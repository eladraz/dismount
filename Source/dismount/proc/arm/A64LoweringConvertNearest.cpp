/*
 * A64LoweringConvertNearest.cpp
 *
 * The round to nearest, ties away, of the convert group (A64LoweringConvert.cpp),
 * which has no FRINT form: the integer to float and the narrowing tail. The
 * helpers are declared in A64LoweringShared.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

using a64lowering::emitNearestAwayIntegerToFloat;
using a64lowering::emitNearestAwayNarrowTail;
using a64lowering::fpTypeOf;

namespace a64lowering {

// Nearest, ties away from zero, of the integer in x9 (signed: sign extended to
// 64 bits) to v0, as a float of 'bits'. The FPCR has no such mode, so the
// rounding is done on the integer. With p the significand bits of the
// destination (53 or 24), sh = max(0, bit length - p) and m = |x9|, the value
// (m >> sh) + bit (sh - 1) of m is the integer m rounded to p bits, away from
// zero on a tie: it has p + 1 bits at most, so it converts exactly, and the
// scale 2^sh (a power of two, exact) gives the result. The bit (sh - 1) is the
// round bit, the one the interpreter increments on (a tie, or above the
// midpoint, goes away). The sign is applied last with fneg. Clobbers x10..x15
// and v1
void emitNearestAwayIntegerToFloat(a64::A64Emitter& e, bool isSigned, uint bits)
{
    const a64::FpType type = fpTypeOf(bits);
    const a64::Width fpWidth = (bits == 64) ? a64::Width::X : a64::Width::W;
    const a64::Width wide = a64::Width::X;
    const uint precision = (bits == 64) ? 53 : 24;
    const uint bias = (bits == 64) ? 1023 : 127;
    if (isSigned)
    {
        // x10 = 1 when negative, x9 = |x9| (negating INT64_MIN keeps the bit 63)
        e.cmpImm(wide, a64::X9, 0);
        e.cset(wide, a64::X10, a64::Cond::LT);
        e.csneg(wide, a64::X9, a64::X9, a64::X9, a64::Cond::GE);
    }
    e.clz(wide, a64::X11, a64::X9);
    e.moveImmediate(wide, a64::X12, 64 - precision);
    e.subReg(wide, a64::X12, a64::X12, a64::X11);            // sh = 64 - p - clz
    e.moveImmediate(wide, a64::X14, 0);
    e.cmpImm(wide, a64::X12, 0);
    e.csel(wide, a64::X12, a64::X14, a64::X12, a64::Cond::LT);   // sh = max(sh, 0)
    e.shiftVar(a64::Shift::LSR, wide, a64::X13, a64::X9, a64::X12);   // m >> sh
    e.subImm(wide, a64::X14, a64::X12, 1);
    e.shiftVar(a64::Shift::LSR, wide, a64::X15, a64::X9, a64::X14);   // bit sh - 1
    e.ubfx(wide, a64::X15, a64::X15, 0, 1);
    e.cmpImm(wide, a64::X12, 0);
    e.cset(wide, a64::X14, a64::Cond::GT);                   // no round bit when sh is 0
    e.logicReg(a64::LogicOp::AND, wide, a64::X15, a64::X15, a64::X14);
    e.addReg(wide, a64::X13, a64::X13, a64::X15);            // the rounded integer
    e.intToFp(false, wide, type, 0, a64::X13);
    e.addImm(wide, a64::X14, a64::X12, bias);                // 2^sh: the exponent
    e.lslImm(fpWidth, a64::X14, a64::X14, (bits == 64) ? 52 : 23);
    e.fmovFromGp(fpWidth, type, 1, a64::X14);
    e.fpArith(a64::FpOp2::FMUL, type, 0, 0, 1);
    if (isSigned)
    {
        e.cmpImm(wide, a64::X10, 0);
        e.fpUnary(a64::FpOp1::FNEG, type, 1, 0);
        e.fcsel(type, 0, 1, 0, a64::Cond::NE);
    }
}

// The tail of the nearest, ties away from zero, double to single conversion.
// The caller has the magnitude |x| in v1 (x in x9 as its bits), d in v2 and u in
// v3: the singles next to |x| below and above (rounded toward zero and toward
// +infinity by the FPCR brackets of the caller), as doubles, which are exact.
// The sum d + u and 2|x| are exact in a double (two adjacent singles, and a
// double scaled by two), so |x| is at or above the midpoint exactly when
// 2|x| >= d + u: the result is then u, else d (a tie gives u, away from zero).
// The midpoint of the largest single and 2^128 (2^128 - 2^103) rounds to
// infinity, which the compare with it gives (u is infinity there, and the sum
// would not be). The sign of x is applied last. A NaN is unordered: d, the NaN
// of the conversion. Clobbers x10, x11 and v4..v7; the result is in v0
void emitNearestAwayNarrowTail(a64::A64Emitter& e)
{
    const a64::Width wide = a64::Width::X;
    const a64::FpType single = a64::FpType::S32;
    const a64::FpType dbl = a64::FpType::D64;
    e.fpArith(a64::FpOp2::FADD, dbl, 4, 2, 3);               // d + u
    e.fpArith(a64::FpOp2::FADD, dbl, 5, 1, 1);               // 2|x|
    e.fcmp(dbl, 5, 4, false);
    e.fcsel(dbl, 6, 3, 2, a64::Cond::GE);                    // u when 2|x| >= d + u
    // 2^128 - 2^103: the biased exponent 1150 and the 24 leading fraction bits set
    e.moveImmediate(wide, a64::X10, 0x47EFFFFFF0000000ULL);
    e.fmovFromGp(wide, dbl, 7, a64::X10);
    e.fcmp(dbl, 1, 7, false);
    e.moveImmediate(wide, a64::X11, 0x7FF0000000000000ULL);
    e.fmovFromGp(wide, dbl, 5, a64::X11);                    // v4, v5 are dead here
    e.fcsel(dbl, 6, 5, 6, a64::Cond::GE);                    // infinity from the midpoint
    e.cmpImm(wide, a64::X9, 0);                              // negative: the sign of x
    e.fpUnary(a64::FpOp1::FNEG, dbl, 7, 6);
    e.fcsel(dbl, 6, 7, 6, a64::Cond::LT);
    e.fcvtPrecision(single, dbl, 0, 6);                      // exact: a single or infinity
}

} // namespace a64lowering
