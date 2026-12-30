/*
 * RV64LoweringVector.cpp
 *
 * The vector floating point operations: the lanes of 2 x f64 and 4 x f32 of 128
 * bits, and of 2 x f32 of 64 bits. There is no vector unit in the lowering (the
 * V extension is not used): each lane is the scalar operation of the
 * lane, written in turn. A lane is loaded from its slot with flw or fld, operated,
 * and stored back to its slot, so a vector is never kept in a register between
 * IR instructions. The scalar rules of the float groups apply to every lane: the
 * rounding mode of the instruction (the rm field, or DYN for ROUND_DYNAMIC) and
 * the NaN policy of the guest.
 *
 * NaN policy (the scalar one of RV64LoweringFloat.cpp and RV64LoweringConvert.cpp,
 * per lane): a RISC-V guest keeps the canonical NaN of the operation. An ARM
 * guest gets the NaN the A64 hardware gives with FPCR.DN = 0, which the
 * interpreter gives too: the first signaling NaN operand, else the first NaN
 * operand, quieted (the payload is kept). An IA-32 or AMD64 guest gets the x86
 * rule of the scalar lowering (RV64LoweringFloat.cpp): the first NaN operand
 * quieted, and the negative default NaN for an invalid operation. A narrowing
 * packs the payload into the top fraction bits and a widening places it at the
 * top, as the interpreter does (the same for every non-RISC-V guest). Compares
 * and selects are exact (no NaN rule), and so is negation.
 *
 * Masks: the result of a vector OP_COMPARE is a mask of one bit per lane (bit i is
 * the boolean of lane i), stored as one byte. OP_SELECT takes the mask the same
 * way: lane i is source 1 where bit i is set, else source 2 (exact bit select).
 *
 * Coverage of the IR operations (an operation which is not DONE is refused by the
 * driver with "the operation is not implemented"; isSupportedVector() is true for
 * exactly the DONE forms):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD SUBTRACT MULTIPLY     DONE   2 x f64, 4 x f32, 2 x f32 (64 bits); fadd fsub fmul; rm
 *   OP_FLOAT_DIVIDE                    DONE   the same forms; fdiv; rm
 *   OP_FLOAT_NEGATE                    DONE   the same forms; fsgnjn (exact)
 *   OP_COMPARE (float)                 DONE   2 x f64, 4 x f32; the 11 COND_FLOAT_*, ALWAYS, NEVER
 *   OP_SELECT (float)                  DONE   2 x f64, 4 x f32 (128 bits); the bit select
 *   OP_SIGNED_TO_FLOAT                 DONE   2 x f64 from 2 x i64, 4 x f32 from 4 x i32; fcvt; rm; fixed point count
 *   OP_UNSIGNED_TO_FLOAT               DONE   the same forms; fcvt.lu / fcvt.wu
 *   OP_FLOAT_CONVERT                   DONE   2 x f64 from 2 x f32 (exact); 2 x f32 from 2 x f64; rm
 *   other operations and types         TODO   the groups of the other files (float to integer
 *                                             vectors, fixed point on the lanes of the float to
 *                                             integer forms, half precision lanes are refused)
 *
 * The modes NEAREST_AWAY and ROUND_TO_ODD are refused for the vector forms (no
 * rm field is used for them, as the A64 vector forms refuse them: no FPCR field).
 * A vector constant operand is refused.
 *
 * Register contract of the group: f0, f1 are the operands of a lane and f3 its
 * result; a0 holds the integer operand, the mask or the mask accumulator, and a1
 * and a2 the integer lanes of a select; t0 to t4 are the compare boolean, the
 * select and the NaN selection; a3 the NaN selection's test; t6 the constants.
 * Nothing is kept between IR instructions.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "RV64BlockLowering.h"

namespace {

// The fclass bits of the NaN selection (bit 8 signaling, bit 9 quiet, bits 8-9 any)
const uint32 CLASS_SIGNALING = 0x100;
const uint32 CLASS_QUIET = 0x200;
const uint32 CLASS_NAN = 0x300;

// The lane bits (32 or 64) of a float vector: 4 x f32 and 2 x f64 of 128 bits, and
// 2 x f32 of 64 bits when allow64; 0 for the others (and the scalars)
uint floatVectorBits(const SemanticType& type, bool allow64)
{
    if ((type.getKind() != SemanticType::KIND_FLOAT) || !type.isVector() ||
        type.isScalable())
        return 0;
    const uint total = type.getTotalBits();
    switch (type.getElementType().getFloatFormat())
    {
    case SemanticType::FLOAT_SINGLE:
        return ((total == 128) || (allow64 && (total == 64))) ? 32 : 0;
    case SemanticType::FLOAT_DOUBLE:
        return (total == 128) ? 64 : 0;
    default:
        return 0;
    }
}

// The lane bits (32 or 64) of an integer vector of 128 bits, 0 for the others
uint integerVectorBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable() || (type.getTotalBits() != 128))
        return 0;
    const uint bits = type.getElementBits();
    return ((bits == 32) || (bits == 64)) ? bits : 0;
}

// True when the operand is a float vector of 'bits' lanes and 'total' bits
bool isFloatVectorOf(const SemanticOperand& operand, uint bits, uint total)
{
    return (floatVectorBits(operand.getType(), true) == bits) &&
           (operand.getType().getTotalBits() == total);
}

rv64::FpFormat fmtOf(uint bits)
{
    return (bits == 64) ? rv64::FMT_D : rv64::FMT_S;
}

// The quiet bit of a NaN of the width (the most significant significand bit)
uint64 quietBitOf(uint bits)
{
    return (bits == 64) ? ((uint64)1 << 51) : ((uint64)1 << 22);
}

// The default NaN of the IA-32 and AMD64 guests: negative, quiet, zero payload
uint64 x86DefaultNanOf(uint bits)
{
    return (bits == 64) ? (uint64)0xFFF8000000000000ULL : (uint64)0xFFC00000ULL;
}

// The bits of 2^exponent (a normal power of two of the width)
uint64 powerOfTwoBits(uint bits, int exponent)
{
    if (bits == 64)
        return (uint64)(1023 + exponent) << 52;
    return (uint64)(127 + exponent) << 23;
}

// The rounding field of an operation: the mode, or DYN for ROUND_DYNAMIC
rv64::Rounding roundingOf(SemanticOperation::RoundingMode mode)
{
    if (mode == SemanticOperation::ROUND_DYNAMIC)
        return rv64::DYN;
    if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
        (mode == SemanticOperation::ROUND_TO_ODD))
        XSTL_THROW(cException,
                   cString("RV64 lowering: the rounding mode has no rm field "
                           "for this vector operation").getBuffer(),
                   EXCEPTION_FAILED);
    return rv64lowering::getRoundingField(mode);
}

// The boolean of a float condition into t0 (t1 is scratch), from the lanes in f0
// and f1. False for a condition which is not a float compare. The truth table is
// the scalar group's (RV64LoweringFloat.cpp): the unordered forms are the negations
bool emitCompare(rv64::RV64Emitter& e, rv64::FpFormat fmt,
                 SemanticOperation::Condition condition)
{
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
    case SemanticOperation::COND_FLOAT_UNORDERED:
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F0);
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T1, rv64::F1, rv64::F1);
        e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_EQUAL:
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_LESS:
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
        e.fcmp(rv64::FCmpOp::FLE, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_GREATER:
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
        e.fcmp(rv64::FCmpOp::FLE, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        // not (less or greater)
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T1, rv64::F1, rv64::F0);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        // not (equal or greater)
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F1);
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T1, rv64::F1, rv64::F0);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        // not greater
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    default:
        return false;
    }
    // The conditions which are negations of a test above
    if ((condition == SemanticOperation::COND_FLOAT_UNORDERED) ||
        (condition == SemanticOperation::COND_FLOAT_NOT_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL))
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
    return true;
}

/*
 * The ARM NaN selection of an ARM guest for a lane of a two operand operation:
 * the hardware wrote f3 from f0 and f1. The first signaling NaN operand (f0
 * before f1) is chosen, else the first NaN operand, quieted, and written over
 * f3. Clobbers t0-t4, t6 and a3.
 */
void emitNanSelection(rv64::RV64Emitter& e, uint bits)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::Reg classes[2] = { rv64::T2, rv64::T3 };
    e.fclass(fmt, rv64::T2, rv64::F0);
    e.fclass(fmt, rv64::T3, rv64::F1);

    rv64::Label picks[2] = { e.newLabel(), e.newLabel() };
    const rv64::Label merge = e.newLabel();
    const rv64::Label done = e.newLabel();
    for (uint k = 0; k < 2; k++)
    {
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, classes[k], CLASS_SIGNALING);
        e.branch(rv64::BranchOp::BNE, rv64::A3, rv64::ZERO, picks[k]);
    }
    for (uint k = 0; k < 2; k++)
    {
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, classes[k], CLASS_QUIET);
        e.branch(rv64::BranchOp::BNE, rv64::A3, rv64::ZERO, picks[k]);
    }
    // No NaN operand: the hardware result stands
    e.j(done);

    for (uint k = 0; k < 2; k++)
    {
        e.bind(picks[k]);
        e.fmvToInt(fmt, rv64::T0, (rv64::FReg)k);
        e.j(merge);
    }
    e.bind(merge);
    e.moveImmediate(rv64::T1, quietBitOf(bits), rv64::T6);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.bind(done);
}

/*
 * The x86 NaN selection (IA-32 and AMD64) for a lane of a two operand operation,
 * as the scalar one (RV64LoweringFloat.cpp): the hardware wrote f3 from f0 and
 * f1. The first NaN operand (f0, then f1) is chosen and quieted and written over
 * f3; without a NaN operand, a NaN result is the negative default NaN. Clobbers
 * t0-t3 and t6.
 */
void emitX86NanSelection(rv64::RV64Emitter& e, uint bits)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::Label pickFirst = e.newLabel();
    const rv64::Label pickSecond = e.newLabel();
    const rv64::Label merge = e.newLabel();
    const rv64::Label done = e.newLabel();
    e.fclass(fmt, rv64::T2, rv64::F0);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_NAN);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickFirst);
    e.fclass(fmt, rv64::T3, rv64::F1);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T3, CLASS_NAN);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickSecond);

    // No NaN operand: a NaN result is the invalid operation's default NaN
    e.fclass(fmt, rv64::T2, rv64::F3);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_NAN);
    e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, done);
    e.moveImmediate(rv64::T0, x86DefaultNanOf(bits), rv64::T6);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.j(done);

    e.bind(pickSecond);
    e.fmvToInt(fmt, rv64::T0, rv64::F1);
    e.j(merge);
    e.bind(pickFirst);
    e.fmvToInt(fmt, rv64::T0, rv64::F0);
    e.bind(merge);
    e.moveImmediate(rv64::T1, quietBitOf(bits), rv64::T6);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.bind(done);
}

/*
 * The NaN of an ARM or IA-32 guest after a conversion of a NaN operand (f0, of
 * 'from' bits): quieted, the sign and the payload kept, written to f3 in the
 * other width. The fraction is the top bits of the source (narrowing) or is placed at
 * the top (widening), as the interpreter packs a NaN. Clobbers t0-t3 and t6.
 */
void emitPropagatedNan(rv64::RV64Emitter& e, uint from)
{
    e.fmvToInt(fmtOf(from), rv64::T0, rv64::F0);
    if (from == 64)
    {
        // Narrowing: the sign to bit 31, the top 23 fraction bits (51..29) to
        // 22..0, the exponent of all ones and the quiet bit
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T0, 63);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, 31);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T0, 12);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::T2, 41);
        e.moveImmediate(rv64::T3, 0x7FC00000ULL, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::T2, rv64::T2, rv64::T3);
        e.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T2);
        e.fmvFromInt(rv64::FMT_S, rv64::F3, rv64::T1);
    } else
    {
        // Widening: the sign to bit 63 (bit 31 alone of the word), the 23 fraction
        // bits to 51..29, the exponent of all ones and the quiet bit
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T0, 31);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, 1);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, 63);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T0, 41);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::T2, 41);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T2, 29);
        e.moveImmediate(rv64::T3, 0x7FF8000000000000ULL, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::T2, rv64::T2, rv64::T3);
        e.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T2);
        e.fmvFromInt(rv64::FMT_D, rv64::F3, rv64::T1);
    }
}

} // namespace

namespace rv64lowering {

bool isSupportedVector(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:
    case SemanticOperation::OP_FLOAT_SUBTRACT:
    case SemanticOperation::OP_FLOAT_MULTIPLY:
    case SemanticOperation::OP_FLOAT_DIVIDE:
    case SemanticOperation::OP_FLOAT_NEGATE:
    case SemanticOperation::OP_FLOAT_CONVERT:
        return floatVectorBits(type, true) != 0;
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
        return floatVectorBits(type, false) != 0;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerVector(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedVector(operation, instruction.getType()))
        return false;

    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
    rv64::RV64Emitter& e = m_emitter;
    const GuestFloatRules::NanRule nanRule =
            getGuestFloatRules(getBlock().getArchitecture()).m_nan;
    const bool isRiscv = (nanRule == GuestFloatRules::NAN_RISCV);
    const bool isX86 = (nanRule == GuestFloatRules::NAN_IA32);

    if (operation == SemanticOperation::OP_FLOAT_CONVERT)
    {
        // A pair of two lanes: 2 x f32 (64 bits) to 2 x f64, or back
        const SemanticOperand& source = instruction.getSource(0);
        const uint from = floatVectorBits(source.getType(), true);
        const uint to = floatVectorBits(destination.getType(), true);
        if ((from == to) || (from == 0) || (to == 0) ||
            (source.getType().getTotalBits() / from != 2) ||
            (destination.getType().getTotalBits() / to != 2))
            fail("the vector precision conversion is between 2 x f32 and 2 x f64 only");
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of a vector precision conversion is not implemented");
        if (isConstant(source))
            fail("a vector constant is not implemented");
        const rv64::Rounding rm = roundingOf(mode);
        const uint sourceOffset = getSlotOffset(source);
        const uint destinationOffset = getSlotOffset(destination);
        for (uint lane = 0; lane < 2; lane++)
        {
            const rv64::Label nanLabel = e.newLabel();
            const rv64::Label done = e.newLabel();
            loadSlotFp(rv64::F0, sourceOffset + lane * (from / 8), from);
            if (!isRiscv)
            {
                e.fclass(fmtOf(from), rv64::T2, rv64::F0);
                e.opImm(rv64::ImmOp::ANDI, rv64::T2, rv64::T2, CLASS_NAN);
                e.branch(rv64::BranchOp::BNE, rv64::T2, rv64::ZERO, nanLabel);
            }
            if (to > from)
                e.fcvtDS(rv64::F3, rv64::F0);
            else
                e.fcvtSD(rv64::F3, rv64::F0, rm);
            if (!isRiscv)
            {
                e.j(done);
                e.bind(nanLabel);
                emitPropagatedNan(e, from);
                e.bind(done);
            }
            storeSlotFp(rv64::F3, destinationOffset + lane * (to / 8), to);
        }
        return true;
    }

    const uint bits = floatVectorBits(instruction.getType(), true);
    const uint total = instruction.getType().getTotalBits();
    const uint lanes = total / bits;
    const uint laneBytes = bits / 8;
    const rv64::FpFormat fmt = fmtOf(bits);

    if (operation == SemanticOperation::OP_COMPARE)
    {
        if ((behavior != SemanticOperation::BEHAVIOR_DEFAULT) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_QUIET) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_SIGNALING))
            fail("this behavior of the vector float compare is not implemented");
        if (destination.getType().getTotalBits() != lanes)
            fail("the result of a vector float compare is a mask of a bit per lane");
        if (!isFloatVectorOf(instruction.getSource(0), bits, total) ||
            !isFloatVectorOf(instruction.getSource(1), bits, total))
            fail("the operands of a vector float compare are not of its type");

        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            e.moveImmediate(rv64::A0, (condition == SemanticOperation::COND_ALWAYS) ?
                                      ((1u << lanes) - 1) : 0);
            storeDestination(rv64::A0, 8);
            return true;
        }
        // The mask accumulates in a0: bit i is the boolean of lane i
        const uint aOffset = getSlotOffset(instruction.getSource(0));
        const uint bOffset = getSlotOffset(instruction.getSource(1));
        e.moveImmediate(rv64::A0, 0);
        for (uint lane = 0; lane < lanes; lane++)
        {
            loadSlotFp(rv64::F0, aOffset + lane * laneBytes, bits);
            loadSlotFp(rv64::F1, bOffset + lane * laneBytes, bits);
            if (!emitCompare(e, fmt, condition))
                fail("this condition is not a float compare");
            e.shiftImm(rv64::ShiftOp::SLLI, rv64::T0, rv64::T0, lane);
            e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
        }
        storeDestination(rv64::A0, 8);
        return true;
    }

    if (operation == SemanticOperation::OP_SELECT)
    {
        const SemanticOperand& mask = instruction.getSource(0);
        if ((mask.getType().getTotalBits() != lanes) ||
            !isFloatVectorOf(instruction.getSource(1), bits, total) ||
            !isFloatVectorOf(instruction.getSource(2), bits, total) ||
            (destination.getType().getTotalBits() != total))
            fail("the operands of a vector float select are not of its type");

        // Lane i is source 1 where bit i of the mask is set, else source 2 (the
        // bits are copied: m = -bit, d = b ^ ((a ^ b) & m))
        const uint aOffset = getSlotOffset(instruction.getSource(1));
        const uint bOffset = getSlotOffset(instruction.getSource(2));
        loadOperand(mask, rv64::A0, 8);
        for (uint lane = 0; lane < lanes; lane++)
        {
            e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, lane);
            e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, 1);
            e.neg(rv64::T0, rv64::T0);
            loadSlot(rv64::A1, aOffset + lane * laneBytes, bits);
            loadSlot(rv64::A2, bOffset + lane * laneBytes, bits);
            e.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::A2);
            e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
            e.op(rv64::RegOp::XOR, rv64::A1, rv64::A2, rv64::T1);
            storeSlot(rv64::A1, getSlotOffset(destination) + lane * laneBytes, bits);
        }
        return true;
    }

    if ((operation == SemanticOperation::OP_SIGNED_TO_FLOAT) ||
        (operation == SemanticOperation::OP_UNSIGNED_TO_FLOAT))
    {
        // 4 x f32 from 4 x i32, or 2 x f64 from 2 x i64: the lanes are converted
        // with one rounding, then scaled by the exact 2^-fbits
        const SemanticOperand& source = instruction.getSource(0);
        if ((integerVectorBits(source.getType()) != bits) ||
            (source.getType().getTotalBits() != total) ||
            (destination.getType().getTotalBits() != total))
            fail("the source of a vector integer to float is not of its lanes");
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of a vector integer to float is not implemented");
        if (isConstant(source))
            fail("a vector constant is not implemented");
        uint fraction = 0;
        if (instruction.getSource(1).isValid())
        {
            if (!isConstant(instruction.getSource(1)))
                fail("the fixed point count of a conversion is a constant");
            fraction = (uint)getConstant(instruction.getSource(1), 64);
            if (fraction > 64)
                fail("the fixed point count is above 64 bits");
        }
        const bool isSigned = (operation == SemanticOperation::OP_SIGNED_TO_FLOAT);
        const rv64::IntKind kind = (bits == 64) ?
                    (isSigned ? rv64::IntKind::L : rv64::IntKind::LU) :
                    (isSigned ? rv64::IntKind::W : rv64::IntKind::WU);
        const rv64::Rounding rm = roundingOf(mode);
        if (fraction != 0)
        {
            e.moveImmediate(rv64::T0, powerOfTwoBits(bits, -(int)fraction), rv64::T6);
            e.fmvFromInt(fmt, rv64::F1, rv64::T0);
        }
        const uint sourceOffset = getSlotOffset(source);
        const uint destinationOffset = getSlotOffset(destination);
        for (uint lane = 0; lane < lanes; lane++)
        {
            loadSlot(rv64::A0, sourceOffset + lane * laneBytes, bits);
            e.fcvtFromInt(fmt, kind, rv64::F3, rv64::A0, rm);
            if (fraction != 0)
                e.fop(rv64::FpOp2::FMUL, fmt, rv64::F3, rv64::F3, rv64::F1, rv64::DYN);
            storeSlotFp(rv64::F3, destinationOffset + lane * laneBytes, bits);
        }
        return true;
    }

    // ADD, SUBTRACT, MULTIPLY, DIVIDE and NEGATE of the lanes
    if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of a vector float operation is not implemented");
    if (destination.getType().getTotalBits() != total)
        fail("the destination of a vector float operation is not of its type");
    const bool isNegate = (operation == SemanticOperation::OP_FLOAT_NEGATE);
    const uint sources = isNegate ? 1 : 2;
    for (uint s = 0; s < sources; s++)
    {
        if (!isFloatVectorOf(instruction.getSource(s), bits, total))
            fail("a source of a vector float operation is not of its type");
        if (isConstant(instruction.getSource(s)))
            fail("a vector constant is not implemented");
    }
    const rv64::Rounding rm = isNegate ? rv64::DYN : roundingOf(mode);
    rv64::FpOp2 op = rv64::FpOp2::FADD;
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:       op = rv64::FpOp2::FADD; break;
    case SemanticOperation::OP_FLOAT_SUBTRACT:  op = rv64::FpOp2::FSUB; break;
    case SemanticOperation::OP_FLOAT_MULTIPLY:  op = rv64::FpOp2::FMUL; break;
    case SemanticOperation::OP_FLOAT_DIVIDE:    op = rv64::FpOp2::FDIV; break;
    default:
        break;
    }
    const uint aOffset = getSlotOffset(instruction.getSource(0));
    const uint bOffset = isNegate ? 0 : getSlotOffset(instruction.getSource(1));
    const uint destinationOffset = getSlotOffset(destination);
    for (uint lane = 0; lane < lanes; lane++)
    {
        loadSlotFp(rv64::F0, aOffset + lane * laneBytes, bits);
        if (isNegate)
            e.fsgnj(rv64::SgnjOp::JN, fmt, rv64::F3, rv64::F0, rv64::F0);
        else
        {
            loadSlotFp(rv64::F1, bOffset + lane * laneBytes, bits);
            e.fop(op, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
            if (isX86)
                emitX86NanSelection(e, bits);
            else if (!isRiscv)
                emitNanSelection(e, bits);
        }
        storeSlotFp(rv64::F3, destinationOffset + lane * laneBytes, bits);
    }
    return true;
}
