/*
 * RV64LoweringConvert.cpp
 *
 * The rounding and the conversions between floats and integers: the round to an
 * integral value, the float to float conversion, the integer to float and the
 * float to integer conversions, with the rounding modes of the IR, the fixed point
 * counts and the three behaviours of the out of range and NaN results. Scalars of
 * single and double precision only; f16 and f80 operands are refused.
 *
 * Rounding. The rm field of the instruction is the static mode (RNE, RTZ, RDN,
 * RUP and RMM, nearest away, which RISC-V has natively); ROUND_DYNAMIC is rm = DYN
 * (frm, written at block entry only). Round to odd is refused except the double
 * to single narrowing: fcvt.s.d with RTZ, then the inexact flag (read from fflags,
 * which a sequence may clear and read as scratch) is ORed into the LSB. The
 * fixed point count is an exact power of two scale.
 *
 * Round to an integral value (OP_FLOAT_ROUND, no Zfa): for |x| < 2^52 (2^23 for
 * single) the value is fcvt.l with the mode, back by fcvt, and the sign of x is
 * copied, so -0 is kept. Otherwise x itself (it is an integer already, or an
 * infinity).
 *
 * NaN policy (the one of RV64LoweringFloat.cpp): a RISC-V guest gets the canonical
 * NaN. A round writes it itself (its NaN branch); a conversion gets it from fcvt,
 * so no fix-up is emitted. An ARM, IA-32 or AMD64 guest gets the NaN the
 * interpreter gives for one NaN operand: quieted, the sign and the payload kept,
 * the payload truncated to the top fraction bits when the width shrinks, as the
 * packing of the interpreter does (emitPropagatedNan). A conversion makes no NaN
 * from a number, so the x86 default NaN of RV64LoweringFloat.cpp does not arise
 * here: the one rule covers both.
 *
 * Float to integer (OP_FLOAT_TO_SIGNED / OP_FLOAT_TO_UNSIGNED), results of 8, 16,
 * 32 and 64 bits. The source is multiplied by 2^fbits (exact), converted by fcvt.l
 * or fcvt.lu with the mode (64 bits, which rounds once and saturates), and then:
 *   BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM (RISC-V): the value is clamped to the
 *     bounds of the destination; a NaN is the maximum (fcvt saturates it there).
 *   BEHAVIOR_CONVERT_SATURATE_NAN_ZERO (ARM): the same, and a NaN gives 0.
 *   BEHAVIOR_CONVERT_INDEFINITE (IA-32, the default): fflags are cleared before the
 *     conversion and read after it; an invalid operation (NV: a NaN, an infinity
 *     or a value out of the 64 bit range) or a value out of the destination's
 *     range gives the integer indefinite (the sign bit of a signed result, all ones
 *     of an unsigned one). The range test is ((v + 2^(w-1)) >> w) == 0 for a signed
 *     result and (v >> w) == 0 for an unsigned one.
 *
 * Integer to float (OP_SIGNED_TO_FLOAT / OP_UNSIGNED_TO_FLOAT), sources of 8, 16,
 * 32 and 64 bits: the narrow value is zero or sign extended to 64 bits and
 * converted by fcvt.l or fcvt.lu (one rounding, the mode of the instruction).
 *
 * Coverage of the IR operations (any other operation is refused by the driver):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ROUND                     DONE   f32, f64; fcvt.l / fcvt.d.l (static, DYN); RMM; NaN policy
 *   OP_FLOAT_CONVERT                   DONE   f32 <-> f64; fcvt.s.d / fcvt.d.s; RMM; round to odd (f64 to f32)
 *   OP_SIGNED_TO_FLOAT                 DONE   8..64 to f32/f64; fcvt.{s,d}.l; fixed point count
 *   OP_UNSIGNED_TO_FLOAT               DONE   8..64 to f32/f64; fcvt.{s,d}.lu; fixed point count
 *   OP_FLOAT_TO_SIGNED OP_FLOAT_TO_UNSIGNED DONE  f32/f64 to 8..64; all modes; 3 behaviours; fixed point count
 *   BEHAVIOR_ROUND_INTEGER_32/64       refused the round to a bounded integer
 *   ROUND_TO_ODD (other than narrowing) refused
 *   f16, f80, bfloat16 operands        refused
 *   vector forms                       the vector group's
 *
 * Register contract: f0 is the value, f1 and f2 the constants, f3 the result;
 * a0 is the operand scratch, a1..a3 the integer result and the clamp bounds; t0
 * and t1 the flags and selects, t2 the class and the rounded integer, t3 a
 * constant of the NaN path; t6 the constant scratch. Nothing is kept between IR
 * instructions, and frm is never written.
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

// The fclass bits of a NaN (a signaling NaN, bit 8, and a quiet one, bit 9)
const uint32 CLASS_NAN = 0x300;

// The fflags bits read after a conversion: NX (inexact) and NV (invalid)
const uint32 FFLAGS_NX = 0x01;
const uint32 FFLAGS_NV = 0x10;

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

rv64::FpFormat fmtOf(uint bits)
{
    return (bits == 64) ? rv64::FMT_D : rv64::FMT_S;
}

// The value 2^exponent of a float of 'bits' (a normal number)
uint64 powerOfTwoBits(uint bits, int exponent)
{
    if (bits == 64)
        return (uint64)(1023 + exponent) << 52;
    return (uint64)(127 + exponent) << 23;
}

// The mask of the low 'width' bits
uint64 maskOf(uint width)
{
    return (width == 64) ? ~(uint64)0 : (((uint64)1 << width) - 1);
}

// The rm field of a static mode, or DYN for ROUND_DYNAMIC
rv64::Rounding roundingOf(SemanticOperation::RoundingMode mode)
{
    if (mode == SemanticOperation::ROUND_DYNAMIC)
        return rv64::DYN;
    return rv64lowering::getRoundingField(mode);
}

// The canonical NaN of the RISC-V guest into f3: positive, the quiet bit only
void emitCanonicalNan(rv64::RV64Emitter& e, uint bits)
{
    e.moveImmediate(rv64::T0, (bits == 64) ? 0x7FF8000000000000ULL : 0x7FC00000ULL,
                    rv64::T6);
    e.fmvFromInt(fmtOf(bits), rv64::F3, rv64::T0);
}

/*
 * The NaN of an ARM or IA-32 guest: the NaN operand in f0 (of 'from' bits) is
 * quieted and written to f3 in 'to' bits. The sign is kept, the fraction is the
 * top bits of the source (narrowing) or is placed at the top (widening), as the
 * interpreter packs a NaN. A NaN of the same width is quieted in place. Clobbers
 * t0-t3 and t6.
 */
void emitPropagatedNan(rv64::RV64Emitter& e, uint from, uint to)
{
    e.fmvToInt(fmtOf(from), rv64::T0, rv64::F0);
    if (from == to)
    {
        e.moveImmediate(rv64::T1, (to == 64) ? ((uint64)1 << 51) : ((uint64)1 << 22),
                        rv64::T6);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        e.fmvFromInt(fmtOf(to), rv64::F3, rv64::T0);
    } else if (from == 64)
    {
        // The sign to bit 31; the top 23 fraction bits (51..29) to 22..0; the
        // exponent of all ones and the quiet bit
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T0, 63);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, 31);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T0, 12);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::T2, 41);
        e.moveImmediate(rv64::T3, 0x7FC00000ULL, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::T2, rv64::T2, rv64::T3);
        e.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T2);
        e.fmvFromInt(rv64::FMT_S, rv64::F3, rv64::T1);
    } else
    {
        // The sign to bit 63 (the word is sign extended: bit 31 alone is kept);
        // the 23 fraction bits to 51..29; the exponent of all ones and the quiet bit
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T0, 31);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, 1);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, 63);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T0, 41);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::T2, 41);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::T2, rv64::T2, 29);
        e.moveImmediate(rv64::T3, 0x7FF8000000000000ULL, rv64::T6);
        e.op(rv64::RegOp::OR, rv64::T2, rv64::T2, rv64::T3);
        e.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T2);
        e.fmvFromInt(rv64::FMT_D, rv64::F3, rv64::T1);
    }
}

// Clamp the 64 bit signed (or unsigned) value in a1 to the bounds of a result of
// 'width' bits < 64: a1 above the maximum is the maximum, and a signed a1 below the
// minimum is the minimum. Clobbers a2, a3, t0, t1 and t6
void emitClamp(rv64::RV64Emitter& e, uint width, bool isSigned)
{
    const uint64 maximum = isSigned ? (((uint64)1 << (width - 1)) - 1) : maskOf(width);
    e.moveImmediate(rv64::A2, maximum, rv64::T6);
    e.op(isSigned ? rv64::RegOp::SLT : rv64::RegOp::SLTU, rv64::T0, rv64::A2, rv64::A1);
    e.neg(rv64::T0, rv64::T0);                     // all ones when a1 > maximum
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::A2);
    e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A1, rv64::A1, rv64::T1);
    if (!isSigned)
        return;
    const uint64 minimum = (uint64)0 - ((uint64)1 << (width - 1));
    e.moveImmediate(rv64::A3, minimum, rv64::T6);
    e.op(rv64::RegOp::SLT, rv64::T0, rv64::A1, rv64::A3);
    e.neg(rv64::T0, rv64::T0);                     // all ones when a1 < minimum
    e.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::A3);
    e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
    e.op(rv64::RegOp::XOR, rv64::A1, rv64::A1, rv64::T1);
}

} // namespace

namespace rv64lowering {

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

} // namespace rv64lowering

bool RV64BlockLowering::lowerConvert(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedConvert(operation, instruction.getType()))
        return false;

    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source = instruction.getSource(0);
    if ((mode == SemanticOperation::ROUND_TO_ODD) &&
        (operation != SemanticOperation::OP_FLOAT_CONVERT))
        fail("the round to odd has no rm field and no instruction");

    // The fixed point count (source 1, an immediate), 0 when absent
    uint fraction = 0;
    if (instruction.getSource(1).isValid())
    {
        if (!isConstant(instruction.getSource(1)))
            fail("the fixed point count of a conversion is a constant");
        fraction = (uint)getConstant(instruction.getSource(1), 64);
        if (fraction > 64)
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
        const bool isRiscv = (getGuestFloatRules(getBlock().getArchitecture()).m_nan ==
                              GuestFloatRules::NAN_RISCV);
        const rv64::FpFormat fmt = fmtOf(bits);
        const rv64::Label nanLabel = m_emitter.newLabel();
        const rv64::Label big = m_emitter.newLabel();
        const rv64::Label done = m_emitter.newLabel();
        loadOperandFp(source, rv64::F0, bits, rv64::A0);
        m_emitter.fclass(fmt, rv64::T2, rv64::F0);
        m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T2, rv64::T2, CLASS_NAN);
        m_emitter.branch(rv64::BranchOp::BNE, rv64::T2, rv64::ZERO, nanLabel);
        // |x| < 2^52 (2^23): fcvt.l with the mode and back, the sign of x kept
        m_emitter.fsgnj(rv64::SgnjOp::JX, fmt, rv64::F1, rv64::F0, rv64::F0);
        m_emitter.moveImmediate(rv64::T0, powerOfTwoBits(bits, (bits == 64) ? 52 : 23),
                                rv64::T6);
        m_emitter.fmvFromInt(fmt, rv64::F2, rv64::T0);
        m_emitter.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T1, rv64::F1, rv64::F2);
        m_emitter.branch(rv64::BranchOp::BEQ, rv64::T1, rv64::ZERO, big);
        m_emitter.fcvtToInt(fmt, rv64::IntKind::L, rv64::T2, rv64::F0,
                            roundingOf(mode));
        m_emitter.fcvtFromInt(fmt, rv64::IntKind::L, rv64::F3, rv64::T2, rv64::RNE);
        m_emitter.fsgnj(rv64::SgnjOp::J, fmt, rv64::F3, rv64::F3, rv64::F0);
        m_emitter.j(done);
        // Large values and infinities are integers already
        m_emitter.bind(big);
        m_emitter.fsgnj(rv64::SgnjOp::J, fmt, rv64::F3, rv64::F0, rv64::F0);
        m_emitter.j(done);
        m_emitter.bind(nanLabel);
        if (isRiscv)
            emitCanonicalNan(m_emitter, bits);
        else
            emitPropagatedNan(m_emitter, bits, bits);
        m_emitter.bind(done);
        storeDestinationFp(rv64::F3, bits);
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
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of the conversion is not implemented");
        if ((mode == SemanticOperation::ROUND_TO_ODD) && ((from != 64) || (to != 32)))
            fail("round to odd is only the double to single conversion");
        const bool isRiscv = (getGuestFloatRules(getBlock().getArchitecture()).m_nan ==
                              GuestFloatRules::NAN_RISCV);
        const rv64::Label nanLabel = m_emitter.newLabel();
        const rv64::Label done = m_emitter.newLabel();
        loadOperandFp(source, rv64::F0, from, rv64::A0);
        if (!isRiscv)
        {
            m_emitter.fclass(fmtOf(from), rv64::T2, rv64::F0);
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T2, rv64::T2, CLASS_NAN);
            m_emitter.branch(rv64::BranchOp::BNE, rv64::T2, rv64::ZERO, nanLabel);
        }
        if (to > from)
            m_emitter.fcvtDS(rv64::F3, rv64::F0);
        else if (mode == SemanticOperation::ROUND_TO_ODD)
        {
            // The truncated value, with the LSB set when it is inexact
            m_emitter.csr(rv64::CsrOp::RW, rv64::ZERO, 1, 0);      // fsflags zero
            m_emitter.fcvtSD(rv64::F3, rv64::F0, rv64::RTZ);
            m_emitter.csr(rv64::CsrOp::RS, rv64::T0, 1, 0);        // frflags t0
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, FFLAGS_NX);
            m_emitter.fmvToInt(rv64::FMT_S, rv64::T1, rv64::F3);
            m_emitter.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T0);
            m_emitter.fmvFromInt(rv64::FMT_S, rv64::F3, rv64::T1);
        } else
            m_emitter.fcvtSD(rv64::F3, rv64::F0, roundingOf(mode));
        if (!isRiscv)
        {
            m_emitter.j(done);
            m_emitter.bind(nanLabel);
            emitPropagatedNan(m_emitter, from, to);
            m_emitter.bind(done);
        }
        storeDestinationFp(rv64::F3, to);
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
        if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
            fail("this behavior of the conversion is not implemented");
        if (mode == SemanticOperation::ROUND_TO_ODD)
            fail("the round to odd has no rm field for an integer to float conversion");
        const rv64::FpFormat fmt = fmtOf(bits);
        loadOperand(source, rv64::A0, width);
        if (isSigned && (width < 64))
        {
            // The narrow value sign extended to 64 bits (the rounding is one fcvt)
            if (width == 32)
                m_emitter.sextW(rv64::A0, rv64::A0);
            else
            {
                m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A0, 64 - width);
                m_emitter.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A0, 64 - width);
            }
        }
        m_emitter.fcvtFromInt(fmt, isSigned ? rv64::IntKind::L : rv64::IntKind::LU,
                              rv64::F3, rv64::A0, roundingOf(mode));
        if (fraction != 0)
        {
            // The exact product with 2^-fbits (a normal power of two, no rounding)
            m_emitter.moveImmediate(rv64::T0, powerOfTwoBits(bits, -(int)fraction),
                                    rv64::T6);
            m_emitter.fmvFromInt(fmt, rv64::F1, rv64::T0);
            m_emitter.fop(rv64::FpOp2::FMUL, fmt, rv64::F3, rv64::F3, rv64::F1,
                          rv64::DYN);
        }
        storeDestinationFp(rv64::F3, bits);
        return true;
    }

    // OP_FLOAT_TO_SIGNED and OP_FLOAT_TO_UNSIGNED
    const bool isSigned = (operation == SemanticOperation::OP_FLOAT_TO_SIGNED);
    const uint width = scalarIntegerBits(destination.getType());
    const uint bits = scalarFloatBits(source.getType());
    if ((width == 0) || (bits == 0))
        fail("the float to integer conversion is of single or double precision to 8..64 bits");
    if ((behavior != SemanticOperation::BEHAVIOR_DEFAULT) &&
        (behavior != SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO) &&
        (behavior != SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM))
        fail("this behavior of the float to integer conversion is not implemented");
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::IntKind kind = isSigned ? rv64::IntKind::L : rv64::IntKind::LU;
    loadOperandFp(source, rv64::F0, bits, rv64::A0);
    if (fraction != 0)
    {
        m_emitter.moveImmediate(rv64::T0, powerOfTwoBits(bits, (int)fraction), rv64::T6);
        m_emitter.fmvFromInt(fmt, rv64::F1, rv64::T0);
        m_emitter.fop(rv64::FpOp2::FMUL, fmt, rv64::F0, rv64::F0, rv64::F1, rv64::DYN);
    }
    if (behavior == SemanticOperation::BEHAVIOR_DEFAULT)
    {
        // The integer indefinite, when the invalid flag is raised or the value is
        // out of the range of the result: ((v + 2^(w-1)) >> w) == 0 (signed), or
        // (v >> w) == 0 (unsigned); a 64 bit result has no range test
        m_emitter.csr(rv64::CsrOp::RW, rv64::ZERO, 1, 0);          // fsflags zero
        m_emitter.fcvtToInt(fmt, kind, rv64::A1, rv64::F0, roundingOf(mode));
        m_emitter.csr(rv64::CsrOp::RS, rv64::T0, 1, 0);            // frflags t0
        m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, FFLAGS_NV);
        if (width < 64)
        {
            if (isSigned)
            {
                m_emitter.moveImmediate(rv64::T1, (uint64)1 << (width - 1), rv64::T6);
                m_emitter.op(rv64::RegOp::ADD, rv64::T1, rv64::A1, rv64::T1);
                m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::T1, width);
            } else
                m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::T1, rv64::A1, width);
        } else
            m_emitter.moveImmediate(rv64::T1, 0, rv64::T6);
        m_emitter.op(rv64::RegOp::OR, rv64::T1, rv64::T1, rv64::T0);
        const rv64::Label inRange = m_emitter.newLabel();
        m_emitter.branch(rv64::BranchOp::BEQ, rv64::T1, rv64::ZERO, inRange);
        m_emitter.moveImmediate(rv64::A1, isSigned ? ((uint64)1 << (width - 1)) :
                                                     maskOf(width), rv64::T6);
        m_emitter.bind(inRange);
    } else
    {
        // Saturation: the 64 bit conversion saturates (a NaN is the maximum for
        // RISC-V, and that is the clamp of the maximum); the ARM NaN is zero
        m_emitter.fcvtToInt(fmt, kind, rv64::A1, rv64::F0, roundingOf(mode));
        if (width < 64)
            emitClamp(m_emitter, width, isSigned);
        if (behavior == SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO)
        {
            m_emitter.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F0);
            m_emitter.neg(rv64::T0, rv64::T0);
            m_emitter.op(rv64::RegOp::AND, rv64::A1, rv64::A1, rv64::T0);
        }
    }
    storeDestination(rv64::A1, width);
    return true;
}
