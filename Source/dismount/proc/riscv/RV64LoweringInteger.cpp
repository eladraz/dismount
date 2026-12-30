/*
 * RV64LoweringInteger.cpp
 *
 * The integer operations of 8 to 64 bits: divide and remainder (the three
 * divide-by-zero behaviours and the signed overflow), the carry chain, the
 * minimum and maximum, and the saturating add and subtract. The counts and the
 * byte and bit order are the bits group's, the shifts the shift group's.
 *
 * Coverage of the IR operations (an operation or width which is not covered is
 * refused by lowerOperation() with "the operation is not implemented"):
 *
 *   Operation                              State  Note
 *   -------------------------------------  -----  ---------------------------
 *   OP_DIVIDE_SIGNED, OP_REMAINDER_SIGNED  DONE   8..64; div/rem, divw/remw at 32 bits
 *   OP_DIVIDE_UNSIGNED, OP_REMAINDER_UNSIGNED DONE 8..64; divu/remu, divuw/remuw at 32
 *   OP_ADD_CARRY, OP_SUBTRACT_BORROW       DONE   8..64; s0 +/- s1 +/- (s2 & 1), plain adds
 *   OP_MINIMUM_*, OP_MAXIMUM_* (s and u)   DONE   8..64; min/max/minu/maxu with Zbb,
 *                                                 else slt and a branch free select
 *   OP_ADD_SATURATE_*, OP_SUBTRACT_SATURATE_* DONE 8..64; see the saturation rules
 *   other operations                       refused by the group
 *
 * Division by zero and the signed overflow (minimum / -1) follow the Behavior
 * of the instruction (SemanticOperation::Behavior):
 *   BEHAVIOR_DIVIDE_ALL_ONES (RISC-V): the native result, no extra code.
 *   BEHAVIOR_DIVIDE_ZERO (ARM): a zero divisor gives a quotient of 0 (the
 *     native quotient is masked); the remainder is the dividend natively.
 *   BEHAVIOR_DIVIDE_FAULT (IA-32, the default): a zero divisor, and for the
 *     signed forms the minimum / -1, exit with TRAP_FAULT at this instruction.
 *     Otherwise the code goes on after the check.
 * The overflow results of the other two behaviours are the native ones: the
 * quotient is the minimum and the remainder 0 (RISC-V, and ARM by msub).
 *
 * Saturation. Below 64 bits the operands are extended to 64 bits, so the sum
 * or the difference is exact, and it is clamped to the bounds of the width. At
 * 64 bits: an unsigned add which wraps is all ones (the wrapped sum is below
 * the second operand); an unsigned subtract which borrows is zero; a signed
 * add or subtract which overflows is the minimum when the first operand is
 * negative, else the maximum (the overflow is the sign of the operand and the
 * result differing).
 *
 * Register contract of the group: a0 is the first operand and the result, a1
 * the second operand, a2 the carry or borrow. t0 and t1 are the compare, the
 * mask and the select; t2 is the wrapped 64 bit sum and t3 the saturation
 * constant. Nothing is kept between IR instructions. t5 and t6 are used only by
 * the operand loads (module base and far constants) and by the fault exit.
 *
 * Widths: every operand is loaded zero extended to its width (loadOperand), and
 * the result is stored at the width of the destination. A signed relation, a
 * signed overflow test and the signed clamp sign extend the operands first.
 *
 * Flags: none (the legalizer turns the flags into IR).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "RV64BlockLowering.h"

namespace {

// The bits of a scalar integer of 8, 16, 32 or 64 bits, 0 for the other types
uint scalarIntegerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

// Sign extends the low 8, 16 or 32 bits of rd to 64 bits
void signExtend64(rv64::RV64Emitter& e, uint bits, rv64::Reg rd)
{
    switch (bits)
    {
    case 8:
        e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 56);
        e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 56);
        break;
    case 16:
        e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 48);
        e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 48);
        break;
    case 32:
        e.sextW(rd, rd);
        break;
    default:
        break;
    }
}

// The largest signed value of 'bits' bits, and the smallest, as 64 bit patterns
uint64 signedMaximum(uint bits)
{
    return ((uint64)1 << (bits - 1)) - 1;
}

uint64 signedMinimum(uint bits)
{
    return (uint64)0 - ((uint64)1 << (bits - 1));
}

// a0 = the minimum (or the maximum) of a0 and a1, signed or unsigned. Both
// operands are already in the form of the relation (sign extended for a signed
// one). With Zbb it is one instruction. Otherwise: t0 = the comparison, its
// mask in t0, and a0 = a1 ^ ((a0 ^ a1) & mask): the mask is set when a0 is the
// answer, which is a0 < a1 for the minimum and a1 < a0 for the maximum
void emitMinMaxRegisters(rv64::RV64Emitter& e, bool isSigned, bool isMaximum)
{
    if (e.hasFeature(RiscvFeatures::FEAT_ZBB))
    {
        const rv64::MinMaxOp op = isSigned ?
            (isMaximum ? rv64::MinMaxOp::MAX : rv64::MinMaxOp::MIN) :
            (isMaximum ? rv64::MinMaxOp::MAXU : rv64::MinMaxOp::MINU);
        e.minMax(op, rv64::A0, rv64::A0, rv64::A1);
        return;
    }
    const rv64::RegOp slt = isSigned ? rv64::RegOp::SLT : rv64::RegOp::SLTU;
    if (isMaximum)
        e.op(slt, rv64::T0, rv64::A1, rv64::A0);
    else
        e.op(slt, rv64::T0, rv64::A0, rv64::A1);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::A1);
    e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A1, rv64::T1);
}

// a0 = a0 +/- a1 saturated (see the file comment). The operands are loaded at
// the width; the 64 bit forms are the ones written in the file comment
void emitSaturate(rv64::RV64Emitter& e, uint bits, bool isAdd, bool isSigned)
{
    if (!isSigned)
    {
        if (isAdd)
        {
            e.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::A1);
            if (bits < 64)
            {
                // The sum is exact: the smaller of the sum and the largest value
                e.moveImmediate(rv64::A1, ((uint64)1 << bits) - 1);
                emitMinMaxRegisters(e, false, false);
            } else
            {
                // A wrapped sum is below the second operand: all ones then
                e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A0, rv64::A1);
                e.neg(rv64::T0, rv64::T0);
                e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
            }
        } else
        {
            // A borrow (a0 < a1) gives zero: the mask is -1 when there is none
            e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A0, rv64::A1);
            e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
            e.opImm(rv64::ImmOp::ADDI, rv64::T0, rv64::T0, -1);
            e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T0);
        }
        return;
    }

    const rv64::RegOp op = isAdd ? rv64::RegOp::ADD : rv64::RegOp::SUB;
    if (bits < 64)
    {
        // The exact result of the sign extended operands, clamped to the bounds
        signExtend64(e, bits, rv64::A0);
        signExtend64(e, bits, rv64::A1);
        e.op(op, rv64::A0, rv64::A0, rv64::A1);
        e.moveImmediate(rv64::A1, signedMaximum(bits));
        emitMinMaxRegisters(e, true, false);
        e.moveImmediate(rv64::A1, signedMinimum(bits));
        emitMinMaxRegisters(e, true, true);
        return;
    }

    // 64 bits: t2 is the wrapped sum (or difference). The overflow is the sign
    // bit of ((a ^ b) & (a ^ r)) for the difference and ((a ^ r) & (b ^ r)) for
    // the sum, where r is the wrapped result. The saturated value is the
    // minimum when a0 is negative, else the maximum: MAX ^ (a0 >> 63)
    e.op(op, rv64::T2, rv64::A0, rv64::A1);
    if (isAdd)
    {
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::T2);
        e.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::T2);
    } else
    {
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::A1);
        e.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::T2);
    }
    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::T0, rv64::T0, 63);   // all ones on overflow
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::T1, rv64::A0, 63);   // all ones when a0 < 0
    e.moveImmediate(rv64::T3, signedMaximum(64));
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::T1, rv64::T3);      // the saturated value
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::T1, rv64::T2);      // saturated ^ wrapped
    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::T2, rv64::T0);
}

} // namespace

namespace rv64lowering {

bool isSupportedInteger(SemanticOperation::Operation operation,
                        const SemanticType& type)
{
    if (scalarIntegerBits(type) == 0)
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
    case SemanticOperation::OP_ADD_CARRY:
    case SemanticOperation::OP_SUBTRACT_BORROW:
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        return true;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerInteger(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedInteger(operation, instruction.getType()))
        return false;

    const uint bits = scalarIntegerBits(instruction.getType());
    if (scalarIntegerBits(instruction.getDestination().getType()) != bits)
        fail("the destination is not of the width of the operands");
    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);

    switch (operation)
    {
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
    {
        const bool isSigned = (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
                              (operation == SemanticOperation::OP_REMAINDER_SIGNED);
        const bool isRemainder =
                (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
                (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
        const SemanticOperation::Behavior behavior = instruction.getBehavior();
        if ((behavior != SemanticOperation::BEHAVIOR_DIVIDE_FAULT) &&
            (behavior != SemanticOperation::BEHAVIOR_DIVIDE_ZERO) &&
            (behavior != SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES))
            fail("the behaviour of a division is not a divide behaviour");

        // The exit of the fault: the trap of the kind TRAP_FAULT at this
        // instruction (the pc is the guest address of the instruction)
        const uint faultReason = (uint)((uint64)SemanticExit::EXIT_TRAP |
            ((uint64)SemanticOperation::TRAP_FAULT << SemanticExit::EXIT_TRAP_KIND_SHIFT));

        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        if (isSigned)
        {
            signExtend64(m_emitter, bits, rv64::A0);
            signExtend64(m_emitter, bits, rv64::A1);
        }

        if (behavior == SemanticOperation::BEHAVIOR_DIVIDE_FAULT)
        {
            // A zero divisor traps; a signed minimum / -1 overflows and traps too
            const rv64::Label notZero = m_emitter.newLabel();
            m_emitter.branch(rv64::BranchOp::BNE, rv64::A1, rv64::ZERO, notZero);
            emitExitConstant(getGuestAddress(), faultReason);
            m_emitter.bind(notZero);
            if (isSigned)
            {
                const rv64::Label noOverflow = m_emitter.newLabel();
                m_emitter.opImm(rv64::ImmOp::ADDI, rv64::T0, rv64::A1, 1);
                m_emitter.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, noOverflow);
                m_emitter.moveImmediate(rv64::T0, signedMinimum(bits));
                m_emitter.branch(rv64::BranchOp::BNE, rv64::A0, rv64::T0, noOverflow);
                emitExitConstant(getGuestAddress(), faultReason);
                m_emitter.bind(noOverflow);
            }
        }

        // The native results: x / 0 is all ones and x % 0 is x, and the minimum
        // / -1 is the minimum (remainder 0). The 32 bit forms are the W ones
        if (bits == 32)
        {
            const rv64::RegOpW op = isRemainder ?
                (isSigned ? rv64::RegOpW::REMW : rv64::RegOpW::REMUW) :
                (isSigned ? rv64::RegOpW::DIVW : rv64::RegOpW::DIVUW);
            m_emitter.opW(op, rv64::A0, rv64::A0, rv64::A1);
        } else
        {
            const rv64::RegOp op = isRemainder ?
                (isSigned ? rv64::RegOp::REM : rv64::RegOp::REMU) :
                (isSigned ? rv64::RegOp::DIV : rv64::RegOp::DIVU);
            m_emitter.op(op, rv64::A0, rv64::A0, rv64::A1);
        }

        // BEHAVIOR_DIVIDE_ZERO: the quotient of a zero divisor is 0. The mask
        // is -1 when a1 is not zero, else 0
        if (!isRemainder && (behavior == SemanticOperation::BEHAVIOR_DIVIDE_ZERO))
        {
            m_emitter.snez(rv64::T0, rv64::A1);
            m_emitter.neg(rv64::T0, rv64::T0);
            m_emitter.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T0);
        }
        storeDestination(rv64::A0, bits);
        return true;
    }

    case SemanticOperation::OP_ADD_CARRY:
    case SemanticOperation::OP_SUBTRACT_BORROW:
    {
        // The carry (the borrow) is a boolean: its bit 0 counts
        const bool isSubtract = (operation == SemanticOperation::OP_SUBTRACT_BORROW);
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        loadOperand(instruction.getSource(2), rv64::A2, 1);
        zeroExtend(rv64::A2, 1);
        const rv64::RegOp op = isSubtract ? rv64::RegOp::SUB : rv64::RegOp::ADD;
        m_emitter.op(op, rv64::A0, rv64::A0, rv64::A1);
        m_emitter.op(op, rv64::A0, rv64::A0, rv64::A2);
        storeDestination(rv64::A0, bits);
        return true;
    }

    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
    {
        const bool isSigned = (operation == SemanticOperation::OP_MINIMUM_SIGNED) ||
                              (operation == SemanticOperation::OP_MAXIMUM_SIGNED);
        const bool isMaximum = (operation == SemanticOperation::OP_MAXIMUM_SIGNED) ||
                               (operation == SemanticOperation::OP_MAXIMUM_UNSIGNED);
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        if (isSigned)
        {
            signExtend64(m_emitter, bits, rv64::A0);
            signExtend64(m_emitter, bits, rv64::A1);
        }
        emitMinMaxRegisters(m_emitter, isSigned, isMaximum);
        storeDestination(rv64::A0, bits);
        return true;
    }

    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
    {
        const bool isAdd = (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
                           (operation == SemanticOperation::OP_ADD_SATURATE_UNSIGNED);
        const bool isSigned = (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
                              (operation == SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED);
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        emitSaturate(m_emitter, bits, isAdd, isSigned);
        storeDestination(rv64::A0, bits);
        return true;
    }

    default:
        return false;
    }
}
