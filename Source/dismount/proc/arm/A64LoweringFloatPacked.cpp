/*
 * A64LoweringFloatPacked.cpp
 *
 * The packed floating point operations of the 128 bit vectors which the vector
 * group does not take: the square root, the minimum and the maximum by the
 * IA-32 rule, and the float to signed integer conversion with the IA-32 integer
 * indefinite. The operands are 4 x f32 or 2 x f64 (128 bits); the conversion
 * of 2 x f64 gives 2 x i32 in 64 bits.
 *
 *   Operation                       Behaviour      Lowering
 *   ------------------------------  -------------  ---------------------------------------
 *   OP_FLOAT_SQUARE_ROOT            (default)      fsqrt (vector, S4 or D2); dynamic rounding
 *   OP_FLOAT_MINIMUM                MINMAX_SECOND  fcmgt v0, b, a (a < b); bsl v0, a, b
 *   OP_FLOAT_MAXIMUM                MINMAX_SECOND  fcmgt v0, a, b (a > b); bsl v0, a, b
 *   OP_FLOAT_TO_SIGNED (128 or 64)  CONVERT_INDEFINITE  frint (the mode), fcmge and fcmgt
 *                                  with the bounds -2^31 and 2^31 (a NaN fails both),
 *                                  fcvtzs, bsl with the integer indefinite 0x80000000
 *
 * The minimum and the maximum are the x86 rule of minps and maxps (the second
 * operand unless the first is strictly the one wanted): a NaN, equal values and
 * both zeros of any sign give the second operand, and the bits of the operands are
 * kept (no quieting, no sign change). They are not fmin or fmax, which propagate
 * NaNs and order the zeros.
 *
 * The conversion rounds the source to an integral value in the mode first (FRINT,
 * the FPCR mode for ROUND_DYNAMIC), so the range test is on the value that is
 * converted: a lane is in range when the rounded value is at least -2^31 and below
 * 2^31. The truncating forms round toward zero the same way. A lane out of range
 * or NaN gives 0x80000000. The 64 bit result packs the low halves of the two 64 bit
 * lanes (the integer lanes of the in-range values are sign extended, so their low
 * halves are the 32 bit results).
 *
 * The square root, the minimum and the maximum keep the FPCR of the block, which
 * is the guest's (DN = 0 for IA-32, FZ = 0): the lane operations are the Advanced
 * SIMD ones of the same names. The flush to zero and denormals are zero of the
 * guest are not propagated (see the float group).
 *
 * Register contract (the group's): v0 result, v1 and v2 the operands, v3 the
 * integer lanes or the square root's operand, v4 and v5 the bounds and the
 * indefinite, v6 and v7 the masks. x9 and x10 hold the constants and the packed
 * 64 bit result. Only v0..v7 and x9, x10 are written.
 *
 * Coverage (isFloatPackedOperation() is by the type; isFloatPackedInstruction() adds the
 * IA-32 behaviour. The 128 bit conversion is claimed by the vector group's predicate, which
 * is behaviour blind; the other behaviours of the same operations are the vector group's):
 *
 *   Operation                 Types                         State
 *   ------------------------  ----------------------------  -----
 *   OP_FLOAT_SQUARE_ROOT      f32 x 4, f64 x 2              DONE (dynamic rounding)
 *   OP_FLOAT_MINIMUM/MAXIMUM  f32 x 4, f64 x 2              DONE (IA-32 behaviour)
 *   OP_FLOAT_TO_SIGNED        f32 x 4 -> i32 x 4            DONE (IA-32 behaviour)
 *                             f64 x 2 -> i32 x 2            DONE (IA-32 behaviour)
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticType.h"
#include "A64LoweringWideSupport.h"

namespace {

using namespace a64wide;

// True for a vector of floats of 128 bits (4 x f32 or 2 x f64)
bool isFloatLanes128(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_FLOAT) && type.isVector() &&
           !type.isScalable() && (type.getTotalBits() == 128) &&
           ((type.getElementBits() == 32) || (type.getElementBits() == 64));
}

// True for a vector of 2 x i32 in 64 bits or 4 x i32 in 128 bits
bool isDwordLanes(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_INTEGER) && type.isVector() &&
           !type.isScalable() && (type.getElementBits() == 32) &&
           ((type.getTotalBits() == 64) || (type.getTotalBits() == 128));
}

// The arrangement of the 128 bit float lanes of 'bits' (32 or 64)
a64::VecArr floatArrangement(uint bits)
{
    return (bits == 32) ? a64::VecArr::S4 : a64::VecArr::D2;
}

// The FRINT of a rounding mode of the IR (ROUND_DYNAMIC: the FPCR mode). False for
// the modes without one (round to odd)
bool frintOf(SemanticOperation::RoundingMode mode, a64::FpOp1& op)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_NEAREST_EVEN:    op = a64::FpOp1::FRINTN; return true;
    case SemanticOperation::ROUND_NEAREST_AWAY:    op = a64::FpOp1::FRINTA; return true;
    case SemanticOperation::ROUND_TOWARD_POSITIVE: op = a64::FpOp1::FRINTP; return true;
    case SemanticOperation::ROUND_TOWARD_NEGATIVE: op = a64::FpOp1::FRINTM; return true;
    case SemanticOperation::ROUND_TOWARD_ZERO:     op = a64::FpOp1::FRINTZ; return true;
    case SemanticOperation::ROUND_DYNAMIC:         op = a64::FpOp1::FRINTI; return true;
    default:                                       return false;
    }
}

// The square root: v0 = fsqrt(v1) on the lanes
const char* emitSquareRoot(const WideContext& c, const SemanticType& type,
                           const WideSource* sources)
{
    if (c.rounding != SemanticOperation::ROUND_DYNAMIC)
        return "the rounding of a packed square root is not dynamic";
    loadVector(c, sources[0], 1);
    c.emitter->vFpUnary(a64::FpOp1::FSQRT, floatArrangement(type.getElementBits()), 0, 1);
    storeResult(c);
    return NULL;
}

// The minimum (isMinimum) or the maximum of the operands a (source 0) and b (source
// 1), the IA-32 rule: v0 = mask ? a : b, where the mask is a < b (minimum, b > a) or
// a > b (maximum). A NaN gives b: the compare is false for it
const char* emitMinMax(const WideContext& c, bool isMinimum, const SemanticType& type,
                       const WideSource* sources)
{
    if (c.behavior != SemanticOperation::BEHAVIOR_MINMAX_SECOND)
        return "the minimum and maximum of vectors take the IA-32 rule";
    const a64::VecArr arr = floatArrangement(type.getElementBits());
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    if (isMinimum)
        c.emitter->vFpCompare(a64::VFpCmpOp::FCMGT, arr, 0, 2, 1);
    else
        c.emitter->vFpCompare(a64::VFpCmpOp::FCMGT, arr, 0, 1, 2);
    c.emitter->vBitSelect(a64::VSelectOp::BSL, true, 0, 1, 2);
    storeResult(c);
    return NULL;
}

// The fixed bits of the float bounds: -2^31 and 2^31 of the source width, and the
// integer indefinite of the result lanes (0x80000000)
void emitBoundDup(const WideContext& c, a64::VecArr arr, uint v, uint bits, bool negative)
{
    if (bits == 32)
    {
        c.emitter->moveImmediate(a64::Width::W, a64::X9, negative ? 0xcf000000u : 0x4f000000u);
        c.emitter->vDupGeneral(arr, v, a64::X9);
    } else
    {
        c.emitter->moveImmediate(a64::Width::X, a64::X9,
                                 negative ? 0xc1e0000000000000ull : 0x41e0000000000000ull);
        c.emitter->vDupGeneral(arr, v, a64::X9);
    }
}

// The float to signed conversion with the IA-32 integer indefinite. Two forms: four
// singles to four dwords, and two doubles to two dwords (the result is 64 bits)
const char* emitToSigned(const WideContext& c, const SemanticType& type,
                         const WideSource* sources, uint count)
{
    if (count != 1)
        return "the conversion with a fixed point count is not implemented";
    if (c.behavior != SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE)
        return "the conversion of vectors takes the IA-32 integer indefinite";
    const SemanticType& source = sources[0].type;
    if (!isFloatLanes128(source) || !isDwordLanes(type))
        return "the conversion needs 4 singles or 2 doubles to dwords";
    const uint bits = source.getElementBits();
    if (((bits == 32) && (type.getTotalBits() != 128)) ||
        ((bits == 64) && (type.getTotalBits() != 64)))
        return "the conversion needs 4 singles to 4 dwords, or 2 doubles to 2 dwords";
    a64::FpOp1 round;
    if (!frintOf(c.rounding, round))
        return "the rounding of the conversion is not one of the four IA-32 modes";
    a64::A64Emitter& e = *c.emitter;
    const a64::VecArr arr = floatArrangement(bits);
    loadVector(c, sources[0], 1);
    e.vFpUnary(round, arr, 2, 1);
    emitBoundDup(c, arr, 4, bits, true);
    emitBoundDup(c, arr, 5, bits, false);
    e.vFpCompare(a64::VFpCmpOp::FCMGE, arr, 6, 2, 4);   // rounded >= -2^31
    e.vFpCompare(a64::VFpCmpOp::FCMGT, arr, 7, 5, 2);   // rounded < 2^31
    e.vLogic(a64::LogicOp::AND, true, 6, 6, 7);
    e.vFpToInt(a64::RoundKind::Z, true, arr, 3, 2);     // exact on the in range lanes
    e.moveImmediate(a64::Width::X, a64::X9, 0x80000000ull);
    e.vDupGeneral(bits == 32 ? a64::VecArr::S4 : a64::VecArr::D2, 5, a64::X9);
    e.vBitSelect(a64::VSelectOp::BSL, true, 6, 3, 5);   // mask ? result : indefinite
    if (bits == 32)
    {
        slotFp(c, a64::MemOp::STORE, 6, c.destOffset, 128);
        return NULL;
    }
    // Two 64 bit lanes, their low halves into one 64 bit result: lane 0 in the low
    // half, lane 1 in the high half
    e.vUmov(a64::VecArr::D2, a64::X9, 6, 0);
    e.ubfx(a64::Width::X, a64::X9, a64::X9, 0, 32);
    e.vUmov(a64::VecArr::D2, a64::X10, 6, 1);
    e.lslImm(a64::Width::X, a64::X10, a64::X10, 32);
    e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X9, a64::X9, a64::X10);
    slotInt(c, a64::MemOp::STORE, 9, c.destOffset, 64);
    return NULL;
}

} // namespace

namespace a64wide {

bool isFloatPackedOperation(SemanticOperation::Operation operation,
                            const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
    case SemanticOperation::OP_FLOAT_MINIMUM:
    case SemanticOperation::OP_FLOAT_MAXIMUM:
        return isFloatLanes128(type);
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return isDwordLanes(type);
    default:
        return false;
    }
}

bool isSupportedFloatPacked(SemanticOperation::Operation operation,
                            const SemanticType& type)
{
    // The 128 bit conversion is claimed by the vector group's predicate (for every
    // behaviour); this group takes its IA-32 behaviour through isFloatPackedInstruction()
    if ((operation == SemanticOperation::OP_FLOAT_TO_SIGNED) && (type.getTotalBits() == 128))
        return false;
    return isFloatPackedOperation(operation, type);
}

bool isFloatPackedInstruction(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!isFloatPackedOperation(operation, instruction.getType()))
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_MINIMUM:
    case SemanticOperation::OP_FLOAT_MAXIMUM:
        return instruction.getBehavior() == SemanticOperation::BEHAVIOR_MINMAX_SECOND;
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return (instruction.getBehavior() == SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE) &&
               !instruction.getSource(1).isValid();
    default:
        return true;
    }
}

const char* emitFloatPacked(const WideContext& c, SemanticOperation::Operation operation,
                            const SemanticType& type, const WideSource* sources,
                            uint count)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
        if ((count != 1) || (sources[0].bits != 128) || !isFloatLanes128(type))
            return "the square root needs one 128 bit float vector";
        return emitSquareRoot(c, type, sources);
    case SemanticOperation::OP_FLOAT_MINIMUM:
    case SemanticOperation::OP_FLOAT_MAXIMUM:
        if ((count != 2) || (sources[0].bits != 128) || (sources[1].bits != 128) ||
            !isFloatLanes128(type))
            return "the minimum and maximum need two 128 bit float vectors";
        return emitMinMax(c, operation == SemanticOperation::OP_FLOAT_MINIMUM, type, sources);
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return emitToSigned(c, type, sources, count);
    default:
        return "the operation is not implemented";
    }
}

} // namespace a64wide
