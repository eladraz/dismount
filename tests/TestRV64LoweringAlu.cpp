/*
 * TestRV64LoweringAlu.cpp
 *
 * Tests of the RV64 ALU group (RV64LoweringAlu.cpp): the integer add, subtract,
 * negate, logic operations, multiplies, compare and select.
 *
 *   - the exact words of one instruction per case, at the base set (RV64GC) and
 *     at the Zba and Zbb set (the and-not is one andn there), compared with
 *     RiscvAssemblerStream, which assembles the text of each instruction as LLVM
 *     writes it (the oracle);
 *   - the booleans (1 bit) of the logic operations, the compare and the select,
 *     and the 8, 16 and 32 bit widths of the signed relations and high halves;
 *   - the coverage: the predicate of each operation and type, and the refusal of
 *     the arithmetic on booleans and of the operations of the other groups.
 *
 * The temporaries of a case are the slots 0 to 3 of the test register map: t0
 * at -1280(s11), t1 at -1264, t2 at -1248 and t3 at -1232.
 *
 * The values themselves are checked by the lift-back and native suites
 * (TestRV64LoweringRiscv and TestRV64LoweringArm64), which run these operations
 * through the interpreter.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// A register map: the state in s11 (x27), the base in s10 (x26), the guest
// registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n
class TestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 27;
    }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 26;
    }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 base features (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The hardware set of the native runs: Zba and Zbb added to the base
RiscvFeatureSet zbbFeatures()
{
    RiscvFeatureSet features;
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text
uint32 assembled(const char* text, const RiscvFeatureSet& features)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              features, cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines,
                uint count, const RiscvFeatureSet& features)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assembled(lines[i], features))
            return false;
    }
    return true;
}

// The group, one instruction at a time: the entry point of the lowering
class AluBlock : public RV64BlockLowering {
public:
    AluBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
             SemanticLoweredBlock& result, const RiscvFeatureSet& features) :
        RV64BlockLowering(block, map, result, features, false,
                          cString("dismount_module_base"))
    {
    }

    // Lower the first instruction of the block (the only one) and finish it
    void lowerFirst(const SemanticBlock& block)
    {
        lowerOperation(*block.getInstructions().begin());
        finishBlock();
    }
};

// A block of one instruction at guest 0x1000 (the lowering reports the address
// of a refusal)
SemanticBlock oneInstruction(const SemanticInstruction& instruction)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
    return block;
}

// Lower the block with the features and compare the words with the lines
void check(const SemanticInstruction& instruction, const char* const* lines,
           uint count, const RiscvFeatureSet& features = baseFeatures())
{
    const SemanticBlock block = oneInstruction(instruction);
    const TestRegisterMap map;
    SemanticLoweredBlock result;
    AluBlock lowering(block, map, result, features);
    lowering.lowerFirst(block);
    TESTS_ASSERT(sameAsText(result, lines, count, features));
}

// True when lowering the block is refused, with the operation and the guest
// address in the failure text
bool refused(const SemanticBlock& block)
{
    const TestRegisterMap map;
    SemanticLoweredBlock result;
    bool thrown = false;
    cString text;
    XSTL_TRY
    {
        AluBlock lowering(block, map, result, baseFeatures());
        lowering.lowerFirst(block);
    }
    XSTL_CATCH(cException& e)
    {
        thrown = true;
        text = cString(e.getMessage());
    }
    return thrown && (text.find(cString("RV64 lowering: operation")) < text.length()) &&
           (text.find(cString("at guest 0x1000")) < text.length());
}

// The temporary n of a case, of an integer of 'bits' bits
SemanticOperand temp(uint n, uint bits)
{
    return SemanticOperand::temporary(n, SemanticType::integer(bits));
}

// An integer constant of 'bits' bits
SemanticOperand constant(int64 value, uint bits)
{
    return SemanticOperand::immediate(value, SemanticType::integer(bits));
}

class TestObjectTestRV64LoweringAlu : public cTestObject {
public:
    // The add, subtract, negate and multiplies, at each width
    void testArithmetic()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i32 = SemanticType::integer(32);
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "add a0, a0, a1", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_ADD, i64, temp(2, 64),
                                      temp(0, 64), temp(1, 64)), lines, 4);
        }
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "sub a0, a0, a1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SUBTRACT, i8, temp(2, 8),
                                      temp(0, 8), temp(1, 8)), lines, 4);
        }
        {
            // The negate is the subtraction from zero
            const char* lines[] = { "lwu a0, -1280(s11)", "sub a0, zero, a0",
                                    "sw a0, -1264(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_NEGATE, i32, temp(1, 32),
                                      temp(0, 32)), lines, 3);
        }
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "mul a0, a0, a1", "sh a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY, i16, temp(2, 16),
                                      temp(0, 16), temp(1, 16)), lines, 4);
        }
        // The high half at 8 bits, unsigned: the product shifted by the width
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "mul a0, a0, a1", "srli a0, a0, 8",
                                    "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 5);
        }
        // The high half at 8 bits, signed: both operands sign extended first
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "slli a0, a0, 56", "srai a0, a0, 56",
                                    "slli a1, a1, 56", "srai a1, a1, 56",
                                    "mul a0, a0, a1", "srai a0, a0, 8",
                                    "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 9);
        }
        // The signed by unsigned high half at 32 bits: only s0 is sign extended
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "addiw a0, a0, 0", "mul a0, a0, a1",
                                    "srai a0, a0, 32", "sw a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED, i32,
                                      temp(2, 32), temp(0, 32), temp(1, 32)), lines, 6);
        }
        // The 64 bit high halves are one instruction each
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "mulh a0, a0, a1", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED, i64,
                                      temp(2, 64), temp(0, 64), temp(1, 64)), lines, 4);
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "mulhu a0, a0, a1", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED, i64,
                                      temp(2, 64), temp(0, 64), temp(1, 64)), lines, 4);
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "mulhsu a0, a0, a1", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED,
                                      i64, temp(2, 64), temp(0, 64), temp(1, 64)),
                  lines, 4);
        }
    }

    // The logic operations, at the widths and for booleans
    void testLogic()
    {
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i1 = SemanticType::integer(1);
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "and a0, a0, a1", "sh a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_AND, i16, temp(2, 16),
                                      temp(0, 16), temp(1, 16)), lines, 4);
        }
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "or a0, a0, a1", "sw a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_OR, i32, temp(2, 32),
                                      temp(0, 32), temp(1, 32)), lines, 4);
        }
        // A boolean: the byte operands, the xor of the two bits
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "xor a0, a0, a1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_XOR, i1, temp(2, 1),
                                      temp(0, 1), temp(1, 1)), lines, 4);
        }
        // NOT of 64 bits is xori -1; NOT of a boolean flips its bit 0
        {
            const char* lines[] = { "ld a0, -1280(s11)", "xori a0, a0, -1",
                                    "sd a0, -1264(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_NOT, i64, temp(1, 64),
                                      temp(0, 64)), lines, 3);
        }
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "xori a0, a0, 1",
                                    "sb a0, -1264(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_NOT, i1, temp(1, 1),
                                      temp(0, 1)), lines, 3);
        }
        // d = ~s0 & s1, without Zbb: the complement of s0 in t0, then and
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "xori t0, a0, -1", "and a0, a1, t0",
                                    "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_AND_NOT, i64, temp(2, 64),
                                      temp(0, 64), temp(1, 64)), lines, 5);
        }
        // With Zbb it is one andn: d = s1 & ~s0
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "andn a0, a1, a0", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_AND_NOT, i64, temp(2, 64),
                                      temp(0, 64), temp(1, 64)), lines, 4, zbbFeatures());
        }
    }

    // The integer compare: each relation, signed ones sign extended first
    void testCompare()
    {
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "xor t0, a0, a1", "sltiu t0, t0, 1",
                                    "sb t0, -1248(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i64, temp(2, 1),
                                        temp(0, 64), temp(1, 64));
            compare.setCondition(SemanticOperation::COND_EQUAL);
            check(compare, lines, 5);
        }
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "xor t0, a0, a1", "sltu t0, zero, t0",
                                    "sb t0, -1248(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i32, temp(2, 1),
                                        temp(0, 32), temp(1, 32));
            compare.setCondition(SemanticOperation::COND_NOT_EQUAL);
            check(compare, lines, 5);
        }
        // Signed less at 8 bits: both bytes sign extended, then slt
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "slli a0, a0, 56", "srai a0, a0, 56",
                                    "slli a1, a1, 56", "srai a1, a1, 56",
                                    "slt t0, a0, a1", "sb t0, -1248(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i8, temp(2, 1),
                                        temp(0, 8), temp(1, 8));
            compare.setCondition(SemanticOperation::COND_SIGNED_LESS);
            check(compare, lines, 8);
        }
        // Signed greater or equal at 16 bits: the negation of the signed less
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "slli a0, a0, 48", "srai a0, a0, 48",
                                    "slli a1, a1, 48", "srai a1, a1, 48",
                                    "slt t0, a0, a1", "xori t0, t0, 1",
                                    "sb t0, -1248(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i16, temp(2, 1),
                                        temp(0, 16), temp(1, 16));
            compare.setCondition(SemanticOperation::COND_SIGNED_GREATER_EQUAL);
            check(compare, lines, 9);
        }
        // Unsigned less or equal at 64 bits: not (b < a), no extension
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "sltu t0, a1, a0", "xori t0, t0, 1",
                                    "sb t0, -1248(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i64, temp(2, 1),
                                        temp(0, 64), temp(1, 64));
            compare.setCondition(SemanticOperation::COND_UNSIGNED_LESS_EQUAL);
            check(compare, lines, 5);
        }
        // ALWAYS and NEVER write the constant, without operands
        {
            const char* lines[] = { "addi t0, zero, 1", "sb t0, -1280(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i64, temp(0, 1),
                                        constant(0, 64), constant(0, 64));
            compare.setCondition(SemanticOperation::COND_ALWAYS);
            check(compare, lines, 2);
        }
        {
            const char* lines[] = { "addi t0, zero, 0", "sb t0, -1280(s11)" };
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, i64, temp(0, 1),
                                        constant(0, 64), constant(0, 64));
            compare.setCondition(SemanticOperation::COND_NEVER);
            check(compare, lines, 2);
        }
    }

    // The select: branch free over the condition byte, and a constant condition
    void testSelect()
    {
        const SemanticType i64 = SemanticType::integer(64);
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "ld a2, -1248(s11)", "sub t0, zero, a0",
                                    "xor t1, a1, a2", "and t1, t1, t0",
                                    "xor a0, a2, t1", "sd a0, -1232(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SELECT, i64, temp(3, 64),
                                      temp(0, 1), temp(1, 64), temp(2, 64)), lines, 8);
        }
        // A constant condition folds to the chosen operand (the second source when
        // it is set, else the third)
        {
            const char* lines[] = { "ld a0, -1264(s11)", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SELECT, i64, temp(2, 64),
                                      constant(0, 1), temp(0, 64), temp(1, 64)), lines, 2);
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SELECT, i64, temp(2, 64),
                                      constant(1, 1), temp(0, 64), temp(1, 64)), lines, 2);
        }
    }

    // The coverage: the predicate of each operation and type, and the refusal of
    // the arithmetic on booleans and of the operations of the other groups
    void testCoverage()
    {
        const SemanticType i1 = SemanticType::integer(1);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i128 = SemanticType::integer(128);
        const SemanticType f64 = SemanticType::floating(SemanticType::FLOAT_DOUBLE);
        TESTS_ASSERT(rv64lowering::isSupportedAlu(SemanticOperation::OP_ADD, i64));
        TESTS_ASSERT(rv64lowering::isSupportedAlu(SemanticOperation::OP_NOT, i8));
        TESTS_ASSERT(rv64lowering::isSupportedAlu(SemanticOperation::OP_AND, i1));
        TESTS_ASSERT(rv64lowering::isSupportedAlu(SemanticOperation::OP_COMPARE, i8));
        TESTS_ASSERT(rv64lowering::isSupportedAlu(SemanticOperation::OP_SELECT, i1));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_ADD, i1));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_MULTIPLY, i1));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_SELECT, i128));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_ADD, f64));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_COMPARE, f64));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_SHIFT_LEFT, i64));
        TESTS_ASSERT(!rv64lowering::isSupportedAlu(SemanticOperation::OP_DIVIDE_SIGNED, i64));

        // Arithmetic on a boolean is refused, with the operation and the address
        {
            const SemanticBlock block = oneInstruction(SemanticInstruction(
                SemanticOperation::OP_ADD, i1, temp(2, 1), temp(0, 1), temp(1, 1)));
            TESTS_ASSERT(refused(block));
        }
    }

    virtual void test()
    {
        testArithmetic();
        testLogic();
        testCompare();
        testSelect();
        testCoverage();
        printf("RV64 lowering alu tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringAlu g_globalTestRV64LoweringAlu;
