/*
 * A64LoweringWideDivide.cpp
 *
 * The 128 bit integer divide and remainder of the wide group (A64LoweringWide.cpp):
 * the forms of idiv and div with 64 bit operands, whose dividend is rdx:rax. The
 * divide is a shift and subtract over 128 steps of the magnitudes in the scratch
 * registers. The fault behaviour (a zero divisor, a quotient that doesn't fit) is
 * the caller's exit; the divide writes the destination slot or refuses the operation.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringWideSupport.h"

namespace {


// The two's complement negation of the 128 bit value lo:hi (subs from zero, then sbc)
void negate128(a64::A64Emitter& e, a64::Reg lo, a64::Reg hi)
{
    e.subReg(a64::Width::X, lo, a64::ZR, lo, a64::Shift::LSL, 0, true);
    e.sbc(a64::Width::X, hi, a64::ZR, hi);
}

// Negates lo:hi when its sign bit (bit 63 of hi) is set
void negateIfSigned128(a64::A64Emitter& e, a64::Reg lo, a64::Reg hi)
{
    const a64::Label keep = e.newLabel();
    e.tbz(hi, 63, keep);
    negate128(e, lo, hi);
    e.bind(keep);
}

} // namespace

namespace a64wide {

// True for the 128 bit integer divide and remainder (the form of idiv, and of div
// with 64 bit operands, whose dividend is rdx:rax)
bool isWideDivide(SemanticOperation::Operation operation)
{
    return (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
           (operation == SemanticOperation::OP_DIVIDE_UNSIGNED) ||
           (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
           (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
}

// The 128 bit divide or remainder of the operands (sources[0] the dividend, sources[1]
// the divisor), with the fault behaviour of the guest: a zero divisor, and the
// signed quotient which doesn't fit (the minimum over -1), branch to 'fault'.
// Otherwise the result is stored at the destination slot. Nothing is kept in a
// register. Registers: x9:x10 the dividend, then the quotient; x13:x14 the divisor;
// x11:x12 the remainder; x15 the count of the 128 steps; x17 the bit shifted out of
// the remainder and the quotient bit; v0 and v1 hold the signs of the quotient and
// of the remainder (the dividend's sign) while the magnitudes are divided.
// Returns NULL when it is written, or the reason it is refused
const char* emitWideDivide(const WideContext& c, SemanticOperation::Operation operation,
                           const WideSource* sources, a64::Label fault)
{
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the divide of values other than 128 bits is not implemented";
    a64::A64Emitter& e = *c.emitter;
    const bool isSigned = (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
                          (operation == SemanticOperation::OP_REMAINDER_SIGNED);
    const bool isRemainder = (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
                             (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
    const a64::Width x = a64::Width::X;

    loadQword(c, sources[0], 0, a64::X9);
    loadQword(c, sources[0], 1, a64::X10);
    loadQword(c, sources[1], 0, a64::X13);
    loadQword(c, sources[1], 1, a64::X14);

    // The divide error: a zero divisor, and the signed dividend of 2^127 over -1
    const a64::Label nonZero = e.newLabel();
    e.cbnz(x, a64::X13, nonZero);
    e.cbz(x, a64::X14, fault);
    e.bind(nonZero);
    if (isSigned)
    {
        const a64::Label noOverflow = e.newLabel();
        e.moveImmediate(x, a64::X17, (uint64)0x8000000000000000ULL);
        e.cmpReg(x, a64::X10, a64::X17);
        e.bcond(a64::Cond::NE, noOverflow);
        e.cbnz(x, a64::X9, noOverflow);
        e.addImm(x, a64::X17, a64::X13, 1, false, true);
        e.bcond(a64::Cond::NE, noOverflow);
        e.addImm(x, a64::X17, a64::X14, 1, false, true);
        e.bcond(a64::Cond::EQ, fault);
        e.bind(noOverflow);

        // The signs: the quotient is negative when the signs differ, the remainder
        // has the sign of the dividend. Both are kept in v0 and v1 for the end
        e.logicReg(a64::LogicOp::EOR, x, a64::X11, a64::X10, a64::X14);
        e.fmovFromGp(x, a64::FpType::D64, 0, a64::X11);
        e.fmovFromGp(x, a64::FpType::D64, 1, a64::X10);
        negateIfSigned128(e, a64::X9, a64::X10);
        negateIfSigned128(e, a64::X13, a64::X14);
    }

    // The restoring division of the magnitudes, one bit of the dividend per step:
    // the remainder takes the top bit of the dividend, the divisor is subtracted
    // when it does not exceed the remainder (the quotient bit), and the quotient
    // bit shifts into the low bit of the dividend. A remainder of 129 bits (the
    // top bit shifted out) is always reduced, and a subtraction which borrows is
    // undone when the quotient bit is zero
    e.moveImmediate(x, a64::X11, 0);
    e.moveImmediate(x, a64::X12, 0);
    e.moveImmediate(x, a64::X15, 128);
    const a64::Label loop = e.newLabel();
    const a64::Label keep = e.newLabel();
    e.bind(loop);
    e.addReg(x, a64::X17, a64::X12, a64::X12, a64::Shift::LSL, 0, true);
    e.adc(x, a64::X17, a64::ZR, a64::ZR);                  // x17 = the bit shifted out
    e.extr(x, a64::X12, a64::X12, a64::X11, 63);           // remainder <<= 1 | dividend top bit
    e.extr(x, a64::X11, a64::X11, a64::X10, 63);
    e.extr(x, a64::X10, a64::X10, a64::X9, 63);            // dividend <<= 1
    e.lslImm(x, a64::X9, a64::X9, 1);
    e.logicReg(a64::LogicOp::ORR, x, a64::X9, a64::X9, a64::X17);
    e.subReg(x, a64::X11, a64::X11, a64::X13, a64::Shift::LSL, 0, true);
    e.sbcs(x, a64::X12, a64::X12, a64::X14);               // the borrow is in C
    e.adc(x, a64::X17, a64::ZR, a64::ZR);                  // x17 = no borrow
    e.logicReg(a64::LogicOp::ORR, x, a64::X9, a64::X9, a64::X17);
    e.tbnz(a64::X9, 0, keep);                              // quotient bit set: kept
    e.addReg(x, a64::X11, a64::X11, a64::X13, a64::Shift::LSL, 0, true);  // restored: adds, adc
    e.adc(x, a64::X12, a64::X12, a64::X14);
    e.bind(keep);
    e.subImm(x, a64::X15, a64::X15, 1, false, true);
    e.bcond(a64::Cond::NE, loop);

    if (isSigned)
    {
        e.fmovToGp(x, a64::FpType::D64, a64::X13, 1);
        const a64::Label keepRemainder = e.newLabel();
        e.tbz(a64::X13, 63, keepRemainder);
        negate128(e, a64::X11, a64::X12);
        e.bind(keepRemainder);
        e.fmovToGp(x, a64::FpType::D64, a64::X14, 0);
        const a64::Label keepQuotient = e.newLabel();
        e.tbz(a64::X14, 63, keepQuotient);
        negate128(e, a64::X9, a64::X10);
        e.bind(keepQuotient);
    }

    const a64::Reg low = isRemainder ? a64::X11 : a64::X9;
    const a64::Reg high = isRemainder ? a64::X12 : a64::X10;
    slotInt(c, a64::MemOp::STORE, low, c.destOffset, 64);
    slotInt(c, a64::MemOp::STORE, high, c.destOffset + 8, 64);
    return NULL;
}

} // namespace a64wide
