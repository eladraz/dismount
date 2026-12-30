/*
 * A64LoweringInteger.cpp
 *
 * The integer operations of 8 to 64 bits: divide and remainder, counts, byte
 * and bit order, the high multiply of mixed signs, the carry chain, the minimum
 * and maximum and the saturating arithmetic. The coverage is the one of the
 * AMD64 group (AMD64Lowering.cpp, the integer rows): the operations and widths
 * of the table below are the ones lowered; the others are refused.
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by lowerOperation() with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_DIVIDE_SIGNED                   DONE   8..64; sdiv, or the fault trap
 *   OP_DIVIDE_UNSIGNED                 DONE   8..64; udiv, or the fault trap
 *   OP_REMAINDER_SIGNED                DONE   as OP_DIVIDE_SIGNED; msub
 *   OP_REMAINDER_UNSIGNED              DONE   as OP_DIVIDE_UNSIGNED; msub
 *   OP_COUNT_LEADING_ZEROS             DONE   8..64; clz, less the bits above 32
 *   OP_COUNT_TRAILING_ZEROS            DONE   8..64; rbit + clz, a sentinel bit below 32
 *   OP_POPULATION_COUNT                DONE   8..64; cnt and addv on a vector register
 *   OP_BYTE_SWAP                       DONE   8..64; rev16, rev, rev
 *   OP_BIT_REVERSE                     DONE   8..64; rbit, shifted down below 32
 *   OP_MULTIPLY_HIGH_SIGNED_UNSIGNED   DONE   16..64 (8 bits refused, as AMD64)
 *   OP_ADD_CARRY                       DONE   8..64; s0 + s1 + (s2 & 1), plain adds
 *   OP_SUBTRACT_BORROW                 DONE   8..64; s0 - s1 - (s2 & 1), plain subtracts
 *   OP_MINIMUM_SIGNED                  DONE   8..64; cmp + csel
 *   OP_MINIMUM_UNSIGNED                DONE   8..64; cmp + csel
 *   OP_MAXIMUM_SIGNED                  DONE   8..64; cmp + csel
 *   OP_MAXIMUM_UNSIGNED                DONE   8..64; cmp + csel
 *   OP_ADD_SATURATE_SIGNED             DONE   8..64; 64 bit flags V and N, else clamped
 *   OP_ADD_SATURATE_UNSIGNED           DONE   8..64; 64 bit flag C, else clamped
 *   OP_SUBTRACT_SATURATE_SIGNED        DONE   8..64; 64 bit flags V and N, else clamped
 *   OP_SUBTRACT_SATURATE_UNSIGNED      DONE   8..64; 64 bit flag C
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: x9 is the first operand and the result, x10 the
 * second operand, x11 and x12 temporaries (the quotient, the carry, the bounds).
 * v0 is the vector temporary of the population count. x16 and x17 are used only by
 * loadOperand (MODULE_RELATIVE constants and slot offsets) and by the fault exit.
 * Nothing is kept between IR instructions. Flags are written only inside a
 * sequence (the saturation and the signed divide check).
 *
 * Widths: the operations on 8, 16 and 32 bits are done in W registers, and the
 * 64 bit ones in X registers. The operands are loaded zero extended to the width,
 * and the result is stored at the width of the destination.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

using a64lowering::emitCarryChain;
using a64lowering::emitMinMax;
using a64lowering::emitSaturate;
using a64lowering::integer::extendSigned;
using a64lowering::integer::extendSigned64;
using a64lowering::registerWidth;

namespace {

// The bits of a scalar integer of 8, 16, 32 or 64 bits, 0 for the other types
uint scalarIntegerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

} // namespace

namespace a64lowering {
namespace integer {

// Sign extends the low 8 or 16 bits of reg within its 32 bit register
void extendSigned(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    if (bits == 8)
        emitter.sxtb(a64::Width::W, reg, reg);
    else if (bits == 16)
        emitter.sxth(a64::Width::W, reg, reg);
}

// Sign extends the low 8, 16 or 32 bits of reg to the 64 bit register
void extendSigned64(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    switch (bits)
    {
    case 8:  emitter.sxtb(a64::Width::X, reg, reg); break;
    case 16: emitter.sxth(a64::Width::X, reg, reg); break;
    case 32: emitter.sxtw(reg, reg); break;
    default: break;
    }
}

} // namespace integer
} // namespace a64lowering

namespace {

// The minimum of a signed value of 'bits' bits, as the register of registerWidth()
// holds it (sign extended in the 32 bit form of 8 and 16 bits)
uint64 signedMinimum(uint bits)
{
    if (bits == 64)
        return (uint64)0x8000000000000000ULL;
    return (uint64)(uint32)(-(int64)((uint64)1 << (bits - 1)));
}

// x9 = the leading zeros of x9 (of 'bits' bits, zero extended): clz of the 32 bit
// value less the bits above the width (the zero value gives the width too)
void emitCountLeading(a64::A64Emitter& emitter, uint bits)
{
    emitter.clz(registerWidth(bits), a64::X9, a64::X9);
    if (bits < 32)
        emitter.subImm(a64::Width::W, a64::X9, a64::X9, 32 - bits);
}

// x9 = the trailing zeros of x9 (of 'bits' bits): rbit then clz. Below 32 bits a
// sentinel bit at the width is set first, so the zero value gives the width
bool emitCountTrailing(a64::A64Emitter& emitter, uint bits)
{
    if ((bits < 32) && !emitter.logicImm(a64::LogicOp::ORR, a64::Width::W, a64::X9,
                                          a64::X9, (uint64)1 << bits))
        return false;
    emitter.rbit(registerWidth(bits), a64::X9, a64::X9);
    emitter.clz(registerWidth(bits), a64::X9, a64::X9);
    return true;
}

// x9 = the number of one bits of x9 (zero extended). The value is moved to the
// low 64 bits of v0, the bytes are counted (cnt), and their sum is added (addv)
void emitPopulationCount(a64::A64Emitter& emitter)
{
    emitter.fmovFromGp(a64::Width::X, a64::FpType::D64, 0, a64::X9);
    emitter.vCnt(a64::VecArr::B8, 0, 0);
    emitter.vAddv(a64::VecArr::B8, 0, 0);
    emitter.fmovToGp(a64::Width::W, a64::FpType::S32, a64::X9, 0);
}

// x9 = the bytes of x9 in reverse order (of 'bits' bits, 8 to 64)
void emitByteSwap(a64::A64Emitter& emitter, uint bits)
{
    switch (bits)
    {
    case 16: emitter.rev16(a64::Width::W, a64::X9, a64::X9); break;
    case 32: emitter.rev(a64::Width::W, a64::X9, a64::X9); break;
    case 64: emitter.rev(a64::Width::X, a64::X9, a64::X9); break;
    default: break;   // a byte is its own reversal
    }
}

// x9 = the bits of x9 in reverse order (of 'bits' bits). Below 32 bits the 32 bit
// reversal leaves the value at the top of the word: it is shifted down
void emitBitReverse(a64::A64Emitter& emitter, uint bits)
{
    emitter.rbit(registerWidth(bits), a64::X9, a64::X9);
    if (bits < 32)
        emitter.lsrImm(a64::Width::W, a64::X9, a64::X9, 32 - bits);
}

// x9 = the high bits of x9 (signed) times x10 (unsigned), of 'bits' bits. Up to 32
// bits the 64 bit product is exact and the high bits are its arithmetic shift. At
// 64 bits the unsigned high half, less x10 when x9 is negative
void emitMultiplyHighSignedUnsigned(a64::A64Emitter& emitter, uint bits)
{
    if (bits == 64)
    {
        emitter.asrImm(a64::Width::X, a64::X11, a64::X9, 63);
        emitter.logicReg(a64::LogicOp::AND, a64::Width::X, a64::X11, a64::X11, a64::X10);
        emitter.umulh(a64::X9, a64::X9, a64::X10);
        emitter.subReg(a64::Width::X, a64::X9, a64::X9, a64::X11);
        return;
    }
    extendSigned64(emitter, bits, a64::X9);
    emitter.madd(a64::Width::X, a64::X9, a64::X9, a64::X10, a64::ZR);
    emitter.asrImm(a64::Width::X, a64::X9, a64::X9, bits);
}

} // namespace

namespace a64lowering {

bool isSupportedInteger(SemanticOperation::Operation operation,
                        const SemanticType& type)
{
    const uint bits = scalarIntegerBits(type);
    if (bits == 0)
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
    case SemanticOperation::OP_COUNT_LEADING_ZEROS:
    case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
    case SemanticOperation::OP_POPULATION_COUNT:
    case SemanticOperation::OP_BYTE_SWAP:
    case SemanticOperation::OP_BIT_REVERSE:
    case SemanticOperation::OP_ADD_CARRY:
    case SemanticOperation::OP_SUBTRACT_BORROW:
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        return true;
    // The 8 bit form is refused, as on AMD64
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
        return bits >= 16;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerInteger(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedInteger(operation, instruction.getType()))
        return false;

    const uint bits = scalarIntegerBits(instruction.getType());
    const a64::Width width = registerWidth(bits);
    const SemanticOperand& destination = instruction.getDestination();
    if (scalarIntegerBits(destination.getType()) != bits)
        fail("the destination is not of the width of the operands");
    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);
    uint result = 9;

    switch (operation)
    {
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
    {
        const bool isSigned = (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
                              (operation == SemanticOperation::OP_REMAINDER_SIGNED);
        const bool isRemainder =
                (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
                (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
        const SemanticOperation::Behavior behavior = instruction.getBehavior();
        const bool isFault = (behavior == SemanticOperation::BEHAVIOR_DIVIDE_FAULT);
        const bool isAllOnes = (behavior == SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
        if (!isFault && !isAllOnes &&
            (behavior != SemanticOperation::BEHAVIOR_DIVIDE_ZERO))
            fail("the behaviour of a division by zero is not a divide behaviour");

        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        if (isSigned)
        {
            extendSigned(m_emitter, bits, a64::X9);
            extendSigned(m_emitter, bits, a64::X10);
        }
        // A fault: the divisor is zero (cbz), or the signed minimum / -1 overflows;
        // the trap exit is the one of OP_TRAP of the fault kind, at this instruction
        a64::Label fault = { 0 };
        a64::Label done = { 0 };
        if (isFault)
        {
            fault = m_emitter.newLabel();
            done = m_emitter.newLabel();
            m_emitter.cbz(width, a64::X10, fault);
            if (isSigned)
            {
                const a64::Label noOverflow = m_emitter.newLabel();
                m_emitter.cmnImm(width, a64::X10, 1);
                m_emitter.bcond(a64::Cond::NE, noOverflow);
                m_emitter.moveImmediate(width, a64::X12, signedMinimum(bits));
                m_emitter.cmpReg(width, a64::X9, a64::X12);
                m_emitter.bcond(a64::Cond::EQ, fault);
                m_emitter.bind(noOverflow);
            }
        }
        // The native quotient is zero for a zero divisor (ZERO), and the minimum
        // for the overflow (sdiv wraps it, as the behaviours want). ALL_ONES sets
        // the quotient of a zero divisor to all ones; the remainder by msub is the
        // dividend then (a - q * 0)
        if (isSigned)
            m_emitter.sdiv(width, a64::X11, a64::X9, a64::X10);
        else
            m_emitter.udiv(width, a64::X11, a64::X9, a64::X10);
        if (isAllOnes)
        {
            m_emitter.cmpImm(width, a64::X10, 0);
            m_emitter.csinv(width, a64::X11, a64::X11, a64::ZR, a64::Cond::NE);
        }
        if (isRemainder)
            m_emitter.msub(width, a64::X11, a64::X11, a64::X10, a64::X9);
        if (isFault)
        {
            m_emitter.b(done);
            m_emitter.bind(fault);
            const uint64 reason = (uint64)SemanticExit::EXIT_TRAP |
                ((uint64)SemanticOperation::TRAP_FAULT << SemanticExit::EXIT_TRAP_KIND_SHIFT);
            emitExitConstant(getGuestAddress(), (uint)reason);
            m_emitter.bind(done);
        }
        result = 11;
        break;
    }
    case SemanticOperation::OP_COUNT_LEADING_ZEROS:
        loadOperand(s0, 9, bits);
        emitCountLeading(m_emitter, bits);
        break;
    case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
        loadOperand(s0, 9, bits);
        if (!emitCountTrailing(m_emitter, bits))
            fail("the sentinel bit has no encoding");
        break;
    case SemanticOperation::OP_POPULATION_COUNT:
        loadOperand(s0, 9, bits);
        emitPopulationCount(m_emitter);
        break;
    case SemanticOperation::OP_BYTE_SWAP:
        loadOperand(s0, 9, bits);
        emitByteSwap(m_emitter, bits);
        break;
    case SemanticOperation::OP_BIT_REVERSE:
        loadOperand(s0, 9, bits);
        emitBitReverse(m_emitter, bits);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        emitMultiplyHighSignedUnsigned(m_emitter, bits);
        break;
    case SemanticOperation::OP_ADD_CARRY:
    case SemanticOperation::OP_SUBTRACT_BORROW:
        // The carry (the borrow) is a boolean: its bit 0 counts
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        loadOperand(instruction.getSource(2), 11, 1);
        if (!emitCarryChain(m_emitter, bits,
                            operation == SemanticOperation::OP_SUBTRACT_BORROW))
            fail("the carry mask has no encoding");
        break;
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        emitMinMax(m_emitter, bits,
                   (operation == SemanticOperation::OP_MINIMUM_SIGNED) ||
                   (operation == SemanticOperation::OP_MAXIMUM_SIGNED),
                   (operation == SemanticOperation::OP_MAXIMUM_SIGNED) ||
                   (operation == SemanticOperation::OP_MAXIMUM_UNSIGNED));
        break;
    case SemanticOperation::OP_ADD_SATURATE_SIGNED:
    case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
    case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        emitSaturate(m_emitter, bits,
                     (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
                     (operation == SemanticOperation::OP_ADD_SATURATE_UNSIGNED),
                     (operation == SemanticOperation::OP_ADD_SATURATE_SIGNED) ||
                     (operation == SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED));
        break;
    default:
        return false;
    }
    storeDestination(result, bits);
    return true;
}
