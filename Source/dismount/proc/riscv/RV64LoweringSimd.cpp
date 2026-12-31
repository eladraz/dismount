/*
 * RV64LoweringSimd.cpp
 *
 * The integer vector operations of 64 and 128 bits that the lanes group does
 * not cover: the shifts, the lane permutations (shuffle, interleave, slide,
 * narrow), the multiplies, the averages, the absolute values and differences,
 * the saturating add and subtract, the pairwise and dot product sums, and the
 * sign mask. There is no vector unit in the lowering (the V extension is not
 * used): each lane is the scalar operation of the lane, written in turn. A lane
 * is loaded from its slot at its own width, operated in the registers, and stored
 * back to the destination slot at its width (loadLane, storeLane). The results are
 * the interpreter's (SemanticInterpreter.cpp, evaluateLane and the vector cases of
 * evaluateOperation): the lane arithmetic wraps at the lane width, and the
 * saturating forms clamp at the lane width.
 *
 * Operands: a constant operand (an immediate, as the 128 bit all ones or zeros of
 * a compare or select, or the index of a shuffle) is read lane by lane at the
 * lowering time (loadLane). A start position (interleave, slide) is a constant:
 * a register start is refused. A shuffle index is read per lane from its operand,
 * so a variable index (the byte shuffle) is a compare chain: each destination
 * lane selects the source lane whose index equals its index.
 *
 * Coverage of the IR operations (any other operation or form is refused by
 * lowerOperation() with "the operation is not implemented"; isSupportedSimd() is
 * true for exactly the forms below, on integer vectors of 64 or 128 bits with
 * 8, 16, 32 or 64 bit lanes unless noted):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_SHIFT_LEFT                      DONE   a count of the lane width or more gives 0
 *   OP_SHIFT_RIGHT_LOGICAL             DONE   the same; a count of 64 or more gives 0
 *   OP_SHIFT_RIGHT_ARITHMETIC          DONE   the sign fills the lane for a large count
 *   OP_SHUFFLE                         DONE   a per lane index (constant or variable); the
 *                                             zero behavior drops an index of 2 lanes or more
 *   OP_INTERLEAVE                      DONE   a constant start; the lanes not written are 0
 *   OP_SLIDE                           DONE   a constant start; the lanes past the end are 0
 *   OP_NARROW                          DONE   two sources to a lane of half the width; signed
 *                                             and unsigned saturation, or the wrap
 *   OP_PAIRWISE_ADD                    DONE   the sums of the adjacent lanes (wrapping)
 *   OP_DOT_PRODUCT                     DONE   accumulator + the products of the source lanes
 *                                             (the behavior gives the extensions)
 *   OP_MULTIPLY                        DONE   the low half of the product
 *   OP_MULTIPLY_HIGH_SIGNED            DONE   8 to 64 bit lanes (MULH for 64 bits)
 *   OP_MULTIPLY_HIGH_UNSIGNED          DONE   the same (MULHU)
 *   OP_MULTIPLY_HIGH_SIGNED_UNSIGNED   DONE   the same (MULHSU)
 *   OP_MULTIPLY_HIGH_ROUNDING          DONE   8 to 32 bit lanes; the rounded Q15 style product,
 *                                             clamped to the maximum
 *   OP_ABSOLUTE                        DONE   the wrapping absolute value (the minimum stays)
 *   OP_ABSOLUTE_DIFFERENCE_UNSIGNED    DONE   |a - b| of the zero extended lanes
 *   OP_AVERAGE_UNSIGNED                DONE   (a + b + 1) >> 1 without overflow
 *   OP_ADD_SATURATE_SIGNED             DONE   clamped at the signed limits (64 bits by the sign)
 *   OP_ADD_SATURATE_UNSIGNED           DONE   clamped at the maximum (64 bits by the carry)
 *   OP_SUBTRACT_SATURATE_SIGNED        DONE   the same as the add
 *   OP_SUBTRACT_SATURATE_UNSIGNED      DONE   0 when a < b
 *   OP_SIGN_MASK                       DONE   the sign bit of each lane of the source; the
 *                                             scalar result has one bit per lane
 *   other operations and forms         refused (the lanes group, or not implemented)
 *
 * Register contract of the group: a0 and a1 hold the lanes of the operands and a0
 * the result; a2 and a3 hold the clamp limits, a4 the sign mask accumulator. t0-t4
 * are the temporaries of the lane operations. t5 and t6 are used by loadLane and
 * the slot accesses (far offsets and constants). Nothing is kept between IR
 * instructions.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

namespace {

// The lanes of 64 and 128 bit integer vectors with 8, 16, 32 or 64 bit lanes
bool isLaneVector(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable())
        return false;
    const uint total = type.getTotalBits();
    const uint lane = type.getElementBits();
    return ((total == 64) || (total == 128)) &&
           ((lane == 8) || (lane == 16) || (lane == 32) || (lane == 64));
}

// The width of a stored scalar of 'bits' bits (8, 16, 32 or 64)
uint storeWidthOf(uint bits)
{
    if (bits <= 8)
        return 8;
    if (bits <= 16)
        return 16;
    return (bits <= 32) ? 32 : 64;
}

// The bits of the lane 'offset' (a multiple of the lane width, below 128) of a
// constant whose 64 bit value is 'value'; the bits above it are its sign
uint64 constantLaneOf(uint64 value, uint offset, uint bits)
{
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    if (offset >= 64)
        return ((value >> 63) != 0) ? mask : 0;
    return (value >> offset) & mask;
}

// Sign extends the low 'bits' of rd to 64 bits (bits below 64)
void extendLane(rv64::RV64Emitter& e, uint bits, rv64::Reg rd)
{
    if (bits == 64)
        return;
    e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 64 - bits);
    e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 64 - bits);
}

// rd = the signed value of rd clamped to [a2, a3] (both signed, 64 bits).
// Clobbers t0 and t1: the two limits are tested by the masks of the compares
void clampLane(rv64::RV64Emitter& e)
{
    e.op(rv64::RegOp::SLT, rv64::T0, rv64::A0, rv64::A2);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::A2);
    e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T1);
    e.op(rv64::RegOp::SLT, rv64::T0, rv64::A3, rv64::A0);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::A3);
    e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T1);
}

// a0 = a0 << a1, or a0 >> a1 (logical), with the count of 64 or more giving 0.
// The left shift and the logical shift of the zero extended lane are truncated
// to the lane by the store, so the counts below 64 need no test
void emitShiftLogical(rv64::RV64Emitter& e, bool isLeft)
{
    e.op(isLeft ? rv64::RegOp::SLL : rv64::RegOp::SRL, rv64::A0, rv64::A0, rv64::A1);
    e.opImm(rv64::ImmOp::SLTIU, rv64::T0, rv64::A1, 64);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = a0 >> min(a1, 63), arithmetic, of the sign extended lane. A count past the
// lane gives the sign of the lane, as the 63 bit shift does
void emitShiftArithmetic(rv64::RV64Emitter& e, uint bits)
{
    extendLane(e, bits, rv64::A0);
    // t0 = a1 < 63; t2 = a1 where that holds, else 63
    e.opImm(rv64::ImmOp::SLTIU, rv64::T0, rv64::A1, 63);
    e.neg(rv64::T1, rv64::T0);
    e.op(rv64::RegOp::AND, rv64::T2, rv64::A1, rv64::T1);
    e.opImm(rv64::ImmOp::XORI, rv64::T1, rv64::T1, -1);
    e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, 63);
    e.op(rv64::RegOp::OR, rv64::A1, rv64::T2, rv64::T1);
    e.op(rv64::RegOp::SRA, rv64::A0, rv64::A0, rv64::A1);
}

// a0 = the high half of a0 * a1 for the lanes of 'bits' bits. The operands are
// sign extended (signedA, signedB) or zero extended; the product of 32 bit lanes
// fits 64 bits, so the high half is the product shifted down
void emitMultiplyHigh(rv64::RV64Emitter& e, uint bits, bool signedA, bool signedB)
{
    if (bits == 64)
    {
        rv64::RegOp op = rv64::RegOp::MULHU;
        if (signedA && signedB)
            op = rv64::RegOp::MULH;
        else if (signedA)
            op = rv64::RegOp::MULHSU;
        e.op(op, rv64::A0, rv64::A0, rv64::A1);
        return;
    }
    if (signedA)
        extendLane(e, bits, rv64::A0);
    if (signedB)
        extendLane(e, bits, rv64::A1);
    e.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::A1);
    e.shiftImm(signedA ? rv64::ShiftOp::SRAI : rv64::ShiftOp::SRLI,
               rv64::A0, rv64::A0, bits);
}

// a0 = the rounded high product of two signed lanes of 'bits' bits (8 to 32):
// (a * b + 2^(bits - 2)) >> (bits - 1), clamped to the maximum of the lane
void emitMultiplyHighRounding(rv64::RV64Emitter& e, uint bits)
{
    extendLane(e, bits, rv64::A0);
    extendLane(e, bits, rv64::A1);
    e.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::A1);
    e.moveImmediate(rv64::T1, (uint64)1 << (bits - 2), rv64::T6);
    e.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::T1);
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A0, bits - 1);
    // Only the minimum times the minimum exceeds the maximum: t0 = maximum < a0
    e.moveImmediate(rv64::T1, ((uint64)1 << (bits - 1)) - 1, rv64::T6);
    e.op(rv64::RegOp::SLT, rv64::T0, rv64::T1, rv64::A0);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::T2, rv64::A0, rv64::T1);
    e.op(rv64::RegOp::AND, rv64::T2, rv64::T2, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T2);
}

// a0 = |a0| of the sign extended lane (the wrapping negation of the minimum)
void emitAbsolute(rv64::RV64Emitter& e, uint bits)
{
    extendLane(e, bits, rv64::A0);
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::T0, rv64::A0, 63);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T0);
    e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = |a0 - a1| of the zero extended lanes (the difference wraps in 64 bits and
// the negation of the lower operand's difference is exact at the lane width)
void emitAbsoluteDifference(rv64::RV64Emitter& e)
{
    e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A0, rv64::A1);
    e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T0);
    e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = (a0 + a1 + 1) >> 1 of the zero extended lanes, without the overflow
void emitAverage(rv64::RV64Emitter& e)
{
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, 1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::A1, 1);
    e.op(rv64::RegOp::ADD, rv64::T0, rv64::T0, rv64::T1);
    e.op(rv64::RegOp::OR, rv64::T1, rv64::A0, rv64::A1);
    e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, 1);
    e.op(rv64::RegOp::ADD, rv64::A0, rv64::T0, rv64::T1);
}

// a0 = the unsigned lanes added (or subtracted) saturated at 0 and the maximum of
// the lane. Below 64 bits the sum is exact in 64 bits and the carry is a compare
// with the maximum; at 64 bits the carry (or the borrow) is the unsigned compare
void emitUnsignedSaturate(rv64::RV64Emitter& e, uint bits, bool isAdd)
{
    if (!isAdd)
    {
        // 0 when a0 < a1, else the difference
        e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A0, rv64::A1);
        e.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
        e.neg(rv64::T0, rv64::T0);
        e.opImm(rv64::ImmOp::XORI, rv64::T1, rv64::T0, -1);
        e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T1);
        return;
    }
    e.mv(rv64::T2, rv64::A0);
    e.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::A1);
    if (bits < 64)
    {
        // The maximum is all ones of the lane: or-ing the mask of a carry gives it
        e.moveImmediate(rv64::T1, ((uint64)1 << bits) - 1, rv64::T6);
        e.op(rv64::RegOp::SLTU, rv64::T0, rv64::T1, rv64::A0);
    } else
    {
        // The sum is below the first operand when it carried
        e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A0, rv64::T2);
    }
    e.neg(rv64::T0, rv64::T0);
    e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = the signed lanes added or subtracted, saturated at the signed limits of
// the lane. Below 64 bits the result is exact in 64 bits and clamped; at 64 bits
// the overflow is the sign test of the operands and the sum, and the saturated
// value is the maximum or the minimum by the sign of the first operand
void emitSignedSaturate(rv64::RV64Emitter& e, uint bits, bool isAdd)
{
    if (bits < 64)
    {
        extendLane(e, bits, rv64::A0);
        extendLane(e, bits, rv64::A1);
        e.op(isAdd ? rv64::RegOp::ADD : rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
        const int64 high = ((int64)1 << (bits - 1)) - 1;
        e.moveImmediate(rv64::A2, (uint64)(-high - 1), rv64::T6);
        e.moveImmediate(rv64::A3, (uint64)high, rv64::T6);
        clampLane(e);
        return;
    }
    // t2 = a, a0 = the sum; t3 = the overflow (all ones when it overflowed)
    e.mv(rv64::T2, rv64::A0);
    e.op(isAdd ? rv64::RegOp::ADD : rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
    e.op(rv64::RegOp::XOR, rv64::T3, rv64::T2, rv64::A0);
    if (isAdd)
        e.op(rv64::RegOp::XOR, rv64::T4, rv64::A1, rv64::A0);
    else
        e.op(rv64::RegOp::XOR, rv64::T4, rv64::T2, rv64::A1);
    e.op(rv64::RegOp::AND, rv64::T3, rv64::T3, rv64::T4);
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::T3, rv64::T3, 63);
    // t4 = the sign of a (all ones when negative); the saturated value is the
    // maximum xor the sign: the maximum when a is positive, the minimum otherwise
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::T4, rv64::T2, 63);
    e.moveImmediate(rv64::T1, 0x7FFFFFFFFFFFFFFFULL, rv64::T6);
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::T1, rv64::T4);
    e.op(rv64::RegOp::XOR, rv64::T4, rv64::A0, rv64::T1);
    e.op(rv64::RegOp::AND, rv64::T4, rv64::T4, rv64::T3);
    e.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T4);
}

// The lane operations of one or two operands: a0 = op(a0) or op(a0, a1) of the
// lanes of 'bits' bits. Returns false for an operation which is not one of them
bool emitLaneOperation(rv64::RV64Emitter& e, SemanticOperation::Operation operation,
                       uint bits)
{
    switch (operation)
    {
    case SemanticOperation::OP_SHIFT_LEFT:
        emitShiftLogical(e, true);
        break;
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
        emitShiftLogical(e, false);
        break;
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
        emitShiftArithmetic(e, bits);
        break;
    case SemanticOperation::OP_MULTIPLY:
        e.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::A1);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
        emitMultiplyHigh(e, bits, true, true);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
        emitMultiplyHigh(e, bits, false, false);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
        emitMultiplyHigh(e, bits, true, false);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING:
        if (bits > 32)
            return false;
        emitMultiplyHighRounding(e, bits);
        break;
    case SemanticOperation::OP_ABSOLUTE:
        emitAbsolute(e, bits);
        break;
    case SemanticOperation::OP_ABSOLUTE_DIFFERENCE_UNSIGNED:
        emitAbsoluteDifference(e);
        break;
    case SemanticOperation::OP_AVERAGE_UNSIGNED:
        emitAverage(e);
        break;
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
        emitSignedSaturate(e, bits,
                           operation == SemanticOperation::OP_ADD_SATURATE_SIGNED);
        break;
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        emitUnsignedSaturate(e, bits,
                             operation == SemanticOperation::OP_ADD_SATURATE_UNSIGNED);
        break;
    default:
        return false;
    }
    return true;
}

} // namespace

namespace rv64lowering {

bool isSupportedSimd(SemanticOperation::Operation operation,
                     const SemanticType& type)
{
    if (operation == SemanticOperation::OP_SIGN_MASK)
    {
        // The scalar result with one bit per lane of the source
        return (type.getKind() == SemanticType::KIND_INTEGER) &&
               !type.isVector() && !type.isScalable() &&
               (type.getTotalBits() >= 1) && (type.getTotalBits() <= 64);
    }
    if (!isLaneVector(type))
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_SHUFFLE:
    case SemanticOperation::OP_INTERLEAVE:
    case SemanticOperation::OP_SLIDE:
    case SemanticOperation::OP_PAIRWISE_ADD:
    case SemanticOperation::OP_DOT_PRODUCT:
    case SemanticOperation::OP_MULTIPLY:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
    case SemanticOperation::OP_ABSOLUTE:
    case SemanticOperation::OP_ABSOLUTE_DIFFERENCE_UNSIGNED:
    case SemanticOperation::OP_AVERAGE_UNSIGNED:
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        return true;
    case SemanticOperation::OP_MULTIPLY_HIGH_ROUNDING:
        return type.getElementBits() <= 32;
    case SemanticOperation::OP_NARROW:
        return type.getElementBits() <= 32;
    default:
        return false;
    }
}

} // namespace rv64lowering

void RV64BlockLowering::loadLane(const SemanticOperand& operand, uint lane,
                                 uint bits, rv64::Reg rd)
{
    if (isModuleRelative(operand))
        fail("a module relative vector operand is not implemented");
    if (isConstant(operand))
    {
        m_emitter.moveImmediate(rd, constantLaneOf(getConstant(operand, 64),
                                                   lane * bits, bits),
                                rv64::T6);
        return;
    }
    loadSlot(rd, getSlotOffset(operand) + lane * (bits / 8), bits);
}

void RV64BlockLowering::storeLane(rv64::Reg rs, uint lane, uint bits)
{
    storeSlot(rs, getSlotOffset(getInstruction().getDestination()) + lane * (bits / 8),
              bits);
}

bool RV64BlockLowering::lowerSimd(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedSimd(operation, instruction.getType()))
        return false;

    const SemanticType type = instruction.getType();
    const SemanticOperand& destination = instruction.getDestination();
    const uint sources = SemanticOperation::getSourcesCount(operation);
    for (uint s = 0; s < sources; s++)
    {
        if (isModuleRelative(instruction.getSource(s)))
            fail("a module relative vector operand is not implemented");
    }

    if (operation == SemanticOperation::OP_SIGN_MASK)
    {
        // The sign bit of each lane of the source, one bit per lane (a0 is free)
        const SemanticType sourceType = instruction.getSource(0).getType();
        if (!isLaneVector(sourceType))
            fail("the source of a sign mask is not a vector of lanes");
        const uint lane = sourceType.getElementBits();
        const uint count = sourceType.getLanes();
        if (count > type.getTotalBits())
            fail("the result of a sign mask has no bit for each lane");
        m_emitter.mv(rv64::A4, rv64::ZERO);
        for (uint i = 0; i < count; i++)
        {
            loadLane(instruction.getSource(0), i, lane, rv64::A0);
            m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::A0, rv64::A0, lane - 1);
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::A0, rv64::A0, 1);
            if (i != 0)
                m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A0, i);
            m_emitter.op(rv64::RegOp::OR, rv64::A4, rv64::A4, rv64::A0);
        }
        storeSlot(rv64::A4, getSlotOffset(destination), storeWidthOf(type.getTotalBits()));
        return true;
    }

    if (!isLaneVector(type))
        fail("the lanes of the operation are not of 64 or 128 bits");
    if (destination.getType().getTotalBits() != type.getTotalBits())
        fail("the destination is not of the lanes of the operation");
    const uint bits = type.getElementBits();
    const uint lanes = type.getLanes();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const uint32 attributes = instruction.getAttributes();

    switch (operation)
    {
    case SemanticOperation::OP_SHUFFLE:
    {
        // d[i] = the source lane of index idx[i] (of the lanes of the two sources,
        // index modulo twice the lanes, or 0 when the zero behavior drops it). The
        // lane is chosen by a compare chain over the candidates
        const SemanticOperand& index = instruction.getSource(2);
        uint indexBits = index.getType().getElementBits();
        if ((indexBits < 1) || (indexBits > 64))
            indexBits = 64;
        const bool isZero = (behavior == SemanticOperation::BEHAVIOR_SHUFFLE_ZERO);
        for (uint i = 0; i < lanes; i++)
        {
            m_emitter.mv(rv64::A0, rv64::ZERO);
            loadLane(index, i, indexBits, rv64::A2);
            if (!isZero)
                m_emitter.opImm(rv64::ImmOp::ANDI, rv64::A2, rv64::A2,
                                (int64)(2 * lanes - 1));
            for (uint j = 0; j < 2 * lanes; j++)
            {
                loadLane(instruction.getSource((j < lanes) ? 0 : 1),
                         j % lanes, bits, rv64::A1);
                m_emitter.opImm(rv64::ImmOp::ADDI, rv64::T0, rv64::A2, -(int64)j);
                m_emitter.seqz(rv64::T0, rv64::T0);
                m_emitter.neg(rv64::T0, rv64::T0);
                m_emitter.op(rv64::RegOp::AND, rv64::A1, rv64::A1, rv64::T0);
                m_emitter.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::A1);
            }
            storeLane(rv64::A0, i, bits);
        }
        return true;
    }
    case SemanticOperation::OP_INTERLEAVE:
    {
        // Lane 2k is the first source's lane start + k, lane 2k + 1 the second's;
        // the lanes past the end of the sources are not written (zero)
        const SemanticOperand& start = instruction.getSource(2);
        if (!isConstant(start))
            fail("the start of an interleave is not a constant");
        const uint64 first = getConstant(start, 64);
        for (uint i = 0; i < lanes; i++)
        {
            const uint64 k = i / 2;
            if (first + k < lanes)
                loadLane(instruction.getSource((i % 2 == 0) ? 0 : 1),
                         (uint)(first + k), bits, rv64::A0);
            else
                m_emitter.mv(rv64::A0, rv64::ZERO);
            storeLane(rv64::A0, i, bits);
        }
        return true;
    }
    case SemanticOperation::OP_SLIDE:
    {
        // Lane i is lane start + i of the two sources (the first, then the second)
        const SemanticOperand& start = instruction.getSource(2);
        if (!isConstant(start))
            fail("the start of a slide is not a constant");
        const uint64 first = getConstant(start, 64);
        for (uint i = 0; i < lanes; i++)
        {
            const uint64 index = first + i;
            if (index >= 2 * (uint64)lanes)
                m_emitter.mv(rv64::A0, rv64::ZERO);
            else if (index < lanes)
                loadLane(instruction.getSource(0), (uint)index, bits, rv64::A0);
            else
                loadLane(instruction.getSource(1), (uint)(index - lanes), bits, rv64::A0);
            storeLane(rv64::A0, i, bits);
        }
        return true;
    }
    case SemanticOperation::OP_NARROW:
    {
        // The lanes of the first source, then of the second, each narrowed to
        // 'bits' bits. A source without a type has elements of twice the width
        uint sourceBits = instruction.getSource(0).getType().getElementBits();
        uint sourceLanes = instruction.getSource(0).getType().getLanes();
        if (sourceBits <= bits)
        {
            sourceBits = 2 * bits;
            sourceLanes = lanes / 2;
        }
        if ((sourceBits > 64) || (bits > 32))
            fail("the lanes of a narrow are not of 64 or 128 bits");
        const bool isSigned =
            (attributes & SemanticInstruction::ATTRIBUTE_SATURATE_SIGNED) != 0;
        const bool isUnsigned =
            (attributes & SemanticInstruction::ATTRIBUTE_SATURATE_UNSIGNED) != 0;
        for (uint j = 0; j < 2 * sourceLanes; j++)
        {
            loadLane(instruction.getSource((j < sourceLanes) ? 0 : 1),
                     (j < sourceLanes) ? j : (j - sourceLanes), sourceBits, rv64::A0);
            extendLane(m_emitter, sourceBits, rv64::A0);
            if (isSigned || isUnsigned)
            {
                // The signed limits of the narrow lane, or [0, all ones] for the
                // unsigned saturation (the source is compared as a signed value)
                const int64 high = isSigned ? (((int64)1 << (bits - 1)) - 1)
                                            : (int64)(((uint64)1 << bits) - 1);
                const int64 low = isSigned ? (-high - 1) : 0;
                m_emitter.moveImmediate(rv64::A2, (uint64)low, rv64::T6);
                m_emitter.moveImmediate(rv64::A3, (uint64)high, rv64::T6);
                clampLane(m_emitter);
            }
            storeLane(rv64::A0, j, bits);
        }
        return true;
    }
    case SemanticOperation::OP_PAIRWISE_ADD:
    {
        // Lane i of the first half sums the lanes 2i and 2i + 1 of the first
        // source, the second half the same of the second source
        const uint half = lanes / 2;
        for (uint i = 0; i < lanes; i++)
        {
            const uint source = (i < half) ? 0 : 1;
            const uint j = (i < half) ? i : (i - half);
            loadLane(instruction.getSource(source), 2 * j, bits, rv64::A0);
            loadLane(instruction.getSource(source), 2 * j + 1, bits, rv64::A1);
            m_emitter.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::A1);
            storeLane(rv64::A0, i, bits);
        }
        return true;
    }
    case SemanticOperation::OP_DOT_PRODUCT:
    {
        // d[i] = s2[i] + the sum of s0[ratio * i + j] * s1[ratio * i + j]. The
        // behavior gives the extension of the products' operands: signed (the
        // default) extends both, unsigned neither, unsigned-signed the second
        uint sourceBits = instruction.getSource(0).getType().getElementBits();
        if ((sourceBits >= bits) || (sourceBits < 1))
            sourceBits = bits / 2;
        const uint ratio = bits / sourceBits;
        const bool signedFirst = (behavior == SemanticOperation::BEHAVIOR_SIGNED);
        const bool signedSecond = (behavior != SemanticOperation::BEHAVIOR_UNSIGNED);
        for (uint i = 0; i < lanes; i++)
        {
            loadLane(instruction.getSource(2), i, bits, rv64::A0);
            for (uint j = 0; j < ratio; j++)
            {
                loadLane(instruction.getSource(0), i * ratio + j, sourceBits, rv64::A1);
                loadLane(instruction.getSource(1), i * ratio + j, sourceBits, rv64::A2);
                if (signedFirst)
                    extendLane(m_emitter, sourceBits, rv64::A1);
                if (signedSecond)
                    extendLane(m_emitter, sourceBits, rv64::A2);
                m_emitter.op(rv64::RegOp::MUL, rv64::T0, rv64::A1, rv64::A2);
                m_emitter.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::T0);
            }
            storeLane(rv64::A0, i, bits);
        }
        return true;
    }
    default:
        break;
    }

    // The lane operations: one or two operands, a lane at a time
    const uint operands = (operation == SemanticOperation::OP_ABSOLUTE) ? 1 : 2;
    for (uint i = 0; i < lanes; i++)
    {
        loadLane(instruction.getSource(0), i, bits, rv64::A0);
        if (operands == 2)
            loadLane(instruction.getSource(1), i, bits, rv64::A1);
        if (!emitLaneOperation(m_emitter, operation, bits))
            fail("the operation is not implemented");
        storeLane(rv64::A0, i, bits);
    }
    return true;
}
