/*
 * TestRV64LoweringShift.cpp
 *
 * Tests of the shift and rotate group of the RV64 lowering (RV64LoweringShift.cpp):
 *
 *   - the coverage predicate over the operations and the types;
 *   - the exact words of a few lowered shapes (a constant and a variable shift,
 *     the Zbb rotate, the composed 16 bit rotate), written as text and assembled
 *     by RiscvAssemblerStream, which is the oracle;
 *   - the semantics: every word of the block is run by an interpreter of the
 *     encodings the group writes (the base integer forms, the loads and stores of
 *     the slots, and Zbb MINU, ROL, ROR, RORI and their W forms), for the base
 *     features and for the Zbb features. The results are compared with the
 *     definition of each operation, written here (a count of the width or more
 *     gives 0 for the logical shifts and the sign fill for the arithmetic shift,
 *     a rotation is taken modulo the width), not with the code under test;
 *   - the words decode with the stream disassembler for the feature set of the block;
 *   - the refusals: a 1 bit shift, a destination of another width, and a count
 *     which is not an integer.
 *
 * The temporaries of the blocks are at 0x300 + 16 * n and the state is s11
 * (x27), so the slot of temporary n is at displacement 0x300 + 16 * n - 2048
 * from s11. The interpreter keeps the state as a 4 KiB array indexed by the
 * slot offset (s11 holds 2048).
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

// The register map of the tests: the state s11 and the base s10, the guest
// registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n
class ShiftRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 features of the tests: the base (RV64GC), or the base with Zbb
RiscvFeatureSet features(bool withZbb)
{
    RiscvFeatureSet set;
    TESTS_ASSERT(set.parse(withZbb ? "rv64gc_zbb" : "rv64gc"));
    return set;
}

// The word of one line of text, as RiscvAssemblerStream encodes it at 0x1000
uint32 assemble(const char* text, bool withZbb)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              features(withZbb), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines,
                uint count, bool withZbb)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i], withZbb))
            return false;
    }
    return true;
}

// Decode one word with the stream disassembler for the feature set: false when
// the word is an invalid instruction
bool decodes(uint32 word, bool withZbb)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, features(withZbb));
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

// The lowering of one block: the shift group (through lowerOperation, as the
// walk does), without the fall-through and the exits
class ShiftBlock : public RV64BlockLowering {
public:
    ShiftBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
               SemanticLoweredBlock& result, bool withZbb) :
        RV64BlockLowering(block, map, result, features(withZbb), false,
                          cString("dismount_module_base"))
    {
    }
    void operation(const SemanticInstruction& instruction)
    {
        lowerOperation(instruction);
    }
    void finish()
    {
        finishBlock();
    }
};

// Lower every instruction of the block in order and return the result
SemanticLoweredBlock lowerAll(const SemanticBlock& block, bool withZbb)
{
    SemanticLoweredBlock result;
    const ShiftRegisterMap map;
    ShiftBlock lowering(block, map, result, withZbb);
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        lowering.operation(*i);
    lowering.finish();
    return result;
}

// A block of one guest instruction at 0x1000 with the instructions appended
SemanticBlock newBlock(OpcodeSubsystems::DisassemblerType guest)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The displacement from s11 of the slot of temporary n
int slotOf(uint temporary)
{
    return (int)(0x300 + 16 * temporary) - 2048;
}

// The message of the exception of a lowering, or empty when it is not refused
cString refusalOf(const SemanticBlock& block)
{
    cString message;
    XSTL_TRY
    {
        lowerAll(block, false);
    }
    XSTL_CATCH(cException& e)
    {
        message = cString(e.getMessage());
    }
    return message;
}

// The state of the interpreter: the 4 KiB of slots (the address is the slot
// offset, s11 holds 2048) and the integer registers
struct Machine {
    uint8 m_memory[4096];
    uint64 m_x[32];
};

uint64 signExtend(uint64 value, uint bits)
{
    if (bits == 64)
        return value;
    const uint64 sign = (uint64)1 << (bits - 1);
    value &= ((uint64)1 << bits) - 1;
    return (value ^ sign) - sign;
}

// Runs the words of the block. Returns false for a word which the interpreter
// does not know (a word of the group is one of these forms)
bool run(const cBuffer& code, Machine& m)
{
    m.m_x[0] = 0;
    for (uint i = 0; i < code.getSize() / 4; i++)
    {
        const uint32 w = wordAt(code, i);
        const uint opcode = w & 0x7F;
        const uint rd = (w >> 7) & 31;
        const uint funct3 = (w >> 12) & 7;
        const uint rs1 = (w >> 15) & 31;
        const uint rs2 = (w >> 20) & 31;
        const uint funct7 = w >> 25;
        const uint64 a = m.m_x[rs1];
        const uint64 b = m.m_x[rs2];
        const uint64 immI = (uint64)(int64)((int32)w >> 20);
        uint64 result = 0;
        bool writes = (rd != 0);
        switch (opcode)
        {
        case 0x37:  // LUI
            result = (uint64)(int64)(int32)(w & 0xFFFFF000u);
            break;
        case 0x03:  // loads: LB LH LW LD LBU LHU LWU
        {
            const uint64 address = a + immI;
            if (address >= 4096)
                return false;
            uint64 value = 0;
            const uint size = (funct3 & 3) == 0 ? 1 : ((funct3 & 3) == 1 ? 2 : ((funct3 & 3) == 2 ? 4 : 8));
            for (uint k = 0; k < size; k++)
                value |= (uint64)m.m_memory[address + k] << (8 * k);
            if (funct3 > 6)
                return false;
            result = (funct3 < 4) ? signExtend(value, 8 * size) : value;
            break;
        }
        case 0x23:  // stores: SB SH SW SD
        {
            const uint64 address = a + (uint64)(int64)(((int32)(w & 0xFE000000u) >> 20) |
                                                       (int32)((w >> 7) & 31));
            const uint size = (funct3 == 0) ? 1 : ((funct3 == 1) ? 2 : ((funct3 == 2) ? 4 : 8));
            if ((funct3 > 3) || (address + size > 4096))
                return false;
            for (uint k = 0; k < size; k++)
                m.m_memory[address + k] = (uint8)(b >> (8 * k));
            writes = false;
            break;
        }
        case 0x13:  // OP-IMM
            switch (funct3)
            {
            case 0: result = a + immI; break;
            case 1:
                if ((w >> 26) != 0)
                    return false;
                result = a << ((w >> 20) & 63);
                break;
            case 3: result = (a < immI) ? 1 : 0; break;
            case 4: result = a ^ immI; break;
            case 6: result = a | immI; break;
            case 7: result = a & immI; break;
            case 5:
            {
                const uint shamt = (w >> 20) & 63;
                if ((w >> 26) == 0)
                    result = a >> shamt;
                else if ((w >> 26) == 0x10)
                    result = (uint64)((int64)a >> shamt);
                else if ((w >> 26) == 0x18)
                    result = (a >> shamt) | (shamt == 0 ? 0 : (a << (64 - shamt)));
                else
                    return false;
                break;
            }
            default:
                return false;
            }
            break;
        case 0x1B:  // OP-IMM-32: RORIW (the 32 bit rotation, sign extended)
        {
            if ((funct3 != 5) || (funct7 != 0x30))
                return false;
            const uint shamt = (w >> 20) & 31;
            const uint32 v = (uint32)a;
            const uint32 r = (shamt == 0) ? v : ((v >> shamt) | (v << (32 - shamt)));
            result = signExtend(r, 32);
            break;
        }
        case 0x33:  // OP: the base register forms and the Zbb forms
            if (funct7 == 0x00)
            {
                switch (funct3)
                {
                case 0: result = a + b; break;
                case 1: result = a << (b & 63); break;
                case 3: result = (a < b) ? 1 : 0; break;
                case 4: result = a ^ b; break;
                case 5: result = a >> (b & 63); break;
                case 6: result = a | b; break;
                case 7: result = a & b; break;
                default: return false;
                }
            } else if ((funct7 == 0x20) && (funct3 == 0))
                result = a - b;
            else if ((funct7 == 0x20) && (funct3 == 5))
                result = (uint64)((int64)a >> (b & 63));
            else if (funct7 == 0x05)
            {
                switch (funct3)
                {
                case 5: result = (a < b) ? a : b; break;   // MINU
                default: return false;
                }
            } else if (funct7 == 0x30)
            {
                const uint shamt = (uint)(b & 63);
                if (funct3 == 1)
                    result = shamt ? ((a << shamt) | (a >> (64 - shamt))) : a;
                else if (funct3 == 5)
                    result = shamt ? ((a >> shamt) | (a << (64 - shamt))) : a;
                else
                    return false;
            } else
                return false;
            break;
        case 0x3B:  // OP-32: ROLW and RORW (rotate the low 32 bits, sign extended)
        {
            if ((funct7 != 0x30) || ((funct3 != 1) && (funct3 != 5)))
                return false;
            const uint shamt = (uint)(b & 31);
            const uint32 v = (uint32)a;
            uint32 r = v;
            if (shamt != 0)
                r = (funct3 == 1) ? ((v << shamt) | (v >> (32 - shamt)))
                                  : ((v >> shamt) | (v << (32 - shamt)));
            result = signExtend(r, 32);
            break;
        }
        default:
            return false;
        }
        if (writes)
            m.m_x[rd] = result;
    }
    return true;
}

// Write the little endian bytes of a value of 'bits' bits at the slot offset
void writeSlot(Machine& m, uint temporary, uint bits, uint64 value)
{
    const uint offset = 0x300 + 16 * temporary;
    for (uint k = 0; k < bits / 8; k++)
        m.m_memory[offset + k] = (uint8)(value >> (8 * k));
}

// The little endian bytes of the destination slot (temporary 2)
uint64 readResult(const Machine& m, uint bits)
{
    const uint offset = 0x300 + 16 * 2;
    uint64 value = 0;
    for (uint k = 0; k < bits / 8; k++)
        value |= (uint64)m.m_memory[offset + k] << (8 * k);
    return value;
}

// The definition of each operation, on a value of 'bits' bits and a count
// (unsigned, of any width): a count of the width or more gives 0 for the
// logical shifts and the sign fill for the arithmetic shift; a rotation is
// taken modulo the width
uint64 expected(SemanticOperation::Operation operation, uint bits, uint64 value, uint64 count)
{
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    const uint64 v = value & mask;
    switch (operation)
    {
    case SemanticOperation::OP_SHIFT_LEFT:
        return (count >= bits) ? 0 : ((v << count) & mask);
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
        return (count >= bits) ? 0 : (v >> count);
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    {
        const uint64 shift = (count >= bits) ? (bits - 1) : count;
        return ((uint64)((int64)signExtend(v, bits) >> shift)) & mask;
    }
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
    {
        const uint n = (uint)(count % bits);
        if (n == 0)
            return v;
        if (operation == SemanticOperation::OP_ROTATE_LEFT)
            return ((v << n) | (v >> (bits - n))) & mask;
        return ((v >> n) | (v << (bits - n))) & mask;
    }
    default:
        return 0;
    }
}

// The IR operation of the test, with the count as a slot (variable) or an
// immediate (constant) of countBits bits
SemanticBlock shiftBlock(SemanticOperation::Operation operation, uint bits, uint countBits,
                         bool isConstant, uint64 count)
{
    SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticOperand countOperand = isConstant ?
        SemanticOperand::immediate((int64)count, SemanticType::integer(countBits)) :
        SemanticOperand::temporary(1, SemanticType::integer(countBits));
    SemanticInstruction shift(operation, SemanticType::integer(bits),
        SemanticOperand::temporary(2, SemanticType::integer(bits)),
        SemanticOperand::temporary(0, SemanticType::integer(bits)),
        countOperand);
    block.append(shift);
    return block;
}

// The lowering of one shift of a value and a count (variable: the count is in
// temporary 1, of countBits): the result of the block, and whether every word
// is one the interpreter runs and decodes
bool checkOne(SemanticOperation::Operation operation, uint bits, uint countBits,
              bool isConstant, uint64 value, uint64 count, bool withZbb)
{
    const SemanticBlock block = shiftBlock(operation, bits, countBits, isConstant, count);
    const SemanticLoweredBlock lowered = lowerAll(block, withZbb);
    const cBuffer& code = lowered.m_code;
    TESTS_ASSERT(code.getSize() > 0);
    for (uint i = 0; i < code.getSize() / 4; i++)
        TESTS_ASSERT(decodes(wordAt(code, i), withZbb));

    Machine m;
    for (uint i = 0; i < 4096; i++)
        m.m_memory[i] = 0;
    for (uint i = 0; i < 32; i++)
        m.m_x[i] = 0;
    m.m_x[27] = 2048;   // the state register s11
    m.m_x[26] = 0;      // the memory base s10
    writeSlot(m, 0, bits, value);
    if (!isConstant)
        writeSlot(m, 1, countBits, count);
    TESTS_ASSERT(run(code, m));
    return readResult(m, bits) == expected(operation, bits, value, count);
}

const SemanticOperation::Operation kShiftOperations[] = {
    SemanticOperation::OP_SHIFT_LEFT,
    SemanticOperation::OP_SHIFT_RIGHT_LOGICAL,
    SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC,
    SemanticOperation::OP_ROTATE_LEFT,
    SemanticOperation::OP_ROTATE_RIGHT,
};
const uint kShiftOperationCount = sizeof(kShiftOperations) / sizeof(kShiftOperations[0]);

const uint kWidths[] = { 8, 16, 32, 64 };
const uint kWidthCount = sizeof(kWidths) / sizeof(kWidths[0]);

// The values of a width: the edges and some patterns
uint64 valueOf(uint index, uint bits)
{
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    const uint64 values[] = {
        0, 1, mask, mask >> 1, (uint64)1 << (bits - 1),
        0x5A5A5A5A5A5A5A5AULL, 0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL,
    };
    return values[index] & mask;
}
const uint kValueCount = 8;

// The counts: the edges of the width, the modulo wrap of the hardware (64 and
// 32), and the values past it; only those which fit countBits
uint64 countOf(uint index)
{
    const uint64 counts[] = { 0, 1, 2, 7, 8, 15, 16, 31, 32, 33, 63, 64, 65, 127, 128, 200, 255 };
    return counts[index];
}
const uint kCountCount = 17;

// Every count of countBits which fits the count type
bool countFits(uint64 count, uint countBits)
{
    return (countBits >= 64) || (count < ((uint64)1 << countBits));
}

class TestObjectTestRV64LoweringShift : public cTestObject {
public:
    // The predicate: the shifts and rotates of 8 to 64 bit integers, and no other
    void testPredicate()
    {
        for (uint o = 0; o < kShiftOperationCount; o++)
        {
            for (uint w = 0; w < kWidthCount; w++)
                TESTS_ASSERT(rv64lowering::isSupportedShift(kShiftOperations[o],
                                                           SemanticType::integer(kWidths[w])));
            TESTS_ASSERT(!rv64lowering::isSupportedShift(kShiftOperations[o], SemanticType::integer(1)));
            TESTS_ASSERT(!rv64lowering::isSupportedShift(kShiftOperations[o],
                                                        SemanticType::floating(SemanticType::FLOAT_SINGLE)));
        }
        TESTS_ASSERT(!rv64lowering::isSupportedShift(SemanticOperation::OP_ADD, SemanticType::integer(32)));
        TESTS_ASSERT(!rv64lowering::isSupportedShift(SemanticOperation::OP_AND, SemanticType::integer(64)));
    }

    // The exact words of four shapes: a 64 bit variable shift (base), a 32 bit
    // variable rotate (Zbb), a constant arithmetic shift of a byte (base), and a
    // constant rotate of a half word, composed (base)
    void testExactWords()
    {
        // The variable logical shift left of 64 bits, the count masked to 0
        // when it is not below the width
        {
            SemanticBlock block = shiftBlock(SemanticOperation::OP_SHIFT_LEFT, 64, 64, false, 0);
            const SemanticLoweredBlock lowered = lowerAll(block, false);
            char load0[32], load1[32], store[32];
            snprintf(load0, sizeof(load0), "ld a0, %d(s11)", slotOf(0));
            snprintf(load1, sizeof(load1), "ld a1, %d(s11)", slotOf(1));
            snprintf(store, sizeof(store), "sd a0, %d(s11)", slotOf(2));
            const char* lines[] = {
                load0, load1, "sll a0, a0, a1", "sltiu t0, a1, 64",
                "sub t0, zero, t0", "and a0, a0, t0", store
            };
            TESTS_ASSERT(sameAsText(lowered, lines, 7, false));
        }
        // The variable 32 bit rotate to the left, with Zbb: one word
        {
            SemanticBlock block = shiftBlock(SemanticOperation::OP_ROTATE_LEFT, 32, 32, false, 0);
            const SemanticLoweredBlock lowered = lowerAll(block, true);
            char load0[32], load1[32], store[32];
            snprintf(load0, sizeof(load0), "lwu a0, %d(s11)", slotOf(0));
            snprintf(load1, sizeof(load1), "lwu a1, %d(s11)", slotOf(1));
            snprintf(store, sizeof(store), "sw a0, %d(s11)", slotOf(2));
            const char* lines[] = { load0, load1, "rolw a0, a0, a1", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 4, true));
        }
        // The constant arithmetic shift of a byte by 3: sign extended, then sra
        {
            SemanticBlock block = shiftBlock(SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, 8, 8, true, 3);
            const SemanticLoweredBlock lowered = lowerAll(block, false);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lbu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sb a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "slli a0, a0, 56", "srai a0, a0, 56", "srai a0, a0, 3", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 5, false));
        }
        // The constant rotate to the right of a half word by 5, composed (no Zbb)
        {
            SemanticBlock block = shiftBlock(SemanticOperation::OP_ROTATE_RIGHT, 16, 8, true, 5);
            const SemanticLoweredBlock lowered = lowerAll(block, false);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lhu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sh a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "srli t0, a0, 5", "slli a0, a0, 11", "or a0, a0, t0", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 5, false));
        }
    }

    // Every operation, width, count width and value, variable and constant
    // counts, for both feature sets: the interpreter and the definition agree
    void testSemantics()
    {
        uint checked = 0;
        for (int zbb = 0; zbb < 2; zbb++)
        {
            for (uint o = 0; o < kShiftOperationCount; o++)
            {
                for (uint w = 0; w < kWidthCount; w++)
                {
                    const uint bits = kWidths[w];
                    const uint countWidths[2] = { 8, bits };
                    for (uint c = 0; c < 2; c++)
                    {
                        if ((c == 1) && (bits == 8))
                            continue;
                        for (uint v = 0; v < kValueCount; v++)
                        {
                            for (uint k = 0; k < kCountCount; k++)
                            {
                                const uint64 count = countOf(k);
                                if (!countFits(count, countWidths[c]))
                                    continue;
                                TESTS_ASSERT(checkOne(kShiftOperations[o], bits, countWidths[c],
                                                      false, valueOf(v, bits), count, zbb != 0));
                                TESTS_ASSERT(checkOne(kShiftOperations[o], bits, countWidths[c],
                                                      true, valueOf(v, bits), count, zbb != 0));
                                checked += 2;
                            }
                        }
                    }
                }
            }
        }
        // Every count value of the 8 bit count, for the wraps and the clamps
        for (int zbb = 0; zbb < 2; zbb++)
        {
            for (uint o = 0; o < kShiftOperationCount; o++)
            {
                for (uint w = 0; w < kWidthCount; w++)
                {
                    for (uint count = 0; count < 256; count += 5)
                    {
                        TESTS_ASSERT(checkOne(kShiftOperations[o], kWidths[w], 8, false,
                                              valueOf(5, kWidths[w]), count, zbb != 0));
                        checked++;
                    }
                }
            }
        }
        TESTS_ASSERT(checked > 0);
        printf("RV64 lowering shift semantics: %u cases, both feature sets\n", (unsigned int)checked);
    }

    // The refusals: a 1 bit shift is not in the group, a destination of another
    // width, and a count which is not an integer
    void testRefusals()
    {
        uint refused = 0;
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction rotate(SemanticOperation::OP_ROTATE_LEFT, SemanticType::integer(1),
                SemanticOperand::temporary(2, SemanticType::integer(1)),
                SemanticOperand::temporary(0, SemanticType::integer(1)),
                SemanticOperand::temporary(1, SemanticType::integer(8)));
            block.append(rotate);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction shift(SemanticOperation::OP_SHIFT_LEFT, SemanticType::integer(32),
                SemanticOperand::temporary(2, SemanticType::integer(16)),
                SemanticOperand::temporary(0, SemanticType::integer(32)),
                SemanticOperand::temporary(1, SemanticType::integer(8)));
            block.append(shift);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the destination is not of the width of the operand")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction shift(SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, SemanticType::integer(32),
                SemanticOperand::temporary(2, SemanticType::integer(32)),
                SemanticOperand::temporary(0, SemanticType::integer(32)),
                SemanticOperand::temporary(1, SemanticType::floating(SemanticType::FLOAT_SINGLE)));
            block.append(shift);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the shift count is not an integer")) < message.length());
            refused++;
        }
        TESTS_ASSERT(refused == 3);
    }

    virtual void test()
    {
        testPredicate();
        testExactWords();
        testSemantics();
        testRefusals();
        printf("RV64 lowering shift tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringShift g_globalTestRV64LoweringShift;
