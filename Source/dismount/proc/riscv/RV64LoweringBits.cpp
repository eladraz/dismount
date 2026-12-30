/*
 * RV64LoweringBits.cpp
 *
 * The bit operations of the RV64 lowering: the leading and the trailing zero
 * counts, the population count, the byte reversal and the bit reversal of
 * integers of 1, 8, 16, 32 and 64 bits (the byte reversal of 8 to 64 bits).
 * The conventions are documented in RV64Lowering.h.
 *
 * The semantics are those of the IR and of the interpreter:
 *   - a count of a value of N bits is N for the value 0 (the size for 0);
 *   - the population count and the reversals take the N bits of the value,
 *     and the result is written with the width of the destination.
 * The value is loaded zero extended to 64 bits, so the bits above the width are
 * never counted and the 64 bit forms serve every width. A count of the 64 bit
 * value is corrected by the width difference, and a trailing count is capped at
 * the width by a sentinel bit at the width.
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by the driver with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_COUNT_LEADING_ZEROS             DONE   1, 8..64; Zbb clz (clzw for 32 bits),
 *                                              else a smear and a population count
 *   OP_COUNT_TRAILING_ZEROS            DONE   1, 8..64; Zbb ctz (ctzw for 32 bits),
 *                                              else the lowest bit and a population
 *                                              count; a sentinel bit at the width
 *   OP_POPULATION_COUNT                DONE   1, 8..64; Zbb cpop, else the SWAR count
 *   OP_BYTE_SWAP                       DONE   8..64; Zbb rev8 (and a shift for 16
 *                                              and 32 bits), else the mask ladder
 *   OP_BIT_REVERSE                     DONE   1, 8..64; Zbb rev8 and the three bit
 *                                              swaps within the bytes, else the six
 *                                              swaps; then a shift down to the width
 *   OP_COUNT_LEADING_SIGN_BITS         TODO   not in this group
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: a0 is the value and the result, t0, t1 and
 * t2 are scratch. The constants are built into t1 (and t6 for a split
 * constant). Nothing is kept between IR instructions.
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

// The bits of a scalar integer of 1, 8, 16, 32 or 64 bits, 0 for the other types
uint integerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

// The mask of the low k bits of every group of 2k bits, over the 64 bits: the
// masks of the swap of the bit groups (k = 1: 0x5555..., k = 8: 0x00FF00FF...)
uint64 swapMask(uint k)
{
    const uint64 low = (k >= 64) ? ~(uint64)0 : (((uint64)1 << k) - 1);
    uint64 mask = low;
    for (uint p = 2 * k; p < 64; p += 2 * k)
        mask |= low << p;
    return mask;
}

// a0 = the population count of a0 (64 bits). The SWAR count: pairs, nibbles,
// then one multiplication that sums the bytes into the top byte
void emitPopulationCount(rv64::RV64Emitter& e)
{
    // a0 -= (a0 >> 1) & 0x5555...: the count of each pair
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, 1);
    e.moveImmediate(rv64::T1, 0x5555555555555555ULL, rv64::T6);
    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
    e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::T0);
    // a0 = (a0 & 0x3333...) + ((a0 >> 2) & 0x3333...): the count of each nibble
    e.moveImmediate(rv64::T1, 0x3333333333333333ULL, rv64::T6);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, 2);
    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T1);
    e.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::T0);
    // a0 = (a0 + (a0 >> 4)) & 0x0F0F...: the count of each byte
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, 4);
    e.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::T0);
    e.moveImmediate(rv64::T1, 0x0F0F0F0F0F0F0F0FULL, rv64::T6);
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T1);
    // a0 = (a0 * 0x0101...) >> 56: the sum of the bytes in the top byte
    e.moveImmediate(rv64::T1, 0x0101010101010101ULL, rv64::T6);
    e.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::T1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::A0, rv64::A0, 56);
}

// a0 = a0 with the bit groups of k bits swapped in pairs of 2k bits:
// a0 = ((a0 >> k) & mask) | ((a0 & mask) << k), mask = swapMask(k)
void emitSwapStage(rv64::RV64Emitter& e, uint k)
{
    e.moveImmediate(rv64::T1, swapMask(k), rv64::T6);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, k);
    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T1);
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A0, k);
    e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = a0 shifted down so that the 64 bit reversal of a value of 'bits' bits
// lands at the bottom (a no-op for 64 bits)
void emitShiftToWidth(rv64::RV64Emitter& e, uint bits)
{
    if (bits < 64)
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::A0, rv64::A0, 64 - bits);
}

// a0 = the leading zeros of a0 (the value of 'bits' bits, zero extended). The
// smear sets every bit below the top one: the population count of the smear is
// the bit length, and the leading zeros are the width less the bit length
void emitCountLeadingBase(rv64::RV64Emitter& e, uint bits)
{
    for (uint s = 1; s < bits; s <<= 1)
    {
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, s);
        e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
    }
    emitPopulationCount(e);
    e.neg(rv64::A0, rv64::A0);
    e.opImm(rv64::ImmOp::ADDI, rv64::A0, rv64::A0, bits);
}

// a0 = the trailing zeros of a0 (of 'bits' bits). The sentinel bit at the width
// makes the zero value give the width; the lowest set bit less one is a mask of
// the trailing zeros, whose population count is their number
void emitCountTrailingBase(rv64::RV64Emitter& e, uint bits)
{
    if (bits < 64)
    {
        e.moveImmediate(rv64::T2, (uint64)1 << bits, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T2);
    }
    e.neg(rv64::T0, rv64::A0);
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T0);
    e.opImm(rv64::ImmOp::ADDI, rv64::A0, rv64::A0, -1);
    emitPopulationCount(e);
}

// a0 = the leading zeros with Zbb: the 32 bit form for a word, else the 64 bit
// count less the width difference (the value is zero extended)
void emitCountLeadingZbb(rv64::RV64Emitter& e, uint bits)
{
    if (bits == 32)
    {
        e.count(rv64::CountOp::CLZ, true, rv64::A0, rv64::A0);
        return;
    }
    e.count(rv64::CountOp::CLZ, false, rv64::A0, rv64::A0);
    if (bits < 64)
        e.opImm(rv64::ImmOp::ADDI, rv64::A0, rv64::A0, -(int)(64 - bits));
}

// a0 = the trailing zeros with Zbb: the 32 bit form for a word, else the sentinel
// at the width (for the 1, 8 and 16 bit values) and the 64 bit count
void emitCountTrailingZbb(rv64::RV64Emitter& e, uint bits)
{
    if (bits == 32)
    {
        e.count(rv64::CountOp::CTZ, true, rv64::A0, rv64::A0);
        return;
    }
    if (bits < 64)
    {
        e.moveImmediate(rv64::T1, (uint64)1 << bits, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T1);
    }
    e.count(rv64::CountOp::CTZ, false, rv64::A0, rv64::A0);
}

// a0 = the bytes of a0 in reverse order (of 'bits' bits, 16 to 64). Zbb: rev8
// reverses the eight bytes, and the value is shifted down to the width
void emitByteSwap(rv64::RV64Emitter& e, uint bits, bool hasZbb)
{
    if (bits == 8)
        return;                     // a byte is its own reversal
    if (hasZbb)
    {
        e.rev8(rv64::A0, rv64::A0);
        emitShiftToWidth(e, bits);
        return;
    }
    // The ladder: the bytes of each group of 2k bits (k = 8, 16, ...) are
    // swapped, up to the width. The zero extended upper bits stay zero
    for (uint k = 8; k < bits; k <<= 1)
        emitSwapStage(e, k);
}

// a0 = the bits of a0 in reverse order (of 'bits' bits). The whole word is
// reversed, and the value is shifted down to the width. Zbb: rev8 reverses the
// bytes and the three swaps reverse the bits in each byte
void emitBitReverse(rv64::RV64Emitter& e, bool hasZbb)
{
    if (hasZbb)
    {
        e.rev8(rv64::A0, rv64::A0);
        emitSwapStage(e, 1);
        emitSwapStage(e, 2);
        emitSwapStage(e, 4);
        return;
    }
    for (uint k = 1; k < 64; k <<= 1)
        emitSwapStage(e, k);
}

// a0 = the bit operation of 'bits' bits on a0 (zero extended), for the features
void emitBitOperation(rv64::RV64Emitter& e, SemanticOperation::Operation operation,
                      uint bits)
{
    const bool hasZbb = e.hasFeature(RiscvFeatures::FEAT_ZBB);
    switch (operation)
    {
    case SemanticOperation::OP_COUNT_LEADING_ZEROS:
        if (hasZbb)
            emitCountLeadingZbb(e, bits);
        else
            emitCountLeadingBase(e, bits);
        break;
    case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
        if (hasZbb)
            emitCountTrailingZbb(e, bits);
        else
            emitCountTrailingBase(e, bits);
        break;
    case SemanticOperation::OP_POPULATION_COUNT:
        if (hasZbb)
            e.count(rv64::CountOp::CPOP, false, rv64::A0, rv64::A0);
        else
            emitPopulationCount(e);
        break;
    case SemanticOperation::OP_BYTE_SWAP:
        emitByteSwap(e, bits, hasZbb);
        break;
    case SemanticOperation::OP_BIT_REVERSE:
        emitBitReverse(e, hasZbb);
        emitShiftToWidth(e, bits);
        break;
    default:
        break;
    }
}

} // namespace

namespace rv64lowering {

bool isSupportedBits(SemanticOperation::Operation operation, const SemanticType& type)
{
    const uint bits = integerBits(type);
    switch (operation)
    {
    case SemanticOperation::OP_COUNT_LEADING_ZEROS:
    case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
    case SemanticOperation::OP_POPULATION_COUNT:
    case SemanticOperation::OP_BIT_REVERSE:
        return bits != 0;
    case SemanticOperation::OP_BYTE_SWAP:
        // The bytes of a bit are not defined (the interpreter refuses them too)
        return bits >= 8;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerBits(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedBits(operation, instruction.getType()))
        return false;

    const uint bits = integerBits(instruction.getType());
    if (integerBits(instruction.getDestination().getType()) != bits)
        fail("the destination is not of the width of the operand");

    loadOperand(instruction.getSource(0), rv64::A0, bits);
    emitBitOperation(m_emitter, operation, bits);
    storeDestination(rv64::A0, bits);
    return true;
}
