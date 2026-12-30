/*
 * A64LoweringAlu.cpp
 *
 * The ALU operations of integers of 8 to 64 bits: add, subtract, logic,
 * multiply, shifts, rotates, compare and select. The logic operations, the
 * compares and the selects also take booleans (1 bit, a byte in the slot).
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by lowerOperation() with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ADD                             DONE   8..64; add imm12 (shifted 12) for a constant
 *   OP_SUBTRACT                        DONE   8..64; sub imm12 (shifted 12) for a constant
 *   OP_AND OP_OR OP_XOR                DONE   1..64; logic immediate for an encodable constant
 *   OP_NOT                             DONE   1..64; eor #1 for a boolean, orn with ZR otherwise
 *   OP_NEGATE                          DONE   8..64; neg
 *   OP_AND_NOT                         DONE   8..64; bic (~s0 & s1 is s1 & ~s0)
 *   OP_MULTIPLY                        DONE   8..64; madd with ZR (the low half)
 *   OP_MULTIPLY_HIGH_SIGNED            DONE   8..64; smulh; 8, 16, 32 by smull and asr
 *   OP_MULTIPLY_HIGH_UNSIGNED          DONE   8..64; umulh; 8, 16, 32 by umull and lsr
 *   OP_SHIFT_LEFT                      DONE   8..64; count >= width gives 0 (lslv + csel)
 *   OP_SHIFT_RIGHT_LOGICAL             DONE   8..64; count >= width gives 0 (lsrv + csel)
 *   OP_SHIFT_RIGHT_ARITHMETIC          DONE   8..64; count >= width gives the sign (clamped)
 *   OP_ROTATE_LEFT OP_ROTATE_RIGHT     DONE   8..64; count modulo the width; 32, 64 by rorv/extr,
 *                                              8, 16 by shifts and orr
 *   OP_COMPARE                         DONE   integer operands 1..64; the 10 integer conditions,
 *                                              ALWAYS and NEVER; cmp + cset (AMD64 widths)
 *   OP_SELECT                          DONE   integer values 1..64; cmp #0 + csel (a constant
 *                                              condition is folded)
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: x9 is the first operand and the result, x10 the
 * second operand (or the count), x11 and x12 temporaries. x16 and x17 are used only
 * by loadOperand (MODULE_RELATIVE constants and slot offsets). Nothing is kept
 * between IR instructions.
 *
 * Widths: the operations on 8, 16 and 32 bits are done in W registers, the 64 bit
 * ones in X registers. The operands are loaded zero extended to the width, and the
 * result is stored at the width of the destination (a boolean is one byte).
 * Flags are neither read nor written.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace {

// The bits of a scalar integer of 1, 8, 16, 32 or 64 bits, 0 for the other types
uint scalarIntegerBits(const SemanticType& type)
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

// The register width of an integer of 'bits' bits
a64::Width registerWidth(uint bits)
{
    return (bits == 64) ? a64::Width::X : a64::Width::W;
}

// Sign extends the low 1, 8 or 16 bits of a register to 32 bits. A boolean is
// its bit 0, and the bit 0 set is -1 (the interpreter's sign extension). The 32
// and 64 bit values are already in their register
void extendSigned(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    switch (bits)
    {
    case 1:  emitter.sbfx(a64::Width::W, reg, reg, 0, 1); break;
    case 8:  emitter.sxtb(a64::Width::W, reg, reg); break;
    case 16: emitter.sxth(a64::Width::W, reg, reg); break;
    default: break;
    }
}

// The operand of a compare, as the relation of its bits: the sign extension of
// a signed relation, the bit 0 of a boolean for the others
void normalizeCompareOperand(a64::A64Emitter& emitter, uint bits, bool isSigned,
                             a64::Reg reg)
{
    if (isSigned)
        extendSigned(emitter, bits, reg);
    else if (bits == 1)
        emitter.ubfx(a64::Width::W, reg, reg, 0, 1);
}

// Zero extends the low 8 or 16 bits of a register (the 32 bit W form, which
// clears the high half); the 32 and 64 bit values need no mask
void maskTo(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    if (bits == 8)
        emitter.uxtb(reg, reg);
    else if (bits == 16)
        emitter.uxth(reg, reg);
}

// The condition of an integer OP_COMPARE, and whether it is a signed relation.
// Return false for the conditions which are not an integer relation
bool integerCondition(SemanticOperation::Condition condition, a64::Cond& cond,
                      bool& isSigned)
{
    isSigned = false;
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:                  cond = a64::Cond::EQ; break;
    case SemanticOperation::COND_NOT_EQUAL:              cond = a64::Cond::NE; break;
    case SemanticOperation::COND_SIGNED_LESS:            cond = a64::Cond::LT; break;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:      cond = a64::Cond::LE; break;
    case SemanticOperation::COND_SIGNED_GREATER:         cond = a64::Cond::GT; break;
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL:   cond = a64::Cond::GE; break;
    case SemanticOperation::COND_UNSIGNED_LESS:          cond = a64::Cond::LO; break;
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:    cond = a64::Cond::LS; break;
    case SemanticOperation::COND_UNSIGNED_GREATER:       cond = a64::Cond::HI; break;
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL: cond = a64::Cond::HS; break;
    default:
        return false;
    }
    isSigned = (condition == SemanticOperation::COND_SIGNED_LESS) ||
               (condition == SemanticOperation::COND_SIGNED_LESS_EQUAL) ||
               (condition == SemanticOperation::COND_SIGNED_GREATER) ||
               (condition == SemanticOperation::COND_SIGNED_GREATER_EQUAL);
    return true;
}

// An add or subtract immediate: imm12, or imm12 shifted by 12 when the low
// 12 bits of the value are zero. Return false when the value has no encoding
bool encodeAddImmediate(uint64 value, uint& imm12, bool& lsl12)
{
    if (value < 4096)
    {
        imm12 = (uint)value;
        lsl12 = false;
        return true;
    }
    if (((value & 0xFFF) == 0) && ((value >> 12) < 4096))
    {
        imm12 = (uint)(value >> 12);
        lsl12 = true;
        return true;
    }
    return false;
}

// x9 = x9 <shift> count, the count in x10 (zero extended, of any width). A
// count of the width or more gives 0, or the sign for the arithmetic shift
void emitVariableShift(a64::A64Emitter& emitter,
                       SemanticOperation::Operation operation, uint bits)
{
    const a64::Width width = registerWidth(bits);
    if (operation == SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC)
    {
        // The register shift takes the count modulo the size: the count is
        // clamped to bits - 1, which is the sign fill
        extendSigned(emitter, bits, a64::X9);
        emitter.moveImmediate(a64::Width::X, a64::X11, bits - 1);
        emitter.cmpImm(a64::Width::X, a64::X10, bits);
        emitter.csel(a64::Width::X, a64::X10, a64::X10, a64::X11, a64::Cond::LO);
        emitter.shiftVar(a64::Shift::ASR, width, a64::X9, a64::X9, a64::X10);
        return;
    }
    const a64::Shift shift = (operation == SemanticOperation::OP_SHIFT_LEFT) ?
                                                a64::Shift::LSL : a64::Shift::LSR;
    emitter.shiftVar(shift, width, a64::X9, a64::X9, a64::X10);
    // The shift by the count (of the width or more) is zero: the flags of the
    // compare select the result, the register shift does not set flags
    emitter.cmpImm(a64::Width::X, a64::X10, bits);
    emitter.csel(width, a64::X9, a64::X9, a64::ZR, a64::Cond::LO);
}

// x9 = x9 <shift> amount, for a constant count (the count is not reduced
// modulo anything: a count of the width or more gives 0, or the sign)
void emitConstantShift(a64::A64Emitter& emitter,
                       SemanticOperation::Operation operation, uint bits,
                       uint64 amount)
{
    const a64::Width width = registerWidth(bits);
    if (operation == SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC)
    {
        if (amount >= bits)
            amount = bits - 1;
        if (amount == 0)
            return;
        extendSigned(emitter, bits, a64::X9);
        emitter.asrImm(width, a64::X9, a64::X9, (uint)amount);
        return;
    }
    if (amount >= bits)
    {
        emitter.moveImmediate(width, a64::X9, 0);
        return;
    }
    if (amount == 0)
        return;
    if (operation == SemanticOperation::OP_SHIFT_LEFT)
        emitter.lslImm(width, a64::X9, a64::X9, (uint)amount);
    else
        emitter.lsrImm(width, a64::X9, a64::X9, (uint)amount);
}

// x9 = x9 rotated by the count in x10 (modulo the width; left when isLeft).
// Rotating left by c is rotating right by -c, so the count is negated first
void emitVariableRotate(a64::A64Emitter& emitter, uint bits, bool isLeft)
{
    if (bits >= 32)
    {
        // rorv takes the count modulo the register size
        const a64::Width width = registerWidth(bits);
        if (isLeft)
            emitter.negReg(width, a64::X10, a64::X10);
        emitter.shiftVar(a64::Shift::ROR, width, a64::X9, a64::X9, a64::X10);
        return;
    }
    // 8 and 16 bits: (v >> n) | (v << ((-n) mod bits)), then the mask. For n = 0
    // both terms are v. The count is in W registers; the mask is bits - 1
    const uint mask = bits - 1;
    if (isLeft)
        emitter.negReg(a64::Width::W, a64::X10, a64::X10);
    emitter.logicImm(a64::LogicOp::AND, a64::Width::W, a64::X10, a64::X10, mask);
    emitter.shiftVar(a64::Shift::LSR, a64::Width::W, a64::X11, a64::X9, a64::X10);
    emitter.negReg(a64::Width::W, a64::X12, a64::X10);
    emitter.logicImm(a64::LogicOp::AND, a64::Width::W, a64::X12, a64::X12, mask);
    emitter.shiftVar(a64::Shift::LSL, a64::Width::W, a64::X12, a64::X9, a64::X12);
    emitter.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X9, a64::X11, a64::X12);
    maskTo(emitter, bits, a64::X9);
}

// x9 = x9 rotated by a constant count (modulo the width; left when isLeft)
void emitConstantRotate(a64::A64Emitter& emitter, uint bits, uint64 count,
                        bool isLeft)
{
    uint amount = (uint)(count % bits);
    if (isLeft && (amount != 0))
        amount = bits - amount;
    if (amount == 0)
        return;
    if (bits >= 32)
    {
        // EXTR with the same register is the rotate by an immediate
        emitter.extr(registerWidth(bits), a64::X9, a64::X9, a64::X9, amount);
        return;
    }
    emitter.lsrImm(a64::Width::W, a64::X11, a64::X9, amount);
    emitter.lslImm(a64::Width::W, a64::X12, a64::X9, bits - amount);
    emitter.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X9, a64::X11, a64::X12);
    maskTo(emitter, bits, a64::X9);
}

// x9 = the high half of x9 * x10 (of 'bits' bits). 64 bits by smulh or umulh;
// the 8, 16 and 32 bit products fit the 64 bit product of smull or umull, and
// the high half is that product shifted right by the width
void emitMultiplyHigh(a64::A64Emitter& emitter, uint bits, bool isSigned)
{
    if (bits == 64)
    {
        if (isSigned)
            emitter.smulh(a64::X9, a64::X9, a64::X10);
        else
            emitter.umulh(a64::X9, a64::X9, a64::X10);
        return;
    }
    if (isSigned)
    {
        extendSigned(emitter, bits, a64::X9);
        extendSigned(emitter, bits, a64::X10);
        emitter.smaddl(a64::X11, a64::X9, a64::X10, a64::ZR);
        emitter.asrImm(a64::Width::X, a64::X9, a64::X11, bits);
    } else
    {
        emitter.umaddl(a64::X11, a64::X9, a64::X10, a64::ZR);
        emitter.lsrImm(a64::Width::X, a64::X9, a64::X11, bits);
    }
}

} // namespace

namespace a64lowering {

bool isSupportedAlu(SemanticOperation::Operation operation,
                    const SemanticType& type)
{
    const uint bits = scalarIntegerBits(type);
    if (bits == 0)
        return false;
    switch (operation)
    {
    // The logic operations, the compares and the selects also take booleans
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        return true;
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_NEGATE:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_MULTIPLY:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
        return bits != 1;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerAlu(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedAlu(operation, instruction.getType()))
        return false;

    // The width of the operation is the width of the operands. For a compare
    // that is the compared width (the instruction type), not the boolean result
    const uint bits = scalarIntegerBits(instruction.getType());
    const a64::Width width = registerWidth(bits);
    const SemanticOperand& destination = instruction.getDestination();
    const uint destinationBits = scalarIntegerBits(destination.getType());
    if (destinationBits == 0)
        fail("the destination is not an integer of 1, 8, 16, 32 or 64 bits");
    if ((operation != SemanticOperation::OP_COMPARE) && (destinationBits != bits))
        fail("the destination is not of the width of the operands");

    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);
    switch (operation)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    {
        loadOperand(s0, 9, bits);
        uint imm12 = 0;
        bool lsl12 = false;
        if (isPlainConstant(s1) &&
            encodeAddImmediate(getConstant(s1, bits), imm12, lsl12))
        {
            if (operation == SemanticOperation::OP_ADD)
                m_emitter.addImm(width, a64::X9, a64::X9, imm12, lsl12);
            else
                m_emitter.subImm(width, a64::X9, a64::X9, imm12, lsl12);
        } else
        {
            loadOperand(s1, 10, bits);
            if (operation == SemanticOperation::OP_ADD)
                m_emitter.addReg(width, a64::X9, a64::X9, a64::X10);
            else
                m_emitter.subReg(width, a64::X9, a64::X9, a64::X10);
        }
        break;
    }
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    {
        const a64::LogicOp logic = (operation == SemanticOperation::OP_AND) ?
                a64::LogicOp::AND : ((operation == SemanticOperation::OP_OR) ?
                a64::LogicOp::ORR : a64::LogicOp::EOR);
        loadOperand(s0, 9, bits);
        if (!(isPlainConstant(s1) &&
              m_emitter.logicImm(logic, width, a64::X9, a64::X9, getConstant(s1, bits))))
        {
            loadOperand(s1, 10, bits);
            m_emitter.logicReg(logic, width, a64::X9, a64::X9, a64::X10);
        }
        break;
    }
    case SemanticOperation::OP_NOT:
        loadOperand(s0, 9, bits);
        if (bits == 1)
        {
            // A boolean flips its only bit
            if (!m_emitter.logicImm(a64::LogicOp::EOR, width, a64::X9, a64::X9, 1))
                fail("the boolean mask has no encoding");
        } else
        {
            // ~x = ORN with ZR
            m_emitter.logicReg(a64::LogicOp::ORN, width, a64::X9, a64::ZR, a64::X9);
        }
        break;
    case SemanticOperation::OP_NEGATE:
        loadOperand(s0, 9, bits);
        m_emitter.negReg(width, a64::X9, a64::X9);
        break;
    case SemanticOperation::OP_AND_NOT:
        // d = ~s0 & s1 = s1 & ~s0: BIC with s0 as the mask (Rn = s1, Rm = s0)
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        m_emitter.logicReg(a64::LogicOp::BIC, width, a64::X10, a64::X10, a64::X9);
        // The result is in x10
        storeDestination(10, destinationBits);
        return true;
    case SemanticOperation::OP_MULTIPLY:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        m_emitter.madd(width, a64::X9, a64::X9, a64::X10, a64::ZR);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        emitMultiplyHigh(m_emitter, bits,
                         operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED);
        break;
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    {
        const uint countBits = scalarIntegerBits(s1.getType());
        if (countBits == 0)
            fail("the shift count is not an integer of 1, 8, 16, 32 or 64 bits");
        loadOperand(s0, 9, bits);
        if (isPlainConstant(s1))
        {
            emitConstantShift(m_emitter, operation, bits, getConstant(s1, countBits));
        } else
        {
            loadOperand(s1, 10, countBits);
            emitVariableShift(m_emitter, operation, bits);
        }
        break;
    }
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
    {
        const bool isLeft = (operation == SemanticOperation::OP_ROTATE_LEFT);
        const uint countBits = scalarIntegerBits(s1.getType());
        if (countBits == 0)
            fail("the rotate count is not an integer of 1, 8, 16, 32 or 64 bits");
        loadOperand(s0, 9, bits);
        if (isPlainConstant(s1))
        {
            emitConstantRotate(m_emitter, bits, getConstant(s1, countBits), isLeft);
        } else
        {
            loadOperand(s1, 10, countBits);
            emitVariableRotate(m_emitter, bits, isLeft);
        }
        break;
    }
    case SemanticOperation::OP_COMPARE:
    {
        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            m_emitter.moveImmediate(a64::Width::W, a64::X9,
                (condition == SemanticOperation::COND_ALWAYS) ? 1 : 0);
            break;
        }
        a64::Cond cond = a64::Cond::EQ;
        bool isSigned = false;
        if (!integerCondition(condition, cond, isSigned))
            fail("this condition is not an integer compare");
        // The operands are compared as their bits (the sign extended ones for a
        // signed relation); a constant is an immediate when it is below 4096 and,
        // for a signed relation, below the sign bit (so it is its own extension)
        loadOperand(s0, 9, bits);
        normalizeCompareOperand(m_emitter, bits, isSigned, a64::X9);
        const uint64 value = isPlainConstant(s1) ? getConstant(s1, bits) : 0;
        if (isPlainConstant(s1) && (value < 4096) &&
            (!isSigned || (value < ((uint64)1 << (bits - 1)))))
        {
            m_emitter.cmpImm(width, a64::X9, (uint)value);
        } else
        {
            loadOperand(s1, 10, bits);
            normalizeCompareOperand(m_emitter, bits, isSigned, a64::X10);
            m_emitter.cmpReg(width, a64::X9, a64::X10);
        }
        m_emitter.cset(a64::Width::W, a64::X9, cond);
        break;
    }
    case SemanticOperation::OP_SELECT:
    {
        // d = s0 ? s1 : s2, the condition is a boolean (a byte, any nonzero is true)
        if (isPlainConstant(s0))
        {
            loadOperand((getConstant(s0, 1) != 0) ? instruction.getSource(1) :
                        instruction.getSource(2), 9, bits);
            break;
        }
        loadOperand(s0, 9, 1);
        loadOperand(instruction.getSource(1), 10, bits);
        loadOperand(instruction.getSource(2), 11, bits);
        m_emitter.cmpImm(a64::Width::W, a64::X9, 0);
        m_emitter.csel(width, a64::X9, a64::X10, a64::X11, a64::Cond::NE);
        break;
    }
    default:
        return false;
    }
    storeDestination(9, destinationBits);
    return true;
}
