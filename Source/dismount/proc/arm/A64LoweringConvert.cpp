/*
 * A64LoweringConvert.cpp
 *
 * The rounding and the conversions between floats and integers: the round to
 * an integral value, the float to float conversion, the integer to float and
 * the float to integer conversions, with the rounding modes of the IR, the
 * fixed point counts and the three behaviours of the out of range and NaN
 * results. Scalars of single and double precision only; the vector forms are
 * the vector group's, and f16 and f80 operands are refused.
 *
 * Rounding. A static mode of the IR is an encoded A64 mode where the
 * instruction has one (FRINT{N,P,M,Z,A} for the round and before the float to
 * integer conversion, FCVTZ{S,U} after it), or the FPCR RMode field around the
 * one instruction (beginStaticRounding: the integer to float conversion and the
 * float conversion). ROUND_DYNAMIC is the FPCR of the block as it is (FRINTI,
 * or FRINTX when the IR signals the inexact exception), as the interpreter takes
 * the guest's mode. The inexact flag is not kept (FPSR parity), so the static
 * forms ignore the signal. Nearest away has an encoding for the rounds (FRINTA)
 * but no FPCR field: the integer to float conversion and the double to single
 * conversion use the tie sequences below (emitNearestAwayIntegerToFloat and
 * emitNearestAwayNarrow); a widening is exact in any mode. Round to odd is
 * FCVTXN (double to single) only.
 *
 * Float to integer (OP_FLOAT_TO_SIGNED / OP_FLOAT_TO_UNSIGNED), destinations of
 * 8, 16, 32 and 64 bits. The source is multiplied by 2^fbits (exact), rounded
 * to an integral value in the mode (FRINT), and truncated by FCVTZS / FCVTZU
 * into a 64 bit register. Rounding before the truncation is what the interpreter
 * does, and it makes the range checks exact (a value of -0.7 that rounds to -1
 * is out of range for an unsigned result, a value that truncates to 0 is not).
 * The three behaviours:
 *   BEHAVIOR_CONVERT_SATURATE_NAN_ZERO (ARM): the 64 bit conversion saturates
 *     and gives 0 for a NaN natively; the result is clamped to the bounds of
 *     the destination (cmp/csel), so the narrow forms saturate at their width.
 *   BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM (RISC-V): the same, and a NaN (fcmp
 *     of the value with itself, unordered) gives the maximum.
 *   BEHAVIOR_CONVERT_INDEFINITE (IA-32, the default): the value is in range
 *     when the ordered compares with the bounds (as floats, exact powers of
 *     two) hold; a NaN, an infinity or an out of range value gives the
 *     integer indefinite (the minimum of a signed result, the all ones of an
 *     unsigned one); the ordered compares are false for a NaN, so it is
 *     covered without a separate test.
 *
 * Integer to float (OP_SIGNED_TO_FLOAT / OP_UNSIGNED_TO_FLOAT), sources of 8,
 * 16, 32 and 64 bits: the narrow signed sources are sign extended into W (sxtb
 * or sxth), the others use the W or X form of SCVTF / UCVTF, and the fixed point
 * count is the exact product with 2^-fbits after the one rounding (the
 * interpreter rounds the integer once; a power of two scale does not change
 * that).
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ROUND                     DONE   f32, f64; frintn/a/p/m/z (static), frinti / frintx (dynamic)
 *   OP_FLOAT_CONVERT                   DONE   f32 <-> f64; fcvt (static rounding bracket); fcvtxn for round to odd (f64 to f32);
 *                                             nearest away: the f64 to f32 tie sequence (brackets toward zero, +inf)
 *   OP_SIGNED_TO_FLOAT                 DONE   8..64 to f32/f64; scvtf; static bracket; fixed point count;
 *                                             nearest away on the integer (clz, shifts, round bit)
 *   OP_UNSIGNED_TO_FLOAT               DONE   8..64 to f32/f64; ucvtf; static bracket; fixed point count;
 *                                             nearest away as the signed one
 *   OP_FLOAT_TO_SIGNED                 DONE   f32/f64 to 8..64; all modes; 3 behaviours; fixed point count
 *   OP_FLOAT_TO_UNSIGNED               DONE   f32/f64 to 8..64; all modes; 3 behaviours; fixed point count
 *   BEHAVIOR_ROUND_INTEGER_32/64       refused the round to a bounded integer
 *   ROUND_TO_ODD (other than fcvtxn)   refused
 *   f16, f80, bfloat16 operands        refused
 *   vector forms                       the vector group's
 *
 * Register contract: v0 is the value and the result; v1..v7 the constants and
 * the tie sequences' operands. x9 is the integer (and the result); x10..x15 the
 * constants, flags and tie temporaries. x16 and x17 only inside the rounding
 * bracket (the driver's contract).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace {

// The bits of a scalar float of single or double precision, 0 for the others
uint scalarFloatBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_FLOAT) || type.isVector() ||
        type.isScalable())
        return 0;
    switch (type.getFloatFormat())
    {
    case SemanticType::FLOAT_SINGLE: return 32;
    case SemanticType::FLOAT_DOUBLE: return 64;
    default: return 0;
    }
}

// The width of a scalar integer of 8, 16, 32 or 64 bits, 0 for the others
uint scalarIntegerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    switch (type.getTotalBits())
    {
    case 8:
    case 16:
    case 32:
    case 64: return type.getTotalBits();
    default: return 0;
    }
}

a64::FpType fpTypeOf(uint bits)
{
    return (bits == 64) ? a64::FpType::D64 : a64::FpType::S32;
}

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

// The guest behaviour of a float to integer conversion
enum ConvertFlavour {
    FLAVOUR_INDEFINITE,        // IA-32: out of range and NaN give the indefinite
    FLAVOUR_SATURATE_ZERO,     // ARM: saturation, NaN gives zero
    FLAVOUR_SATURATE_MAXIMUM   // RISC-V: saturation, NaN gives the maximum
};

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

} // namespace

namespace a64lowering {

bool isSupportedConvert(SemanticOperation::Operation operation,
                        const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ROUND:
    case SemanticOperation::OP_FLOAT_CONVERT:
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
        return scalarFloatBits(type) != 0;
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
    case SemanticOperation::OP_FLOAT_TO_UNSIGNED:
        // The integer result: the source (f32 or f64) is checked by the lowering
        return scalarIntegerBits(type) != 0;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerConvert(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedConvert(operation, instruction.getType()))
        return false;

    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source = instruction.getSource(0);
    const bool isSignal = (instruction.getKind() ==
                           SemanticOperation::FLOAT_ROUND_SIGNAL_INEXACT);
    if ((mode == SemanticOperation::ROUND_TO_ODD) &&
        (operation != SemanticOperation::OP_FLOAT_CONVERT))
        fail("the round to odd has no FPCR RMode field and no instruction");
    if ((behavior != SemanticOperation::BEHAVIOR_DEFAULT) &&
        (operation != SemanticOperation::OP_FLOAT_ROUND) &&
        (operation != SemanticOperation::OP_FLOAT_TO_SIGNED) &&
        (operation != SemanticOperation::OP_FLOAT_TO_UNSIGNED))
        fail("this behavior of the conversion is not implemented");

    // The fixed point count (source 1, an immediate), 0 when absent
    uint fractionBits = 0;
    if (instruction.getSource(1).isValid())
    {
        if (!isConstant(instruction.getSource(1)))
            fail("the fixed point count of a conversion is a constant");
        fractionBits = (uint)getConstant(instruction.getSource(1), 64);
        if (fractionBits > 64)
            fail("the fixed point count is above 64 bits");
    }

    if (operation == SemanticOperation::OP_FLOAT_ROUND)
    {
        const uint bits = scalarFloatBits(instruction.getType());
        if (!source.isValid() || (scalarFloatBits(source.getType()) != bits) ||
            (scalarFloatBits(destination.getType()) != bits))
            fail("the round is of one float width");
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("the round to a bounded integer is not implemented");
        loadOperandFp(source, 0, bits, 9);
        // A static mode is its FRINT (the flags are not kept, so the inexact
        // signal needs no FRINTX bracket); the dynamic mode is the FPCR's
        if (mode == SemanticOperation::ROUND_DYNAMIC)
            m_emitter.fpUnary(isSignal ? a64::FpOp1::FRINTX : a64::FpOp1::FRINTI,
                              fpTypeOf(bits), 0, 0);
        else
            m_emitter.fpUnary(frintOf(mode), fpTypeOf(bits), 0, 0);
        storeDestinationFp(0, bits);
        return true;
    }

    if (operation == SemanticOperation::OP_FLOAT_CONVERT)
    {
        const uint from = scalarFloatBits(source.getType());
        const uint to = scalarFloatBits(destination.getType());
        if ((from == 0) || (to == 0))
            fail("the conversion between float formats is of single or double precision");
        if (from == to)
            fail("the conversion has the same source and destination format");
        loadOperandFp(source, 0, from, 9);
        if (mode == SemanticOperation::ROUND_NEAREST_AWAY)
        {
            // The widening is exact; the narrowing is the tie sequence
            if (to == 32)
            {
                // |x| in v1 and its brackets d (v2), u (v3), as doubles
                m_emitter.fmovToGp(a64::Width::X, a64::FpType::D64, a64::X9, 0);
                m_emitter.fpUnary(a64::FpOp1::FABS, a64::FpType::D64, 1, 0);
                beginStaticRounding(SemanticOperation::ROUND_TOWARD_ZERO);
                m_emitter.fcvtPrecision(a64::FpType::S32, a64::FpType::D64, 2, 1);
                endStaticRounding();
                m_emitter.fcvtPrecision(a64::FpType::D64, a64::FpType::S32, 2, 2);
                beginStaticRounding(SemanticOperation::ROUND_TOWARD_POSITIVE);
                m_emitter.fcvtPrecision(a64::FpType::S32, a64::FpType::D64, 3, 1);
                endStaticRounding();
                m_emitter.fcvtPrecision(a64::FpType::D64, a64::FpType::S32, 3, 3);
                emitNearestAwayNarrowTail(m_emitter);
            } else
                m_emitter.fcvtPrecision(fpTypeOf(to), fpTypeOf(from), 0, 0);
        } else if (mode == SemanticOperation::ROUND_TO_ODD)
        {
            if ((from != 64) || (to != 32))
                fail("round to odd is only the double to single conversion");
            m_emitter.fcvtxn(0, 0);
        } else if (mode == SemanticOperation::ROUND_DYNAMIC)
            m_emitter.fcvtPrecision(fpTypeOf(to), fpTypeOf(from), 0, 0);
        else
        {
            beginStaticRounding(mode);
            m_emitter.fcvtPrecision(fpTypeOf(to), fpTypeOf(from), 0, 0);
            endStaticRounding();
        }
        storeDestinationFp(0, to);
        return true;
    }

    if ((operation == SemanticOperation::OP_SIGNED_TO_FLOAT) ||
        (operation == SemanticOperation::OP_UNSIGNED_TO_FLOAT))
    {
        const bool isSigned = (operation == SemanticOperation::OP_SIGNED_TO_FLOAT);
        const uint bits = scalarFloatBits(instruction.getType());
        const uint width = scalarIntegerBits(source.getType());
        if ((bits == 0) || (width == 0) ||
            (scalarFloatBits(destination.getType()) != bits))
            fail("the integer to float conversion is of an 8..64 bit integer to single or double");
        // The integer in x9 (a narrow signed one sign extended to 64 bits for the tie
        // sequence, into W for the others)
        loadOperand(source, 9, width);
        const a64::Width intWidth = (width == 64) ? a64::Width::X : a64::Width::W;
        if (mode == SemanticOperation::ROUND_NEAREST_AWAY)
        {
            if (isSigned && (width == 8))
                m_emitter.sxtb(a64::Width::X, a64::X9, a64::X9);
            else if (isSigned && (width == 16))
                m_emitter.sxth(a64::Width::X, a64::X9, a64::X9);
            else if (isSigned && (width == 32))
                m_emitter.sxtw(a64::X9, a64::X9);
            emitNearestAwayIntegerToFloat(m_emitter, isSigned, bits);
        } else
        {
            if (isSigned && (width == 8))
                m_emitter.sxtb(a64::Width::W, a64::X9, a64::X9);
            else if (isSigned && (width == 16))
                m_emitter.sxth(a64::Width::W, a64::X9, a64::X9);
            if (mode == SemanticOperation::ROUND_DYNAMIC)
                m_emitter.intToFp(isSigned, intWidth, fpTypeOf(bits), 0, a64::X9);
            else
            {
                beginStaticRounding(mode);
                m_emitter.intToFp(isSigned, intWidth, fpTypeOf(bits), 0, a64::X9);
                endStaticRounding();
            }
        }
        if (fractionBits != 0)
        {
            // The exact product with 2^-fbits (a power of two, no overflow or underflow)
            m_emitter.moveImmediate((bits == 64) ? a64::Width::X : a64::Width::W, a64::X10,
                                    powerOfTwoBits(bits, -(int)fractionBits, false));
            m_emitter.fmovFromGp((bits == 64) ? a64::Width::X : a64::Width::W,
                                 fpTypeOf(bits), 1, a64::X10);
            m_emitter.fpArith(a64::FpOp2::FMUL, fpTypeOf(bits), 0, 0, 1);
        }
        storeDestinationFp(0, bits);
        return true;
    }

    // OP_FLOAT_TO_SIGNED and OP_FLOAT_TO_UNSIGNED
    const bool isSigned = (operation == SemanticOperation::OP_FLOAT_TO_SIGNED);
    const uint width = scalarIntegerBits(destination.getType());
    const uint bits = scalarFloatBits(source.getType());
    if ((width == 0) || (bits == 0))
        fail("the float to integer conversion is of single or double precision to 8..64 bits");
    if (mode == SemanticOperation::ROUND_TO_ODD)
        fail("the round to odd has no FPCR RMode field and no instruction");
    ConvertFlavour flavour = FLAVOUR_INDEFINITE;
    switch (behavior)
    {
    case SemanticOperation::BEHAVIOR_DEFAULT:          // the integer indefinite
        break;
    case SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO:
        flavour = FLAVOUR_SATURATE_ZERO;
        break;
    case SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM:
        flavour = FLAVOUR_SATURATE_MAXIMUM;
        break;
    default:
        fail("this behavior of the float to integer conversion is not implemented");
    }

    // The value: scaled by 2^fbits, rounded to an integral value in the mode
    // (FRINTI is the FPCR mode), truncated to the integer of 64 bits
    loadOperandFp(source, 0, bits, 9);
    if (fractionBits != 0)
    {
        m_emitter.moveImmediate((bits == 64) ? a64::Width::X : a64::Width::W, a64::X10,
                                powerOfTwoBits(bits, (int)fractionBits, false));
        m_emitter.fmovFromGp((bits == 64) ? a64::Width::X : a64::Width::W,
                             fpTypeOf(bits), 1, a64::X10);
        m_emitter.fpArith(a64::FpOp2::FMUL, fpTypeOf(bits), 0, 0, 1);
    }
    m_emitter.fpUnary(frintOf(mode), fpTypeOf(bits), 0, 0);
    emitIntegerResult(m_emitter, bits, width, isSigned, flavour);
    storeDestination(9, width);
    return true;
}
