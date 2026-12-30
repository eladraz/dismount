/*
 * A64LoweringPacked.cpp
 *
 * The 128 bit integer lanes of the packed operations: the lane add and subtract,
 * the integer compare and select (masks of a bit per lane), the shuffles
 * (constant indexes), the interleave and the byte slide, and the per lane
 * arithmetic (multiply, high multiply, shifts by a count per lane, absolute
 * value, average, absolute difference, saturation). The shared helpers are in
 * A64LoweringWideSupport.h.
 *
 * Coverage (an operation which is not DONE is refused by the target, with the
 * legalizer's message; a DONE form which the emitter refuses throws). Lanes are
 * 8, 16, 32 or 64 bits, 128 bits in all:
 *
 *   Operation                           Lanes      Lowering
 *   ----------------------------------  ---------  -------------------------------
 *   OP_ADD, OP_SUBTRACT                 8..64      add, sub (vector)
 *   OP_COMPARE (integer, mask result)   8..64      per lane cmp and cset into the mask bits
 *   OP_SELECT (mask, 128 bit values)    8..64      per lane tst and csel
 *   OP_SHUFFLE (constant indexes)       8..64      ins of each lane (indexes modulo 2 lanes)
 *   OP_INTERLEAVE (constant start)      8..64      ins of each lane
 *   OP_SLIDE (constant start)           8..64      ext (bytes of the two sources, or zero)
 *   OP_MULTIPLY                         8..64      madd with ZR (the low half)
 *   OP_MULTIPLY_HIGH_SIGNED/UNSIGNED    8..64      mul and asr/lsr; smulh/umulh for 64
 *   OP_SHIFT_LEFT, _RIGHT_LOGICAL       8..64      lslv/lsrv; a count of the width or more gives 0
 *   OP_SHIFT_RIGHT_ARITHMETIC           8..64      asrv with the count clamped to width-1
 *   OP_ABSOLUTE                         8..64      neg and csel (wraps as the IR)
 *   OP_AVERAGE_UNSIGNED                 8..32      (a + b + 1) >> 1
 *   OP_ABSOLUTE_DIFFERENCE_UNSIGNED     8..64      subs and csel
 *   OP_ADD/SUBTRACT_SATURATE_SIGNED     8..32      sum in 64 bits, clamped by csel
 *   OP_ADD/SUBTRACT_SATURATE_UNSIGNED   8..32      sum in 64 bits, clamped by csel
 *   OP_DOT_PRODUCT (integer)            32, 64     madd per source lane pair (A64LoweringPackedLanes.cpp)
 *   OP_NARROW                           8..32      smov, clamp by csel, ins (A64LoweringPackedConvert.cpp)
 *   OP_SIGN_MASK (8 or 16 bits)         8 to 64    lsr of each lane's top bit, orr (A64LoweringPackedConvert.cpp)
 *   OP_SIGNED/UNSIGNED_TO_FLOAT         2 x f64    from 2 x 32 bit lanes of 64 bits (A64LoweringPackedConvert.cpp)
 *
 * The per lane forms read the lanes with UMOV or SMOV and write them with INS
 * (the low bits of the lane), so they run on any host without the vector
 * arithmetic the emitter does not have. Register contract: v0 is the result,
 * v1 and v2 the operands, v3 a zero vector (the slide); x9 the mask bits, x10
 * and x11 the lanes, x12 and x13 temporaries.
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

// The 128 bit integer lanes of 8, 16 or 32 bits (and of 64 bits when allow64)
bool isLanes128(const SemanticType& type, bool allow64)
{
    return isIntegerLanes(type, allow64) && (type.getTotalBits() == 128);
}

// The bits of a mask of 'lanes' lanes in its slot: 8 bits, or 16 for more than 8 lanes
uint maskStoreBits(uint lanes)
{
    return (lanes <= 8) ? 8 : 16;
}

// The lane of a constant operand: the 'index'th field of 'bits' bits
uint64 constantField(const WideSource& s, uint index, uint bits)
{
    const uint64 mask = (bits >= 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    return (s.low >> (index * bits)) & mask;
}

// Vector add and subtract of 128 bit lanes
const char* emitArithmetic(const WideContext& c, SemanticOperation::Operation operation,
                           const WideSource* sources, uint lane)
{
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the operands of the vector add or subtract are not 128 bits";
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    if (operation == SemanticOperation::OP_ADD)
        c.emitter->vAdd(laneArrangement(lane), 0, 1, 2);
    else
        c.emitter->vSub(laneArrangement(lane), 0, 1, 2);
    storeResult(c);
    return NULL;
}

// The integer compare: one mask bit per lane (bit i is lane i), stored in the mask slot
const char* emitCompare(const WideContext& c, const SemanticType& type,
                        const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    const uint lane = type.getElementBits();
    const uint lanes = type.getLanes();
    a64::Cond cond;
    bool isSigned = true;
    switch (c.condition)
    {
    case SemanticOperation::COND_EQUAL:                cond = a64::Cond::EQ; break;
    case SemanticOperation::COND_NOT_EQUAL:            cond = a64::Cond::NE; break;
    case SemanticOperation::COND_SIGNED_LESS:          cond = a64::Cond::LT; break;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:    cond = a64::Cond::LE; break;
    case SemanticOperation::COND_SIGNED_GREATER:       cond = a64::Cond::GT; break;
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL: cond = a64::Cond::GE; break;
    case SemanticOperation::COND_UNSIGNED_LESS:          cond = a64::Cond::LO; isSigned = false; break;
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:    cond = a64::Cond::LS; isSigned = false; break;
    case SemanticOperation::COND_UNSIGNED_GREATER:       cond = a64::Cond::HI; isSigned = false; break;
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL: cond = a64::Cond::HS; isSigned = false; break;
    default:
        return "the condition of an integer compare of vectors is not implemented";
    }
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the compare of vectors of other sizes is not implemented";
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    e.moveImmediate(a64::Width::W, a64::X9, 0);
    for (uint i = 0; i < lanes; i++)
    {
        readLane(c, lane, isSigned, 1, i, a64::X10);
        readLane(c, lane, isSigned, 2, i, a64::X11);
        e.cmpReg(a64::Width::X, a64::X10, a64::X11);
        e.cset(a64::Width::X, a64::X12, cond);
        if (i != 0)
            e.lslImm(a64::Width::X, a64::X12, a64::X12, i);
        e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X9, a64::X9, a64::X12);
    }
    slotInt(c, a64::MemOp::STORE, 9, c.destOffset, maskStoreBits(lanes));
    return NULL;
}

// The select of 128 bit integer lanes by a mask of a bit per lane (bit i set picks
// the first value's lane i)
const char* emitSelect(const WideContext& c, const SemanticType& type,
                       const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    const uint lane = type.getElementBits();
    const uint lanes = type.getLanes();
    const WideSource& mask = sources[0];
    if (mask.isConstant || (mask.bits != lanes))
        return "the select needs a mask in a slot, of a bit per lane";
    if ((sources[1].bits != 128) || (sources[2].bits != 128))
        return "the select of vectors of other sizes is not implemented";
    loadVector(c, sources[1], 1);
    loadVector(c, sources[2], 2);
    slotInt(c, a64::MemOp::LOAD, 9, mask.offset, maskStoreBits(lanes));
    for (uint i = 0; i < lanes; i++)
    {
        readLane(c, lane, false, 1, i, a64::X10);
        readLane(c, lane, false, 2, i, a64::X11);
        e.ubfx(a64::Width::X, a64::X12, a64::X9, i, 1);
        e.subImm(a64::Width::X, a64::ZR, a64::X12, 0, false, true);
        e.csel(a64::Width::X, a64::X10, a64::X10, a64::X11, a64::Cond::NE);
        writeLane(c, lane, i, a64::X10);
    }
    storeResult(c);
    return NULL;
}

// The shuffle by constant indexes (a lane of the first source is 0 to lanes - 1, of
// the second lanes to 2 * lanes - 1), the interleave and the slide by constant starts
const char* emitLaneMove(const WideContext& c, SemanticOperation::Operation operation,
                         const SemanticType& type, const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    const uint lane = type.getElementBits();
    const uint lanes = type.getLanes();
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the lane move of vectors of other sizes is not implemented";
    const WideSource& constant = sources[2];
    if (!constant.isConstant)
    {
        if (operation == SemanticOperation::OP_SHUFFLE)
            return emitVariableShuffle(c, type, sources);
        return "the lane indexes or the start are not a constant";
    }
    loadVector(c, sources[0], 1);
    loadVector(c, sources[1], 2);
    if (operation == SemanticOperation::OP_SHUFFLE)
    {
        const uint indexBits = constant.type.getElementBits();
        if ((constant.type.getLanes() != lanes) || (indexBits * lanes > 64))
            return "the shuffle indexes are not a constant of a lane per index";
        for (uint i = 0; i < lanes; i++)
        {
            const uint64 index = constantField(constant, i, indexBits);
            if (index >= 2 * (uint64)lanes)
                return "a shuffle index beyond the two sources is not implemented";
            e.vInsElement(laneArrangement(lane), 0, i, (index < lanes) ? 1 : 2,
                          (uint)(index % lanes));
        }
    } else if (operation == SemanticOperation::OP_INTERLEAVE)
    {
        const uint start = (uint)constant.low;
        for (uint k = 0; (k < lanes / 2) && (start + k < lanes); k++)
        {
            e.vInsElement(laneArrangement(lane), 0, 2 * k, 1, start + k);
            e.vInsElement(laneArrangement(lane), 0, 2 * k + 1, 2, start + k);
        }
    } else
    {
        // The bytes of the two sources (first:second) from byte 'bytes' on
        const uint bytes = (uint)constant.low * (lane / 8);
        if (bytes >= 32)
        {
            e.vMovi(a64::VecArr::B16, 0, 0);
        } else if (bytes < 16)
        {
            e.vExt(true, 0, 1, 2, bytes);
        } else
        {
            e.vMovi(a64::VecArr::B16, 3, 0);
            e.vExt(true, 0, 2, 3, bytes - 16);
        }
    }
    storeResult(c);
    return NULL;
}

} // namespace

namespace a64wide {

bool isSupportedPacked(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
    case SemanticOperation::OP_SHUFFLE:
    case SemanticOperation::OP_INTERLEAVE:
    case SemanticOperation::OP_SLIDE:
        return isLanes128(type, true);
    case SemanticOperation::OP_AVERAGE_UNSIGNED:
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        return isLanes128(type, false);
    case SemanticOperation::OP_NARROW:
    case SemanticOperation::OP_SIGN_MASK:
        return isSupportedConvertPacked(operation, type);
    case SemanticOperation::OP_PAIRWISE_ADD:
    case SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING:
        return isSupportedSsse(operation, type);
    default:
        return isLaneOperation(operation) && isLanes128(type, true);
    }
}

const char* emitPacked(const WideContext& c, SemanticOperation::Operation operation,
                       const SemanticType& type, const WideSource* sources,
                       uint count)
{
    switch (operation)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
        if (count != 2)
            return "the add of vectors takes two operands";
        return emitArithmetic(c, operation, sources, type.getElementBits());
    case SemanticOperation::OP_COMPARE:
        return emitCompare(c, type, sources);
    case SemanticOperation::OP_SELECT:
        return emitSelect(c, type, sources);
    case SemanticOperation::OP_SHUFFLE:
    case SemanticOperation::OP_INTERLEAVE:
    case SemanticOperation::OP_SLIDE:
        return emitLaneMove(c, operation, type, sources);
    case SemanticOperation::OP_NARROW:
    case SemanticOperation::OP_SIGN_MASK:
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
        return emitConvertPacked(c, operation, type, sources, count);
    case SemanticOperation::OP_PAIRWISE_ADD:
    case SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING:
        return emitSsse(c, operation, type, sources, count);
    default:
        if (!isLaneOperation(operation))
            return "the operation is not implemented";
        return emitLanes(c, operation, type, sources, count);
    }
}

} // namespace a64wide
