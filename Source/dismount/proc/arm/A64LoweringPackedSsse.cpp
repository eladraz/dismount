/*
 * A64LoweringPackedSsse.cpp
 *
 * The packed integer forms of the SSSE3 instructions which the lanes of the
 * packed group (A64LoweringPacked.cpp) don't cover: the shuffle by lane indexes
 * held in a register (pshufb), the pairwise add (phaddw, phaddd) and the rounding
 * high multiply (pmulhrsw). Each is a loop over the result lanes with the scalar
 * registers, like the rest of the packed group. The shared helpers are in
 * A64LoweringWideSupport.h.
 *
 * Coverage (the operations not listed are refused by the target):
 *
 *   Operation                           Lanes      Lowering
 *   ----------------------------------  ---------  -------------------------------
 *   OP_SHUFFLE (indexes in a vector)    8          the 32 bytes of the two sources
 *                                                  in four GP registers, the
 *                                                  byte picked by a csel chain
 *   OP_PAIRWISE_ADD                     8..32      umov of the two lanes, add, ins
 *   OP_MULTIPLY_HIGH_ROUNDING           16         smov of each lane, madd, the
 *                                                  rounding shift, saturation
 *
 * Register contract: v0 is the result, v1 and v3 the first and second source of
 * the shuffle, v2 its index vector; x9..x15 are scratch (the variable shuffle
 * uses all of them). A shuffle index beyond the two sources follows the
 * instruction's behavior: wrapped (the default) or zero (BEHAVIOR_SHUFFLE_ZERO,
 * refused here).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64LoweringWideSupport.h"

namespace a64wide {

namespace {

// The 128 bit integer lanes of 'lanes' bits (8, 16 or 32)
bool isSsseLanes(const SemanticType& type, uint lanes)
{
    return isIntegerLanes(type, false) && (type.getTotalBits() == 128) &&
           (type.getElementBits() == lanes);
}

// pmulhrsw: the signed products of the lanes, (p + 2^14) >> 15, saturated to 16 bits
const char* emitMultiplyHighRounding(const WideContext& c, const SemanticType& type,
                                     const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the operands of the rounding high multiply are not 128 bits";
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    for (uint i = 0; i < type.getLanes(); i++)
    {
        readLane(c, 16, true, 1, i, 10);
        readLane(c, 16, true, 2, i, 11);
        e.madd(a64::Width::X, a64::X10, a64::X10, a64::X11, a64::ZR);
        e.addImm(a64::Width::X, a64::X10, a64::X10, 4, true);    // + 0x4000
        e.asrImm(a64::Width::X, a64::X10, a64::X10, 15);
        e.moveImmediate(a64::Width::X, a64::X12, 0x7FFF);
        e.cmpReg(a64::Width::X, a64::X10, a64::X12);
        e.csel(a64::Width::X, a64::X10, a64::X12, a64::X10, a64::Cond::GT);
        writeLane(c, 16, i, 10);
    }
    storeResult(c);
    return NULL;
}

// phaddw, phaddd: lane i of the result (i below half the lanes) is the sum of the
// destination lanes 2i and 2i+1, the upper half the sums of the source
const char* emitPairwise(const WideContext& c, const SemanticType& type,
                         const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the operands of the pairwise add are not 128 bits";
    const uint lane = type.getElementBits();
    const uint lanes = type.getLanes();
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    for (uint i = 0; i < lanes; i++)
    {
        const uint half = lanes / 2;
        const uint v = (i < half) ? 1 : 2;
        const uint k = (i < half) ? 2 * i : 2 * (i - half);
        readLane(c, lane, false, v, k, 10);
        readLane(c, lane, false, v, k + 1, 11);
        e.addReg(a64::Width::X, a64::X10, a64::X10, a64::X11);
        writeLane(c, lane, i, 10);
    }
    storeResult(c);
    return NULL;
}

} // namespace

// The shuffle whose indexes are a vector (pshufb): index i of the result selects
// byte (index & 31) of v1:v3 (the bytes of the first source are 0..15). Each
// byte is read from the GP copies of the four quads: the quad is picked by bits
// 3..4 of the index, the byte by bits 0..2
const char* emitVariableShuffle(const WideContext& c, const SemanticType& type,
                                const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    if (type.getElementBits() != 8)
        return "the shuffle by a vector of indexes is implemented for bytes only";
    if ((sources[0].bits != 128) || (sources[1].bits != 128) || (sources[2].bits != 128))
        return "the operands of the variable shuffle are not 128 bits";
    if (c.behavior == SemanticOperation::BEHAVIOR_SHUFFLE_ZERO)
        return "the shuffle with zero for an index beyond the sources is not implemented";
    loadVector(c, sources[0], 1);
    loadVector(c, sources[2], 2);
    loadVector(c, sources[1], 3);
    for (uint i = 0; i < 16; i++)
    {
        // x9 = the index (5 bits); x10..x13 = the qwords of the two sources
        e.vUmov(a64::VecArr::B16, a64::X9, 2, i);
        e.ubfx(a64::Width::X, a64::X9, a64::X9, 0, 5);
        e.vUmov(a64::VecArr::D2, a64::X10, 1, 0);
        e.vUmov(a64::VecArr::D2, a64::X11, 1, 1);
        e.vUmov(a64::VecArr::D2, a64::X12, 3, 0);
        e.vUmov(a64::VecArr::D2, a64::X13, 3, 1);
        // bit 3 of the index picks the qword of the first and bit 4 of the second
        e.ubfx(a64::Width::X, a64::X14, a64::X9, 3, 1);
        e.cmpImm(a64::Width::X, a64::X14, 0);
        e.csel(a64::Width::X, a64::X10, a64::X11, a64::X10, a64::Cond::NE);
        e.ubfx(a64::Width::X, a64::X15, a64::X9, 4, 1);
        e.cmpImm(a64::Width::X, a64::X15, 0);
        e.csel(a64::Width::X, a64::X12, a64::X13, a64::X12, a64::Cond::NE);
        e.csel(a64::Width::X, a64::X10, a64::X12, a64::X10, a64::Cond::NE);
        // the byte is bits 0..2 of the index times 8, shifted down
        e.ubfx(a64::Width::X, a64::X11, a64::X9, 0, 3);
        e.lslImm(a64::Width::X, a64::X11, a64::X11, 3);
        e.shiftVar(a64::Shift::LSR, a64::Width::X, a64::X10, a64::X10, a64::X11);
        e.vInsGeneral(a64::VecArr::B16, 0, i, a64::X10);
    }
    storeResult(c);
    return NULL;
}

bool isSupportedSsse(SemanticOperation::Operation operation, const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_PAIRWISE_ADD:
        return isSsseLanes(type, 8) || isSsseLanes(type, 16) || isSsseLanes(type, 32);
    case SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING:
        return isSsseLanes(type, 16);
    default:
        return false;
    }
}

const char* emitSsse(const WideContext& c, SemanticOperation::Operation operation,
                     const SemanticType& type, const WideSource* sources, uint count)
{
    if (count != 2)
        return "the operation of vectors takes two operands";
    if (operation == SemanticOperation::OP_PAIRWISE_ADD)
        return emitPairwise(c, type, sources);
    if (operation == SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING)
        return emitMultiplyHighRounding(c, type, sources);
    return "the operation is not implemented";
}

} // namespace a64wide
