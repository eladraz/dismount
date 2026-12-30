/*
 * A64LoweringConvertInteger.cpp
 *
 * The bounds, the rounding instruction and the integer result of a float to
 * integer conversion (see A64LoweringConvert.cpp).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

namespace a64lowering {

// The value 2^exponent (or -2^exponent) of a float of 'bits': the biased
// exponent and the zero fraction. The exponent is within the normal range
uint64 powerOfTwoBits(uint bits, int exponent, bool negative)
{
    if (bits == 64)
        return ((uint64)(1023 + exponent) << 52) | (negative ? ((uint64)1 << 63) : 0);
    return ((uint64)(127 + exponent) << 23) | (negative ? ((uint64)1 << 31) : 0);
}

// The mask of the low 'width' bits
uint64 maskOf(uint width)
{
    return (width == 64) ? ~(uint64)0 : (((uint64)1 << width) - 1);
}

// The FRINT of a rounding mode (ROUND_DYNAMIC: the FPCR mode)
a64::FpOp1 frintOf(SemanticOperation::RoundingMode mode)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_NEAREST_EVEN:    return a64::FpOp1::FRINTN;
    case SemanticOperation::ROUND_NEAREST_AWAY:    return a64::FpOp1::FRINTA;
    case SemanticOperation::ROUND_TOWARD_POSITIVE: return a64::FpOp1::FRINTP;
    case SemanticOperation::ROUND_TOWARD_NEGATIVE: return a64::FpOp1::FRINTM;
    case SemanticOperation::ROUND_TOWARD_ZERO:     return a64::FpOp1::FRINTZ;
    default:                                       return a64::FpOp1::FRINTI;
    }
}

// The float to integer conversion of v0 (already rounded to an integral value,
// and multiplied by 2^fbits) into x9, for a result of 'width' bits. Clobbers
// x9..x12 and v1 (the bounds of the indefinite form)
void emitIntegerResult(a64::A64Emitter& e, uint bits, uint width, bool isSigned,
                       ConvertFlavour flavour)
{
    const a64::FpType type = fpTypeOf(bits);
    const uint64 maximum = isSigned ? ((((uint64)1) << (width - 1)) - 1) : maskOf(width);
    const uint64 minimum = isSigned ? ((uint64)0 - ((uint64)1 << (width - 1))) : 0;
    const a64::Width wide = a64::Width::X;
    const a64::Width narrow = a64::Width::W;
    const a64::Width fpWidth = (bits == 64) ? a64::Width::X : a64::Width::W;

    e.fcvtToInt(a64::RoundKind::Z, isSigned, wide, type, a64::X9, 0);
    if (flavour == FLAVOUR_INDEFINITE)
    {
        // In range: the ordered compares with the bounds, exact at the powers of
        // two. Signed: -2^(w-1) <= v < 2^(w-1). Unsigned: -1 < v < 2^w
        const uint64 indefinite = isSigned ? minimum : maximum;
        e.moveImmediate(wide, a64::X12, indefinite);
        e.moveImmediate(fpWidth, a64::X10, powerOfTwoBits(bits, isSigned ? (int)width - 1 : 0,
                                                          true));
        e.fmovFromGp(fpWidth, type, 1, a64::X10);
        e.fcmp(type, 0, 1, false);
        e.cset(narrow, a64::X10, isSigned ? a64::Cond::GE : a64::Cond::GT);
        e.moveImmediate(fpWidth, a64::X11, powerOfTwoBits(bits, (int)width -
                        (isSigned ? 1 : 0), false));
        e.fmovFromGp(fpWidth, type, 1, a64::X11);
        e.fcmp(type, 0, 1, false);
        e.cset(narrow, a64::X11, a64::Cond::MI);
        e.logicReg(a64::LogicOp::AND, narrow, a64::X10, a64::X10, a64::X11);
        e.cmpImm(narrow, a64::X10, 0);
        e.csel(wide, a64::X9, a64::X9, a64::X12, a64::Cond::NE);
        return;
    }

    // ARM and RISC-V: the 64 bit conversion saturates natively (NaN is zero); a
    // narrower result is clamped to its bounds. The maximum is in x11
    e.moveImmediate(wide, a64::X11, maximum);
    if (width < 64)
    {
        if (isSigned)
        {
            e.moveImmediate(wide, a64::X12, minimum);
            e.cmpReg(wide, a64::X9, a64::X11);
            e.csel(wide, a64::X9, a64::X11, a64::X9, a64::Cond::GT);
            e.cmpReg(wide, a64::X9, a64::X12);
            e.csel(wide, a64::X9, a64::X12, a64::X9, a64::Cond::LT);
        } else
        {
            e.cmpReg(wide, a64::X9, a64::X11);
            e.csel(wide, a64::X9, a64::X11, a64::X9, a64::Cond::HI);
        }
    }
    if (flavour == FLAVOUR_SATURATE_MAXIMUM)
    {
        // The NaN is unordered with itself: the maximum
        e.fcmp(type, 0, 0, false);
        e.csel(wide, a64::X9, a64::X11, a64::X9, a64::Cond::VS);
    }
}

} // namespace a64lowering

