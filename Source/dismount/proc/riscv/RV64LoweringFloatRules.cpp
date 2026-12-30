/*
 * RV64LoweringFloatRules.cpp
 *
 * The float operations where the guests disagree on the NaN and zero rules:
 * the minimum and the maximum of two scalars, and the class of a scalar (the
 * RISC-V fclass mask). The rule of a minimum or a maximum is its behavior
 * (SemanticOperation::Behavior); the NaN rule of a guest is GuestFloatRules.
 * The results are those of the A64 back end (A64LoweringFloatRules.cpp) and of
 * the interpreter (SemanticFloat::minimumMaximum with the guest's environment).
 *
 * Minimum and maximum, the operands in f0 (the first) and f1 (the second), the
 * result in f2. fminMax is the RISC-V minimumNumber and maximumNumber: a NaN
 * operand gives the other one, both NaN give the canonical NaN, and the zeros
 * are ordered -0 below +0.
 *
 *   Behavior                       Lowering
 *   -----------------------------  ---------------------------------------------
 *   BEHAVIOR_MINMAX_SECOND         flt (minimum: f0 < f1; maximum: f1 < f0), then
 *                                  f0 when set, else f1, copied with fsgnj (the
 *                                  raw bits: no quieting). A NaN, equal values
 *                                  and both zeros give the second (IA-32 minss,
 *                                  maxss). Every guest, no fminMax.
 *   BEHAVIOR_MINMAX_PROPAGATE_NAN  fminMax, then the guest's NaN rule:
 *                                  RISC-V (DN = 1): a NaN operand gives the
 *                                  canonical NaN.
 *                                  ARM (DN = 0): a NaN operand gives the first
 *                                  signaling NaN, else the first NaN, quieted.
 *   BEHAVIOR_MINMAX_NUMBER         fminMax alone for RISC-V (the minimumNumber
 *                                  rule is the RISC-V guest's). ARM: the FMINNM
 *                                  rule of the interpreter, where a quiet NaN
 *                                  with a number gives the number (the hardware
 *                                  result), and a signaling NaN, or two NaN,
 *                                  give the ARM NaN of the row above.
 *   IA-32 with PROPAGATE_NAN or NUMBER is refused.
 *
 * Class (OP_FLOAT_CLASSIFY) of a scalar of 32 or 64 bits: one fclass of the
 * operand (RISC-V Unprivileged specification, FCLASS), which is the mask of
 * SemanticFloat::classify bit for bit: -inf 0x001, -normal 0x002, -subnormal
 * 0x004, -0 0x008, +0 0x010, +subnormal 0x020, +normal 0x040, +inf 0x080,
 * signaling NaN 0x100, quiet NaN 0x200. The result is an integer of 32 or 64
 * bits. The operand is loaded with flw or fld (NaN boxed), never fmv.d.x.
 *
 * The ARM NaN choice is the interpreter's NAN_SIGNALING_FIRST rule, and the
 * selection moves the bits through the integer scratch, so a float never
 * leaves its width (f32 uses fmv.x.w and fmv.w.x only).
 *
 * Coverage of the IR operations (any other operation is refused by the driver):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_MINIMUM OP_FLOAT_MAXIMUM  DONE   f32, f64 (scalar); the three behaviors
 *   OP_FLOAT_CLASSIFY                  DONE   integer result of 32 or 64 bits;
 *                                             an f32 or f64 operand
 *
 * Register contract of the group: f0, f1 are the operands and f2 the result;
 * a0, a1 the scratch of the constant operands; t0-t3 the flags and the classes
 * of the NaN selection; t6 the quiet bit of the ARM choice. Nothing is kept
 * between IR instructions.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "RV64BlockLowering.h"

namespace {

// The fclass bits of the NaN selection: a signaling NaN (bit 8), a quiet NaN
// (bit 9), and either one
const uint32 CLASS_SIGNALING = 0x100;
const uint32 CLASS_QUIET = 0x200;
const uint32 CLASS_NAN = 0x300;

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

rv64::FpFormat fmtOf(uint bits)
{
    return (bits == 64) ? rv64::FMT_D : rv64::FMT_S;
}

// The quiet bit of a NaN of the width (the most significant significand bit)
uint64 quietBitOf(uint bits)
{
    return (bits == 64) ? ((uint64)1 << 51) : ((uint64)1 << 22);
}

// The canonical NaN of the width: positive, quiet, zero payload (RISC-V)
uint64 canonicalNanOf(uint bits)
{
    return (bits == 64) ? (uint64)0x7ff8000000000000 : (uint64)0x7fc00000;
}

/*
 * The RISC-V NaN rule of PROPAGATE_NAN after fminMax wrote f2: a NaN operand
 * gives the canonical NaN (the default NaN of FPCR.DN = 1). Clobbers t0-t3
 * and t6 when a NaN is chosen.
 */
void emitRiscvCanonicalNan(rv64::RV64Emitter& e, uint bits)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::Label done = e.newLabel();
    e.fclass(fmt, rv64::T2, rv64::F0);
    e.fclass(fmt, rv64::T3, rv64::F1);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T2, rv64::T3);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, CLASS_NAN);
    e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, done);
    e.moveImmediate(rv64::T1, canonicalNanOf(bits), rv64::T6);
    e.fmvFromInt(fmt, rv64::F2, rv64::T1);
    e.bind(done);
}

/*
 * The ARM NaN rule after fminMax wrote f2 (the interpreter's NAN_SIGNALING_FIRST
 * with the minimum and maximum of FPCR.DN = 0): the first signaling NaN in
 * source order, else the first NaN, quieted by the quiet bit. For PROPAGATE_NAN
 * any NaN operand selects. For the number rule (FMINNM) the hardware result
 * stands, except when a signaling NaN is an operand or both operands are NaN
 * (the quiet NaN with a number gives the number). Clobbers t0-t3 and t6, and
 * f2 when a NaN is chosen.
 */
void emitArmNan(rv64::RV64Emitter& e, uint bits, bool isNumber)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::Label done = e.newLabel();
    const rv64::Label pickFirst = e.newLabel();
    const rv64::Label pickSecond = e.newLabel();
    const rv64::Label merge = e.newLabel();
    e.fclass(fmt, rv64::T2, rv64::F0);
    e.fclass(fmt, rv64::T3, rv64::F1);
    if (isNumber)
    {
        // t0 = both operands are NaN, t1 = a signaling NaN is an operand
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_NAN);
        e.op(rv64::RegOp::SLTU, rv64::T0, rv64::ZERO, rv64::T0);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T3, CLASS_NAN);
        e.op(rv64::RegOp::SLTU, rv64::T1, rv64::ZERO, rv64::T1);
        e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
        e.op(rv64::RegOp::OR, rv64::T1, rv64::T2, rv64::T3);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T1, CLASS_SIGNALING);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, done);
    } else
    {
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T2, rv64::T3);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, CLASS_NAN);
        e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, done);
    }

    // The first signaling NaN, else the first NaN (operand 0 before operand 1)
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_SIGNALING);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickFirst);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T3, CLASS_SIGNALING);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickSecond);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_QUIET);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickFirst);
    e.j(pickSecond);

    e.bind(pickFirst);
    e.fmvToInt(fmt, rv64::T0, rv64::F0);
    e.j(merge);
    e.bind(pickSecond);
    e.fmvToInt(fmt, rv64::T0, rv64::F1);

    e.bind(merge);
    e.moveImmediate(rv64::T1, quietBitOf(bits), rv64::T6);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
    e.fmvFromInt(fmt, rv64::F2, rv64::T0);
    e.bind(done);
}

} // namespace

namespace rv64lowering {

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

} // namespace rv64lowering

bool RV64BlockLowering::lowerFloatRules(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedFloatRules(operation, instruction.getType()))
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
        loadOperandFp(source, rv64::F0, bits, rv64::A0);
        m_emitter.fclass(fmtOf(bits), rv64::T0, rv64::F0);
        storeDestination(rv64::T0, classBits(destination.getType()));
        return true;
    }

    // The minimum and the maximum of two scalars of the width of the operation
    const uint bits = scalarFloatBits(instruction.getType());
    const rv64::FpFormat fmt = fmtOf(bits);
    if (scalarFloatBits(destination.getType()) != bits)
        fail("the destination is not of the width of the operation");
    if ((scalarFloatBits(instruction.getSource(0).getType()) != bits) ||
        (scalarFloatBits(instruction.getSource(1).getType()) != bits))
        fail("a source is not of the width of the destination");

    const bool isMaximum = (operation == SemanticOperation::OP_FLOAT_MAXIMUM);
    const SemanticOperation::Behavior behavior = instruction.getBehavior();
    const GuestFloatRules rules =
            getGuestFloatRules(getBlock().getArchitecture());
    loadOperandFp(instruction.getSource(0), rv64::F0, bits, rv64::A0);
    loadOperandFp(instruction.getSource(1), rv64::F1, bits, rv64::A1);

    if (behavior == SemanticOperation::BEHAVIOR_MINMAX_SECOND)
    {
        // The IA-32 rule: minimum a < b ? a : b, maximum a > b ? a : b, on the
        // raw bits (an unordered compare is false, so the second is taken)
        if (isMaximum)
            m_emitter.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
        else
            m_emitter.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
        const rv64::Label second = m_emitter.newLabel();
        const rv64::Label done = m_emitter.newLabel();
        m_emitter.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, second);
        m_emitter.fsgnj(rv64::SgnjOp::J, fmt, rv64::F2, rv64::F0, rv64::F0);
        m_emitter.j(done);
        m_emitter.bind(second);
        m_emitter.fsgnj(rv64::SgnjOp::J, fmt, rv64::F2, rv64::F1, rv64::F1);
        m_emitter.bind(done);
        storeDestinationFp(rv64::F2, bits);
        return true;
    }

    if ((behavior != SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN) &&
        (behavior != SemanticOperation::BEHAVIOR_MINMAX_NUMBER))
        fail("this behavior of the minimum or maximum is not implemented");
    if (rules.m_nan == GuestFloatRules::NAN_IA32)
        fail("the NaN rule of this guest for the minimum and maximum is not implemented");

    // The hardware minimumNumber or maximumNumber, then the guest's NaN rule
    m_emitter.fminMax(isMaximum, fmt, rv64::F2, rv64::F0, rv64::F1);
    const bool isNumber = (behavior == SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
    if (rules.m_nan == GuestFloatRules::NAN_RISCV)
    {
        if (!isNumber)
            emitRiscvCanonicalNan(m_emitter, bits);
    } else
    {
        emitArmNan(m_emitter, bits, isNumber);
    }
    storeDestinationFp(rv64::F2, bits);
    return true;
}
