/*
 * TestA64LoweringCore.cpp
 *
 * Tests of the core group of the A64 lowering (A64Lowering.cpp): the exact words
 * of three small blocks (a fall-through after no-op guest instructions, a branch
 * to a constant, a conditional branch on a slot), the words of the exits of a
 * trap, a helper and the register branches, the local labels, lower() through
 * an assembler, the refusals, the module relative flavours and a register scan
 * which decodes every word of the lowered blocks. The expected words are
 * assembled by the text assembler (ArmAssemblerStream) from the text written
 * here; the register rule is the one of the register contract (A64Lowering.h).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/AssemblerInterface.h"
#include "dismount/assembler/BinaryDependencies.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The register map of the tests: state x28 and base x27 (both can be changed),
// the guest registers at 0x100 + 8 * id, the temporaries at 0x300 + 16 * n, the
// program counter at 0x400 and the exit reason at 0x408. No guest register is in
// a target register unless m_targetGuest names it
class CoreRegisterMap : public SemanticRegisterMap {
public:
    CoreRegisterMap() : m_state(28), m_base(27), m_targetGuest(0xFFFFFFFF) {}
    virtual bool getTargetRegister(uint guestRegister, uint& targetRegister) const
    {
        if (guestRegister != m_targetGuest)
            return false;
        targetRegister = 0;
        return true;
    }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return m_state; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return m_base; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
    uint m_state;
    uint m_base;
    uint m_targetGuest;
};

// The stack of the first pass binary: the lowering doesn't use it
class CoreTestStack : public StackInterface {
public:
    CoreTestStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source)
    {
        return source;
    }
    RegisterAllocationTable m_registers;
};

// The word the text assembler gives for one line at an address
uint32 assembled(const char* text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), cString(text), address, 0, word, size);
    return word;
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// Start a guest instruction of the block
void beginGuest(SemanticBlock& block, uint64 address, uint size)
{
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), size);
}

// The offset of a label of the result, -1 when the result doesn't define it
int64 labelOffset(const SemanticLoweredBlock& result, const cString& name)
{
    for (cList<SemanticLoweredBlock::LabelDefinition>::iterator l = result.m_labels.begin();
         l != result.m_labels.end(); l++)
    {
        if ((*l).m_name == name)
            return (int64)(*l).m_offset;
    }
    return -1;
}

// The reference of the result to a label, NULL when there is none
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

// The text the stream disassembler prints for one word
cString disassemble(uint32 word, uint64 address)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, ArmFeatureSet::all());
    OpcodePtr opcode = disassembler.next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
    return formatted->string();
}

// True when the token (length chars at text) equals word
bool isToken(const char* text, uint length, const char* word)
{
    uint i = 0;
    for (; word[i] != 0; i++)
    {
        if ((i >= length) || (text[i] != word[i]))
            return false;
    }
    return i == length;
}

// Check one token of the disassembly. A register is one of the prefixes with a number; the
// allowed ones are x9..x17, the state and base registers, v0..v7 and v16..v31 (the w and the
// s, d, q, h, b names are the same registers). Everything else (sp, xzr, lr, x18..x26, x29,
// x30, v8..v15) is counted as disallowed
void checkToken(const char* text, uint length, uint state, uint base,
                uint& registers, uint& disallowed)
{
    if (isToken(text, length, "sp") || isToken(text, length, "wsp") ||
        isToken(text, length, "xzr") || isToken(text, length, "wzr") ||
        isToken(text, length, "lr") || isToken(text, length, "fp"))
    {
        registers++;
        disallowed++;
        return;
    }
    if ((length < 2) || (text[0] == 0))
        return;
    const char kind = text[0];
    if (kind != 'x' && kind != 'w' && kind != 'v' && kind != 'q' && kind != 'd' &&
        kind != 's' && kind != 'h' && kind != 'b')
        return;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return;
        number = number * 10 + (uint)(text[i] - '0');
    }
    registers++;
    bool allowed = false;
    if ((kind == 'x') || (kind == 'w'))
        allowed = ((number >= 9) && (number <= 17)) || (number == state) || (number == base);
    else
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    if (!allowed)
        disallowed++;
}

// The register tokens of the disassembly of one word
void scanWord(uint32 word, uint64 address, uint state, uint base,
              uint& registers, uint& disallowed)
{
    const cString text = disassemble(word, address);
    const cSArray<char> ascii = text.getASCIIstring();
    const char* p = ascii.getBuffer();
    const char* token = p;
    uint length = 0;
    for (;; p++)
    {
        const char c = *p;
        const bool isWordChar = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
                                ((c >= '0') && (c <= '9')) || (c == '_');
        if (isWordChar)
        {
            length++;
            continue;
        }
        if (length != 0)
            checkToken(token, length, state, base, registers, disallowed);
        length = 0;
        token = p + 1;
        if (c == 0)
            break;
    }
}

class TestObjectTestA64LoweringCore : public cTestObject {
public:
    // Lower a block with a register map; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, const SemanticRegisterMap& map,
                         bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, map, result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block, and scan every word of the code for the registers of the contract
    void lowerAndScan(const SemanticBlock& block, const CoreRegisterMap& map,
                      SemanticLoweredBlock& result)
    {
        A64Lowering lowering;
        lowering.lowerBlock(block, map, result);
        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(result.m_code, i), i * 4, map.m_state, map.m_base,
                     registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
    }

    // One NOP and a HINT, then the fall-through: no code but the branch to the next instruction
    void testNopAndFallThrough()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x1000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_NOP, t64, SemanticOperand()));
        beginGuest(block, 0x1004, 2);
        SemanticInstruction hint(SemanticOperation::OP_HINT, t64, SemanticOperand());
        hint.setKind(SemanticOperation::HINT_SPIN);
        block.append(hint);

        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 4);
        // b B_1006 (the fall-through, the end of the second guest instruction)
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("b 0x0", 0));
        TESTS_ASSERT(labelOffset(result, cString("B_1000")) == 0);
        TESTS_ASSERT(labelOffset(result, cString("B_1004")) == 0);
        TESTS_ASSERT(result.m_labels.length() == 2);
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* fall = findDependency(result, cString("B_1006"));
        TESTS_ASSERT(fall != NULL);
        TESTS_ASSERT(fall->m_offset == 0);
        TESTS_ASSERT(fall->m_size == 4);
        TESTS_ASSERT(fall->m_kind == BinaryDependencies::DEP_RELATIVE);
        TESTS_ASSERT(fall->m_fixup == (uint)a64::FIXUP_BRANCH26);
    }

    // A branch to a constant guest address is one b, and the block ends there
    void testBranchToConstant()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x1000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH, t64, SemanticOperand(),
                                         SemanticOperand::guestAddress(0x2000, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 4);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("b 0x0", 0));
        // Only the branch target: no fall-through reference
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* target = findDependency(result, cString("B_2000"));
        TESTS_ASSERT(target != NULL);
        TESTS_ASSERT(target->m_offset == 0);
        TESTS_ASSERT(target->m_fixup == (uint)a64::FIXUP_BRANCH26);
        TESTS_ASSERT(labelOffset(result, cString("B_1000")) == 0);
    }

    // A conditional branch on a 1 bit slot: ldrb, cbz over b B_3000, then b B_1004
    void testConditionalOnSlot()
    {
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x1000, 4);
        const SemanticOperand flag = block.newTemporary(t1);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag,
                                         SemanticOperand::guestAddress(0x3000, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 16);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("ldrb w9, [x28, #0x300]", 0));
        // cbz w9 skips the next word (offset 4 to 12)
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("cbz w9, 0xc", 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("b 0x8", 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("b 0xc", 12));
        const SemanticLoweredBlock::LabelDependency* taken = findDependency(result, cString("B_3000"));
        const SemanticLoweredBlock::LabelDependency* fall = findDependency(result, cString("B_1004"));
        TESTS_ASSERT(result.m_dependencies.length() == 2);
        TESTS_ASSERT(taken != NULL && taken->m_offset == 8);
        TESTS_ASSERT(fall != NULL && fall->m_offset == 12);
        TESTS_ASSERT(taken->m_fixup == (uint)a64::FIXUP_BRANCH26);
        TESTS_ASSERT(fall->m_fixup == (uint)a64::FIXUP_BRANCH26);
    }

    // A trap: pc is the trapping instruction, the reason is EXIT_TRAP | kind << 8 | number << 16
    void testTrap()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x4000, 4);
        SemanticInstruction trap(SemanticOperation::OP_TRAP, t64, SemanticOperand(),
                                 SemanticOperand::immediate(0x80, t64));
        trap.setKind(SemanticOperation::TRAP_SYSTEM_CALL);
        block.append(trap);
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        // reason 4 | 2 << 8 | 0x80 << 16 = 0x800204
        TESTS_ASSERT(result.m_code.getSize() == 24);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("movz x9, #0x4000", 0));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("str x9, [x28, #0x400]", 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("movz x10, #0x204", 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("movk x10, #0x80, lsl #16", 12));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("str x10, [x28, #0x408]", 16));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("b 0x14", 20));
        const SemanticLoweredBlock::LabelDependency* exit =
                                    findDependency(result, SemanticLabel::getExitLabel());
        TESTS_ASSERT(exit != NULL && exit->m_offset == 20);
        TESTS_ASSERT(exit != NULL && exit->m_fixup == (uint)a64::FIXUP_BRANCH26);
        TESTS_ASSERT(result.m_dependencies.length() == 1);
    }

    // A helper without operands: pc is the address after the guest instruction, reason 5 | n << 16
    void testHelper()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x5000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_HELPER, t64, SemanticOperand(),
                                         SemanticOperand::immediate(7, t64)));
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        TESTS_ASSERT(result.m_code.getSize() == 24);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("movz x9, #0x5004", 0));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("str x9, [x28, #0x400]", 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("movz x10, #0x5", 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("movk x10, #0x7, lsl #16", 12));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("str x10, [x28, #0x408]", 16));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("b 0x14", 20));
        TESTS_ASSERT(findDependency(result, SemanticLabel::getExitLabel()) != NULL);
        TESTS_ASSERT(result.m_dependencies.length() == 1);
    }

    // A branch, a call and a return to a register: the same exit with reason 1, 2 and 3
    void testRegisterExits()
    {
        const SemanticType t64 = SemanticType::integer(64);
        const SemanticOperation::Operation ops[] = {
            SemanticOperation::OP_BRANCH_INDIRECT, SemanticOperation::OP_CALL, SemanticOperation::OP_RETURN
        };
        const uint reasons[] = { 1, 2, 3 };
        for (uint i = 0; i < 3; i++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            beginGuest(block, 0x6000, 4);
            block.newTemporary(t64);
            const SemanticOperand target = block.newTemporary(t64);
            block.append(SemanticInstruction(ops[i], t64, SemanticOperand(), target));
            CoreRegisterMap map;
            SemanticLoweredBlock result;
            lowerAndScan(block, map, result);
            // ldr x9 from the target slot; str the pc; movz the reason; str it; b exit
            char text[80];
            snprintf(text, sizeof(text), "ldr x9, [x28, #0x%x]", (unsigned)map.getTemporaryOffset(target.getIndex()));
            TESTS_ASSERT(result.m_code.getSize() == 20);
            TESTS_ASSERT(wordAt(result.m_code, 0) == assembled(text, 0));
            TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("str x9, [x28, #0x400]", 4));
            snprintf(text, sizeof(text), "movz x10, #0x%x", (unsigned)reasons[i]);
            TESTS_ASSERT(wordAt(result.m_code, 2) == assembled(text, 8));
            TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("str x10, [x28, #0x408]", 12));
            TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("b 0x10", 16));
            TESTS_ASSERT(findDependency(result, SemanticLabel::getExitLabel()) != NULL);
        }
    }

    // Local labels: a backward and a forward conditional branch resolved inside the block
    SemanticBlock buildLocalLabelBlock()
    {
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x7000, 4);
        const SemanticOperand flag = block.newTemporary(t1);
        block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(),
                                         SemanticOperand::label(1)));
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag, SemanticOperand::label(1)));
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag, SemanticOperand::label(0)));
        block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(),
                                         SemanticOperand::label(0)));
        return block;
    }

    void testLocalLabels()
    {
        SemanticBlock block = buildLocalLabelBlock();
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        lowerAndScan(block, map, result);
        // 0: ldrb, 4: cbnz to L_1 (offset 0), 8: ldrb, 12: cbnz to L_0 (offset 16), 16: b B_7004
        TESTS_ASSERT(result.m_code.getSize() == 20);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("ldrb w9, [x28, #0x300]", 0));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("cbnz w9, 0x0", 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("ldrb w9, [x28, #0x300]", 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("cbnz w9, 0x10", 12));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("b 0x10", 16));
        // The local labels are resolved: the only reference is the fall-through
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        TESTS_ASSERT(findDependency(result, cString("B_7004")) != NULL);
        TESTS_ASSERT(result.m_labels.length() == 1);
    }

    // A block of 500 labels, each with a forward and a backward cbnz to its neighbours
    // (the last one jumps forward to the first, the first back to the last). Every
    // conditional loads its flag first, so a label is 16 bytes of code. The walk binds
    // every label where it is reached, so the words must resolve to the label offsets
    void testManyLabels()
    {
        const uint count = 500;
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x9000, 4);
        const SemanticOperand flag = block.newTemporary(t1);
        for (uint k = 0; k < count; k++)
        {
            block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64,
                                             SemanticOperand(), SemanticOperand::label(k)));
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                             SemanticOperand(), flag,
                                             SemanticOperand::label((k + 1) % count)));
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                             SemanticOperand(), flag,
                                             SemanticOperand::label((k + count - 1) % count)));
        }
        CoreRegisterMap map;
        SemanticLoweredBlock result;
        A64Lowering lowering;
        lowering.lowerBlock(block, map, result);
        // Four words per label (the labels take no code), then the fall-through branch
        TESTS_ASSERT(result.m_code.getSize() == 16 * count + 4);
        TESTS_ASSERT(result.m_labels.length() == 1);
        TESTS_ASSERT(findDependency(result, cString("B_9004")) != NULL);
        // The reference is written as a branch to itself until the translator links it
        char text[64];
        snprintf(text, sizeof(text), "b 0x%x", (unsigned)(16 * count));
        TESTS_ASSERT(wordAt(result.m_code, 4 * count) == assembled(text, 16 * count));
        for (uint k = 0; k < count; k++)
        {
            const uint at = 16 * k;
            const uint next = 16 * ((k + 1) % count);
            const uint previous = 16 * ((k + count - 1) % count);
            TESTS_ASSERT(wordAt(result.m_code, 4 * k) ==
                         assembled("ldrb w9, [x28, #0x300]", at));
            snprintf(text, sizeof(text), "cbnz w9, 0x%x", (unsigned)next);
            TESTS_ASSERT(wordAt(result.m_code, 4 * k + 1) == assembled(text, at + 4));
            TESTS_ASSERT(wordAt(result.m_code, 4 * k + 2) ==
                         assembled("ldrb w9, [x28, #0x300]", at + 8));
            snprintf(text, sizeof(text), "cbnz w9, 0x%x", (unsigned)previous);
            TESTS_ASSERT(wordAt(result.m_code, 4 * k + 3) == assembled(text, at + 12));
        }
    }

    // lower() writes the words and the references of the block to an assembler
    void testLowerToAssembler()
    {
        const SemanticType t1 = SemanticType::integer(1);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x7000, 4);
        const SemanticOperand flag = block.newTemporary(t1);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                         SemanticOperand(), flag,
                                         SemanticOperand::guestAddress(0x8000, t64)));
        CoreRegisterMap map;
        FirstPassBinaryPtr binary(new FirstPassBinary(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, false));
        binary->createNewBlockWithoutChange(0, StackInterfacePtr(new CoreTestStack(binary)));
        binary->changeBasicBlock(0);
        AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                                binary, OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        A64Lowering lowering;
        lowering.lower(block, map, *assembler);

        const cBuffer& code = binary->getCurrentBlockData();
        TESTS_ASSERT(code.getSize() == 16);
        TESTS_ASSERT(wordAt(code, 0) == assembled("ldrb w9, [x28, #0x300]", 0));
        TESTS_ASSERT(wordAt(code, 1) == assembled("cbz w9, 0xc", 4));
        TESTS_ASSERT(wordAt(code, 2) == assembled("b 0x8", 8));
        TESTS_ASSERT(wordAt(code, 3) == assembled("b 0xc", 12));
        // The two references are branch26 dependencies, as ArmAssembler writes them
        const BinaryDependencies::DependencyObjectList& list =
                                    binary->getCurrentDependecies().getList();
        TESTS_ASSERT(list.length() == 2);
        uint seen = 0;
        for (BinaryDependencies::DependencyObjectList::iterator d = list.begin(); d != list.end(); d++)
        {
            const BinaryDependencies::DependencyObject& dep = *d;
            TESTS_ASSERT(dep.m_type == BinaryDependencies::DEP_RELATIVE);
            TESTS_ASSERT(dep.m_length == 4);
            TESTS_ASSERT(dep.m_shiftRightCount == 2);
            if (dep.m_name == cString("B_8000"))
            {
                TESTS_ASSERT(dep.m_position == 8);
                seen++;
            }
            else if (dep.m_name == cString("B_7004"))
            {
                TESTS_ASSERT(dep.m_position == 12);
                seen++;
            }
        }
        TESTS_ASSERT(seen == 2);
        // A block with local labels is refused by lower()
        SemanticBlock labelled = buildLocalLabelBlock();
        bool refused = false;
        XSTL_TRY
        {
            lowering.lower(labelled, map, *assembler);
        }
        XSTL_CATCH(cException& e)
        {
            refused = true;
            TESTS_ASSERT(cString(e.getMessage()).find(cString("A64 lowering:")) == 0);
        }
        TESTS_ASSERT(refused);
    }

    // The state and the base are x19..x28 and distinct, no guest register is in a target register,
    // and an operation which isn't covered names itself and the guest address
    void testRefusals()
    {
        const SemanticType t64 = SemanticType::integer(64);
        const char* const range = "the state and the memory base must be x19-x28";
        SemanticBlock nop(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(nop, 0x1000, 4);
        nop.append(SemanticInstruction(SemanticOperation::OP_NOP, t64, SemanticOperand()));

        const uint badState[] = { 18, 30, 29 };
        for (uint i = 0; i < 3; i++)
        {
            CoreRegisterMap map;
            map.m_state = badState[i];
            bool thrown = false;
            cString message = lowerFailure(nop, map, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString(range)) < message.length());
            TESTS_ASSERT(message.find(cString("A64 lowering:")) == 0);
        }
        // x18 as the memory base
        {
            CoreRegisterMap map;
            map.m_base = 18;
            bool thrown = false;
            cString message = lowerFailure(nop, map, thrown);
            TESTS_ASSERT(thrown && message.find(cString(range)) < message.length());
        }
        // the state and the base are the same register
        {
            CoreRegisterMap map;
            map.m_base = map.m_state;
            bool thrown = false;
            cString message = lowerFailure(nop, map, thrown);
            TESTS_ASSERT(thrown && message.find(cString("same register")) < message.length());
        }
        // a guest register which lives in a target register
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            beginGuest(block, 0x1000, 4);
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_INDIRECT, t64,
                                             SemanticOperand(),
                                             SemanticOperand::registerOperand(5, t64)));
            CoreRegisterMap map;
            map.m_targetGuest = 5;
            bool thrown = false;
            cString message = lowerFailure(block, map, thrown);
            TESTS_ASSERT(thrown && message.find(cString("target register")) < message.length());
        }
        // a conditional branch to a register is refused, as on AMD64
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            beginGuest(block, 0x1000, 4);
            const SemanticOperand flag = block.newTemporary(SemanticType::integer(1));
            const SemanticOperand target = block.newTemporary(t64);
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                             SemanticOperand(), flag, target));
            CoreRegisterMap map;
            bool thrown = false;
            cString message = lowerFailure(block, map, thrown);
            TESTS_ASSERT(thrown && message.find(cString("to a register")) < message.length());
        }
        // a branch to a local label which the block doesn't define
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            beginGuest(block, 0x1000, 4);
            const SemanticOperand flag = block.newTemporary(SemanticType::integer(1));
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                             SemanticOperand(), flag, SemanticOperand::label(7)));
            CoreRegisterMap map;
            bool thrown = false;
            cString message = lowerFailure(block, map, thrown);
            TESTS_ASSERT(thrown && message.find(cString("A64 lowering: a branch to a label")) == 0);
        }
        // an operation without a lowering names the operation and the guest address
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            beginGuest(block, 0x1000, 4);
            SemanticOperand dest = block.newTemporary(t64);
            block.append(SemanticInstruction(SemanticOperation::OP_BIT_DEPOSIT, t64, dest,
                                             SemanticOperand::immediate(1, t64),
                                             SemanticOperand::immediate(2, t64)));
            CoreRegisterMap map;
            bool thrown = false;
            cString message = lowerFailure(block, map, thrown);
            cString expected("A64 lowering: operation ");
            expected += cString(SemanticOperation::getName(SemanticOperation::OP_BIT_DEPOSIT));
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(expected) == 0);
            TESTS_ASSERT(message.find(cString(" at guest 0x1000: ")) < message.length());
        }
    }

    // An operation without a position independent form refuses a MODULE_RELATIVE
    // source (the multiply, which has none). The exits and the branches of a
    // module relative block are in TestA64LoweringModule.cpp
    void testModuleRelativeRefused()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x1000, 4);
        SemanticOperand dest = block.newTemporary(t64);
        block.append(SemanticInstruction(SemanticOperation::OP_MULTIPLY, t64, dest,
                        SemanticOperand::immediate(0x2000, t64, SemanticOperand::MODULE_RELATIVE),
                        SemanticOperand::immediate(3, t64)));
        bool thrown = false;
        const cString message = lowerFailure(block, CoreRegisterMap(), thrown);
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message.find(cString("no position independent form")) < message.length());
    }

    // Every word of the lowered test blocks decodes to the allowed registers only
    void testRegisterScan()
    {
        // The scan ran on every word of the blocks above, and it saw registers
        TESTS_ASSERT(m_scannedWords == 38);
        TESTS_ASSERT(m_seenRegisters > 0);
        // The scan is not vacuous: an add through x20 (a register of the contract's
        // reserved set) is counted as disallowed, the allowed x9 and x28 are not
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("add x20, x9, x9", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 1);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("str x9, [x28, #0x400]", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 2);
        TESTS_ASSERT(disallowed == 0);
    }

    TestObjectTestA64LoweringCore() : m_scannedWords(0), m_seenRegisters(0) {}

    virtual void test()
    {
        testNopAndFallThrough();
        testBranchToConstant();
        testConditionalOnSlot();
        testTrap();
        testHelper();
        testRegisterExits();
        testLocalLabels();
        testManyLabels();
        testLowerToAssembler();
        testRefusals();
        testModuleRelativeRefused();
        testRegisterScan();
        printf("A64 lowering core tests passed (%u words scanned)\n", (unsigned)m_scannedWords);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, and the register tokens seen
    uint m_scannedWords;
    uint m_seenRegisters;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringCore g_globalTestA64LoweringCore;
