/*
 * TestRV64LoweringDriver.cpp
 *
 * Tests of the RV64 lowering driver (RV64Lowering.cpp):
 *
 *   - the slots: the state bias of 2048, the offsets which fit one load or
 *     store, the far offsets through lui, add and t6 (including the carry case
 *     where the low 12 bits are 0x800 or more), the widths, the float slots;
 *   - the operands and the constants: the values truncated to their width,
 *     the constants of one to six words, the float constants through fmv;
 *   - the refusals: the state and the memory base, a guest register in a target
 *     register, the reserved scratch registers, the module base stub;
 *   - the local branches: the short form, and the long form (inverted branch
 *     over a jal) that a block whose branches are out of range is lowered with;
 *   - the patch of the references (patchFixup) at the edges of the fields.
 *
 * The instruction words are compared with RiscvAssemblerStream, which
 * assembles the text of each instruction as LLVM writes it. The constants are
 * checked by an interpreter of the integer encodings the emitter uses, and the
 * branch fields are decoded from their formats of the RISC-V unprivileged
 * specification. The retried block must decode with RiscvStreamDisassembler.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// A register map: the state in s11 (x27) and the base in s10 (x26) by default,
// the guest registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n.
// The guest register 'inTarget' (if any) lives in a target register
class TestRegisterMap : public SemanticRegisterMap {
public:
    TestRegisterMap(uint state, uint base, uint inTarget = ~0u) :
        m_state(state), m_base(base), m_inTarget(inTarget) {}
    virtual bool getTargetRegister(uint guestRegister, uint& target) const
    {
        if (guestRegister != m_inTarget)
            return false;
        target = 0;
        return true;
    }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return m_state; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return m_base; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    uint m_state;
    uint m_base;
    uint m_inTarget;
};

// The RV64 base features of the tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The id of the RISC-V integer register xn of the register map
uint regId(uint n)
{
    return (uint)riscvdis::RISCV_REG_X0 + n;
}

// The 64 bit immediate of the test blocks
SemanticOperand imm(int64 value)
{
    return SemanticOperand::immediate(value, SemanticType::integer(64));
}

// A block of one RISC-V guest instruction at 0x1000 (an add): the guest
// address of a failure text
void addGuest(SemanticBlock& block, SemanticOperand destination)
{
    const SemanticType type = SemanticType::integer(64);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(SemanticInstruction(SemanticOperation::OP_ADD, type,
                                     destination, imm(1), imm(2)));
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The bits of a word, sign extended from 'bits' bits
int64 signExtend(uint64 value, uint bits)
{
    const uint64 sign = (uint64)1 << (bits - 1);
    return (int64)((value ^ sign) - sign);
}

// The offset of a B-type word (imm[12|10:5] and imm[4:1|11])
int64 branchOffset(uint32 w)
{
    const uint64 imm = ((uint64)(w >> 31) & 1) << 12 | ((uint64)(w >> 7) & 1) << 11 |
                       ((uint64)(w >> 25) & 0x3F) << 5 | ((uint64)(w >> 8) & 0xF) << 1;
    return signExtend(imm, 13);
}

// The offset of a J-type word (imm[20|10:1|11|19:12])
int64 jalOffset(uint32 w)
{
    const uint64 imm = ((uint64)(w >> 31) & 1) << 20 | ((uint64)(w >> 12) & 0xFF) << 12 |
                       ((uint64)(w >> 20) & 1) << 11 | ((uint64)(w >> 21) & 0x3FF) << 1;
    return signExtend(imm, 21);
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text at 0x1000
uint32 assemble(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines, uint count)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i]))
            return false;
    }
    return true;
}

// Decode one word with the stream disassembler (RV64, base features): false
// when the word is an invalid instruction
bool decodes(uint32 word)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, baseFeatures());
    bool valid = true;
    XSTL_TRY
    {
        OpcodePtr opcode = disassembler.next();
        TESTS_ASSERT(opcode->getOpcodeSize() == 4);
    }
    XSTL_CATCH(DisassemblerInvalidOpcodeException&)
    {
        valid = false;
    }
    return valid;
}

// The value of register 'reg' after the first 'count' words of the code, by an
// interpreter of the encodings the constants use: lui, addi, addiw, xori,
// slli, srli, srai, add and sub. False for any other word
bool evaluate(const cBuffer& code, uint count, uint reg, uint64& value)
{
    uint64 x[32];
    for (uint i = 0; i < 32; i++)
        x[i] = 0;
    for (uint i = 0; i < count; i++)
    {
        const uint32 w = wordAt(code, i);
        const uint32 opcode = w & 0x7F;
        const uint rd = (w >> 7) & 31;
        const uint funct3 = (w >> 12) & 7;
        const uint rs1 = (w >> 15) & 31;
        const uint rs2 = (w >> 20) & 31;
        const uint funct7 = w >> 25;
        const uint64 imm = (uint64)(int64)((int32)w >> 20);
        uint64 result = 0;
        switch (opcode)
        {
        case 0x37:  // LUI
            result = (uint64)(int64)(int32)(w & 0xFFFFF000u);
            break;
        case 0x13:  // OP-IMM
            if (funct3 == 0)
                result = x[rs1] + imm;
            else if (funct3 == 4)
                result = x[rs1] ^ imm;
            else if ((funct3 == 1) && ((w >> 26) == 0))
                result = x[rs1] << ((w >> 20) & 63);
            else if ((funct3 == 5) && ((w >> 26) == 0))
                result = x[rs1] >> ((w >> 20) & 63);
            else if ((funct3 == 5) && ((w >> 26) == 0x10))
                result = (uint64)((int64)x[rs1] >> ((w >> 20) & 63));
            else
                return false;
            break;
        case 0x1B:  // ADDIW
            if (funct3 != 0)
                return false;
            result = (uint64)(int64)(int32)((uint32)x[rs1] + (uint32)imm);
            break;
        case 0x33:  // OP
            if (funct3 != 0)
                return false;
            if (funct7 == 0)
                result = x[rs1] + x[rs2];
            else if (funct7 == 0x20)
                result = x[rs1] - x[rs2];
            else
                return false;
            break;
        default:
            return false;
        }
        if (rd != 0)
            x[rd] = result;
    }
    value = x[reg];
    return true;
}

// The driver of one block: the operations of the lowering, public for the tests
class DriverBlock : public RV64BlockLowering {
public:
    DriverBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
                SemanticLoweredBlock& result, bool longBranches = false) :
        RV64BlockLowering(block, map, result, baseFeatures(), false,
                          cString("dismount_module_base"))
    {
        setLongLocalBranches(longBranches);
    }

    void slot(uint rd, uint offset, uint bits) { loadSlot((rv64::Reg)rd, offset, bits); }
    void store(uint rs, uint offset, uint bits) { storeSlot((rv64::Reg)rs, offset, bits); }
    void slotFp(uint fd, uint offset, uint bits) { loadSlotFp((rv64::FReg)fd, offset, bits); }
    void storeFp(uint fs, uint offset, uint bits) { storeSlotFp((rv64::FReg)fs, offset, bits); }
    void constant(uint rd, uint64 value, uint bits) { loadConstant((rv64::Reg)rd, value, bits); }
    void operand(const SemanticOperand& o, uint rd, uint bits) { loadOperand(o, (rv64::Reg)rd, bits); }
    void operandFp(const SemanticOperand& o, uint fd, uint bits, uint scratch)
    {
        loadOperandFp(o, (rv64::FReg)fd, bits, (rv64::Reg)scratch);
    }
    void nops(uint count)
    {
        for (uint i = 0; i < count; i++)
            m_emitter.nop();
    }
    // A local label, defined here (the walk does this for an OP_LABEL)
    void label(const char* name)
    {
        defineLocalLabel(cString(name));
        m_emitter.bind(getLocalEmitterLabel(cString(name)));
    }
    void branch(rv64::BranchOp op, uint a, uint b, const char* name)
    {
        emitLocalBranch(op, (rv64::Reg)a, (rv64::Reg)b, cString(name));
    }
};

// The patch of one reference of 8 bytes (or 4 for a jal) at offset 0 or 4
void patchWords(cBuffer& code, uint offset, rv64::FixupKind kind, uint64 place, uint64 target)
{
    SemanticLoweredBlock::LabelDependency dep;
    dep.m_name = cString("B_1000");
    dep.m_offset = offset;
    dep.m_size = (kind == rv64::FIXUP_JAL20) ? 4 : 8;
    dep.m_kind = BinaryDependencies::DEP_RELATIVE;
    dep.m_fixup = (uint)kind;
    RV64Lowering::patchFixup(code, dep, place, target);
}

// The code of a reference: the words of the instructions with their fields
// zero (the patch fills the immediates). The text is assembled by the oracle
cBuffer codeOf(const char* const* lines, uint count)
{
    cBuffer code(4 * count);
    for (uint i = 0; i < count; i++)
    {
        const uint32 word = assemble(lines[i]);
        for (uint b = 0; b < 4; b++)
            code[4 * i + b] = (uint8)(word >> (8 * b));
    }
    return code;
}

class TestObjectTestRV64LoweringDriver : public cTestObject {
public:
    // The slots of the RISC-V layout (x at 0..0xff, temporaries at 0x200) are
    // one instruction each: the displacement is the offset minus the bias
    void testNearSlots()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        TestRegisterMap map(regId(27), regId(26));
        SemanticLoweredBlock result;
        DriverBlock b(block, map, result);
        b.slot(10, 0, 64);            // ld a0, -2048(s11)
        b.slot(11, 0x200, 64);        // ld a1, -1536(s11)
        b.slot(12, 0x200, 32);        // lwu a2
        b.slot(13, 0x200, 16);        // lhu a3
        b.slot(14, 0x200, 8);         // lbu a4
        b.slot(15, 0x200, 1);         // lbu a5: an i1 is a byte
        b.slot(16, 4095, 64);         // ld a6, 2047(s11): the last one-word offset
        b.store(5, 0x200, 64);        // sd t0
        b.store(6, 0x200, 1);         // sb t1
        b.slotFp(1, 0x200, 32);       // flw ft1
        b.slotFp(2, 0x200, 64);       // fld ft2
        b.storeFp(3, 0x200, 64);      // fsd ft3
        b.finishBlock();

        static const char* const lines[] = {
            "ld a0, -2048(s11)", "ld a1, -1536(s11)", "lwu a2, -1536(s11)",
            "lhu a3, -1536(s11)", "lbu a4, -1536(s11)", "lbu a5, -1536(s11)",
            "ld a6, 2047(s11)", "sd t0, -1536(s11)", "sb t1, -1536(s11)",
            "flw ft1, -1536(s11)", "fld ft2, -1536(s11)", "fsd ft3, -1536(s11)"
        };
        TESTS_ASSERT(sameAsText(result, lines, sizeof(lines) / sizeof(lines[0])));
    }

    // The ARM layout (x at 0x1000, v at 0x1400, temporaries at 0x10000) is far:
    // lui t6, hi; add t6, t6, s11; then the access with lo. The carry case
    // (the low 12 bits of the displacement 0x1900 are 0x900, so hi is 2 and lo
    // is negative) is checked by the offset 0x2100
    void testFarSlots()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        TestRegisterMap map(regId(27), regId(26));
        SemanticLoweredBlock result;
        DriverBlock b(block, map, result);
        b.slot(10, 0x1000, 64);       // displacement 2048: hi 1, lo -2048
        b.slotFp(0, 0x1400, 64);      // displacement 3072: hi 1, lo -1024
        b.store(5, 0x10000, 32);      // displacement 63488: hi 16, lo -2048
        b.slot(11, 0x2000, 64);       // displacement 6144: hi 2, lo -2048
        b.slot(12, 0x2100, 64);       // displacement 6400: hi 2, lo -1792 (carry)
        b.finishBlock();

        static const char* const lines[] = {
            "lui t6, 1", "add t6, t6, s11", "ld a0, -2048(t6)",
            "lui t6, 1", "add t6, t6, s11", "fld ft0, -1024(t6)",
            "lui t6, 16", "add t6, t6, s11", "sw t0, -2048(t6)",
            "lui t6, 2", "add t6, t6, s11", "ld a1, -2048(t6)",
            "lui t6, 2", "add t6, t6, s11", "ld a2, -1792(t6)"
        };
        TESTS_ASSERT(sameAsText(result, lines, sizeof(lines) / sizeof(lines[0])));
    }

    // The constants: the value of the words is the constant, for 64 bit and
    // for the truncated widths; each constant is one to six words
    void testConstants()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        TestRegisterMap map(regId(27), regId(26));

        const uint64 edges[] = {
            0, 1, 2047, 2048, 0x7FF, 0x800, 0xFFF, 0x1000, 0x12345678, 0x80000000ull,
            0xFFFFFFFFull, 0x100000000ull, 0x123456789ABCDEF0ull, 0x8000000000000000ull,
            0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0xDEADBEEFCAFEBABEull,
            0x0000FFFF00000000ull, 0xFFFFFFFF80000000ull
        };
        const uint EDGES = sizeof(edges) / sizeof(edges[0]);
        uint checked = 0;
        uint64 state = 0x9E3779B97F4A7C15ull;
        for (uint i = 0; i < EDGES + 400; i++)
        {
            uint64 value = edges[i < EDGES ? i : 0];
            if (i >= EDGES)
            {
                state = state * 6364136223846793005ull + 1442695040888963407ull;
                value = state >> (state % 64);
                if (i % 3 == 0)
                    value = ~value;
            }
            SemanticLoweredBlock result;
            DriverBlock b(block, map, result);
            b.constant(10, value, 64);
            b.finishBlock();
            const uint words = result.m_code.getSize() / 4;
            TESTS_ASSERT((words >= 1) && (words <= 6));
            TESTS_ASSERT(rv64::RV64Emitter::moveImmediateLength(value, baseFeatures(), true) == 4 * words);
            uint64 got = 0;
            TESTS_ASSERT(evaluate(result.m_code, words, 10, got));
            TESTS_ASSERT(got == value);
            checked++;
        }
        TESTS_ASSERT(checked == EDGES + 400);

        // A constant of a narrower width is truncated to it
        const uint64 wide = 0x123456789ull;
        const uint bits[] = { 1, 8, 16, 32 };
        const uint64 expected[] = { 1, 0x89, 0x6789, 0x23456789 };
        for (uint i = 0; i < 4; i++)
        {
            SemanticLoweredBlock result;
            DriverBlock b(block, map, result);
            b.constant(10, wide, bits[i]);
            b.finishBlock();
            uint64 got = 0;
            TESTS_ASSERT(evaluate(result.m_code, result.m_code.getSize() / 4, 10, got));
            TESTS_ASSERT(got == expected[i]);
        }
    }

    // The operands: a constant, a temporary (a slot) and a float through an
    // integer scratch; the float of 32 bits is moved with fmv.w.x
    void testOperands()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        TestRegisterMap map(regId(27), regId(26));

        // A temporary 3 is at 0x330: displacement -1232, which fits
        SemanticLoweredBlock slots;
        DriverBlock s(block, map, slots);
        s.operand(SemanticOperand::temporary(3, type), 10, 64);
        s.operandFp(SemanticOperand::temporary(3, type), 1, 64, 5);
        s.finishBlock();
        static const char* const slotLines[] = {
            "ld a0, -1232(s11)", "fld ft1, -1232(s11)"
        };
        TESTS_ASSERT(sameAsText(slots, slotLines, 2));

        // The float 1.0 of 32 bits: its bits through t0, then fmv.w.x only
        SemanticLoweredBlock floatBits;
        DriverBlock f(block, map, floatBits);
        f.operandFp(imm(0x3F800000), 1, 32, 5);
        f.finishBlock();
        const uint words = floatBits.m_code.getSize() / 4;
        TESTS_ASSERT(words >= 2);
        TESTS_ASSERT(wordAt(floatBits.m_code, words - 1) == assemble("fmv.w.x ft1, t0"));
        uint64 bitsValue = 0;
        TESTS_ASSERT(evaluate(floatBits.m_code, words - 1, 5, bitsValue));
        TESTS_ASSERT(bitsValue == 0x3F800000ull);

        // The float 1.0 of 64 bits: fmv.d.x
        SemanticLoweredBlock doubleBits;
        DriverBlock d(block, map, doubleBits);
        d.operandFp(imm(0x3FF0000000000000ll), 1, 64, 5);
        d.finishBlock();
        const uint doubleWords = doubleBits.m_code.getSize() / 4;
        TESTS_ASSERT(wordAt(doubleBits.m_code, doubleWords - 1) == assemble("fmv.d.x ft1, t0"));
        uint64 doubleValue = 0;
        TESTS_ASSERT(evaluate(doubleBits.m_code, doubleWords - 1, 5, doubleValue));
        TESTS_ASSERT(doubleValue == 0x3FF0000000000000ull);

        // An i32 constant operand is its low 32 bits, zero extended
        SemanticLoweredBlock truncated;
        DriverBlock t(block, map, truncated);
        t.operand(imm(0x1FFFFFFFFll), 10, 32);
        t.finishBlock();
        uint64 low = 0;
        TESTS_ASSERT(evaluate(truncated.m_code, truncated.m_code.getSize() / 4, 10, low));
        TESTS_ASSERT(low == 0xFFFFFFFFull);
    }

    // The register map: the state and the base are s1-s11 and distinct, and a
    // guest register which lives in a target register is refused
    void testRefusals()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        SemanticLoweredBlock result;

        const TestRegisterMap same(regId(27), regId(27));
        const TestRegisterMap outsideState(regId(8), regId(26));
        const TestRegisterMap outsideBase(regId(27), regId(10));
        const TestRegisterMap* maps[] = { &same, &outsideState, &outsideBase };
        const char* texts[] = {
            "the state and the memory base are the same register",
            "the state and memory base must be s1-s11",
            "the state and memory base must be s1-s11"
        };
        uint refused = 0;
        for (uint m = 0; m < 3; m++)
        {
            cString message;
            bool thrown = false;
            XSTL_TRY
            {
                DriverBlock b(block, *maps[m], result);
            }
            XSTL_CATCH(cException& e)
            {
                thrown = true;
                message = cString(e.getMessage());
            }
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString(texts[m])) < message.length());
            refused++;
        }
        TESTS_ASSERT(refused == 3);

        // A guest register in a target register: the block is refused in the
        // constructor, with the failure text of the lowering
        SemanticBlock targetBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(targetBlock, SemanticOperand::registerOperand(regId(5), type));
        const TestRegisterMap inTarget(regId(27), regId(26), regId(5));
        bool thrown = false;
        cString message;
        XSTL_TRY
        {
            DriverBlock b(targetBlock, inTarget, result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message.find(cString("a guest register which lives in a target register")) <
                     message.length());

        // The reserved scratch registers: no operand is loaded into t5 or t6,
        // a slot is not stored from t6, and a float operand has no t5 or t6
        // scratch. Each refusal names the operation and the guest address
        const TestRegisterMap map(regId(27), regId(26));
        uint scratchRefused = 0;
        for (uint variant = 0; variant < 4; variant++)
        {
            DriverBlock b(block, map, result);
            cString text;
            bool failed = false;
            XSTL_TRY
            {
                if (variant == 0)
                    b.operand(imm(1), 31, 64);
                else if (variant == 1)
                    b.operand(imm(1), 30, 64);
                else if (variant == 2)
                    b.store(31, 0x200, 64);
                else
                    b.operandFp(imm(1), 1, 32, 31);
            }
            XSTL_CATCH(cException& e)
            {
                failed = true;
                text = cString(e.getMessage());
            }
            TESTS_ASSERT(failed);
            TESTS_ASSERT(text.find(cString("RV64 lowering: operation")) < text.length());
            TESTS_ASSERT(text.find(cString("at guest 0x1000")) < text.length());
            scratchRefused++;
        }
        TESTS_ASSERT(scratchRefused == 4);

        // A module relative constant has no base until the module group is written
        bool moduleRefused = false;
        XSTL_TRY
        {
            DriverBlock b(block, map, result);
            b.operand(SemanticOperand::immediate(8, type, SemanticOperand::MODULE_RELATIVE), 10, 64);
        }
        XSTL_CATCH(cException&)
        {
            moduleRefused = true;
        }
        TESTS_ASSERT(moduleRefused);

        // The floating point callee-saved registers are reserved (fs0 is f8): a
        // float operand loaded into it is refused by the emitter
        DriverBlock reservedFp(block, map, result);
        cString fpText;
        bool fpFailed = false;
        XSTL_TRY
        {
            reservedFp.operandFp(imm(1), 8, 32, 10);
        }
        XSTL_CATCH(cException& e)
        {
            fpFailed = true;
            fpText = cString(e.getMessage());
        }
        TESTS_ASSERT(fpFailed);
        TESTS_ASSERT(fpText.find(cString("a reserved floating point register is used")) <
                     fpText.length());

        // A module relative constant loads the module base into t5 (the module group,
        // RV64LoweringModule.cpp), then the offset is added in the operand's register
        SemanticLoweredBlock moduleOperand;
        DriverBlock m(block, map, moduleOperand);
        m.operand(SemanticOperand::immediate(8, type, SemanticOperand::MODULE_RELATIVE), 10, 64);
        m.finishBlock();
        static const char* const moduleLines[] = {
            "auipc t5, 0", "ld t5, 0(t5)", "addi a0, t5, 8"
        };
        TESTS_ASSERT(sameAsText(moduleOperand, moduleLines, 3));
    }

    // The local branches: the short form is one B-type word; the long form is
    // the inverted branch over a jal, and the block with a branch beyond +-4 KiB
    // is refused by finish() with RV64RangeError, and lowered again in the long
    // form, whose branch targets are right (the words decode)
    void testLocalBranches()
    {
        const SemanticType type = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        addGuest(block, block.newTemporary(type));
        TestRegisterMap map(regId(27), regId(26));

        // Short: a backward branch over two nops, offset -8
        SemanticLoweredBlock shortBlock;
        DriverBlock s(block, map, shortBlock);
        s.label("L_0");
        s.nops(2);
        s.branch(rv64::BranchOp::BEQ, 10, 10, "L_0");
        s.finishBlock();
        TESTS_ASSERT(shortBlock.m_code.getSize() == 12);
        TESTS_ASSERT(branchOffset(wordAt(shortBlock.m_code, 2)) == -8);
        TESTS_ASSERT((wordAt(shortBlock.m_code, 2) & 0x7F) == 0x63);

        // A branch to a label the block doesn't define is refused
        SemanticLoweredBlock undefined;
        bool refused = false;
        XSTL_TRY
        {
            DriverBlock u(block, map, undefined);
            u.branch(rv64::BranchOp::BEQ, 10, 10, "L_9");
            u.finishBlock();
        }
        XSTL_CATCH(cException&)
        {
            refused = true;
        }
        TESTS_ASSERT(refused);

        // The retry block: L_0 at 0, a forward branch to L_1 at 0, 5000 nops,
        // L_1, and a backward branch to L_0. The forward branch and the
        // backward branch are over 4 KiB, so the short form is refused
        // (RV64RangeError from finish), and the long form is written
        const uint NOPS = 5000;
        SemanticLoweredBlock shortForm;
        bool rangeError = false;
        XSTL_TRY
        {
            DriverBlock first(block, map, shortForm);
            first.label("L_0");
            first.branch(rv64::BranchOp::BNE, 10, 11, "L_1");
            first.nops(NOPS);
            first.label("L_1");
            first.branch(rv64::BranchOp::BEQ, 10, 10, "L_0");
            first.finishBlock();
        }
        XSTL_CATCH(rv64::RV64RangeError&)
        {
            rangeError = true;
        }
        TESTS_ASSERT(rangeError);

        SemanticLoweredBlock longForm;
        DriverBlock second(block, map, longForm, true);
        second.label("L_0");
        second.branch(rv64::BranchOp::BNE, 10, 11, "L_1");
        second.nops(NOPS);
        second.label("L_1");
        second.branch(rv64::BranchOp::BEQ, 10, 10, "L_0");
        second.finishBlock();

        // Word 0: beq a0, a1 over the jal (+8); word 1: jal zero to L_1 at 20008
        const uint total = 2 + NOPS + 2;
        TESTS_ASSERT(longForm.m_code.getSize() == 4 * total);
        TESTS_ASSERT((wordAt(longForm.m_code, 0) & 0x7F) == 0x63);
        TESTS_ASSERT(((wordAt(longForm.m_code, 0) >> 12) & 7) == 0);   // BEQ: the inverse of BNE
        TESTS_ASSERT(branchOffset(wordAt(longForm.m_code, 0)) == 8);
        TESTS_ASSERT((wordAt(longForm.m_code, 1) & 0x7F) == 0x6F);
        TESTS_ASSERT(jalOffset(wordAt(longForm.m_code, 1)) == 4 * (2 + NOPS) - 4);
        for (uint i = 0; i < NOPS; i++)
            TESTS_ASSERT(wordAt(longForm.m_code, 2 + i) == 0x00000013u);

        // Word 2 + NOPS: bne a0, a0 over the jal (+8); the jal goes back to L_0 at 0
        const uint back = 2 + NOPS;
        TESTS_ASSERT((wordAt(longForm.m_code, back) & 0x7F) == 0x63);
        TESTS_ASSERT(((wordAt(longForm.m_code, back) >> 12) & 7) == 1);   // BNE: the inverse of BEQ
        TESTS_ASSERT(branchOffset(wordAt(longForm.m_code, back)) == 8);
        TESTS_ASSERT((wordAt(longForm.m_code, back + 1) & 0x7F) == 0x6F);
        TESTS_ASSERT(jalOffset(wordAt(longForm.m_code, back + 1)) == -4 * (int64)(back + 1));

        // The words of the block decode (the nops and the four control words)
        TESTS_ASSERT(decodes(wordAt(longForm.m_code, 0)));
        TESTS_ASSERT(decodes(wordAt(longForm.m_code, 1)));
        TESTS_ASSERT(decodes(wordAt(longForm.m_code, 2)));
        TESTS_ASSERT(decodes(wordAt(longForm.m_code, back)));
        TESTS_ASSERT(decodes(wordAt(longForm.m_code, back + 1)));
    }

    // patchFixup: the jal field at its edges (+-1 MiB), the pairs at their
    // edges (+-2 GiB) and the hi20 carry, against the text of the instructions
    void testPatchFixup()
    {
        const uint64 place = 0x10000;
        static const char* const jalLines[] = { "jal zero, 0" };
        static const char* const pairLines[] = { "auipc t6, 0", "jalr zero, 0(t6)" };

        // jal zero: the range is -2^20 .. 2^20 - 2 (one word)
        cBuffer high = codeOf(jalLines, 1);
        patchWords(high, 0, rv64::FIXUP_JAL20, place, place + 0xFFFFE);
        TESTS_ASSERT(jalOffset(wordAt(high, 0)) == 0xFFFFE);
        cBuffer low = codeOf(jalLines, 1);
        patchWords(low, 0, rv64::FIXUP_JAL20, place, place - 0x100000);
        TESTS_ASSERT(jalOffset(wordAt(low, 0)) == -0x100000);
        TESTS_ASSERT(rv64::RV64Emitter::isInRange(rv64::FIXUP_JAL20, 0x100000 - 2));
        TESTS_ASSERT(!rv64::RV64Emitter::isInRange(rv64::FIXUP_JAL20, 0x100000));
        TESTS_ASSERT(!rv64::RV64Emitter::isInRange(rv64::FIXUP_JAL20, -0x100002));

        bool rangeError = false;
        XSTL_TRY
        {
            cBuffer distant = codeOf(jalLines, 1);
            patchWords(distant, 0, rv64::FIXUP_JAL20, place, place + 0x100000);
        }
        XSTL_CATCH(rv64::RV64RangeError&)
        {
            rangeError = true;
        }
        TESTS_ASSERT(rangeError);

        // The pair: auipc t6, hi; jalr zero, lo(t6). The expected words are
        // the text of the two instructions for the hi20 and the signed lo12
        struct Pair {
            int64 m_distance;
            const char* m_auipc;
            const char* m_jalr;
        };
        const Pair pairs[] = {
            { 0x7FE,         "auipc t6, 0",        "jalr zero, 2046(t6)" },
            { 0x800,         "auipc t6, 1",        "jalr zero, -2048(t6)" },
            { 0x7FFFF7FEll,  "auipc t6, 0x7ffff",  "jalr zero, 2046(t6)" },
            { -0x80000800ll, "auipc t6, 0x80000",  "jalr zero, -2048(t6)" }
        };
        const uint PAIRS = sizeof(pairs) / sizeof(pairs[0]);
        for (uint p = 0; p < PAIRS; p++)
        {
            cBuffer code = codeOf(pairLines, 2);
            patchWords(code, 0, rv64::FIXUP_PCREL_JALR, place,
                       place + (uint64)pairs[p].m_distance);
            TESTS_ASSERT(wordAt(code, 0) == assemble(pairs[p].m_auipc));
            TESTS_ASSERT(wordAt(code, 1) == assemble(pairs[p].m_jalr));
        }

        // A pair at offset 4 of a longer code (after a jal): the distance is
        // from the place of the pair, and the jal word is not changed
        static const char* const afterJal[] = { "jal zero, 0", "auipc t6, 0", "jalr zero, 0(t6)" };
        cBuffer second = codeOf(afterJal, 3);
        const uint32 jalBefore = wordAt(second, 0);
        patchWords(second, 4, rv64::FIXUP_PCREL_JALR, place, place + 4 + 0x800);
        TESTS_ASSERT(wordAt(second, 0) == jalBefore);
        TESTS_ASSERT(wordAt(second, 1) == assemble("auipc t6, 1"));
        TESTS_ASSERT(wordAt(second, 2) == assemble("jalr zero, -2048(t6)"));

        // The distances just outside the range of hi20 (2^31 - 2049 and
        // -2^31 - 2048 are the last valid ones) are refused
        const int64 outside[] = { 0x7FFFF800ll, -0x80000801ll };
        for (uint o = 0; o < 2; o++)
        {
            bool outRange = false;
            XSTL_TRY
            {
                cBuffer code = codeOf(pairLines, 2);
                patchWords(code, 0, rv64::FIXUP_PCREL_JALR, place, place + (uint64)outside[o]);
            }
            XSTL_CATCH(rv64::RV64RangeError&)
            {
                outRange = true;
            }
            TESTS_ASSERT(outRange);
            TESTS_ASSERT(!rv64::RV64Emitter::isInRange(rv64::FIXUP_PCREL_JALR, outside[o]));
        }
        TESTS_ASSERT(rv64::RV64Emitter::isInRange(rv64::FIXUP_PCREL_JALR, 0x7FFFF7FEll));
        TESTS_ASSERT(rv64::RV64Emitter::isInRange(rv64::FIXUP_PCREL_JALR, -0x80000800ll));

        // A reference of the wrong size is refused
        bool wrongSize = false;
        XSTL_TRY
        {
            SemanticLoweredBlock::LabelDependency dep;
            dep.m_name = cString("B_1000");
            dep.m_offset = 0;
            dep.m_size = 4;
            dep.m_kind = BinaryDependencies::DEP_RELATIVE;
            dep.m_fixup = (uint)rv64::FIXUP_PCREL_JALR;
            cBuffer code = codeOf(pairLines, 2);
            RV64Lowering::patchFixup(code, dep, place, place + 8);
        }
        XSTL_CATCH(cException&)
        {
            wrongSize = true;
        }
        TESTS_ASSERT(wrongSize);
    }

    virtual void test()
    {
        testNearSlots();
        testFarSlots();
        testConstants();
        testOperands();
        testRefusals();
        testLocalBranches();
        testPatchFixup();
        printf("RV64 lowering driver tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringDriver g_globalTestRV64LoweringDriver;
