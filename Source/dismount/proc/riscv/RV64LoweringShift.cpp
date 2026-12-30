/*
 * RV64LoweringShift.cpp
 *
 * The shift and rotate group of the RV64 lowering: the logical and the
 * arithmetic shifts to the left and to the right, and the rotations to the
 * left and to the right, of integers of 8, 16, 32 and 64 bits. The conventions
 * are documented in RV64Lowering.h.
 *
 * The semantics are those of the IR and of the A64 group:
 *   - a count is an unsigned integer of its own width (zero extended), and
 *     a shift count of the width or more gives 0 (logical shifts) or the sign
 *     fill (arithmetic shift, the count clamped to width - 1);
 *   - a rotation takes the count modulo the width.
 * RISC-V takes a shift count modulo 64 (or 32 for the W forms), so the count
 * is compared with the width and the result masked, or clamped, before the
 * shift. The result is written with the width of the destination (a store of
 * the low bits), so the words above the width are never observed.
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by the driver with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_SHIFT_LEFT                      DONE   8..64; sll, a count >= width gives 0
 *   OP_SHIFT_RIGHT_LOGICAL             DONE   8..64; srl, a count >= width gives 0
 *   OP_SHIFT_RIGHT_ARITHMETIC          DONE   8..64; sign extended, sra by the count clamped to width - 1
 *   OP_ROTATE_LEFT OP_ROTATE_RIGHT     DONE   8..64; Zbb rol/ror (rolw/rorw) for 32 and 64 bits and
 *                                              rori/roriw for a constant; the others composed of shifts
 *   other operations                   TODO   the groups of the other files
 *
 * Constant counts are folded: a shift by the width or more is a move of 0 (or
 * the sign shift by width - 1), and a rotation takes the count modulo the width.
 *
 * Register contract of the group: a0 is the value and the result, a1 the count,
 * t0 and t1 are scratch. The count is loaded zero extended to its own width.
 * Nothing is kept between IR instructions.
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

// True for a constant of the guest (a MODULE_RELATIVE constant is an address)
bool isPlainConstant(const SemanticOperand& operand)
{
    return ((operand.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
            (operand.getKind() == SemanticOperand::KIND_GUEST_ADDRESS)) &&
           !operand.isModuleRelative();
}

// Sign extends the low 'bits' of a0 to 64 bits (nothing for 64 bits)
void signExtend(rv64::RV64Emitter& e, uint bits)
{
    if (bits == 64)
        return;
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A0, 64 - bits);
    e.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A0, 64 - bits);
}

// a0 = a0 << a1 or a0 >> a1 (logical), for a count which is not a constant. The
// hardware takes the count modulo 64, so the result is cleared when the count
// is not below the width
void emitVariableLogical(rv64::RV64Emitter& e, bool isLeft, uint bits)
{
    e.op(isLeft ? rv64::RegOp::SLL : rv64::RegOp::SRL, rv64::A0, rv64::A0, rv64::A1);
    e.opImm(rv64::ImmOp::SLTIU, rv64::T0, rv64::A1, bits);  // t0 = count < width
    e.neg(rv64::T0, rv64::T0);                              // t0 = all ones or zero
    e.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = a0 >> a1 (arithmetic), the value sign extended. The count is clamped to
// width - 1 (MINU with Zbb, else a mask select), which gives the sign fill
void emitVariableArithmetic(rv64::RV64Emitter& e, uint bits)
{
    signExtend(e, bits);
    if (e.hasFeature(RiscvFeatures::FEAT_ZBB))
    {
        e.moveImmediate(rv64::T0, bits - 1);
        e.minMax(rv64::MinMaxOp::MINU, rv64::A1, rv64::A1, rv64::T0);
    } else
    {
        // a1 = (count & mask) | ((width - 1) & ~mask), mask = count < width
        e.opImm(rv64::ImmOp::SLTIU, rv64::T0, rv64::A1, bits);
        e.neg(rv64::T0, rv64::T0);
        e.opImm(rv64::ImmOp::XORI, rv64::T1, rv64::T0, -1);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, bits - 1);
        e.op(rv64::RegOp::AND, rv64::A1, rv64::A1, rv64::T0);
        e.op(rv64::RegOp::OR, rv64::A1, rv64::A1, rv64::T1);
    }
    e.op(rv64::RegOp::SRA, rv64::A0, rv64::A0, rv64::A1);
}

// a0 = a0 <shift> amount, for a constant count. The count is not reduced: a
// count of the width or more gives 0, or the sign fill (width - 1)
void emitConstantShift(rv64::RV64Emitter& e, SemanticOperation::Operation operation,
                       uint bits, uint64 amount)
{
    if (operation == SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC)
    {
        if (amount >= bits)
            amount = bits - 1;
        if (amount == 0)
            return;
        signExtend(e, bits);
        e.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A0, (uint)amount);
        return;
    }
    if (amount >= bits)
    {
        e.moveImmediate(rv64::A0, 0);
        return;
    }
    if (amount == 0)
        return;
    e.shiftImm((operation == SemanticOperation::OP_SHIFT_LEFT) ? rv64::ShiftOp::SLLI :
                                                                  rv64::ShiftOp::SRLI,
               rv64::A0, rv64::A0, (uint)amount);
}

// a0 = a0 rotated by a constant count, taken modulo the width. A rotation to
// the left by n is a rotation to the right by width - n
void emitConstantRotate(rv64::RV64Emitter& e, uint bits, uint64 count, bool isLeft)
{
    // The width is a power of two, so the count modulo the width is its low bits
    uint amount = (uint)(count & (bits - 1));
    if (isLeft && (amount != 0))
        amount = bits - amount;
    if (amount == 0)
        return;
    if ((bits >= 32) && e.hasFeature(RiscvFeatures::FEAT_ZBB))
    {
        e.rotateImm(bits == 32, rv64::A0, rv64::A0, amount);
        return;
    }
    // a0 = (a0 >> amount) | (a0 << (width - amount)); the bits above the width
    // are discarded by the store
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A0, amount);
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A0, bits - amount);
    e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T0);
}

// a0 = a0 rotated by the count in a1, taken modulo the width. Zbb ROL and ROR
// take the count modulo 64 (or 32 for the W forms), which is the width for the
// 32 and 64 bit values; the 8 and 16 bit values are composed of two shifts
void emitVariableRotate(rv64::RV64Emitter& e, uint bits, bool isLeft)
{
    if ((bits >= 32) && e.hasFeature(RiscvFeatures::FEAT_ZBB))
    {
        e.rotate(isLeft, bits == 32, rv64::A0, rv64::A0, rv64::A1);
        return;
    }
    // t0 = the right rotation (the count of a left rotation is negated modulo
    // the width). a0 = (a0 >> t0) | (a0 << ((width - t0) mod width))
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::A1, bits - 1);
    if (isLeft)
    {
        e.neg(rv64::T0, rv64::T0);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, bits - 1);
    }
    e.op(rv64::RegOp::SRL, rv64::T1, rv64::A0, rv64::T0);
    e.neg(rv64::T0, rv64::T0);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, bits - 1);
    e.op(rv64::RegOp::SLL, rv64::A0, rv64::A0, rv64::T0);
    e.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::T1);
}

} // namespace

namespace rv64lowering {

bool isSupportedShift(SemanticOperation::Operation operation, const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
        // 1 bit values are not shifted (the A64 group refuses them too)
        return integerBits(type) >= 8;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerShift(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedShift(operation, instruction.getType()))
        return false;

    const uint bits = integerBits(instruction.getType());
    if (integerBits(instruction.getDestination().getType()) != bits)
        fail("the destination is not of the width of the operand");

    const bool isRotate = (operation == SemanticOperation::OP_ROTATE_LEFT) ||
                          (operation == SemanticOperation::OP_ROTATE_RIGHT);
    const bool isLeft = (operation == SemanticOperation::OP_SHIFT_LEFT) ||
                        (operation == SemanticOperation::OP_ROTATE_LEFT);
    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);
    const uint countBits = integerBits(s1.getType());
    if (countBits == 0)
        fail("the shift count is not an integer of 1, 8, 16, 32 or 64 bits");

    loadOperand(s0, rv64::A0, bits);
    if (isPlainConstant(s1))
    {
        const uint64 count = getConstant(s1, countBits);
        if (isRotate)
            emitConstantRotate(m_emitter, bits, count, isLeft);
        else
            emitConstantShift(m_emitter, operation, bits, count);
    } else
    {
        loadOperand(s1, rv64::A1, countBits);
        if (isRotate)
            emitVariableRotate(m_emitter, bits, isLeft);
        else if (operation == SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC)
            emitVariableArithmetic(m_emitter, bits);
        else
            emitVariableLogical(m_emitter, isLeft, bits);
    }
    storeDestination(rv64::A0, bits);
    return true;
}
