/*
 * A64LoweringFloatRules.cpp
 *
 * The float operations where the guests disagree on the NaN and zero rules:
 * the minimum and the maximum of two scalars, and the class of a scalar (the
 * RISC-V fclass mask). The rule of a minimum or a maximum is its behavior
 * (SemanticOperation::Behavior); the NaN rule of a guest is GuestFloatRules.
 *
 * Minimum and maximum, the operands in v0 (the first) and v1 (the second), the
 * result in v2:
 *
 *   Behavior                  Lowering
 *   ------------------------  ---------------------------------------------------
 *   BEHAVIOR_MINMAX_SECOND    fcmp v0, v1; fcsel v2, v0, v1, MI (minimum) or GT
 *                             (maximum): the second operand unless the first is
 *                             strictly the one wanted, so a NaN, equal values and
 *                             both zeros give the second (IA-32 minss, maxss).
 *                             The raw bits of the operand: no quieting, no sign
 *                             change.
 *   BEHAVIOR_MINMAX_PROPAGATE_NAN  fmin / fmax (ARM FMIN, FMAX). The NaN rule of
 *                             the block's entry FPCR: ARM (DN = 0) gives the
 *                             first signaling NaN, else the first NaN, quieted;
 *                             RISC-V (DN = 1) gives the default NaN. The zeros
 *                             are ordered -0 below +0. Refused for IA-32.
 *   BEHAVIOR_MINMAX_NUMBER    fminnm / fmaxnm (ARM FMINNM, FMAXNM). The ARM
 *                             guest: its rule is the one of FMINNM (a quiet NaN
 *                             gives the number, a signaling NaN is quieted), so
 *                             no fixup. The RISC-V guest (IEEE minimumNumber): a
 *                             single NaN, quiet or signaling, gives the other
 *                             operand, and both NaN give the canonical NaN. With
 *                             FPCR.DN = 1 the hardware gives the default NaN for
 *                             a signaling NaN and a number, so the fixup picks
 *                             the number: x11 and x12 are the NaN flags of the
 *                             operands (fcmp of an operand with itself, VS), x13
 *                             is exactly one NaN, x14 only the first, x15 only
 *                             the second; v2 is the other operand when x14 is
 *                             set, then the first when x15 is set. Else the
 *                             hardware result stands. IA-32 is refused.
 *
 * The signed zeros of the number rule: -0 is the minimum, +0 the maximum (the
 * hardware and the interpreter agree). The operands are loaded before the
 * operation; the rounding is not involved (the operations are exact).
 *
 * Class (OP_FLOAT_CLASSIFY) of a scalar of 32 or 64 bits: the 10 bit mask of
 * RISC-V fclass, bit for bit as SemanticFloat::classify, computed on the
 * integer image of the operand (the fields of the format, no FP compare: the
 * compares would not tell a signaling NaN apart without the bits). Bits:
 * -inf 0x001, -normal 0x002, -subnormal 0x004, -0 0x008, +0 0x010,
 * +subnormal 0x020, +normal 0x040, +inf 0x080, signaling NaN 0x100, quiet NaN
 * 0x200 (the quiet bit is the top bit of the fraction). The result is an
 * integer of 32 or 64 bits.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_MINIMUM OP_FLOAT_MAXIMUM  DONE   f32, f64 (scalar); the three behaviors
 *   OP_FLOAT_CLASSIFY                  DONE   integer result of 32 or 64 bits;
 *                                             an f32 or f64 operand
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: v0, v1 and v2 are the operands and the
 * result; x9 and x10 the scratch of the operand loads, x11..x15 the scratch of
 * the fixup and of the class. x16 and x17 are not used (loadOperand and
 * loadOperandFp use x17 only for an offset which doesn't encode).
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
// (f16, f80, the vector floats)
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

// The width of an integer result of the class: 32 or 64 bits, 0 for the others
uint classBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    return ((bits == 32) || (bits == 64)) ? bits : 0;
}

a64::FpType fpTypeOf(uint bits)
{
    return (bits == 64) ? a64::FpType::D64 : a64::FpType::S32;
}

// x13 = negative when x12 (the sign, 1 for negative) is set, else positive.
// Clobbers x14 and x15
void selectClassMask(a64::A64Emitter& emitter, uint negative, uint positive)
{
    emitter.moveImmediate(a64::Width::W, a64::X14, negative);
    emitter.moveImmediate(a64::Width::W, a64::X15, positive);
    emitter.cmpImm(a64::Width::W, a64::X12, 0);
    emitter.csel(a64::Width::W, a64::X13, a64::X14, a64::X15, a64::Cond::NE);
}

} // namespace

namespace a64lowering {

bool isSupportedFloatRules(SemanticOperation::Operation operation,
                           const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_MINIMUM:
    case SemanticOperation::OP_FLOAT_MAXIMUM:
        return scalarFloatBits(type) != 0;
    case SemanticOperation::OP_FLOAT_CLASSIFY:
        return classBits(type) != 0;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerFloatRules(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedFloatRules(operation, instruction.getType()))
        return false;

    const SemanticOperand& destination = instruction.getDestination();
    if (operation == SemanticOperation::OP_FLOAT_CLASSIFY)
    {
        const SemanticOperand& source = instruction.getSource(0);
        const uint bits = scalarFloatBits(source.getType());
        if (bits == 0)
            fail("the class of a float of this format is not implemented");
        if (classBits(destination.getType()) == 0)
            fail("the class is an integer of 32 or 64 bits");

        // x9 = the integer image, zero extended; the fields are taken from it
        const uint fraction = (bits == 64) ? 52 : 23;
        const uint exponent = (bits == 64) ? 11 : 8;
        const uint64 expMax = ((uint64)1 << exponent) - 1;
        const a64::Width w = widthOf(bits);
        loadOperand(source, 9, bits);
        m_emitter.ubfx(w, a64::X10, a64::X9, fraction, exponent);
        m_emitter.ubfx(w, a64::X11, a64::X9, 0, fraction);
        m_emitter.ubfx(w, a64::X12, a64::X9, bits - 1, 1);

        // Branches over the classes: the exponent all ones (infinity or NaN),
        // the exponent zero (zero or subnormal), else normal
        const a64::Label finite = m_emitter.newLabel();
        const a64::Label nan = m_emitter.newLabel();
        const a64::Label normal = m_emitter.newLabel();
        const a64::Label subnormal = m_emitter.newLabel();
        const a64::Label done = m_emitter.newLabel();
        m_emitter.cmpImm(w, a64::X10, (uint)expMax);
        m_emitter.bcond(a64::Cond::NE, finite);
        m_emitter.cbnz(w, a64::X11, nan);
        selectClassMask(m_emitter, 0x001, 0x080);
        m_emitter.b(done);

        m_emitter.bind(finite);
        m_emitter.cbnz(w, a64::X10, normal);
        m_emitter.cbnz(w, a64::X11, subnormal);
        selectClassMask(m_emitter, 0x008, 0x010);
        m_emitter.b(done);

        m_emitter.bind(subnormal);
        selectClassMask(m_emitter, 0x004, 0x020);
        m_emitter.b(done);

        m_emitter.bind(normal);
        selectClassMask(m_emitter, 0x002, 0x040);
        m_emitter.b(done);

        // A NaN: 0x100 + 0x100 * quiet bit
        m_emitter.bind(nan);
        m_emitter.ubfx(w, a64::X13, a64::X11, fraction - 1, 1);
        m_emitter.lslImm(a64::Width::W, a64::X13, a64::X13, 8);
        m_emitter.addImm(a64::Width::W, a64::X13, a64::X13, 0x100);

        m_emitter.bind(done);
        storeDestination(13, classBits(destination.getType()));
        return true;
    }

    // The minimum and the maximum of two scalars of the width of the operation
    const uint bits = scalarFloatBits(instruction.getType());
    const a64::FpType type = fpTypeOf(bits);
    if (scalarFloatBits(destination.getType()) != bits)
        fail("the destination is not of the width of the operation");
    if ((scalarFloatBits(instruction.getSource(0).getType()) != bits) ||
        (scalarFloatBits(instruction.getSource(1).getType()) != bits))
        fail("a source is not of the width of the destination");

    const bool isMinimum = (operation == SemanticOperation::OP_FLOAT_MINIMUM);
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const GuestFloatRules rules =
            getGuestFloatRules(getBlock().getArchitecture());
    loadOperandFp(instruction.getSource(0), 0, bits, 9);
    loadOperandFp(instruction.getSource(1), 1, bits, 10);

    if (behavior == SemanticOperation::BEHAVIOR_MINMAX_SECOND)
    {
        // The IA-32 rule, a compare and a select of the raw operand bits
        m_emitter.fcmp(type, 0, 1, false);
        m_emitter.fcsel(type, 2, 0, 1,
                        isMinimum ? a64::Cond::MI : a64::Cond::GT);
    } else if (rules.m_nan == GuestFloatRules::NAN_IA32)
    {
        fail("the NaN rule of this guest for the minimum and maximum is not implemented");
    } else if (behavior == SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN)
    {
        // The entry FPCR gives the guest's NaN rule (DN of the RISC-V guests)
        m_emitter.fpArith(isMinimum ? a64::FpOp2::FMIN : a64::FpOp2::FMAX,
                          type, 2, 0, 1);
    } else
    {
        // BEHAVIOR_MINMAX_NUMBER: the ARM rule of FMINNM is the interpreter's
        m_emitter.fpArith(isMinimum ? a64::FpOp2::FMINNM : a64::FpOp2::FMAXNM,
                          type, 2, 0, 1);
        if (rules.m_nan == GuestFloatRules::NAN_RISCV)
        {
            // Exactly one NaN gives the other operand (see the header)
            m_emitter.fcmp(type, 0, 0, false);
            m_emitter.cset(a64::Width::W, a64::X11, a64::Cond::VS);
            m_emitter.fcmp(type, 1, 1, false);
            m_emitter.cset(a64::Width::W, a64::X12, a64::Cond::VS);
            m_emitter.logicReg(a64::LogicOp::EOR, a64::Width::W, a64::X13,
                               a64::X11, a64::X12);
            m_emitter.logicReg(a64::LogicOp::AND, a64::Width::W, a64::X14,
                               a64::X13, a64::X11);
            m_emitter.logicReg(a64::LogicOp::AND, a64::Width::W, a64::X15,
                               a64::X13, a64::X12);
            m_emitter.cmpImm(a64::Width::W, a64::X14, 0);
            m_emitter.fcsel(type, 2, 1, 2, a64::Cond::NE);
            m_emitter.cmpImm(a64::Width::W, a64::X15, 0);
            m_emitter.fcsel(type, 2, 0, 2, a64::Cond::NE);
        }
    }
    storeDestinationFp(2, bits);
    return true;
}
