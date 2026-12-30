/*
 * A64LoweringPackedConvert.cpp
 *
 * The packed conversions of the integer group: the narrowing of two sources into
 * one (the lanes of the first source, then of the second, each narrowed to half
 * its width, with the saturation of the instruction's attribute or without it),
 * the sign mask (bit i is the sign of lane i, into an integer of a bit per lane),
 * and the conversion of two 32 bit integers to two doubles (the lanes of a 64 bit
 * source, which the vector group does not take: its lanes differ in width).
 *
 *   Operation                            Lanes                 Lowering
 *   -----------------------------------  --------------------  ---------------------------
 *   OP_NARROW (result 128 bits)          8, 16, 32 bit result  smov of each source lane, a
 *                                                              clamp by csel (none, signed
 *                                                              or unsigned), ins
 *   OP_SIGN_MASK (result 8 or 16 bits)   8 to 64 bit lanes     lsr of each lane's top bit,
 *   (the odd widths are widened)                               shifted to its bit, orr
 *   OP_SIGNED/UNSIGNED_TO_FLOAT          32 bit to 2 x 64 bit  smov or umov, scvtf or ucvtf
 *                                                              into a scalar, ins
 *
 * The lanes are read and written by the helpers of A64LoweringWideSupport.h. The
 * register contract is the group's: v0 result, v1 and v2 operands, v3 the scalar of
 * a conversion, x9 the sign mask, x10 and x11 lanes, x12 a clamp bound.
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

// x10 = x10 clamped to [low, high] (signed, 64 bit values)
void clampRange(a64::A64Emitter& e, int64 low, int64 high)
{
    e.moveImmediate(a64::Width::X, a64::X12, (uint64)high);
    e.subReg(a64::Width::X, a64::ZR, a64::X10, a64::X12, a64::Shift::LSL, 0, true);
    e.csel(a64::Width::X, a64::X10, a64::X10, a64::X12, a64::Cond::LE);
    e.moveImmediate(a64::Width::X, a64::X12, (uint64)low);
    e.subReg(a64::Width::X, a64::ZR, a64::X10, a64::X12, a64::Shift::LSL, 0, true);
    e.csel(a64::Width::X, a64::X10, a64::X10, a64::X12, a64::Cond::GE);
}

// The narrowing: lane i of the result (i < the lanes of the first source) is the first
// source's lane i, the others are the second source's. The source lanes are signed
const char* emitNarrow(const WideContext& c, const SemanticType& type,
                       const WideSource* sources)
{
    const uint bits = type.getElementBits();
    const uint sourceBits = sources[0].type.getElementBits();
    const uint sourceLanes = sources[0].type.getLanes();
    if ((sourceBits != 2 * bits) || (sources[1].type.getElementBits() != sourceBits) ||
        (sources[0].bits != 128) || (sources[1].bits != 128) || (sourceLanes * 2 != type.getLanes()))
        return "the narrowing needs two 128 bit sources of lanes twice as wide";
    const bool saturateSigned = (c.attributes & SemanticInstruction::ATTRIBUTE_SATURATE_SIGNED) != 0;
    const bool saturateUnsigned = (c.attributes & SemanticInstruction::ATTRIBUTE_SATURATE_UNSIGNED) != 0;
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    for (uint i = 0; i < 2 * sourceLanes; i++)
    {
        const bool first = (i < sourceLanes);
        readLane(c, sourceBits, true, first ? 1 : 2, first ? i : i - sourceLanes, a64::X10);
        if (saturateSigned)
            clampRange(*c.emitter, -((int64)1 << (bits - 1)), ((int64)1 << (bits - 1)) - 1);
        else if (saturateUnsigned)
            clampRange(*c.emitter, 0, (int64)(((uint64)1 << bits) - 1));
        writeLane(c, bits, i, a64::X10);
    }
    storeResult(c);
    return NULL;
}

// The sign mask: bit i of the result is the top bit of source lane i
const char* emitSignMask(const WideContext& c, const SemanticType& type,
                         const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    const uint lane = sources[0].type.getElementBits();
    const uint lanes = sources[0].type.getLanes();
    // The bits above the lanes are zero: a carrier wider than the lanes (movmskps: 4 lanes
    // in 8 bits) holds the mask as well
    if ((sources[0].bits != 128) || (lanes > type.getTotalBits()))
        return "the sign mask needs a bit per lane of a 128 bit source";
    loadVector(c, sources[0], 1);
    e.moveImmediate(a64::Width::W, a64::X9, 0);
    for (uint i = 0; i < lanes; i++)
    {
        readLane(c, lane, false, 1, i, a64::X10);
        e.lsrImm(a64::Width::X, a64::X10, a64::X10, lane - 1);
        if (i != 0)
            e.lslImm(a64::Width::X, a64::X10, a64::X10, i);
        e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X9, a64::X9, a64::X10);
    }
    slotInt(c, a64::MemOp::STORE, 9, c.destOffset, type.getTotalBits());
    return NULL;
}

// The conversion of the two 32 bit lanes of a 64 bit source to two doubles: each lane is
// extended to 64 bits, converted in v3 and inserted into the result
const char* emitIntToFloat(const WideContext& c, SemanticOperation::Operation operation,
                           const SemanticType& type, const WideSource* sources, uint count)
{
    a64::A64Emitter& e = *c.emitter;
    if (count != 1)
        return "the conversion with a fraction is not implemented";
    const WideSource& source = sources[0];
    const bool isSigned = (operation == SemanticOperation::OP_SIGNED_TO_FLOAT);
    if ((source.bits != 64) || (source.type.getElementBits() != 32) ||
        (type.getElementBits() != 64) || (type.getLanes() != source.type.getLanes()))
        return "the conversion is not of 32 bit integers to doubles";
    loadVector(c, source, 1);
    for (uint i = 0; i < type.getLanes(); i++)
    {
        readLane(c, 32, isSigned, 1, i, a64::X10);
        e.intToFp(isSigned, a64::Width::X, a64::FpType::D64, 3, a64::X10);
        e.vInsElement(a64::VecArr::D2, 0, i, 3, 0);
    }
    storeResult(c);
    return NULL;
}

} // namespace

namespace a64wide {

bool isSupportedConvertPacked(SemanticOperation::Operation operation,
                              const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_NARROW:
        return isIntegerLanes(type, false) && (type.getTotalBits() == 128);
    case SemanticOperation::OP_SIGN_MASK:
        return !type.isVector() && (type.getKind() == SemanticType::KIND_INTEGER) &&
               ((type.getTotalBits() == 8) || (type.getTotalBits() == 16));
    default:
        return false;
    }
}

bool isWidenedIntToFloat(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if ((operation != SemanticOperation::OP_SIGNED_TO_FLOAT) &&
        (operation != SemanticOperation::OP_UNSIGNED_TO_FLOAT))
        return false;
    // A fixed point count (the second source) is the vector group's
    if (instruction.getSource(1).isValid())
        return false;
    const SemanticType source = instruction.getSource(0).getType();
    const SemanticType& result = instruction.getType();
    return (source.getKind() == SemanticType::KIND_INTEGER) && source.isVector() &&
           !source.isScalable() && (source.getElementBits() == 32) &&
           (source.getTotalBits() == 64) &&
           (result.getKind() == SemanticType::KIND_FLOAT) && result.isVector() &&
           !result.isScalable() && (result.getElementBits() == 64) &&
           (result.getTotalBits() == 128);
}

const char* emitConvertPacked(const WideContext& c, SemanticOperation::Operation operation,
                              const SemanticType& type, const WideSource* sources,
                              uint count)
{
    if (operation == SemanticOperation::OP_NARROW)
        return emitNarrow(c, type, sources);
    if (operation == SemanticOperation::OP_SIGN_MASK)
        return emitSignMask(c, type, sources);
    return emitIntToFloat(c, operation, type, sources, count);
}

} // namespace a64wide
