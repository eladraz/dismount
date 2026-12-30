/*
 * A64LoweringSaturate.cpp
 *
 * The carry chain, the minimum and maximum, and the saturating add and subtract
 * of the integer group (lowerInteger() in A64LoweringInteger.cpp dispatches to
 * them). The helpers are declared in A64LoweringShared.h.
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

namespace a64lowering {

// x9 = x9 +/- x10 +/- (x11 & 1), the carry (the borrow) being a boolean. The
// plain adds: the IR carry is not the host flag
bool emitCarryChain(a64::A64Emitter& emitter, uint bits, bool isSubtract)
{
    const a64::Width width = registerWidth(bits);
    if (!emitter.logicImm(a64::LogicOp::AND, a64::Width::W, a64::X11, a64::X11, 1))
        return false;
    if (isSubtract)
    {
        emitter.subReg(width, a64::X9, a64::X9, a64::X10);
        emitter.subReg(width, a64::X9, a64::X9, a64::X11);
    } else
    {
        emitter.addReg(width, a64::X9, a64::X9, a64::X10);
        emitter.addReg(width, a64::X9, a64::X9, a64::X11);
    }
    return true;
}

// x9 = the minimum or the maximum of x9 and x10 (of 'bits' bits). The signed
// relation compares the sign extended values
void emitMinMax(a64::A64Emitter& emitter, uint bits, bool isSigned, bool isMaximum)
{
    const a64::Width width = registerWidth(bits);
    if (isSigned)
    {
        extendSigned(emitter, bits, a64::X9);
        extendSigned(emitter, bits, a64::X10);
    }
    emitter.cmpReg(width, a64::X9, a64::X10);
    a64::Cond cond = a64::Cond::LS;
    if (isSigned)
        cond = isMaximum ? a64::Cond::GE : a64::Cond::LE;
    else
        cond = isMaximum ? a64::Cond::HS : a64::Cond::LS;
    // x9 keeps the first operand when the condition holds, else takes x10
    emitter.csel(width, a64::X9, a64::X9, a64::X10, cond);
}

// x9 = x9 +/- x10 saturated to the range of the operation. 64 bits: the flags of
// the operation (C for the unsigned add, the borrow for the unsigned subtract, V
// and N for the signed forms). Narrower: the operands are extended to 64 bits (so
// the result is exact), then clamped to the bounds of the width
void emitSaturate(a64::A64Emitter& emitter, uint bits, bool isAdd, bool isSigned)
{
    const a64::Width wide = a64::Width::X;
    // The unsigned subtract: the carry is set when there is no borrow
    if (!isSigned && !isAdd)
    {
        emitter.subReg(wide, a64::X9, a64::X9, a64::X10, a64::Shift::LSL, 0, true);
        emitter.csel(wide, a64::X9, a64::X9, a64::ZR, a64::Cond::HS);
        return;
    }
    if (bits == 64)
    {
        if (isSigned)
        {
            // x11 is the minimum, x12 the maximum: the wrapped result is negative
            // for an overflow to the maximum. The constants are loaded before the flags
            emitter.moveImmediate(wide, a64::X11, 0x8000000000000000ULL);
            emitter.moveImmediate(wide, a64::X12, 0x7fffffffffffffffULL);
            if (isAdd)
                emitter.addReg(wide, a64::X9, a64::X9, a64::X10, a64::Shift::LSL, 0, true);
            else
                emitter.subReg(wide, a64::X9, a64::X9, a64::X10, a64::Shift::LSL, 0, true);
            emitter.csel(wide, a64::X11, a64::X12, a64::X11, a64::Cond::MI);
            emitter.csel(wide, a64::X9, a64::X11, a64::X9, a64::Cond::VS);
        } else
        {
            // The unsigned add: the carry sets all ones
            emitter.addReg(wide, a64::X9, a64::X9, a64::X10, a64::Shift::LSL, 0, true);
            emitter.csinv(wide, a64::X9, a64::X9, a64::ZR, a64::Cond::LO);
        }
        return;
    }
    // The narrow forms: 64 bit sum or difference, then the clamp
    if (isSigned)
    {
        extendSigned64(emitter, bits, a64::X9);
        extendSigned64(emitter, bits, a64::X10);
    }
    if (isAdd)
        emitter.addReg(wide, a64::X9, a64::X9, a64::X10);
    else
        emitter.subReg(wide, a64::X9, a64::X9, a64::X10);
    if (isSigned)
    {
        const int64 maximum = ((int64)1 << (bits - 1)) - 1;
        emitter.moveImmediate(wide, a64::X11, (uint64)maximum);
        emitter.cmpReg(wide, a64::X9, a64::X11);
        emitter.csel(wide, a64::X9, a64::X9, a64::X11, a64::Cond::LE);
        emitter.moveImmediate(wide, a64::X12, (uint64)(-maximum - 1));
        emitter.cmpReg(wide, a64::X9, a64::X12);
        emitter.csel(wide, a64::X9, a64::X9, a64::X12, a64::Cond::GE);
    } else
    {
        emitter.moveImmediate(wide, a64::X11, ((uint64)1 << bits) - 1);
        emitter.cmpReg(wide, a64::X9, a64::X11);
        emitter.csel(wide, a64::X9, a64::X9, a64::X11, a64::Cond::LS);
    }
}

} // namespace a64lowering
