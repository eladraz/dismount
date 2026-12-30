/*
 * A64LoweringPackedLanes.cpp
 *
 * The per lane arithmetic of the packed integer group: multiply, the high
 * multiply, the shifts by a count per lane, the absolute value, the average,
 * the absolute difference and the saturations. Each lane is read with UMOV or
 * SMOV into x10 (and x11), the body computes x10, and INS writes the low bits of
 * the lane (A64LoweringPacked.cpp has the coverage table and the other forms).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64LoweringWideSupport.h"

namespace {

using namespace a64wide;

// The signed clamp of x10 to [minimum, maximum] of 'lane' bits (the value is 64 bits)
void clampSigned(a64::A64Emitter& e, uint lane)
{
    const int64 maximum = ((int64)1 << (lane - 1)) - 1;
    const int64 minimum = -((int64)1 << (lane - 1));
    e.moveImmediate(a64::Width::X, a64::X12, (uint64)maximum);
    e.subReg(a64::Width::X, a64::ZR, a64::X10, a64::X12, a64::Shift::LSL, 0, true);
    e.csel(a64::Width::X, a64::X10, a64::X10, a64::X12, a64::Cond::LE);
    e.moveImmediate(a64::Width::X, a64::X12, (uint64)minimum);
    e.subReg(a64::Width::X, a64::ZR, a64::X10, a64::X12, a64::Shift::LSL, 0, true);
    e.csel(a64::Width::X, a64::X10, a64::X10, a64::X12, a64::Cond::GE);
}

// The lane operation of x10 (the first operand, and the result) and x11 (the second)
void emitLaneBody(a64::A64Emitter& e, SemanticOperation::Operation operation, uint lane)
{
    using a64::Width;
    const Width X = Width::X;
    switch (operation)
    {
    case SemanticOperation::OP_MULTIPLY:
        e.madd(X, a64::X10, a64::X10, a64::X11, a64::ZR);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
        if (lane == 64)
            e.smulh(a64::X10, a64::X10, a64::X11);
        else
        {
            e.madd(X, a64::X10, a64::X10, a64::X11, a64::ZR);
            e.asrImm(X, a64::X10, a64::X10, lane);
        }
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
        if (lane == 64)
            e.umulh(a64::X10, a64::X10, a64::X11);
        else
        {
            e.madd(X, a64::X10, a64::X10, a64::X11, a64::ZR);
            e.lsrImm(X, a64::X10, a64::X10, lane);
        }
        break;
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
        // A count below the width shifts, the others give 0 (count in x11, unsigned)
        e.shiftVar(operation == SemanticOperation::OP_SHIFT_LEFT ? a64::Shift::LSL :
                                                                  a64::Shift::LSR,
                   X, a64::X10, a64::X10, a64::X11);
        e.subImm(X, a64::ZR, a64::X11, lane, false, true);
        e.csel(X, a64::X10, a64::X10, a64::ZR, a64::Cond::LO);
        break;
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
        // A count of width - 1 or more gives the sign in all the bits
        e.moveImmediate(X, a64::X12, lane - 1);
        e.subImm(X, a64::ZR, a64::X11, lane - 1, false, true);
        e.csel(X, a64::X11, a64::X11, a64::X12, a64::Cond::LO);
        e.shiftVar(a64::Shift::ASR, X, a64::X10, a64::X10, a64::X11);
        break;
    case SemanticOperation::OP_ABSOLUTE:
        e.subReg(X, a64::X11, a64::ZR, a64::X10);
        e.subImm(X, a64::ZR, a64::X10, 0, false, true);
        e.csel(X, a64::X10, a64::X10, a64::X11, a64::Cond::PL);
        break;
    case SemanticOperation::OP_AVERAGE_UNSIGNED:
        e.addReg(X, a64::X10, a64::X10, a64::X11);
        e.addImm(X, a64::X10, a64::X10, 1);
        e.lsrImm(X, a64::X10, a64::X10, 1);
        break;
    case SemanticOperation::OP_ABSOLUTE_DIFFERENCE_UNSIGNED:
        // (a >= b) ? a - b : b - a, the flags of a - b
        e.subReg(X, a64::ZR, a64::X10, a64::X11, a64::Shift::LSL, 0, true);
        e.subReg(X, a64::X12, a64::X10, a64::X11);
        e.subReg(X, a64::X13, a64::X11, a64::X10);
        e.csel(X, a64::X10, a64::X12, a64::X13, a64::Cond::HS);
        break;
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
        e.addReg(X, a64::X10, a64::X10, a64::X11);
        clampSigned(e, lane);
        break;
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
        e.subReg(X, a64::X10, a64::X10, a64::X11);
        clampSigned(e, lane);
        break;
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
        e.addReg(X, a64::X10, a64::X10, a64::X11);
        e.moveImmediate(X, a64::X12, ((uint64)1 << lane) - 1);
        e.subReg(X, a64::ZR, a64::X10, a64::X12, a64::Shift::LSL, 0, true);
        e.csel(X, a64::X10, a64::X10, a64::X12, a64::Cond::LS);
        break;
    default:  // OP_SUBTRACT_SATURATE_UNSIGNED: a - b, or 0 when a < b (the flags of a - b)
        e.subReg(X, a64::ZR, a64::X10, a64::X11, a64::Shift::LSL, 0, true);
        e.subReg(X, a64::X12, a64::X10, a64::X11);
        e.csel(X, a64::X10, a64::X12, a64::ZR, a64::Cond::HS);
        break;
    }
}

} // namespace

namespace a64wide {

// The dot product of integer lanes: lane i of the result is s2[i] plus the products
// of the source lanes that make it (ratio = result bits / source bits, consecutive).
// The behavior: both signed, both unsigned, or the first unsigned and the second signed
static const char* emitDotProduct(const WideContext& c, const SemanticType& type,
                           const WideSource* sources, uint count)
{
    a64::A64Emitter& e = *c.emitter;
    const uint bits = type.getElementBits();
    const uint sourceBits = sources[0].type.getElementBits();
    if ((count != 3) || (sourceBits < 1) || (sourceBits >= bits) || ((bits % sourceBits) != 0))
        return "the dot product of these lanes is not implemented";
    const SemanticOperation::Behavior behavior = c.behavior;
    if ((behavior != SemanticOperation::BEHAVIOR_SIGNED) &&
        (behavior != SemanticOperation::BEHAVIOR_UNSIGNED) &&
        (behavior != SemanticOperation::BEHAVIOR_UNSIGNED_SIGNED))
        return "the behavior of the dot product is not implemented";
    if ((sources[0].bits != 128) || (sources[1].bits != 128) || (sources[2].bits != 128))
        return "the dot product of vectors of other sizes is not implemented";
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    loadVector(c, sources[2], 3);
    const uint ratio = bits / sourceBits;
    const bool signedFirst = (behavior == SemanticOperation::BEHAVIOR_SIGNED);
    const bool signedSecond = (behavior != SemanticOperation::BEHAVIOR_UNSIGNED);
    for (uint i = 0; i < type.getLanes(); i++)
    {
        readLane(c, bits, false, 3, i, a64::X10);
        for (uint j = 0; j < ratio; j++)
        {
            const uint index = i * ratio + j;
            readLane(c, sourceBits, signedFirst, 1, index, a64::X11);
            readLane(c, sourceBits, signedSecond, 2, index, a64::X12);
            e.madd(a64::Width::X, a64::X10, a64::X11, a64::X12, a64::X10);
        }
        writeLane(c, bits, i, a64::X10);
    }
    storeResult(c);
    return NULL;
}

// The per lane operations: the lanes of the operands are read, the body computes x10,
// and the result lane is written
const char* emitLanes(const WideContext& c, SemanticOperation::Operation operation,
                      const SemanticType& type, const WideSource* sources, uint count)
{
    if (operation == SemanticOperation::OP_DOT_PRODUCT)
        return emitDotProduct(c, type, sources, count);
    a64::A64Emitter& e = *c.emitter;
    const uint lane = type.getElementBits();
    const uint lanes = type.getLanes();
    const bool isUnary = (operation == SemanticOperation::OP_ABSOLUTE);
    const bool signedFirst = isUnary ||
        (operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED) ||
        (operation == SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC) ||
        (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
        (operation == SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED);
    const bool signedSecond = (operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED) ||
        (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
        (operation == SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED);
    if (sources[0].bits != 128)
        return "the operand of the lane operation is not 128 bits";
    loadVector(c, sources[0], 1);
    if (count > 1)
    {
        if (sources[1].bits != 128)
            return "the operand of the lane operation is not 128 bits";
        loadVector(c, sources[1], 2);
    }
    for (uint i = 0; i < lanes; i++)
    {
        readLane(c, lane, signedFirst, 1, i, a64::X10);
        if (count > 1)
            readLane(c, lane, signedSecond, 2, i, a64::X11);
        emitLaneBody(e, operation, lane);
        writeLane(c, lane, i, a64::X10);
    }
    storeResult(c);
    return NULL;
}

// The operation's lanes of a 128 bit integer type: the ones the emitters above write
bool isLaneOperation(SemanticOperation::Operation operation)
{
    switch (operation)
    {
    case SemanticOperation::OP_MULTIPLY:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_ABSOLUTE:
    case SemanticOperation::OP_AVERAGE_UNSIGNED:
    case SemanticOperation::OP_ABSOLUTE_DIFFERENCE_UNSIGNED:
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
    case SemanticOperation::OP_DOT_PRODUCT:
        return true;
    default:
        return false;
    }
}

} // namespace a64wide
