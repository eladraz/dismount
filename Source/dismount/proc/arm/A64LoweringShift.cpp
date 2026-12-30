/*
 * A64LoweringShift.cpp
 *
 * The shifts, the rotates and the multiply-high of integers of 8 to 64 bits
 * (lowerAlu() in A64LoweringAlu.cpp dispatches to them). The register
 * contract and the widths are those of A64LoweringAlu.cpp. The helpers are
 * declared in A64LoweringShared.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

using a64lowering::emitConstantRotate;
using a64lowering::emitConstantShift;
using a64lowering::emitMultiplyHigh;
using a64lowering::emitVariableRotate;
using a64lowering::emitVariableShift;
using a64lowering::alu::extendSigned;
using a64lowering::registerWidth;

namespace {

// Zero extends the low 8 or 16 bits of a register (the 32 bit W form, which
// clears the high half); the 32 and 64 bit values need no mask
void maskTo(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    if (bits == 8)
        emitter.uxtb(reg, reg);
    else if (bits == 16)
        emitter.uxth(reg, reg);
}

} // namespace

namespace a64lowering {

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

} // namespace a64lowering
