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
 * The NaN rules of the lanes are those of the scalar group (rv64lowering::emitX86Nan and
 * emitNanPropagation, RV64LoweringFloat.cpp), with the sources of the operation: one for the
 * square root, three for the fused multiply-add (the addend first for ARM).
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
 *   OP_SIGNED_TO_FLOAT                 DONE   2 x f64 from 2 x i64 or from the first two i32
 *                                             (cvtdq2pd), 4 x f32 from 4 x i32, 2 x f32 from 2 x
 *                                             i32 (64 bits); fcvt; rm; fixed point count
 *   OP_UNSIGNED_TO_FLOAT               DONE   the same forms; fcvt.lu / fcvt.wu
 *   OP_FLOAT_CONVERT                   DONE   2 x f64 from 2 x f32 (exact); 2 x f32 from 2 x f64; rm
 *   OP_FLOAT_SQUARE_ROOT               DONE   the same forms; fsqrt; rm; NaN policy of the lane
 *   OP_FLOAT_MULTIPLY_ADD              DONE   4 x f32, 2 x f64; fmadd (one rounding); rm; NaN policy
 *   OP_FLOAT_MINIMUM OP_FLOAT_MAXIMUM  DONE   4 x f32, 2 x f64; BEHAVIOR_MINMAX_SECOND (IA-32), flt
 *                                             and the raw bits of the chosen lane
 *   OP_FLOAT_TO_SIGNED                 DONE   4 x i32 from 4 x f32, 2 x i32 from 2 x f64 (64 bits);
 *                                             IA-32 BEHAVIOR_CONVERT_INDEFINITE, rm
 *   other operations and types         TODO   the groups of the other files (half precision lanes
 *                                             are refused, the float to unsigned lanes are not written)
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

// The NaN rules of the scalar float group (RV64LoweringFloat.cpp), applied to
// each lane: the x86 rule and the ARM propagation of count sources in f0..f2
namespace rv64lowering {
void emitX86Nan(rv64::RV64Emitter& e, uint bits, uint count);
void emitNanPropagation(rv64::RV64Emitter& e, uint bits, uint count,
                        const uint* order, bool isFused);
}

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

// The lane bits (32 or 64) of an integer vector of 64 or 128 bits, 0 for the others
uint integerVectorBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable() || ((type.getTotalBits() != 128) && (type.getTotalBits() != 64)))
        return 0;
    const uint bits = type.getElementBits();
    return ((bits == 32) || (bits == 64)) ? bits : 0;
}

// The 32 bit signed lanes of an integer vector of 64 or 128 bits: the result of a
// float to integer conversion (cvtps2dq, cvttpd2dq); 0 for the others
uint int32VectorBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable() || (type.getElementBits() != 32))
        return 0;
    return ((type.getTotalBits() == 128) || (type.getTotalBits() == 64)) ?
                type.getTotalBits() : 0;
}

// The fflags bit of an invalid operation (NV)
const uint32 FFLAGS_NV = 0x10;

/*
 * The IA-32 conversion of f0 to a signed 32 bit integer in a1, as the scalar one
 * (RV64LoweringConvert.cpp, BEHAVIOR_CONVERT_INDEFINITE): fflags are cleared, the
 * value is converted to 64 bits with the rounding, and the integer indefinite
 * (0x80000000) is the result when NV is raised or the value is out of the range.
 * Clobbers t0, t1, a1 and t6.
 */
void emitIndefinite32(rv64::RV64Emitter& e, rv64::FpFormat fmt, rv64::Rounding rm)
{
    e.csr(rv64::CsrOp::RW, rv64::ZERO, 1, 0);                  // fsflags zero
    e.fcvtToInt(fmt, rv64::IntKind::L, rv64::A1, rv64::F0, rm);
    e.csr(rv64::CsrOp::RS, rv64::T0, 1, 0);                    // frflags t0
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, FFLAGS_NV);
    // In range when ((v + 2^31) >> 32) == 0
    e.moveImmediate(rv64::T1, (uint64)1 << 31, rv64::T6);
    e.op(rv64::RegOp::ADD, rv64::T1, rv64::A1, rv64::T1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T1, 32);
    e.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T0);
    const rv64::Label inRange = e.newLabel();
    e.branch(rv64::BranchOp::BEQ, rv64::T1, rv64::ZERO, inRange);
    e.moveImmediate(rv64::A1, (uint64)1 << 31, rv64::T6);
    e.bind(inRange);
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
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
    case SemanticOperation::OP_FLOAT_MULTIPLY_ADD:
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
        return floatVectorBits(type, true) != 0;
    case SemanticOperation::OP_FLOAT_MINIMUM:
    case SemanticOperation::OP_FLOAT_MAXIMUM:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        return floatVectorBits(type, false) != 0;
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return int32VectorBits(type) != 0;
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

    if (operation == SemanticOperation::OP_FLOAT_TO_SIGNED)
    {
        // The IA-32 conversion of each lane to a signed 32 bit integer (cvtps2dq,
        // cvttpd2dq): the lanes of the source are 32 or 64 bit floats, one result lane each
        const SemanticOperand& source = instruction.getSource(0);
        const uint from = floatVectorBits(source.getType(), true);
        const uint lanes = destination.getType().getTotalBits() / 32;
        if ((from == 0) || (int32VectorBits(destination.getType()) == 0) ||
            (source.getType().getTotalBits() / from != lanes))
            fail("the vector float to integer conversion is of 32 bit lanes from float lanes of the same count");
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of a vector float to integer conversion is not implemented");
        if (instruction.getSource(1).isValid())
            fail("a fixed point vector float to integer conversion is not implemented");
        if (isConstant(source))
            fail("a vector constant is not implemented");
        const rv64::Rounding rm = roundingOf(mode);
        const uint sourceOffset = getSlotOffset(source);
        const uint destinationOffset = getSlotOffset(destination);
        for (uint lane = 0; lane < lanes; lane++)
        {
            loadSlotFp(rv64::F0, sourceOffset + lane * (from / 8), from);
            emitIndefinite32(e, fmtOf(from), rm);
            storeSlot(rv64::A1, destinationOffset + lane * 4, 32);
        }
        return true;
    }

    const uint bits = floatVectorBits(instruction.getType(), true);
    const uint total = instruction.getType().getTotalBits();
    const uint lanes = total / bits;
    const uint laneBytes = bits / 8;
    const rv64::FpFormat fmt = fmtOf(bits);

    if ((operation == SemanticOperation::OP_FLOAT_MINIMUM) ||
        (operation == SemanticOperation::OP_FLOAT_MAXIMUM))
    {
        // The IA-32 minps and maxps rule of each lane (RV64LoweringFloatRules.cpp):
        // the first operand when it is less (minimum) or greater (maximum) than the
        // second, else the second. A NaN, equal values and both zeros give the second
        if (behavior != SemanticOperation::BEHAVIOR_MINMAX_SECOND)
            fail("the NaN rule of this guest for a vector minimum or maximum is not implemented");
        if (!isFloatVectorOf(instruction.getSource(0), bits, total) ||
            !isFloatVectorOf(instruction.getSource(1), bits, total) ||
            (destination.getType().getTotalBits() != total))
            fail("the operands of a vector minimum or maximum are not of its type");
        if (isConstant(instruction.getSource(0)) || isConstant(instruction.getSource(1)))
            fail("a vector constant is not implemented");
        const bool isMaximum = (operation == SemanticOperation::OP_FLOAT_MAXIMUM);
        const uint aOffset = getSlotOffset(instruction.getSource(0));
        const uint bOffset = getSlotOffset(instruction.getSource(1));
        const uint destinationOffset = getSlotOffset(destination);
        for (uint lane = 0; lane < lanes; lane++)
        {
            const rv64::Label second = e.newLabel();
            const rv64::Label done = e.newLabel();
            loadSlotFp(rv64::F0, aOffset + lane * laneBytes, bits);
            loadSlotFp(rv64::F1, bOffset + lane * laneBytes, bits);
            if (isMaximum)
                e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
            else
                e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
            e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, second);
            e.fsgnj(rv64::SgnjOp::J, fmt, rv64::F3, rv64::F0, rv64::F0);
            e.j(done);
            e.bind(second);
            e.fsgnj(rv64::SgnjOp::J, fmt, rv64::F3, rv64::F1, rv64::F1);
            e.bind(done);
            storeSlotFp(rv64::F3, destinationOffset + lane * laneBytes, bits);
        }
        return true;
    }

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
        // The float lanes are converted from the integer lanes of the source, which
        // are 32 or 64 bits and may be the first lanes of a wider source (cvtdq2pd
        // reads two of four), one rounding each, then scaled by the exact 2^-fbits
        const SemanticOperand& source = instruction.getSource(0);
        const uint sourceBits = integerVectorBits(source.getType());
        if ((sourceBits == 0) || (source.getType().getTotalBits() < lanes * sourceBits) ||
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
        const rv64::IntKind kind = (sourceBits == 64) ?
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
            loadSlot(rv64::A0, sourceOffset + lane * (sourceBits / 8), sourceBits);
            e.fcvtFromInt(fmt, kind, rv64::F3, rv64::A0, rm);
            if (fraction != 0)
                e.fop(rv64::FpOp2::FMUL, fmt, rv64::F3, rv64::F3, rv64::F1, rv64::DYN);
            storeSlotFp(rv64::F3, destinationOffset + lane * laneBytes, bits);
        }
        return true;
    }

    // ADD, SUBTRACT, MULTIPLY, DIVIDE, NEGATE, SQUARE ROOT and MULTIPLY_ADD of the lanes
    if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of a vector float operation is not implemented");
    if (destination.getType().getTotalBits() != total)
        fail("the destination of a vector float operation is not of its type");
    const bool isNegate = (operation == SemanticOperation::OP_FLOAT_NEGATE);
    const bool isSquareRoot = (operation == SemanticOperation::OP_FLOAT_SQUARE_ROOT);
    const bool isFused = (operation == SemanticOperation::OP_FLOAT_MULTIPLY_ADD);
    const uint sources = (isNegate || isSquareRoot) ? 1 : (isFused ? 3 : 2);
    uint offsets[3] = { 0, 0, 0 };
    for (uint s = 0; s < sources; s++)
    {
        if (!isFloatVectorOf(instruction.getSource(s), bits, total))
            fail("a source of a vector float operation is not of its type");
        if (isConstant(instruction.getSource(s)))
            fail("a vector constant is not implemented");
        offsets[s] = getSlotOffset(instruction.getSource(s));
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
    const uint destinationOffset = getSlotOffset(destination);
    // The NaN policy of the guest, per lane (the orders of the scalar group)
    const uint order1[1] = { 0 };
    const uint order2[2] = { 0, 1 };
    const uint order3[3] = { 2, 0, 1 };
    for (uint lane = 0; lane < lanes; lane++)
    {
        loadSlotFp(rv64::F0, offsets[0] + lane * laneBytes, bits);
        if (isNegate)
            e.fsgnj(rv64::SgnjOp::JN, fmt, rv64::F3, rv64::F0, rv64::F0);
        else
        {
            if (sources >= 2)
                loadSlotFp(rv64::F1, offsets[1] + lane * laneBytes, bits);
            if (isFused)
                loadSlotFp(rv64::F2, offsets[2] + lane * laneBytes, bits);
            if (isSquareRoot)
                e.fsqrt(fmt, rv64::F3, rv64::F0, rm);
            else if (isFused)
                e.fma(rv64::FmaOp::FMADD, fmt, rv64::F3, rv64::F0, rv64::F1, rv64::F2, rm);
            else
                e.fop(op, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
            if (isX86)
                rv64lowering::emitX86Nan(e, bits, sources);
            else if (isFused)
                rv64lowering::emitNanPropagation(e, bits, 3, order3, true);
            else if (isSquareRoot)
                rv64lowering::emitNanPropagation(e, bits, 1, order1, false);
            else if (!isRiscv)
                rv64lowering::emitNanPropagation(e, bits, 2, order2, false);
        }
        storeSlotFp(rv64::F3, destinationOffset + lane * laneBytes, bits);
    }
    return true;

}
