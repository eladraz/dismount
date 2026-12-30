/*
 * A64LoweringWideLanes.cpp
 *
 * The lane operations of the wide group (A64LoweringWide.cpp): the extraction,
 * the insertion and the broadcast of lanes, the logic of 128 bit values (and, or,
 * xor, not, and-not, bitwise select), and the minimum and maximum of integer
 * lanes. The operands are the sources of the instruction, the result is the
 * destination slot; the rules are the ones of the file comment of the group.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringWideSupport.h"

namespace a64wide {

// The lane and logic operations of the wide group (see emitWide() in A64LoweringWide.cpp)
const char* emitWideLanes(const WideContext& c, SemanticOperation::Operation operation,
                          const SemanticType& type, const WideSource* sources)
{
    a64::A64Emitter& e = *c.emitter;
    const uint bits = type.getTotalBits();
    const uint dest = c.destOffset;
    switch (operation)
    {

    case SemanticOperation::OP_EXTRACT:
    {
        // d = the bits of s0 at bit s1 (a lane index for a vector source)
        const WideSource& source = sources[0];
        const WideSource& position = sources[1];
        if (!position.isConstant)
            return "the position is not a constant";
        const uint scale = (source.type.isVector() && !type.isVector()) ?
                           source.type.getElementBits() : 1;
        const uint64 at = (uint64)(uint32)position.low * scale;
        const uint sourceBits = source.bits;
        if (bits == 128)
        {
            if (at >= sourceBits)
            {
                e.vMovi(a64::VecArr::B16, 0, 0);
            } else
            {
                if (at != 0)
                    return "an extraction of 128 bits at a position other than 0 is not implemented";
                if (sourceBits == 128)
                {
                    loadVector(c, source, 0);
                } else
                {
                    loadInt(c, source, 10, sourceBits);
                    e.vMovi(a64::VecArr::B16, 0, 0);
                    e.vInsGeneral(a64::VecArr::D2, 0, 0, a64::X10);
                }
            }
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if (at >= sourceBits)
        {
            e.moveImmediate(a64::Width::X, a64::X10, 0);
        } else if (sourceBits <= 64)
        {
            loadInt(c, source, 10, sourceBits);
            if (at > 0)
                e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)at);
        } else
        {
            // The qwords of the 128 bit source: the bits from the low one, and
            // the ones of the high one the field needs
            if (at < 64)
            {
                loadQword(c, source, 0, 10);
                if (at > 0)
                    e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)at);
                if (at + bits > 64)
                {
                    loadQword(c, source, 1, 11);
                    e.lslImm(a64::Width::X, a64::X11, a64::X11, (uint)(64 - at));
                    e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X10, a64::X10,
                               a64::X11);
                }
            } else
            {
                loadQword(c, source, 1, 10);
                if (at > 64)
                    e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)(at - 64));
            }
        }
        if (bits < 64)
            e.ubfx(a64::Width::X, a64::X10, a64::X10, 0, bits);
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_INSERT:
    {
        // d = s0 with s1 written at bit s2 (a lane index for a vector d)
        const WideSource& base = sources[0];
        const WideSource& inserted = sources[1];
        const WideSource& position = sources[2];
        if (base.bits != bits)
            return "the value and the result are not the same size";
        if (!position.isConstant)
            return "the position is not a constant";
        const uint scale = (type.isVector() && !inserted.type.isVector()) ?
                           type.getElementBits() : 1;
        const uint64 at = (uint64)(uint32)position.low * scale;
        if (bits == 128)
        {
            if (at >= 128)
            {
                loadVector(c, base, 0);
            } else if ((inserted.bits == 128) && (at == 0))
            {
                loadVector(c, inserted, 0);
            } else
            {
                const uint ib = inserted.bits;
                const bool isWhole = (ib == 8) || (ib == 16) || (ib == 32) || (ib == 64);
                if (!isWhole || ((at % 8) != 0) || (at + ib > 128))
                    return "an insertion into 128 bits is implemented for the whole bytes only";
                // The base is copied first (x9 may be used for it), the inserted
                // value is read before the store of the copy
                loadVector(c, base, 0);
                loadInt(c, inserted, 9, ib);
                slotFp(c, a64::MemOp::STORE, 0, dest, 128);
                slotInt(c, a64::MemOp::STORE, 9, dest + (uint)(at / 8), ib);
                return NULL;
            }
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        loadInt(c, base, 10, bits);
        if (at < bits)
        {
            if (inserted.bits > 64)
                return "the inserted value is wider than the result";
            const uint count = (at + inserted.bits > bits) ? (uint)(bits - at) :
                               inserted.bits;
            loadInt(c, inserted, 11, inserted.bits);
            if (count < inserted.bits)
                e.ubfx(a64::Width::X, a64::X11, a64::X11, 0, count);
            e.bfi(a64::Width::X, a64::X10, a64::X11, (uint)at, count);
        }
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_BROADCAST:
    {
        // every lane is the low element of the scalar
        const WideSource& scalar = sources[0];
        const uint lane = type.getElementBits();
        const uint lanes = type.getLanes();
        if (scalar.bits > 64)
            return "the broadcast of a value of more than 64 bits is not implemented";
        loadInt(c, scalar, 9, (scalar.bits < lane) ? scalar.bits : lane);
        if (bits == 128)
        {
            e.vDupGeneral(arrangementOf(lane, 128), 0, a64::X9);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
        } else if (lane == 64)
        {
            return "the broadcast of these lanes is not implemented";
        } else if (bits == 64)
        {
            e.vDupGeneral(arrangementOf(lane, 64), 0, a64::X9);
            slotFp(c, a64::MemOp::STORE, 0, dest, 64);
        } else
        {
            for (uint i = 0; i < lanes; i++)
                slotInt(c, a64::MemOp::STORE, 9, dest + i * (lane / 8), lane);
        }
        return NULL;
    }
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
    {
        // The vectors of the bits: v0 (and the result), v1, v2; q for 128 bits
        const uint operands = (operation == SemanticOperation::OP_NOT) ? 1 :
                              (operation == SemanticOperation::OP_BITWISE_SELECT) ? 3 : 2;
        for (uint i = 0; i < operands; i++)
        {
            if (sources[i].bits != bits)
                return "the logic of values of other sizes is not implemented";
            loadVector(c, sources[i], i);
        }
        const bool q = (bits == 128);
        switch (operation)
        {
        case SemanticOperation::OP_AND:     e.vLogic(a64::LogicOp::AND, q, 0, 0, 1); break;
        case SemanticOperation::OP_OR:      e.vLogic(a64::LogicOp::ORR, q, 0, 0, 1); break;
        case SemanticOperation::OP_XOR:     e.vLogic(a64::LogicOp::EOR, q, 0, 0, 1); break;
        case SemanticOperation::OP_NOT:     e.vNot(q, 0, 0); break;
        case SemanticOperation::OP_AND_NOT: e.vLogic(a64::LogicOp::BIC, q, 0, 1, 0); break;
        default:  // d = (s0 & s1) | (~s0 & s2): the mask s0 is v0
            e.vBitSelect(a64::VSelectOp::BSL, q, 0, 1, 2);
            break;
        }
        slotFp(c, a64::MemOp::STORE, 0, dest, bits);
        return NULL;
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
        const uint lane = type.getElementBits();
        if ((sources[0].bits != bits) || (sources[1].bits != bits))
            return "the minimum or maximum of values of other sizes is not implemented";
        loadVector(c, sources[0], 0);
        loadVector(c, sources[1], 1);
        if (lane == 64)
        {
            // The mask of a > b, then the select of the lanes (bsl takes the
            // mask's bit: b or a for the minimum, a or b for the maximum)
            e.vCompare(isSigned ? a64::VCmpOp::CMGT : a64::VCmpOp::CMHI, a64::VecArr::D2,
                       2, 0, 1);
            if (isMaximum)
                e.vBitSelect(a64::VSelectOp::BSL, true, 2, 0, 1);
            else
                e.vBitSelect(a64::VSelectOp::BSL, true, 2, 1, 0);
            slotFp(c, a64::MemOp::STORE, 2, dest, 128);
            return NULL;
        }
        a64::VMinMaxOp minMax;
        if (isSigned)
            minMax = isMaximum ? a64::VMinMaxOp::SMAX : a64::VMinMaxOp::SMIN;
        else
            minMax = isMaximum ? a64::VMinMaxOp::UMAX : a64::VMinMaxOp::UMIN;
        e.vMinMax(minMax, arrangementOf(lane, bits), 0, 0, 1);
        slotFp(c, a64::MemOp::STORE, 0, dest, bits);
        return NULL;
    }
    default:
        return "the operation is not a lane or logic operation";
    }
}

} // namespace a64wide
