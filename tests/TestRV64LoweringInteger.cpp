/*
 * TestRV64LoweringInteger.cpp
 *
 * Tests of the RV64 integer group (RV64LoweringInteger.cpp): the divide and the
 * remainder with their three divide-by-zero behaviours and the signed overflow,
 * the carry and the borrow, the minimum and maximum, and the saturating add and
 * subtract.
 *
 *   - the exact words of one instruction per case, at the base set (RV64GC) and
 *     at the Zba and Zbb set (min, max, minu and maxu are one instruction there),
 *     compared with RiscvAssemblerStream, which assembles the text of each
 *     instruction as LLVM writes it (the oracle);
 *   - the fault forms of the divide: the branches over the trap exit are checked
 *     by their fields (the B-type immediate is decoded and the target is the
 *     instruction the divide must be), since the exit code between them is the
 *     exit lowering's;
 *   - the coverage: the predicate of each operation and width, and the refusals
 *     (a destination of another width, a behaviour which is not a divide one).
 *
 * The values themselves are checked by the lift-back suites (TestRV64LoweringRiscv
 * and TestRV64LoweringArm64), which run these operations through the interpreter.
 *
 * The temporaries of a case are the slots 0 to 3 of the test register map: t0
 * at -1280(s11), t1 at -1264, t2 at -1248 and t3 at -1232.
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
class IntegerBlock : public RV64BlockLowering {
public:
    IntegerBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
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
    IntegerBlock lowering(block, map, result, features);
    lowering.lowerFirst(block);
    TESTS_ASSERT(sameAsText(result, lines, count, features));
}

// The failure text of lowering the block (empty when it lowers)
cString failureOf(const SemanticBlock& block)
{
    const TestRegisterMap map;
    SemanticLoweredBlock result;
    cString text;
    XSTL_TRY
    {
        IntegerBlock lowering(block, map, result, baseFeatures());
        lowering.lowerFirst(block);
    }
    XSTL_CATCH(cException& e)
    {
        text = cString(e.getMessage());
    }
    return text;
}

// The B-type branch words: the immediate is the byte offset of the target
int64 branchOffset(uint32 word)
{
    uint32 imm = (((word >> 31) & 1) << 12) | (((word >> 7) & 1) << 11) |
                 (((word >> 25) & 0x3f) << 5) | (((word >> 8) & 0xf) << 1);
    if (imm & 0x1000)
        return (int64)imm - 0x2000;
    return (int64)imm;
}

// True when the word is a BNE of rs1 and rs2 (the immediate is not compared).
// The fields are the ones of the unprivileged specification: opcode 0x63 (BRANCH),
// funct3 001 (BNE), rs1 at bit 15 and rs2 at bit 20
bool isBne(uint32 word, uint rs1, uint rs2)
{
    const uint32 mask = 0x7f | (7u << 12) | (0x1fu << 15) | (0x1fu << 20);
    return (word & mask) == (0x63u | (1u << 12) | (rs1 << 15) | (rs2 << 20));
}

// The word at the index of a branch target
uint32 targetWord(const SemanticLoweredBlock& result, uint index, int64 offset)
{
    const int64 target = (int64)index + offset / 4;
    TESTS_ASSERT(target >= 0);
    TESTS_ASSERT((uint)target < result.m_code.getSize() / 4);
    return wordAt(result.m_code, (uint)target);
}

// The temporary n of a case, of an integer of 'bits' bits
SemanticOperand temp(uint n, uint bits)
{
    return SemanticOperand::temporary(n, SemanticType::integer(bits));
}

// The register numbers of the fault branch fields: a0 = 10, a1 = 11, t0 = 5
const uint REG_A0 = 10;
const uint REG_A1 = 11;
const uint REG_T0 = 5;

class TestObjectTestRV64LoweringInteger : public cTestObject {
public:
    // The divide and the remainder with the ALL_ONES behaviour (RISC-V) are the
    // native instructions, with the operands extended as the signedness needs
    void testDivideNative()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i16 = SemanticType::integer(16);
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "div a0, a0, a1", "sd a0, -1248(s11)" };
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_SIGNED, i64,
                                       temp(2, 64), temp(0, 64), temp(1, 64));
            divide.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
            check(divide, lines, 4);
        }
        // The signed 16 bit remainder: both operands sign extended, then rem
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "slli a0, a0, 48", "srai a0, a0, 48",
                                    "slli a1, a1, 48", "srai a1, a1, 48",
                                    "rem a0, a0, a1", "sh a0, -1248(s11)" };
            SemanticInstruction remainder(SemanticOperation::OP_REMAINDER_SIGNED, i16,
                                          temp(2, 16), temp(0, 16), temp(1, 16));
            remainder.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
            check(remainder, lines, 8);
        }
        // The signed 32 bit quotient: the W form, the operands sign extended
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "addiw a0, a0, 0", "addiw a1, a1, 0",
                                    "divw a0, a0, a1", "sw a0, -1248(s11)" };
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_SIGNED, i32,
                                       temp(2, 32), temp(0, 32), temp(1, 32));
            divide.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
            check(divide, lines, 6);
        }
        // The unsigned 32 bit remainder: the W form on the zero extended operands
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "remuw a0, a0, a1", "sw a0, -1248(s11)" };
            SemanticInstruction remainder(SemanticOperation::OP_REMAINDER_UNSIGNED, i32,
                                          temp(2, 32), temp(0, 32), temp(1, 32));
            remainder.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
            check(remainder, lines, 4);
        }
    }

    // BEHAVIOR_DIVIDE_ZERO (ARM): the quotient of a zero divisor is 0, so the
    // quotient is masked; the remainder is the dividend already (no mask)
    void testDivideZero()
    {
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "divu a0, a0, a1", "sltu t0, zero, a1",
                                    "sub t0, zero, t0", "and a0, a0, t0",
                                    "sb a0, -1248(s11)" };
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_UNSIGNED, i8,
                                       temp(2, 8), temp(0, 8), temp(1, 8));
            divide.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
            check(divide, lines, 7);
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "rem a0, a0, a1", "sd a0, -1248(s11)" };
            SemanticInstruction remainder(SemanticOperation::OP_REMAINDER_SIGNED, i64,
                                          temp(2, 64), temp(0, 64), temp(1, 64));
            remainder.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
            check(remainder, lines, 4);
        }
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "addiw a0, a0, 0", "addiw a1, a1, 0",
                                    "divw a0, a0, a1", "sltu t0, zero, a1",
                                    "sub t0, zero, t0", "and a0, a0, t0",
                                    "sw a0, -1248(s11)" };
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_SIGNED, i32,
                                       temp(2, 32), temp(0, 32), temp(1, 32));
            divide.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
            check(divide, lines, 9);
        }
    }

    // BEHAVIOR_DIVIDE_FAULT (IA-32, the default): a zero divisor branches over
    // the trap exit to the divide; the signed forms check the overflow too
    void testDivideFault()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i32 = SemanticType::integer(32);
        // The unsigned 64 bit quotient: one branch, "bne a1, zero, divide"
        {
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_UNSIGNED, i64,
                                       temp(2, 64), temp(0, 64), temp(1, 64));
            const SemanticBlock block = oneInstruction(divide);
            const TestRegisterMap map;
            SemanticLoweredBlock result;
            IntegerBlock lowering(block, map, result, baseFeatures());
            lowering.lowerFirst(block);
            const uint count = result.m_code.getSize() / 4;
            TESTS_ASSERT(count > 5);
            TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("ld a0, -1280(s11)", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("ld a1, -1264(s11)", baseFeatures()));
            const uint32 branch = wordAt(result.m_code, 2);
            TESTS_ASSERT(isBne(branch, REG_A1, 0));
            // The target is the divide, and the trap exit lies between
            TESTS_ASSERT(branchOffset(branch) / 4 > 3);
            TESTS_ASSERT(targetWord(result, 2, branchOffset(branch)) ==
                         assembled("divu a0, a0, a1", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, count - 1) == assembled("sd a0, -1248(s11)", baseFeatures()));
        }
        // The signed 32 bit remainder: a zero divisor branches to the overflow
        // check, which branches over the trap when the divisor is not -1; the
        // minimum is compared with a0 (the sign extended operands)
        {
            SemanticInstruction remainder(SemanticOperation::OP_REMAINDER_SIGNED, i32,
                                          temp(2, 32), temp(0, 32), temp(1, 32));
            const SemanticBlock block = oneInstruction(remainder);
            const TestRegisterMap map;
            SemanticLoweredBlock result;
            IntegerBlock lowering(block, map, result, baseFeatures());
            lowering.lowerFirst(block);
            const uint count = result.m_code.getSize() / 4;
            TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("lwu a0, -1280(s11)", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("lwu a1, -1264(s11)", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("addiw a0, a0, 0", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("addiw a1, a1, 0", baseFeatures()));
            // A zero divisor: over the trap to the overflow check
            const uint32 zeroBranch = wordAt(result.m_code, 4);
            TESTS_ASSERT(isBne(zeroBranch, REG_A1, 0));
            const uint checkIndex = 4 + branchOffset(zeroBranch) / 4;
            TESTS_ASSERT(targetWord(result, 4, branchOffset(zeroBranch)) ==
                         assembled("addi t0, a1, 1", baseFeatures()));
            // The divisor is not -1: over the trap to the remainder
            const uint32 minusOneBranch = wordAt(result.m_code, checkIndex + 1);
            TESTS_ASSERT(isBne(minusOneBranch, REG_T0, 0));
            const uint remainderIndex = checkIndex + 1 + branchOffset(minusOneBranch) / 4;
            TESTS_ASSERT(remainderIndex > checkIndex + 1);
            // The dividend is not the minimum: over the trap to the remainder too
            // (the minimum is built in t0 between the two, by the constant code)
            uint minimumBranch = checkIndex + 2;
            while (minimumBranch < count && !isBne(wordAt(result.m_code, minimumBranch), REG_A0, REG_T0))
                minimumBranch++;
            TESTS_ASSERT(minimumBranch < count);
            TESTS_ASSERT(minimumBranch + branchOffset(wordAt(result.m_code, minimumBranch)) / 4 ==
                         remainderIndex);
            TESTS_ASSERT(wordAt(result.m_code, remainderIndex) ==
                         assembled("remw a0, a0, a1", baseFeatures()));
            TESTS_ASSERT(wordAt(result.m_code, count - 1) == assembled("sw a0, -1248(s11)", baseFeatures()));
        }
    }

    // The carry and the borrow: the 1 bit operand is masked to its bit 0, then the
    // two plain additions (or subtractions)
    void testCarry()
    {
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i8 = SemanticType::integer(8);
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "lbu a2, -1248(s11)", "andi a2, a2, 1",
                                    "add a0, a0, a1", "add a0, a0, a2",
                                    "sh a0, -1232(s11)" };
            SemanticInstruction carry(SemanticOperation::OP_ADD_CARRY, i16,
                                      temp(3, 16), temp(0, 16), temp(1, 16), temp(2, 1));
            check(carry, lines, 7);
        }
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "lbu a2, -1248(s11)", "andi a2, a2, 1",
                                    "sub a0, a0, a1", "sub a0, a0, a2",
                                    "sb a0, -1232(s11)" };
            SemanticInstruction borrow(SemanticOperation::OP_SUBTRACT_BORROW, i8,
                                       temp(3, 8), temp(0, 8), temp(1, 8), temp(2, 1));
            check(borrow, lines, 7);
        }
    }

    // The minimum and the maximum: with Zbb one instruction, else slt and the
    // branch free select (the mask of the comparison selects a0 or a1)
    void testMinMax()
    {
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "slli a0, a0, 56", "srai a0, a0, 56",
                                    "slli a1, a1, 56", "srai a1, a1, 56",
                                    "slt t0, a0, a1", "sub t0, zero, t0",
                                    "xor t1, a0, a1", "and t1, t1, t0",
                                    "xor a0, a1, t1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MINIMUM_SIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 12);
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "sltu t0, a1, a0", "sub t0, zero, t0",
                                    "xor t1, a0, a1", "and t1, t1, t0",
                                    "xor a0, a1, t1", "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MAXIMUM_UNSIGNED, i64,
                                      temp(2, 64), temp(0, 64), temp(1, 64)), lines, 8);
        }
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "minu a0, a0, a1", "sh a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MINIMUM_UNSIGNED, i16,
                                      temp(2, 16), temp(0, 16), temp(1, 16)), lines, 4,
                  zbbFeatures());
        }
        {
            const char* lines[] = { "lwu a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "addiw a0, a0, 0", "addiw a1, a1, 0",
                                    "max a0, a0, a1", "sw a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_MAXIMUM_SIGNED, i32,
                                      temp(2, 32), temp(0, 32), temp(1, 32)), lines, 6,
                  zbbFeatures());
        }
    }

    // The saturating add and subtract: the bounds of the width, below 64 bits
    // through the exact 64 bit result, at 64 bits by the flags of the sign bits
    // (signed) or the wrapped result (unsigned)
    void testSaturate()
    {
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i64 = SemanticType::integer(64);
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "add a0, a0, a1", "addi a1, zero, 255",
                                    "sltu t0, a0, a1", "sub t0, zero, t0",
                                    "xor t1, a0, a1", "and t1, t1, t0",
                                    "xor a0, a1, t1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_ADD_SATURATE_UNSIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 10);
        }
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "add a0, a0, a1", "addi a1, zero, 255",
                                    "minu a0, a0, a1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_ADD_SATURATE_UNSIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 6,
                  zbbFeatures());
        }
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "add a0, a0, a1", "sltu t0, a0, a1",
                                    "sub t0, zero, t0", "or a0, a0, t0",
                                    "sd a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_ADD_SATURATE_UNSIGNED, i64,
                                      temp(2, 64), temp(0, 64), temp(1, 64)), lines, 7);
        }
        {
            const char* lines[] = { "lhu a0, -1280(s11)", "lhu a1, -1264(s11)",
                                    "sltu t0, a0, a1", "sub a0, a0, a1",
                                    "addi t0, t0, -1", "and a0, a0, t0",
                                    "sh a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED,
                                      i16, temp(2, 16), temp(0, 16), temp(1, 16)), lines, 7);
        }
        // Signed 8 bit: the sum clamped to 127, then to -128
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "slli a0, a0, 56", "srai a0, a0, 56",
                                    "slli a1, a1, 56", "srai a1, a1, 56",
                                    "add a0, a0, a1", "addi a1, zero, 127",
                                    "slt t0, a0, a1", "sub t0, zero, t0",
                                    "xor t1, a0, a1", "and t1, t1, t0",
                                    "xor a0, a1, t1", "addi a1, zero, -128",
                                    "slt t0, a1, a0", "sub t0, zero, t0",
                                    "xor t1, a0, a1", "and t1, t1, t0",
                                    "xor a0, a1, t1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_ADD_SATURATE_SIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 20);
        }
        // Signed 8 bit difference with Zbb: min and max are single instructions
        {
            const char* lines[] = { "lbu a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "slli a0, a0, 56", "srai a0, a0, 56",
                                    "slli a1, a1, 56", "srai a1, a1, 56",
                                    "sub a0, a0, a1", "addi a1, zero, 127",
                                    "min a0, a0, a1", "addi a1, zero, -128",
                                    "max a0, a0, a1", "sb a0, -1248(s11)" };
            check(SemanticInstruction(SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED, i8,
                                      temp(2, 8), temp(0, 8), temp(1, 8)), lines, 12,
                  zbbFeatures());
        }
    }

    // The coverage: the predicate of each operation and width, and the refusals
    void testCoverage()
    {
        const SemanticType i1 = SemanticType::integer(1);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i128 = SemanticType::integer(128);
        const SemanticType f64 = SemanticType::floating(SemanticType::FLOAT_DOUBLE);
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_DIVIDE_SIGNED, i64));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_REMAINDER_UNSIGNED, i8));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_ADD_CARRY, i32));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_SUBTRACT_BORROW, i8));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_MAXIMUM_SIGNED, i32));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_MINIMUM_UNSIGNED, i64));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_ADD_SATURATE_SIGNED, i8));
        TESTS_ASSERT(rv64lowering::isSupportedInteger(SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED, i64));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_DIVIDE_SIGNED, i1));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_ADD_SATURATE_SIGNED, i1));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_DIVIDE_SIGNED, i128));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_DIVIDE_SIGNED, f64));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_ADD, i64));
        TESTS_ASSERT(!rv64lowering::isSupportedInteger(SemanticOperation::OP_COUNT_LEADING_SIGN_BITS, i64));
    }

    // The refusals: a destination of another width, and a behaviour which is not a
    // divide behaviour; the failure names the operation and the guest address
    void testRefusals()
    {
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        {
            const SemanticBlock block = oneInstruction(SemanticInstruction(
                SemanticOperation::OP_DIVIDE_UNSIGNED, i64, temp(2, 32),
                temp(0, 64), temp(1, 64)));
            const cString text = failureOf(block);
            TESTS_ASSERT(text.find(cString("destination is not of the width")) < text.length());
            TESTS_ASSERT(text.find(cString("at guest 0x1000")) < text.length());
        }
        {
            SemanticInstruction remainder(SemanticOperation::OP_REMAINDER_SIGNED, i32,
                                          temp(2, 32), temp(0, 32), temp(1, 32));
            // A behaviour of another group (the enumerators are shared, so one whose
            // value is not one of the three divide behaviours)
            remainder.setBehavior(SemanticOperation::BEHAVIOR_COMPARE_SIGNALING);
            const cString text = failureOf(oneInstruction(remainder));
            TESTS_ASSERT(text.find(cString("not a divide behaviour")) < text.length());
        }
    }

    virtual void test()
    {
        testDivideNative();
        testDivideZero();
        testDivideFault();
        testCarry();
        testMinMax();
        testSaturate();
        testCoverage();
        testRefusals();
        printf("RV64 lowering integer tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringInteger g_globalTestRV64LoweringInteger;
