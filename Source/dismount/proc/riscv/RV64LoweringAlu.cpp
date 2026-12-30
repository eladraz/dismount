/*
 * RV64LoweringAlu.cpp
 *
 * The integer ALU operations of 1 to 64 bits: add, subtract, negate, the
 * logic operations (and, or, xor, not, and-not), the multiplies (the low half
 * and the high halves), the integer compare and the select. The logic
 * operations, the compare and the select also take booleans (1 bit, a byte in
 * the slot). The shifts and rotates are the shift group's, the divisions and
 * carries the integer group's, the counts and byte operations the bits group's.
 *
 * Coverage of the IR operations (an operation or width which is not covered is
 * refused by lowerOperation() with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ADD OP_SUBTRACT OP_NEGATE       DONE   8..64; add, sub, sub from zero
 *   OP_AND OP_OR OP_XOR                DONE   1..64
 *   OP_NOT                             DONE   1..64; xori 1 for a boolean, xori -1 otherwise
 *   OP_AND_NOT                         DONE   1..64; andn with Zbb, else not and and
 *   OP_MULTIPLY                        DONE   8..64; mul (the low half is exact at any width)
 *   OP_MULTIPLY_HIGH_SIGNED            DONE   8..64; mulh at 64 bits, else the 64 bit product
 *                                              of the sign extended operands shifted right
 *   OP_MULTIPLY_HIGH_UNSIGNED          DONE   8..64; mulhu at 64 bits, else mul of the zero
 *                                              extended operands shifted right
 *   OP_MULTIPLY_HIGH_SIGNED_UNSIGNED   DONE   8..64; mulhsu at 64 bits, else the signed
 *                                              operand sign extended, the other zero extended
 *   OP_COMPARE (integer)               DONE   1..64; the 10 integer conditions, ALWAYS, NEVER
 *   OP_SELECT (integer, half)          DONE   1..64, and a half precision value (16 bits, the
 *                                              other bits of the slot are kept); branch free
 *                                              (a constant condition is folded)
 *   other operations                   refused by the group (the other groups' or not implemented)
 *
 * Register contract of the group: a0 and a1 (a2 for the select) are the
 * operands and a0 the result; t0 and t1 are the compare boolean, the mask and
 * the select's difference. A logic operation with Zbb needs no other register.
 * Nothing is kept between IR instructions. t5 and t6 are used only by the
 * operand loads (module base and far constants).
 *
 * Widths: every operand is loaded zero extended to its width (loadOperand), so
 * the 64 bit operations give the right low bits for every width, and the
 * result is stored at the width of the destination. A signed relation, and the
 * high halves below 64 bits, sign extend the operands first (a boolean's bit 0
 * set is -1, as the interpreter's sign extension).
 *
 * Flags: none (the legalizer turns the flags into IR).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "RV64BlockLowering.h"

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

// The width of an operation's value: the integer widths, and for a select also the
// 16 bits of a half precision value (a select copies the bits, so it needs no float
// arithmetic). 0 for the other types
uint valueBits(SemanticOperation::Operation operation, const SemanticType& type)
{
    if ((operation == SemanticOperation::OP_SELECT) &&
        (type.getKind() == SemanticType::KIND_FLOAT) && !type.isVector() &&
        !type.isScalable() && (type.getFloatFormat() == SemanticType::FLOAT_HALF))
        return 16;
    return scalarIntegerBits(type);
}

// Sign extends the low 'bits' of rd to 64 bits. A boolean's bit 0 set is -1
void signExtend64(rv64::RV64Emitter& e, uint bits, rv64::Reg rd)
{
    switch (bits)
    {
    case 1:
        e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 63);
        e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 63);
        break;
    case 8:
        e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 56);
        e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 56);
        break;
    case 16:
        e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 48);
        e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 48);
        break;
    case 32:
        e.sextW(rd, rd);
        break;
    default:
        break;
    }
}

// The integer condition of an OP_COMPARE and whether it is a signed relation.
// False for a condition which is not an integer relation (ALWAYS and NEVER
// are handled by the caller)
bool isIntegerRelation(SemanticOperation::Condition condition, bool& isSigned)
{
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:
    case SemanticOperation::COND_NOT_EQUAL:
    case SemanticOperation::COND_UNSIGNED_LESS:
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
    case SemanticOperation::COND_UNSIGNED_GREATER:
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL:
        isSigned = false;
        return true;
    case SemanticOperation::COND_SIGNED_LESS:
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:
    case SemanticOperation::COND_SIGNED_GREATER:
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL:
        isSigned = true;
        return true;
    default:
        return false;
    }
}

// t0 = a <condition> b on the operands a0 and a1 (already extended as the
// relation needs). LESS is slt(u) a, b; GREATER swaps the operands; the
// LESS_EQUAL and GREATER_EQUAL forms are the negation of the opposite strict
// relation
void emitRelation(rv64::RV64Emitter& e, SemanticOperation::Condition condition,
                  bool isSigned)
{
    const rv64::RegOp slt = isSigned ? rv64::RegOp::SLT : rv64::RegOp::SLTU;
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::A1);
        e.seqz(rv64::T0, rv64::T0);
        break;
    case SemanticOperation::COND_NOT_EQUAL:
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::A1);
        e.snez(rv64::T0, rv64::T0);
        break;
    case SemanticOperation::COND_SIGNED_LESS:
    case SemanticOperation::COND_UNSIGNED_LESS:
        e.op(slt, rv64::T0, rv64::A0, rv64::A1);
        break;
    case SemanticOperation::COND_SIGNED_GREATER:
    case SemanticOperation::COND_UNSIGNED_GREATER:
        e.op(slt, rv64::T0, rv64::A1, rv64::A0);
        break;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
        // a <= b is not b < a
        e.op(slt, rv64::T0, rv64::A1, rv64::A0);
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
        break;
    default:
        // a >= b is not a < b
        e.op(slt, rv64::T0, rv64::A0, rv64::A1);
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
        break;
    }
}

} // namespace

namespace rv64lowering {

bool isSupportedAlu(SemanticOperation::Operation operation,
                    const SemanticType& type)
{
    const uint bits = valueBits(operation, type);
    if (bits == 0)
        return false;
    switch (operation)
    {
    // The logic operations and the compares also take booleans
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_COMPARE:
        return true;
    case SemanticOperation::OP_SELECT:
        return true;
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_NEGATE:
    case SemanticOperation::OP_MULTIPLY:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
        return bits != 1;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerAlu(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedAlu(operation, instruction.getType()))
        return false;

    // The width of the operation is the width of the operands. For a compare
    // that is the compared width (the instruction type), not the boolean result
    const uint bits = valueBits(operation, instruction.getType());
    const uint destinationBits = valueBits(operation, instruction.getDestination().getType());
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
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_MULTIPLY:
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        switch (operation)
        {
        case SemanticOperation::OP_ADD:
            m_emitter.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_SUBTRACT:
            m_emitter.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_AND:
            m_emitter.op(rv64::RegOp::AND, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_OR:
            m_emitter.op(rv64::RegOp::OR, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_XOR:
            m_emitter.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::A1);
            break;
        default:
            // The low half of the product is the same at every width
            m_emitter.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::A1);
            break;
        }
        break;

    case SemanticOperation::OP_NOT:
        loadOperand(s0, rv64::A0, bits);
        if (bits == 1)
            m_emitter.opImm(rv64::ImmOp::XORI, rv64::A0, rv64::A0, 1);
        else
            m_emitter.notOp(rv64::A0, rv64::A0);
        break;

    case SemanticOperation::OP_NEGATE:
        loadOperand(s0, rv64::A0, bits);
        m_emitter.neg(rv64::A0, rv64::A0);
        break;

    case SemanticOperation::OP_AND_NOT:
        // d = ~s0 & s1: andn d, s1, s0 with Zbb, else not and and
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        if (m_emitter.hasFeature(RiscvFeatures::FEAT_ZBB))
        {
            m_emitter.logicNeg(rv64::LogicNegOp::ANDN, rv64::A0, rv64::A1, rv64::A0);
        } else
        {
            m_emitter.notOp(rv64::T0, rv64::A0);
            m_emitter.op(rv64::RegOp::AND, rv64::A0, rv64::A1, rv64::T0);
        }
        break;

    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
    {
        // The 64 bit high halves are one instruction. Below 64 bits the 64 bit
        // product of the extended operands holds the whole product (at most
        // 2^63 in magnitude), and its high half is that product shifted right
        // s0 is signed for SIGNED and SIGNED_UNSIGNED; s1 only for SIGNED
        const bool isSigned = (operation != SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED);
        const bool isSecondSigned = (operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED);
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        if (bits == 64)
        {
            const rv64::RegOp op = (operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED) ?
                rv64::RegOp::MULH : ((operation == SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED) ?
                rv64::RegOp::MULHU : rv64::RegOp::MULHSU);
            m_emitter.op(op, rv64::A0, rv64::A0, rv64::A1);
            break;
        }
        if (isSigned)
            signExtend64(m_emitter, bits, rv64::A0);
        if (isSecondSigned)
            signExtend64(m_emitter, bits, rv64::A1);
        m_emitter.op(rv64::RegOp::MUL, rv64::A0, rv64::A0, rv64::A1);
        if (isSigned)
            m_emitter.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A0, bits);
        else
            m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::A0, rv64::A0, bits);
        break;
    }

    case SemanticOperation::OP_COMPARE:
    {
        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            m_emitter.moveImmediate(rv64::T0,
                (condition == SemanticOperation::COND_ALWAYS) ? 1 : 0);
            storeDestination(rv64::T0, destinationBits);
            return true;
        }
        bool isSigned = false;
        if (!isIntegerRelation(condition, isSigned))
            fail("this condition is not an integer compare");
        loadOperand(s0, rv64::A0, bits);
        loadOperand(s1, rv64::A1, bits);
        if (isSigned)
        {
            signExtend64(m_emitter, bits, rv64::A0);
            signExtend64(m_emitter, bits, rv64::A1);
        }
        emitRelation(m_emitter, condition, isSigned);
        storeDestination(rv64::T0, destinationBits);
        return true;
    }

    case SemanticOperation::OP_SELECT:
    {
        // d = s0 ? s1 : s2, the condition is a boolean
        if (s0.getType().getTotalBits() != 1)
            fail("the condition of a select is a boolean");
        if (isConstant(s0))
        {
            loadOperand((getConstant(s0, 1) != 0) ? s1 : instruction.getSource(2),
                        rv64::A0, bits);
            break;
        }
        // m = -c (all ones when c is set), d = s2 ^ ((s1 ^ s2) & m)
        loadOperand(s0, rv64::A0, 1);
        loadOperand(s1, rv64::A1, bits);
        loadOperand(instruction.getSource(2), rv64::A2, bits);
        m_emitter.neg(rv64::T0, rv64::A0);
        m_emitter.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::A2);
        m_emitter.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
        m_emitter.op(rv64::RegOp::XOR, rv64::A0, rv64::A2, rv64::T1);
        break;
    }

    default:
        return false;
    }
    storeDestination(rv64::A0, destinationBits);
    return true;
}
