/*
 * TestRV64LoweringCore.cpp
 *
 * Tests of the core group of the RV64 lowering (RV64LoweringCore.cpp): the
 * control flow, the exits and the fall-through.
 *
 *   - the exact words of three control-flow blocks: a branch to a constant
 *     (auipc + jalr), a conditional branch on a slot to a constant (the inverted
 *     test over the jump), and a conditional branch to a local label (a loop);
 *   - the references of those blocks: the label, the field offset, the size of
 *     8 bytes and the fixup kind of the pair;
 *   - the exit blocks (a branch to a register) and the fall-through, checked by
 *     the same words and references;
 *   - a decode scan over every block the tests lower: each word decodes with
 *     RiscvStreamDisassembler, and its text names no register of the contract
 *     (ra, sp, gp, tp, s0/fp, s1-s9, fs0-fs11, or their x numbers; s10 and s11
 *     are the memory base and the state, and are allowed).
 *
 * The instruction words are compared with RiscvAssemblerStream, which
 * assembles the text of each instruction as LLVM writes it (the oracle). The
 * scan runs over every block of this file, and asserts that it scanned words.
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
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvNotation.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// A register map: the state in s11 (x27), the memory base in s10 (x26), the
// guest registers at 0x100 + 8 * id, the temporaries at 0x300 + 16 * n
class CoreRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return regId(27); }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return regId(26); }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    static uint regId(uint n) { return (uint)riscvdis::RISCV_REG_X0 + n; }
};

// The RISC-V base features of the tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// Begin a guest instruction of 4 bytes at 'address'
void beginGuest(SemanticBlock& block, uint64 address)
{
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), 4);
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text at 0x1000
uint32 assembled(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// The text of one word from the stream disassembler (RV64, base features).
// 'valid' is false when the word is an invalid instruction
cString textOf(uint32 word, bool& valid)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, baseFeatures());
    valid = true;
    XSTL_TRY
    {
        OpcodePtr opcode = disassembler.next();
        TESTS_ASSERT(opcode->getOpcodeSize() == 4);
        DefaultOpcodeDataFormatter formatter(1);
        OpcodeFormatterPtr fr = disassembler.getOpcodeFormat(opcode, formatter, 0);
        return fr->string();
    }
    XSTL_CATCH(DisassemblerInvalidOpcodeException&)
    {
        valid = false;
    }
    return cString();
}

// True when the token is a register the lowering never uses (the contract of
// the RISC-V register roles): ra, sp, gp, tp, s0/fp, s1-s9, fs0-fs11, and the
// x numbers of those registers
bool isForbiddenToken(const char* token)
{
    static const char* const forbidden[] = {
        "ra", "sp", "gp", "tp", "s0", "fp",
        "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9",
        "fs0", "fs1", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7", "fs8", "fs9",
        "fs10", "fs11",
        "x1", "x2", "x3", "x4", "x8", "x9",
        "x18", "x19", "x20", "x21", "x22", "x23", "x24", "x25"
    };
    for (uint i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++)
    {
        const char* name = forbidden[i];
        uint k = 0;
        while ((token[k] != 0) && (name[k] != 0) && (token[k] == name[k]))
            k++;
        if ((token[k] == 0) && (name[k] == 0))
            return true;
    }
    return false;
}

// Decode every word of a lowered block and check its text: each decodes, and
// names no forbidden register. Returns the number of words scanned
uint scanBlock(const SemanticLoweredBlock& result)
{
    const uint count = result.m_code.getSize() / 4;
    for (uint i = 0; i < count; i++)
    {
        bool valid = false;
        const uint32 word = wordAt(result.m_code, i);
        const cString text = textOf(word, valid);
        TESTS_ASSERT(valid);
        const cSArray<char> ascii = text.getASCIIstring();
        const char* s = ascii.getBuffer();
        // Split on every character which is not a letter or a digit
        char token[32];
        uint length = 0;
        for (uint c = 0; ; c++)
        {
            const char ch = s[c];
            const bool isWord = ((ch >= 'a') && (ch <= 'z')) || ((ch >= '0') && (ch <= '9'));
            if (isWord && (length < sizeof(token) - 1))
            {
                token[length++] = ch;
                continue;
            }
            if (length != 0)
            {
                token[length] = 0;
                TESTS_ASSERT(!isForbiddenToken(token));
                length = 0;
            }
            if (ch == 0)
                break;
        }
    }
    return count;
}

// The number of words scanned by the tests (the scan must not be vacuous)
uint g_scannedWords = 0;

// Lower a block with the RV64 lowering (base features) and scan its words
void lowerAndScan(const SemanticBlock& block, const SemanticRegisterMap& map,
                  SemanticLoweredBlock& result)
{
    RV64Lowering lowering;
    lowering.setFeatures(baseFeatures());
    lowering.lowerBlock(block, map, result);
    g_scannedWords += scanBlock(result);
}

// The dependency of a name, or NULL
const SemanticLoweredBlock::LabelDependency* findDependency(
                                const SemanticLoweredBlock& result, const cString& name)
{
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = result.m_dependencies.begin();
         d != result.m_dependencies.end(); d++)
    {
        if ((*d).m_name == name)
            return &(*d);
    }
    return NULL;
}

class TestObjectTestRV64LoweringCore : public cTestObject {
public:
    // A branch to a constant guest address: auipc t6, 0 ; jalr zero, 0(t6), the
    // reference to B_2000 at 0 (the pair), and no fall-through (the block ends)
    void testBranchToConstant()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH, t64, SemanticOperand(),
                                         SemanticOperand::guestAddress(0x2000, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 8);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* target = findDependency(result, cString("B_2000"));
        TESTS_ASSERT(target != NULL);
        TESTS_ASSERT(target->m_offset == 0);
        TESTS_ASSERT(target->m_size == 8);
        TESTS_ASSERT(target->m_kind == BinaryDependencies::DEP_RELATIVE);
        TESTS_ASSERT(target->m_fixup == (uint)rv64::FIXUP_PCREL_JALR);
    }

    // A conditional branch on a 1 bit temporary (the slot at 0x300, offset -1280
    // from s11): lbu, andi, then beq over the jump (the test is inverted), and
    // the reference to B_3000 at the auipc. The block falls through after it
    void testConditionalOnSlot()
    {
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        const SemanticOperand flag = block.newTemporary(t1);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag,
                                         SemanticOperand::guestAddress(0x3000, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 28);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("lbu a0, -1280(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("andi a0, a0, 1"));
        // beq a0, zero skips the jump (offset 8 to 20, the fall-through pair)
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("beq a0, zero, 12"));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 6) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(result.m_dependencies.length() == 2);
        const SemanticLoweredBlock::LabelDependency* taken = findDependency(result, cString("B_3000"));
        const SemanticLoweredBlock::LabelDependency* fall = findDependency(result, cString("B_1004"));
        TESTS_ASSERT(taken != NULL && taken->m_offset == 12);
        TESTS_ASSERT(taken != NULL && taken->m_fixup == (uint)rv64::FIXUP_PCREL_JALR);
        // The block falls through to 0x1004 after the test
        TESTS_ASSERT(fall != NULL && fall->m_offset == 20);
        TESTS_ASSERT(fall != NULL && fall->m_fixup == (uint)rv64::FIXUP_PCREL_JALR);
    }

    // A loop on a local label: L_1 is bound at 0, the bne at 4 goes back to it
    // (the 1 bit temporary is loaded zero extended by its lbu), then the
    // fall-through pair
    void testLocalLoop()
    {
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        const SemanticOperand flag = block.newTemporary(t1);
        block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(),
                                         SemanticOperand::label(1)));
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag, SemanticOperand::label(1)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 16);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("lbu a0, -1280(s11)"));
        // bne a0, zero goes back 4 bytes, to the label at 0
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("bne a0, zero, -4"));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("jalr zero, 0(t6)"));
        // Only the fall-through is a reference: the loop is local
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* fall = findDependency(result, cString("B_1004"));
        TESTS_ASSERT(fall != NULL && fall->m_offset == 8);
    }

    // A branch to a register leaves through the exit with EXIT_BRANCH (1): the
    // target is loaded into a2, stored as the pc, the reason into a1 and the
    // reason slot, then the pair to the exit label
    void testIndirectExit()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        const SemanticOperand target = block.newTemporary(t64);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_INDIRECT, t64,
                                         SemanticOperand(), target));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 24);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("ld a2, -1280(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("sd a2, -1024(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("addi a1, zero, 1"));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("sd a1, -1016(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* exit =
                                    findDependency(result, SemanticLabel::getExitLabel());
        TESTS_ASSERT(exit != NULL && exit->m_offset == 16);
        TESTS_ASSERT(exit != NULL && exit->m_fixup == (uint)rv64::FIXUP_PCREL_JALR);
    }

    // A trap: the pc is the trapping instruction (0x4000, lui a2, 4) and the
    // reason is EXIT_TRAP | kind << 8 | number << 16 = 4 | 2 << 8 | 0x80 << 16
    void testTrap()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x4000);
        SemanticInstruction trap(SemanticOperation::OP_TRAP, t64, SemanticOperand(),
                                 SemanticOperand::immediate(0x80, t64));
        trap.setKind(SemanticOperation::TRAP_SYSTEM_CALL);
        block.append(trap);
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 28);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("lui a2, 4"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("sd a2, -1024(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("lui a1, 0x800"));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("addiw a1, a1, 0x204"));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("sd a1, -1016(s11)"));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 6) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        TESTS_ASSERT(findDependency(result, SemanticLabel::getExitLabel()) != NULL);
    }

    // The fall-through of a block with no leaving instruction: one pair to the
    // next guest address, at the end of the block
    void testFallThrough()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        block.append(SemanticInstruction(SemanticOperation::OP_NOP, t64, SemanticOperand()));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 8);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("auipc t6, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("jalr zero, 0(t6)"));
        TESTS_ASSERT(findDependency(result, cString("B_1004")) != NULL);
    }

    // The scan saw the words of every block above: 2 + 7 + 4 + 6 + 7 + 2
    // With near links the jump to a constant guest address is one jal, the
    // reference is a FIXUP_JAL20 of 4 bytes
    void testNearLink()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        beginGuest(block, 0x1000);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH, t64, SemanticOperand(),
                                         SemanticOperand::guestAddress(0x2000, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        RV64Lowering lowering;
        lowering.setFeatures(baseFeatures());
        lowering.setNearLinks(true);
        lowering.lowerBlock(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 4);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("jal zero, 0"));
        const SemanticLoweredBlock::LabelDependency* target = findDependency(result, cString("B_2000"));
        TESTS_ASSERT(target != NULL);
        TESTS_ASSERT(target->m_size == 4);
        TESTS_ASSERT(target->m_fixup == (uint)rv64::FIXUP_JAL20);
    }

    void testScanNotVacuous()
    {
        TESTS_ASSERT(g_scannedWords == 28);
    }

    virtual void test()
    {
        testBranchToConstant();
        testConditionalOnSlot();
        testLocalLoop();
        testIndirectExit();
        testTrap();
        testFallThrough();
        testNearLink();
        testScanNotVacuous();
        printf("RV64 lowering core tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringCore g_globalTestRV64LoweringCore;
