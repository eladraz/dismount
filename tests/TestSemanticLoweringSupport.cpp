/*
 * TestSemanticLoweringSupport.cpp
 *
 * Tests of the target-neutral lowering pieces (SemanticLoweredBlock.h and
 * SemanticLoweringSupport.h):
 *
 *   - the label names equal AMD64Lowering's for many addresses, the exit
 *     label is AMD64Lowering's, and the local and block name predicates;
 *   - the exit reason values and shifts equal AMD64Lowering's;
 *   - the walk of BlockLoweringBase, with a test target that records its
 *     calls: the B_ labels and their offsets, the fall-through (unset and
 *     set, and not after a branch, a return or a trap), the local labels,
 *     the module relative refusal, the failure text, the register checks
 *     of getSlotOffset(), the operand helpers and the width masks;
 *   - getGuestFloatRules for each guest, and the refusal of a guest without
 *     rules.
 *
 * The expected values are written out here, or taken from AMD64Lowering,
 * never from the code under test.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/BinaryDependencies.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "dismount/proc/ia32/AMD64Lowering.h"
#include "dismount/proc/ia32/IA32Semantics.h"

namespace {

// The addresses of the label tests
const uint64 LABEL_ADDRESSES[] = {
    0, 1, 0x10, 0xdeadbeef, 0x140001000ULL, 0xffffffffffffffffULL
};
const uint LABEL_ADDRESSES_COUNT = sizeof(LABEL_ADDRESSES) / sizeof(LABEL_ADDRESSES[0]);

// The text of a name
cString text(const char* value)
{
    return cString(value);
}

// The 64 bit immediate of the test blocks
SemanticOperand imm(int64 value)
{
    return SemanticOperand::immediate(value, SemanticType::integer(64));
}

// The register map of the test target: state in x15, base in x14, the guest
// registers at 0x100 + 8 * id, the temporaries at 0x300 + 16 * n, except guest
// register 'inTarget' which lives in target register 19
class TestRegisterMap : public SemanticRegisterMap {
public:
    TestRegisterMap() : m_inTarget(0xFFFF) {}
    virtual bool getTargetRegister(uint guestRegister,
                                   uint& targetRegister) const
    {
        if (guestRegister != m_inTarget)
            return false;
        targetRegister = 19;
        return true;
    }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return 15; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return 14; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
    uint m_inTarget;
};

// A target which records the walk. Each IR instruction it lowers writes 4
// bytes; an unconditional leave is a branch, a return or a trap. The public
// methods expose the protected helpers of the base to the tests.
class RecordingLowering : public BlockLoweringBase {
public:
    using BlockLoweringBase::isConstant;
    using BlockLoweringBase::isModuleRelative;
    RecordingLowering(const SemanticBlock& block,
                      const SemanticRegisterMap& map,
                      SemanticLoweredBlock& result) :
        BlockLoweringBase(block, map, result, text("TestTarget")),
        m_offset(0), m_operations(0), m_fallThroughs(0),
        m_fallThroughAddress(0), m_fallThroughOffset(0), m_finishes(0),
        m_lastIndex(0), m_lastGuest(0), m_lastBits(0),
        m_failOperation(SemanticOperation::OP_NOP), m_failReason(0),
        m_hasModuleForm(false)
    {
    }

    // The walk, the records
    uint m_offset;
    uint m_operations;
    uint m_fallThroughs;
    uint64 m_fallThroughAddress;
    uint m_fallThroughOffset;
    uint m_finishes;
    uint m_lastIndex;
    uint64 m_lastGuest;
    uint m_lastBits;
    // The operation which fails, and its reason (failure test); no reason
    // (the default) means that nothing fails
    SemanticOperation::Operation m_failOperation;
    const char* m_failReason;
    // hasModuleRelativeForm() answer
    bool m_hasModuleForm;

    // Public views of the protected helpers
    uint slot(const SemanticOperand& operand) { return getSlotOffset(operand); }
    uint64 constant(const SemanticOperand& operand, uint bits)
    {
        return getConstant(operand, bits);
    }
    uint width(const SemanticType& type, uint widths)
    {
        return getWidth(type, widths);
    }
    uint mask(uint bits) { return getWidthMask(bits); }
    void defineLocal(const cString& name) { defineLocalLabel(name); }
    bool lookupLocal(const cString& name, uint& offset)
    {
        return lookupLocalLabel(name, offset);
    }
    cString localName(const SemanticOperand& label)
    {
        return getLocalLabel(label);
    }
    void failWith(const char* reason) { fail(reason); }

protected:
    virtual bool lowerOperation(const SemanticInstruction& instruction)
    {
        m_operations++;
        m_lastIndex = getIndex();
        m_lastGuest = getGuestAddress();
        m_lastBits = getTypeBits();
        const SemanticOperation::Operation operation =
                                        instruction.getOperation();
        if ((m_failReason != 0) && (operation == m_failOperation))
            fail(m_failReason);
        if (operation == SemanticOperation::OP_RETURN)
        {
            // A reference the target leaves to the link
            addDependency(SemanticLabel::getExitLabel(), m_offset, 4,
                          BinaryDependencies::DEP_RELATIVE, 0);
        }
        m_offset += 4;
        return (operation == SemanticOperation::OP_BRANCH) ||
               (operation == SemanticOperation::OP_RETURN) ||
               (operation == SemanticOperation::OP_TRAP);
    }
    virtual void emitFallThroughJump(uint64 address)
    {
        m_fallThroughs++;
        m_fallThroughAddress = address;
        m_fallThroughOffset = m_offset;
        m_offset += 4;
    }
    virtual uint getCodeOffset() const { return m_offset; }
    virtual void finishOperation(const SemanticInstruction&) { m_finishes++; }
    virtual bool hasModuleRelativeForm(const SemanticInstruction&) const
    {
        return m_hasModuleForm;
    }
};

// Build a block of one guest instruction per IR instruction: the guest
// addresses 0x1000, 0x1003 and 0x1008 (sizes 3, 5 and 2), the operations
// ADD, SUBTRACT and AND
void buildThreeInstructions(SemanticBlock& block)
{
    const SemanticType type = SemanticType::integer(64);
    const SemanticOperand dst = block.newTemporary(type);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 3);
    block.append(SemanticInstruction(SemanticOperation::OP_ADD, type, dst,
                                     imm(1), imm(2)));
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1003), 5);
    block.append(SemanticInstruction(SemanticOperation::OP_SUBTRACT, type,
                                     dst, imm(3), imm(4)));
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1008), 2);
    block.append(SemanticInstruction(SemanticOperation::OP_AND, type, dst,
                                     imm(5), imm(6)));
}

// Append a one-instruction guest instruction at 'address' with the operation
void appendGuest(SemanticBlock& block, uint64 address,
                 SemanticOperation::Operation operation)
{
    const SemanticType type = SemanticType::integer(64);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, address), 4);
    block.append(SemanticInstruction(operation, type,
                                     SemanticOperand(), imm(7)));
}

// Return true if the result defines 'name' at 'offset'
bool hasLabel(const SemanticLoweredBlock& result, const cString& name,
              uint offset)
{
    for (cList<SemanticLoweredBlock::LabelDefinition>::iterator l =
            result.m_labels.begin(); l != result.m_labels.end(); l++)
        if (((*l).m_name == name) && ((*l).m_offset == offset))
            return true;
    return false;
}

// Lower 'block' with a RecordingLowering, and return the failure text, or
// an empty text when it lowers. A non-null 'reason' makes the 'failOperation'
// instruction fail with it; a null 'reason' lets every instruction lower
cString lowerAndCatch(SemanticBlock& block, const SemanticRegisterMap& map,
                      SemanticLoweredBlock& result,
                      SemanticOperation::Operation failOperation,
                      const char* reason, bool& thrown)
{
    RecordingLowering lowering(block, map, result);
    lowering.m_failOperation = failOperation;
    lowering.m_failReason = reason;
    thrown = false;
    cString message;
    XSTL_TRY
    {
        lowering.lower();
    }
    XSTL_CATCH(cException& e)
    {
        thrown = true;
        message = cString(e.getMessage());
    }
    return message;
}

class TestObjectTestSemanticLoweringSupport : public cTestObject {
public:
    // The label names of the exit and the blocks equal AMD64Lowering's
    void testLabelNames()
    {
        for (uint i = 0; i < LABEL_ADDRESSES_COUNT; i++)
        {
            const uint64 address = LABEL_ADDRESSES[i];
            const cString expected = AMD64Lowering::getBlockLabel(address);
            TESTS_ASSERT(SemanticLabel::getBlockLabel(address) == expected);
            TESTS_ASSERT(SemanticLabel::isBlockLabelName(expected));
            TESTS_ASSERT(!SemanticLabel::isLocalLabelName(expected));
        }
        TESTS_ASSERT(SemanticLabel::getBlockLabel(0xdeadbeef) == text("B_deadbeef"));
        TESTS_ASSERT(SemanticLabel::getBlockLabel(0xffffffffffffffffULL) ==
                     text("B_ffffffffffffffff"));
        TESTS_ASSERT(SemanticLabel::getExitLabel() == text("dismount_exit"));
        // Two targets, two names: the AMD64 name stays its own
        TESTS_ASSERT(!(SemanticLabel::getExitLabel() ==
                       AMD64Lowering::getExitLabel()));
        TESTS_ASSERT(!SemanticLabel::isBlockLabelName(
                                    SemanticLabel::getExitLabel()));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(
                                    SemanticLabel::getExitLabel()));
    }

    void testLabelPredicates()
    {
        TESTS_ASSERT(SemanticLabel::isLocalLabelName(text("L_0")));
        TESTS_ASSERT(SemanticLabel::isLocalLabelName(text("L_12")));
        TESTS_ASSERT(SemanticLabel::isLocalLabelName(text("L_007")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("L_")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("L_1a")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("L1")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("l_1")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("B_1")));
        TESTS_ASSERT(!SemanticLabel::isLocalLabelName(text("")));
        TESTS_ASSERT(SemanticLabel::isBlockLabelName(text("B_1")));
        TESTS_ASSERT(SemanticLabel::isBlockLabelName(text("B_deadbeef")));
        TESTS_ASSERT(!SemanticLabel::isBlockLabelName(text("B_")));
        TESTS_ASSERT(!SemanticLabel::isBlockLabelName(text("B_DEAD")));
        TESTS_ASSERT(!SemanticLabel::isBlockLabelName(text("B_1g")));
        TESTS_ASSERT(!SemanticLabel::isBlockLabelName(text("L_1")));
    }

    // The exit values and the shifts are AMD64Lowering's
    void testExitValues()
    {
        TESTS_ASSERT((int)SemanticExit::EXIT_NONE == (int)AMD64Lowering::EXIT_NONE);
        TESTS_ASSERT((int)SemanticExit::EXIT_BRANCH == (int)AMD64Lowering::EXIT_BRANCH);
        TESTS_ASSERT((int)SemanticExit::EXIT_CALL == (int)AMD64Lowering::EXIT_CALL);
        TESTS_ASSERT((int)SemanticExit::EXIT_RETURN == (int)AMD64Lowering::EXIT_RETURN);
        TESTS_ASSERT((int)SemanticExit::EXIT_TRAP == (int)AMD64Lowering::EXIT_TRAP);
        TESTS_ASSERT((int)SemanticExit::EXIT_HELPER == (int)AMD64Lowering::EXIT_HELPER);
        TESTS_ASSERT(SemanticExit::EXIT_TRAP_KIND_SHIFT ==
                     AMD64Lowering::EXIT_TRAP_KIND_SHIFT);
        TESTS_ASSERT(SemanticExit::EXIT_TRAP_NUMBER_SHIFT ==
                     AMD64Lowering::EXIT_TRAP_NUMBER_SHIFT);
        TESTS_ASSERT(SemanticExit::EXIT_HELPER_NUMBER_SHIFT ==
                     AMD64Lowering::EXIT_HELPER_NUMBER_SHIFT);
        // The published numbers
        TESTS_ASSERT(SemanticExit::EXIT_HELPER == 5);
        TESTS_ASSERT(SemanticExit::EXIT_INSTRUCTION == 6);
        TESTS_ASSERT(SemanticExit::EXIT_TRAP_KIND_SHIFT == 8);
        TESTS_ASSERT(SemanticExit::EXIT_TRAP_NUMBER_SHIFT == 16);
    }

    // The published helper numbers of IA-32: append only, never renumbered
    void testHelperNumbers()
    {
        TESTS_ASSERT(ia32dis::IA32_HELPER_CPUID == 0);
        TESTS_ASSERT(ia32dis::IA32_HELPER_RDTSC == 1);
        TESTS_ASSERT(ia32dis::IA32_HELPER_IN == 2);
        TESTS_ASSERT(ia32dis::IA32_HELPER_OUT == 3);
        TESTS_ASSERT(ia32dis::IA32_HELPER_DECIMAL_ADJUST == 4);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_F2XM1 == 5);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FYL2X == 6);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FYL2XP1 == 7);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FPATAN == 8);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FPTAN == 9);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FSIN == 10);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FCOS == 11);
        TESTS_ASSERT(ia32dis::IA32_HELPER_X87_FSINCOS == 12);
        TESTS_ASSERT(ia32dis::IA32_HELPER_RECIPROCAL_ESTIMATE == 13);
        TESTS_ASSERT(ia32dis::IA32_HELPER_RECIPROCAL_SQRT_ESTIMATE == 14);
        TESTS_ASSERT(ia32dis::IA32_HELPER_RDTSCP == 15);
        // A new helper raises the count and adds its line above
        TESTS_ASSERT(ia32dis::IA32_HELPERS_COUNT == 16);
    }

    // The labels, the offsets and the context of a three instruction block
    void testWalkLabels()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        buildThreeInstructions(block);
        TestRegisterMap map;
        SemanticLoweredBlock result;
        RecordingLowering lowering(block, map, result);
        lowering.lower();

        TESTS_ASSERT(lowering.m_operations == 3);
        TESTS_ASSERT(lowering.m_lastIndex == 2);
        TESTS_ASSERT(lowering.m_lastGuest == 0x1008);
        TESTS_ASSERT(lowering.m_lastBits == 64);
        TESTS_ASSERT(lowering.m_finishes == 3);
        TESTS_ASSERT(result.m_labels.length() == 3);
        TESTS_ASSERT(hasLabel(result, text("B_1000"), 0));
        TESTS_ASSERT(hasLabel(result, text("B_1003"), 4));
        TESTS_ASSERT(hasLabel(result, text("B_1008"), 8));
        TESTS_ASSERT(result.m_dependencies.length() == 0);
    }

    // Unset: the block continues after its last guest instruction (0x100a)
    // and the jump is written after the three instructions. Set: the address
    // set is the one used
    void testFallThrough()
    {
        TestRegisterMap map;
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            buildThreeInstructions(block);
            SemanticLoweredBlock result;
            RecordingLowering lowering(block, map, result);
            lowering.lower();
            TESTS_ASSERT(lowering.m_fallThroughs == 1);
            TESTS_ASSERT(lowering.m_fallThroughAddress == 0x100a);
            TESTS_ASSERT(lowering.m_fallThroughOffset == 12);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            buildThreeInstructions(block);
            block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, 0x2000));
            SemanticLoweredBlock result;
            RecordingLowering lowering(block, map, result);
            lowering.lower();
            TESTS_ASSERT(lowering.m_fallThroughs == 1);
            TESTS_ASSERT(lowering.m_fallThroughAddress == 0x2000);
        }
    }

    // A block that ends with a branch, a return or a trap has no fall-through.
    // An OP_NOP after the branch keeps that end; an operation after it
    // continues the block
    void testNoFallThroughAfterLeave()
    {
        TestRegisterMap map;
        const SemanticOperation::Operation leaves[] = {
            SemanticOperation::OP_BRANCH, SemanticOperation::OP_RETURN,
            SemanticOperation::OP_TRAP
        };
        for (uint i = 0; i < 3; i++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            appendGuest(block, 0x1000, leaves[i]);
            appendGuest(block, 0x1004, SemanticOperation::OP_NOP);
            SemanticLoweredBlock result;
            RecordingLowering lowering(block, map, result);
            lowering.lower();
            TESTS_ASSERT(lowering.m_fallThroughs == 0);
            TESTS_ASSERT(lowering.m_finishes == 2);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            appendGuest(block, 0x1000, SemanticOperation::OP_BRANCH);
            appendGuest(block, 0x1004, SemanticOperation::OP_ADD);
            SemanticLoweredBlock result;
            RecordingLowering lowering(block, map, result);
            lowering.lower();
            TESTS_ASSERT(lowering.m_fallThroughs == 1);
            TESTS_ASSERT(lowering.m_fallThroughAddress == 0x1008);
        }
    }

    // An OP_LABEL defines L_<n> at the code offset without reaching the
    // target, and the label can be looked up after it
    void testLocalLabels()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        const SemanticType type = SemanticType::integer(64);
        const SemanticOperand label = block.newLabel();
        block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
        block.append(SemanticInstruction(SemanticOperation::OP_LABEL, type,
                                         SemanticOperand(), label));
        block.append(SemanticInstruction(SemanticOperation::OP_ADD, type,
                                         block.newTemporary(type), imm(1), imm(2)));
        TestRegisterMap map;
        SemanticLoweredBlock result;
        RecordingLowering lowering(block, map, result);
        lowering.lower();
        // The label took no code and the ADD was the only operation
        TESTS_ASSERT(lowering.m_operations == 1);
        // The LABEL and the ADD (the fall-through jump has no call)
        TESTS_ASSERT(lowering.m_finishes == 2);
        TESTS_ASSERT(lowering.localName(label) == text("L_0"));
        uint offset = 0xffff;
        TESTS_ASSERT(lowering.lookupLocal(text("L_0"), offset));
        TESTS_ASSERT(offset == 0);
        TESTS_ASSERT(!lowering.lookupLocal(text("L_1"), offset));
        TESTS_ASSERT(hasLabel(result, text("B_1000"), 0));

        // A second definition of the same label is refused
        SemanticBlock twice(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        const SemanticOperand again = twice.newLabel();
        twice.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x2000), 4);
        twice.append(SemanticInstruction(SemanticOperation::OP_LABEL, type,
                                         SemanticOperand(), again));
        twice.append(SemanticInstruction(SemanticOperation::OP_LABEL, type,
                                         SemanticOperand(), again));
        SemanticLoweredBlock twiceResult;
        bool thrown = false;
        cString message = lowerAndCatch(twice, map, twiceResult,
                                        SemanticOperation::OP_NOP, 0, thrown);
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message == text("TestTarget lowering: operation label<64 bits> "
                                     "at guest 0x2000: a local label is defined twice"));
    }

    // The failure text: "<target> lowering: operation <name><N bits> at guest
    // 0x<va>: <reason>" for the instruction that fails
    void testFailureText()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        buildThreeInstructions(block);
        TestRegisterMap map;
        SemanticLoweredBlock result;
        bool thrown = false;
        cString message = lowerAndCatch(block, map, result,
                                        SemanticOperation::OP_SUBTRACT,
                                        "the reason", thrown);
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message == text("TestTarget lowering: operation subtract<64 bits> "
                                     "at guest 0x1003: the reason"));

        // A failure of the first instruction names its own guest address
        SemanticLoweredBlock other;
        message = lowerAndCatch(block, map, other, SemanticOperation::OP_ADD,
                                "first", thrown);
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message == text("TestTarget lowering: operation add<64 bits> "
                                     "at guest 0x1000: first"));
    }

    // getSlotOffset: the state offset of a guest register, the temporary
    // offset, a guest register in a target register is refused, a constant
    // is refused
    void testSlotOffset()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TestRegisterMap map;
        map.m_inTarget = 7;
        SemanticLoweredBlock result;
        RecordingLowering lowering(block, map, result);
        const SemanticType type = SemanticType::integer(64);
        TESTS_ASSERT(lowering.slot(SemanticOperand::registerOperand(5, type)) == 0x128);
        TESTS_ASSERT(lowering.slot(SemanticOperand::temporary(2, type)) == 0x320);

        // Outside of a lowering the context is the one of OP_NOP, index 0
        bool refused = false;
        try
        {
            lowering.slot(SemanticOperand::registerOperand(7, type));
        }
        catch (cException& e)
        {
            refused = (cString(e.getMessage()) ==
                       text("TestTarget lowering: operation nop<0 bits> at guest 0x0: "
                            "a guest register which lives in a target register is not "
                            "implemented"));
        }
        TESTS_ASSERT(refused);
        TESTS_EXCEPTION(lowering.slot(imm(3)));
    }

    // The operand helpers: constants, truncation, the MODULE_RELATIVE flag,
    // the width masks and checks
    void testOperandHelpers()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TestRegisterMap map;
        SemanticLoweredBlock result;
        RecordingLowering lowering(block, map, result);
        const SemanticType type = SemanticType::integer(64);

        TESTS_ASSERT(RecordingLowering::isConstant(imm(1)));
        TESTS_ASSERT(RecordingLowering::isConstant(
                SemanticOperand::guestAddress(0x1000, type)));
        TESTS_ASSERT(!RecordingLowering::isConstant(
                                SemanticOperand::registerOperand(1, type)));
        TESTS_ASSERT(!RecordingLowering::isConstant(
                                SemanticOperand::temporary(0, type)));

        TESTS_ASSERT(lowering.constant(
                SemanticOperand::immediate(0x1ff, SemanticType::integer(8)), 8) == 0xff);
        TESTS_ASSERT(lowering.constant(imm(3), 1) == 1);
        TESTS_ASSERT(lowering.constant(imm(2), 1) == 0);
        TESTS_ASSERT(lowering.constant(imm(0x12345), 16) == 0x2345);
        TESTS_ASSERT(lowering.constant(imm(-1), 64) == 0xffffffffffffffffULL);

        const SemanticOperand relative = SemanticOperand::immediate(
                0x40, type, SemanticOperand::MODULE_RELATIVE);
        TESTS_ASSERT(RecordingLowering::isModuleRelative(relative));
        TESTS_ASSERT(!RecordingLowering::isModuleRelative(imm(0x40)));

        TESTS_ASSERT(lowering.mask(1) == RecordingLowering::WIDTH_1);
        TESTS_ASSERT(lowering.mask(8) == RecordingLowering::WIDTH_8);
        TESTS_ASSERT(lowering.mask(16) == RecordingLowering::WIDTH_16);
        TESTS_ASSERT(lowering.mask(32) == RecordingLowering::WIDTH_32);
        TESTS_ASSERT(lowering.mask(64) == RecordingLowering::WIDTH_64);
        TESTS_ASSERT(lowering.mask(128) == RecordingLowering::WIDTH_128);
        TESTS_ASSERT(lowering.mask(24) == 0);
        TESTS_ASSERT(RecordingLowering::WIDTH_INTEGERS ==
                     (RecordingLowering::WIDTH_8 | RecordingLowering::WIDTH_16 |
                      RecordingLowering::WIDTH_32 | RecordingLowering::WIDTH_64));
        TESTS_ASSERT(lowering.width(SemanticType::integer(32),
                                    RecordingLowering::WIDTH_ALL) == 32);
        TESTS_ASSERT(lowering.width(SemanticType::integer(1),
                                    RecordingLowering::WIDTH_ALL) == 1);
        bool refused = false;
        try
        {
            lowering.width(SemanticType::integer(128), RecordingLowering::WIDTH_ALL);
        }
        catch (cException&)
        {
            refused = true;
        }
        TESTS_ASSERT(refused);
    }

    // A MODULE_RELATIVE source is refused by an operation without that form,
    // and accepted when the target has it
    void testModuleRelative()
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        const SemanticType type = SemanticType::integer(64);
        block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
        block.append(SemanticInstruction(SemanticOperation::OP_ADD, type,
                block.newTemporary(type), SemanticOperand::immediate(
                        0x40, type, SemanticOperand::MODULE_RELATIVE), imm(1)));
        TestRegisterMap map;

        bool thrown = false;
        SemanticLoweredBlock refusedResult;
        cString message = lowerAndCatch(block, map, refusedResult,
                                        SemanticOperation::OP_NOP, 0, thrown);
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(message == text("TestTarget lowering: operation add<64 bits> at "
                                     "guest 0x1000: MODULE_RELATIVE constant operand: "
                                     "this operation has no position independent form"));

        SemanticLoweredBlock result;
        RecordingLowering lowering(block, map, result);
        lowering.m_hasModuleForm = true;
        lowering.lower();
        TESTS_ASSERT(lowering.m_operations == 1);
    }

    // The float policy of each guest, and the refusal of a guest without one
    void testGuestFloatRules()
    {
        const OpcodeSubsystems::DisassemblerType arm[] = {
            OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
            OpcodeSubsystems::DISASSEMBLER_ARM_64_BE,
            OpcodeSubsystems::DISASSEMBLER_ARM_32_LE
        };
        for (uint i = 0; i < 3; i++)
        {
            const GuestFloatRules rules = getGuestFloatRules(arm[i]);
            TESTS_ASSERT(rules.m_nan == GuestFloatRules::NAN_ARM);
            TESTS_ASSERT(rules.m_convertBehavior ==
                         SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
            TESTS_ASSERT(rules.m_minMaxBehavior ==
                         SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN);
        }
        const OpcodeSubsystems::DisassemblerType riscv[] = {
            OpcodeSubsystems::DISASSEMBLER_RISCV_32,
            OpcodeSubsystems::DISASSEMBLER_RISCV_64
        };
        for (uint i = 0; i < 2; i++)
        {
            const GuestFloatRules rules = getGuestFloatRules(riscv[i]);
            TESTS_ASSERT(rules.m_nan == GuestFloatRules::NAN_RISCV);
            TESTS_ASSERT(rules.m_convertBehavior ==
                         SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM);
            TESTS_ASSERT(rules.m_minMaxBehavior ==
                         SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
        }
        const OpcodeSubsystems::DisassemblerType ia32[] = {
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            OpcodeSubsystems::DISASSEMBLER_AMD_64
        };
        for (uint i = 0; i < 2; i++)
        {
            const GuestFloatRules rules = getGuestFloatRules(ia32[i]);
            TESTS_ASSERT(rules.m_nan == GuestFloatRules::NAN_IA32);
            TESTS_ASSERT(rules.m_convertBehavior ==
                         SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE);
            TESTS_ASSERT(rules.m_minMaxBehavior ==
                         SemanticOperation::BEHAVIOR_MINMAX_SECOND);
        }
        TESTS_EXCEPTION(getGuestFloatRules(OpcodeSubsystems::DISASSEMBLER_STRING));
    }

    virtual void test()
    {
        testLabelNames();
        testLabelPredicates();
        testExitValues();
        testHelperNumbers();
        testWalkLabels();
        testFallThrough();
        testNoFallThroughAfterLeave();
        testLocalLabels();
        testFailureText();
        testSlotOffset();
        testOperandHelpers();
        testModuleRelative();
        testGuestFloatRules();
        printf("semantic lowering support tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestSemanticLoweringSupport g_globalTestSemanticLoweringSupport;
