/*
 * A64LoweringVectorLanes.cpp
 *
 * The lane helpers of the vector group (A64LoweringVector.cpp): the lane bits
 * of a float or integer vector, the lane bits and arrangements of an operation,
 * the lane compare and the packing of the lanes. They are declared in
 * A64LoweringShared.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

using a64lowering::arrangementOf;
using a64lowering::emitLaneCompare;
using a64lowering::floatVectorBits;
using a64lowering::integerVectorBits;
using a64lowering::isConvertDestination;
using a64lowering::isFloatCondition;
using a64lowering::laneBitsOf;
using a64lowering::loadLaneBits;
using a64lowering::packLanes;
using a64lowering::scaleBits;

namespace a64lowering {

// The lane bits of a float vector: 2 x f64 or 4 x f32 of 128 bits and, when
// allow64, 2 x f32 of 64 bits; 0 for the others (and the scalars)
uint floatVectorBits(const SemanticType& type, bool allow64)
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
// vectors too, the select takes the float vectors
uint laneBitsOf(SemanticOperation::Operation operation, const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
        return integerVectorBits(type);
    case SemanticOperation::OP_SELECT:
        // The integer selects are the packed group's (the mask in the slot bits)
        return floatVectorBits(type);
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

} // namespace a64lowering
