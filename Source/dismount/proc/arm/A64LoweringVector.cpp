/*
 * A64LoweringVector.cpp
 *
 * The vector floating point operations and the vector selects and conversions:
 * 2 x f64 and 4 x f32 of 128 bits, and 2 x f32 of 64 bits for the arithmetic
 * and the precision conversions. The operations are the Advanced SIMD
 * instructions of the same names: FADD, FSUB, FMUL, FDIV and FNEG on the lanes,
 * the vector compare (FCMEQ, FCMGE, FCMGT with the NOT and the ORR of the
 * conditions), the bit select (BSL) of the lanes of a float or integer vector,
 * the signed and unsigned integer to float (SCVTF, UCVTF), the float to signed
 * integer conversions (FCVTZS, FCVTAS, FCVTMS, FCVTNS, FCVTPS) and the precision
 * conversions (FCVTL, FCVTN between f32 and f64). The scalar floats are the float
 * group's (A64LoweringFloat.cpp), the 128 bit moves and the vector logic are the
 * wide group's.
 *
 * The lanes are the scalar operations lane by lane, so the results are those of
 * the scalar lowering: the rounding modes of the arithmetic, of the conversions
 * and of the integer to float conversion, and the NaN rules of FPCR (the entry
 * FPCR of the block carries the guest's default NaN mode). A static rounding mode
 * brackets the FP operation with beginStaticRounding() / endStaticRounding(), as
 * the scalar group does; ROUND_DYNAMIC uses the FPCR of the block as it is, and
 * the nearest away and round to odd modes have no FPCR field and are refused.
 *
 * The 64 bit vectors (2 x f32) are loaded and stored as their low qword (ldr d,
 * str d): the FP instructions of the .2s arrangement write the high half as zero,
 * and the slot of a 64 bit value holds the 8 bytes of the value.
 *
 * Masks: the result of a vector OP_COMPARE is a mask of one bit per lane (a
 * SemanticType::mask of the lanes), the bit i is the boolean of lane i, and the
 * mask of an OP_SELECT is read the same way. The vector compare of a condition
 * is a mask of all ones or zero per lane (FCMxx), and the lanes are packed into
 * the bits of x9 with the lane bits (1 << i) and UMOV. The lane truth tables
 * (a, b the operands, the lane relation LESS, EQUAL, GREATER or UNORDERED):
 *
 *   Condition                       Lane mask (v0 from v1 = a, v2 = b)
 *   ------------------------------  ---------------------------------------
 *   COND_FLOAT_ORDERED              GE(a,b) | GE(b,a)
 *   COND_FLOAT_UNORDERED            NOT (ORDERED)
 *   COND_FLOAT_EQUAL                EQ(a,b)
 *   COND_FLOAT_NOT_EQUAL            NOT EQ(a,b)
 *   COND_FLOAT_LESS                 GT(b,a)
 *   COND_FLOAT_LESS_EQUAL           GE(b,a)
 *   COND_FLOAT_GREATER              GT(a,b)
 *   COND_FLOAT_GREATER_EQUAL        GE(a,b)
 *   COND_FLOAT_UNORDERED_OR_EQUAL   NOT (GT(a,b) | GT(b,a))
 *   COND_FLOAT_UNORDERED_OR_LESS    NOT GE(a,b)
 *   COND_FLOAT_UNORDERED_OR_LESS_EQUAL  NOT GT(a,b)
 *   COND_ALWAYS, COND_NEVER         all lanes, no lane
 *
 * The lane compares signal for any NaN (FCMGE, FCMGT), the scalar compare only
 * for a signaling one: the boolean is the same, and the exception flags are not
 * kept (see the float group).
 *
 * Float to integer conversions: the behavior of the guest decides the NaN and the
 * out of range lanes. BEHAVIOR_CONVERT_SATURATE_NAN_ZERO (ARM) is FCVTZS and its
 * family as they are; BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM (RISC-V) is the same
 * with the NaN lanes replaced by the maximum (FCMEQ of the operand with itself,
 * then BSL). The IA-32 integer indefinite (BEHAVIOR_CONVERT_INDEFINITE, the
 * default) is refused: the directed saturation of the conversions can't give it
 * without a per lane fix-up of each out of range value. The fixed point form
 * (a fraction count) is refused, as is ROUND_DYNAMIC (the vector conversions
 * have no FPCR form) and ROUND_TO_ODD.
 *
 * The fixed point count of an integer to float conversion is the scalar's: the
 * conversion, then the exact product with 2^-fbits (a power of two, the lanes
 * stay in range for a count of 64 bits or less).
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address). The predicate
 * isSupportedVector() is true for exactly the DONE pairs, by the type of the
 * instruction (the result; for OP_COMPARE the float vector, the mask is the
 * destination; for OP_FLOAT_CONVERT the destination):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD SUBTRACT MULTIPLY     DONE   2 x f64, 4 x f32, 2 x f32 (64 bits); fadd fsub fmul; static rounding
 *   OP_FLOAT_DIVIDE                    DONE   the same types; fdiv; static rounding
 *   OP_FLOAT_NEGATE                    DONE   the same types; fneg (exact)
 *   OP_COMPARE (float)                 DONE   2 x f64, 4 x f32; the 11 COND_FLOAT_*, ALWAYS, NEVER
 *   OP_SELECT                          DONE   2 x f64, 4 x f32, 2 x i64, 4 x i32 (128 bits); a mask per lane, bsl
 *   OP_SIGNED_TO_FLOAT                 DONE   2 x f64 from 2 x i64, 4 x f32 from 4 x i32; scvtf; static rounding; fixed point count
 *   OP_UNSIGNED_TO_FLOAT               DONE   the same forms; ucvtf
 *   OP_FLOAT_TO_SIGNED                 DONE   2 x i64 from 2 x f64, 4 x i32 from 4 x f32; fcvtz/a/m/n/p; NaN zero or maximum
 *   OP_FLOAT_CONVERT                   DONE   2 x f64 from 2 x f32 (fcvtl); 2 x f32 (64 bits) from 2 x f64 (fcvtn); static rounding
 *   other operations and types         TODO   the groups of the other files (half precision lanes are refused)
 *
 * Register contract of the group: v0 is the result, v1 and v2 the operands, v3,
 * v4 the temporaries (the masks and the lane bits); x9 the mask of a compare or
 * select, x10 and x11 the lane bits and the constants; x16 and x17 only inside
 * the rounding bracket and the slot accesses (see A64BlockLowering.h).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace {

// The lane bits of a float vector: 2 x f64 or 4 x f32 of 128 bits and, when
// allow64, 2 x f32 of 64 bits; 0 for the others (and the scalars)
uint floatVectorBits(const SemanticType& type, bool allow64 = false)
{
    if ((type.getKind() != SemanticType::KIND_FLOAT) || !type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    switch (type.getElementType().getFloatFormat())
    {
    case SemanticType::FLOAT_SINGLE:
        return ((bits == 128) || (allow64 && (bits == 64))) ? 32 : 0;
    case SemanticType::FLOAT_DOUBLE: return (bits == 128) ? 64 : 0;
    default: return 0;
    }
}

// The element bits of a 128 bit integer vector of 32 or 64 bit lanes, 0 for the others
uint integerVectorBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable() || (type.getTotalBits() != 128))
        return 0;
    const uint bits = type.getElementBits();
    return ((bits == 32) || (bits == 64)) ? bits : 0;
}

// The lane bits of the vector of an operation (the instruction's type); 0 when
// the type is not a vector of the operation. The arithmetic takes the 64 bit
// vectors too, the select takes the float and the integer vectors
uint laneBitsOf(SemanticOperation::Operation operation, const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return integerVectorBits(type);
    case SemanticOperation::OP_SELECT:
    {
        const uint bits = floatVectorBits(type);
        return bits ? bits : integerVectorBits(type);
    }
    case SemanticOperation::OP_FLOAT_ADD:
    case SemanticOperation::OP_FLOAT_SUBTRACT:
    case SemanticOperation::OP_FLOAT_MULTIPLY:
    case SemanticOperation::OP_FLOAT_DIVIDE:
    case SemanticOperation::OP_FLOAT_NEGATE:
        return floatVectorBits(type, true);
    default:
        return floatVectorBits(type);
    }
}

// The destination of a precision conversion: 2 x f64 (FCVTL from 2 x f32) or 2 x f32
// of 64 bits (FCVTN from 2 x f64)
bool isConvertDestination(const SemanticType& type)
{
    const uint bits = floatVectorBits(type, true);
    const uint total = type.getTotalBits();
    return ((bits == 64) && (total == 128)) || ((bits == 32) && (total == 64));
}

// The arrangement of a vector of 'bits' lanes and 'total' bits (S2 for 2 x f32)
a64::VecArr arrangementOf(uint bits, uint total)
{
    if (total == 64)
        return a64::VecArr::S2;
    return (bits == 32) ? a64::VecArr::S4 : a64::VecArr::D2;
}

// The float bits of 2^-count (count from 1 to 64): the scale of a fixed point count
uint64 scaleBits(uint bits, uint count)
{
    return (bits == 64) ? ((uint64)(1023 - count) << 52) : ((uint64)(127 - count) << 23);
}

// True for the eleven float conditions of a compare (the lane masks below)
bool isFloatCondition(SemanticOperation::Condition condition)
{
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
    case SemanticOperation::COND_FLOAT_UNORDERED:
    case SemanticOperation::COND_FLOAT_EQUAL:
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
    case SemanticOperation::COND_FLOAT_LESS:
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
    case SemanticOperation::COND_FLOAT_GREATER:
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        return true;
    default:
        return false;
    }
}

// v = the lane bits: lane i holds 1 << i (x10 and x11 are used)
void loadLaneBits(a64::A64Emitter& e, uint v, uint lanes, uint bits)
{
    uint64 halves[2] = { 0, 0 };
    for (uint i = 0; i < lanes; i++)
        halves[(i * bits) / 64] |= ((uint64)1 << i) << ((i * bits) % 64);
    e.moveImmediate(a64::Width::X, a64::X10, halves[0]);
    e.moveImmediate(a64::Width::X, a64::X11, halves[1]);
    e.vInsGeneral(a64::VecArr::D2, v, 0, a64::X10);
    e.vInsGeneral(a64::VecArr::D2, v, 1, a64::X11);
}

// v0 = the lane mask of the condition (all ones in the lanes where it holds), from
// v1 = a and v2 = b; v3 and v4 are the temporaries. The condition is one of the
// eleven float conditions (see the table above)
void emitLaneCompare(a64::A64Emitter& e, SemanticOperation::Condition condition,
                     a64::VecArr arr)
{
    const a64::VFpCmpOp ge = a64::VFpCmpOp::FCMGE;
    const a64::VFpCmpOp gt = a64::VFpCmpOp::FCMGT;
    const a64::VFpCmpOp eq = a64::VFpCmpOp::FCMEQ;
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
    case SemanticOperation::COND_FLOAT_UNORDERED:
        e.vFpCompare(ge, arr, 3, 1, 2);
        e.vFpCompare(ge, arr, 4, 2, 1);
        e.vLogic(a64::LogicOp::ORR, true, 0, 3, 4);
        if (condition == SemanticOperation::COND_FLOAT_UNORDERED)
            e.vNot(true, 0, 0);
        break;
    case SemanticOperation::COND_FLOAT_EQUAL:
        e.vFpCompare(eq, arr, 0, 1, 2);
        break;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
        e.vFpCompare(eq, arr, 0, 1, 2);
        e.vNot(true, 0, 0);
        break;
    case SemanticOperation::COND_FLOAT_LESS:
        e.vFpCompare(gt, arr, 0, 2, 1);
        break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
        e.vFpCompare(ge, arr, 0, 2, 1);
        break;
    case SemanticOperation::COND_FLOAT_GREATER:
        e.vFpCompare(gt, arr, 0, 1, 2);
        break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
        e.vFpCompare(ge, arr, 0, 1, 2);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        e.vFpCompare(gt, arr, 3, 1, 2);
        e.vFpCompare(gt, arr, 4, 2, 1);
        e.vLogic(a64::LogicOp::ORR, true, 3, 3, 4);
        e.vNot(true, 0, 3);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        e.vFpCompare(ge, arr, 0, 1, 2);
        e.vNot(true, 0, 0);
        break;
    default:   // COND_FLOAT_UNORDERED_OR_LESS_EQUAL
        e.vFpCompare(gt, arr, 0, 1, 2);
        e.vNot(true, 0, 0);
        break;
    }
}

// x9 = the mask of the lanes of v0 (each lane all ones or zero): bit i is set when
// lane i is set (v4 and x10 are used)
void packLanes(a64::A64Emitter& e, a64::VecArr arr, uint lanes, uint bits)
{
    loadLaneBits(e, 4, lanes, bits);
    e.vLogic(a64::LogicOp::AND, true, 0, 0, 4);
    e.moveImmediate(a64::Width::W, a64::X9, 0);
    for (uint i = 0; i < lanes; i++)
    {
        e.vUmov(arr, a64::X10, 0, i);
        e.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X9, a64::X9, a64::X10);
    }
}

} // namespace

namespace a64lowering {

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
        return laneBitsOf(operation, type) != 0;
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
        return floatVectorBits(type) != 0;
    case SemanticOperation::OP_SELECT:
        return laneBitsOf(operation, type) != 0;
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return integerVectorBits(type) != 0;
    case SemanticOperation::OP_FLOAT_CONVERT:
        return isConvertDestination(type);
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerVector(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedVector(operation, instruction.getType()))
        return false;

    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const bool isBracketed = (mode != SemanticOperation::ROUND_DYNAMIC);

    if (operation == SemanticOperation::OP_FLOAT_CONVERT)
    {
        // FCVTL (2 x f32 to 2 x f64) or FCVTN (2 x f64 to 2 x f32 of 64 bits)
        const SemanticOperand& source = instruction.getSource(0);
        const bool widen = (destination.getType().getTotalBits() == 128);
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of a vector precision conversion is not implemented");
        if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
            (mode == SemanticOperation::ROUND_TO_ODD))
            fail("the rounding mode has no FPCR RMode field");
        if (!isConvertDestination(destination.getType()) ||
            (source.getType().getTotalBits() != (widen ? 64u : 128u)) ||
            (floatVectorBits(source.getType(), true) != (widen ? 32u : 64u)))
            fail("the vector precision conversion is between 2 x f32 and 2 x f64 only");
        if (isConstant(source))
            fail("a vector constant is not implemented");
        if (widen)
            accessSlotFp(a64::MemOp::LOAD, 1, getSlotOffset(source), a64::MemSize::SZ64);
        else
            loadOperandVector(source, 1);
        if (isBracketed)
            beginStaticRounding(mode);
        if (widen)
            m_emitter.vFcvtl(false, a64::VecArr::D2, 0, 1);
        else
            m_emitter.vFcvtn(false, a64::VecArr::D2, 0, 1);
        if (isBracketed)
            endStaticRounding();
        if (widen)
            storeDestinationVector(0);
        else
            storeDestinationFp(0, 64);
        return true;
    }

    const uint bits = laneBitsOf(operation, instruction.getType());
    const uint total = instruction.getType().getTotalBits();
    const uint lanes = total / bits;
    const a64::VecArr arr = arrangementOf(bits, total);

    if (operation == SemanticOperation::OP_COMPARE)
    {
        if ((behavior != SemanticOperation::BEHAVIOR_DEFAULT) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_QUIET) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_SIGNALING))
            fail("this behavior of the float compare is not implemented");
        if (destination.getType().getTotalBits() != lanes)
            fail("the result of a vector float compare is a mask of a bit per lane");
        if ((floatVectorBits(instruction.getSource(0).getType()) != bits) ||
            (floatVectorBits(instruction.getSource(1).getType()) != bits))
            fail("the operands of a vector float compare are not of its width");

        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            m_emitter.moveImmediate(a64::Width::W, a64::X9,
                (condition == SemanticOperation::COND_ALWAYS) ? ((1u << lanes) - 1) : 0);
            storeDestination(9, 8);
            return true;
        }
        if (!isFloatCondition(condition))
            fail("this condition is not a float compare");
        loadOperandVector(instruction.getSource(0), 1);
        loadOperandVector(instruction.getSource(1), 2);
        emitLaneCompare(m_emitter, condition, arr);
        packLanes(m_emitter, arr, lanes, bits);
        storeDestination(9, 8);
        return true;
    }

    if (operation == SemanticOperation::OP_SELECT)
    {
        const SemanticOperand& mask = instruction.getSource(0);
        if ((mask.getType().getTotalBits() != lanes) ||
            (laneBitsOf(operation, destination.getType()) != bits) ||
            (laneBitsOf(operation, instruction.getSource(1).getType()) != bits) ||
            (laneBitsOf(operation, instruction.getSource(2).getType()) != bits))
            fail("the select of vectors needs a mask of a bit per lane and the same vectors");

        // The lanes: v0 = the lane masks (the bits of x9 by lane), BSL picks v1 or v2
        loadOperand(mask, 9, 8);
        loadOperandVector(instruction.getSource(1), 1);
        loadOperandVector(instruction.getSource(2), 2);
        m_emitter.vDupGeneral(arr, 3, a64::X9);
        loadLaneBits(m_emitter, 4, lanes, bits);
        m_emitter.vCompare(a64::VCmpOp::CMTST, arr, 0, 3, 4);
        m_emitter.vBitSelect(a64::VSelectOp::BSL, true, 0, 1, 2);
        storeDestinationVector(0);
        return true;
    }

    if ((operation == SemanticOperation::OP_SIGNED_TO_FLOAT) ||
        (operation == SemanticOperation::OP_UNSIGNED_TO_FLOAT))
    {
        const bool isSigned = (operation == SemanticOperation::OP_SIGNED_TO_FLOAT);
        const SemanticOperand& source = instruction.getSource(0);
        if ((integerVectorBits(source.getType()) != bits) ||
            (floatVectorBits(destination.getType()) != bits))
            fail("the integer lanes of a conversion to float are not of the width of the float");
        if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
            (mode == SemanticOperation::ROUND_TO_ODD))
            fail("the rounding mode has no FPCR RMode field");

        // The fixed point count (source 1, an immediate), 0 when absent
        uint fractionBits = 0;
        const SemanticOperand& fraction = instruction.getSource(1);
        if (fraction.isValid())
        {
            if (!isConstant(fraction))
                fail("the fixed point count of a vector conversion is a constant");
            const uint64 count = getConstant(fraction, 64);
            if (count > 64)
                fail("the fixed point count is above 64 bits");
            fractionBits = (uint)count;
        }

        loadOperandVector(source, 1);
        if (isBracketed)
            beginStaticRounding(mode);
        m_emitter.vIntToFp(isSigned, arr, 0, 1);
        if (isBracketed)
            endStaticRounding();
        if (fractionBits != 0)
        {
            // The exact product with 2^-fbits in every lane (v2 = the scale)
            m_emitter.moveImmediate(a64::Width::X, a64::X10, scaleBits(bits, fractionBits));
            m_emitter.vDupGeneral(arr, 2, a64::X10);
            m_emitter.vFp(a64::FpOp2::FMUL, arr, 0, 0, 2);
        }
        storeDestinationVector(0);
        return true;
    }

    if (operation == SemanticOperation::OP_FLOAT_TO_SIGNED)
    {
        const SemanticOperand& source = instruction.getSource(0);
        const bool isNanMaximum =
            (behavior == SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM);
        if ((behavior != SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO) && !isNanMaximum)
            fail("the IA-32 integer indefinite of a vector conversion is not implemented: "
                 "the ARM saturation (BEHAVIOR_CONVERT_SATURATE_NAN_ZERO) and the RISC-V one are");
        if ((floatVectorBits(source.getType()) != bits))
            fail("the lanes of a conversion to integer are not of the width of the float");
        const SemanticOperand& fraction = instruction.getSource(1);
        if (fraction.isValid() && (!isConstant(fraction) || (getConstant(fraction, 32) != 0)))
            fail("the fixed point conversion of vectors is not implemented");

        // The directed modes of the conversion instructions (FCVTNS, FCVTAS, FCVTPS,
        // FCVTMS, FCVTZS): the rounding is the instruction's
        a64::RoundKind roundKind = a64::RoundKind::Z;
        switch (mode)
        {
        case SemanticOperation::ROUND_NEAREST_EVEN:    roundKind = a64::RoundKind::N; break;
        case SemanticOperation::ROUND_NEAREST_AWAY:    roundKind = a64::RoundKind::A; break;
        case SemanticOperation::ROUND_TOWARD_POSITIVE: roundKind = a64::RoundKind::P; break;
        case SemanticOperation::ROUND_TOWARD_NEGATIVE: roundKind = a64::RoundKind::M; break;
        case SemanticOperation::ROUND_TOWARD_ZERO:     roundKind = a64::RoundKind::Z; break;
        case SemanticOperation::ROUND_DYNAMIC:
            fail("the dynamic rounding of a vector conversion to integer has no encoding");
            break;
        default:
            fail("the rounding mode of a vector conversion to integer has no encoding");
            break;
        }

        loadOperandVector(source, 1);
        m_emitter.vFpToInt(roundKind, true, arr, 0, 1);
        if (isNanMaximum)
        {
            // The NaN lanes (not equal to themselves) take the maximum of the lane
            const uint64 maximum = (bits == 32) ? 0x7fffffffu : 0x7fffffffffffffffull;
            m_emitter.vFpCompare(a64::VFpCmpOp::FCMEQ, arr, 3, 1, 1);
            m_emitter.moveImmediate(a64::Width::X, a64::X10, maximum);
            m_emitter.vDupGeneral(arr, 2, a64::X10);
            m_emitter.vBitSelect(a64::VSelectOp::BSL, true, 3, 0, 2);
            storeDestinationVector(3);
            return true;
        }
        storeDestinationVector(0);
        return true;
    }

    // The arithmetic: v1 and v2 are the operands, v0 the result. The operands are
    // loaded before any rounding bracket. A 64 bit vector is its low qword
    if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of the float operation is not implemented");
    if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
        (mode == SemanticOperation::ROUND_TO_ODD))
        fail("the rounding mode has no FPCR RMode field");
    if (laneBitsOf(operation, destination.getType()) != bits)
        fail("the destination is not of the width of the operation");

    a64::FpOp2 binary = a64::FpOp2::FADD;
    bool isBinary = true;
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:      binary = a64::FpOp2::FADD; break;
    case SemanticOperation::OP_FLOAT_SUBTRACT: binary = a64::FpOp2::FSUB; break;
    case SemanticOperation::OP_FLOAT_MULTIPLY: binary = a64::FpOp2::FMUL; break;
    case SemanticOperation::OP_FLOAT_DIVIDE:   binary = a64::FpOp2::FDIV; break;
    default:                                   isBinary = false; break;
    }
    const uint sources = isBinary ? 2 : 1;
    for (uint s = 0; s < sources; s++)
    {
        const SemanticOperand& source = instruction.getSource(s);
        if ((laneBitsOf(operation, source.getType()) != bits) ||
            (source.getType().getTotalBits() != total))
            fail("a source is not of the width of the destination");
        if (isConstant(source))
            fail("a vector constant is not implemented");
        if (total == 128)
            loadOperandVector(source, s + 1);
        else
            accessSlotFp(a64::MemOp::LOAD, s + 1, getSlotOffset(source), a64::MemSize::SZ64);
    }

    // Negation is exact: it never changes the FPCR and is not bracketed
    const bool isBracketedArithmetic = isBinary && isBracketed;
    if (isBracketedArithmetic)
        beginStaticRounding(mode);
    if (isBinary)
        m_emitter.vFp(binary, arr, 0, 1, 2);
    else
        m_emitter.vFpUnary(a64::FpOp1::FNEG, arr, 0, 1);
    if (isBracketedArithmetic)
        endStaticRounding();
    if (total == 128)
        storeDestinationVector(0);
    else
        storeDestinationFp(0, 64);
    return true;
}
