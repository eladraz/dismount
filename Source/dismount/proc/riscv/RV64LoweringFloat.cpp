/*
 * RV64LoweringFloat.cpp
 *
 * The scalar floating point operations of single and double precision:
 * arithmetic, square root, the sign operations (absolute value and negation),
 * the fused multiply-add, the compare and the select. The arithmetic is the
 * F and D instruction of the same operation with the rounding mode of the
 * instruction (the rm field), so a static mode is never written into frm and
 * ROUND_DYNAMIC is rm = DYN (frm, written at block entry only). Round to odd
 * and nearest away have no rm field for these operations and are refused, as
 * the A64 lowering refuses them. The conversions and the min, max and classify
 * operations are the other groups'.
 *
 * NaN policy (the A64 back end's, bit for bit):
 *   A RISC-V guest gets the hardware result: the canonical NaN, which is the
 *   RISC-V result.
 *   An ARM guest gets the result of the A64 hardware with FPCR.DN = 0, which
 *   the guest also gives: a NaN operand is propagated and quieted, and the
 *   default NaN is the positive canonical one. RISC-V canonicalises every NaN,
 *   so the lowering adds the selection after the operation
 *   (emitNanPropagation). The choice is the interpreter's
 *   NAN_SIGNALING_FIRST rule: the first signaling NaN operand in source order,
 *   else the first NaN operand, quieted by OR-ing the quiet bit (the payload is
 *   kept). For a fused multiply-add the order is addend, multiplicand,
 *   multiplier, and an invalid product (infinity times zero) keeps the default
 *   NaN unless the addend is a signaling NaN. The selection reads the class of
 *   each operand with fclass (bit 8 signaling, bit 9 quiet, bits 0 and 7 the
 *   infinities, bits 3 and 4 the zeros) and moves the bits through the integer
 *   scratch, so a float never leaves its width (f32 uses fmv.w.x only).
 *   An IA-32 or AMD64 guest gets the x86 policy of the A64 back end, in its
 *   software form (RISC-V has no FPCR.AH, so the FEAT_AFP path does not apply):
 *   an invalid operation gives the negative quiet NaN (0xFFC00000 and
 *   0xFFF8000000000000), and a NaN operand is propagated with the first operand
 *   taking precedence, quieted (emitX86Nan). This covers add, subtract,
 *   multiply, divide, square root and the fused multiply-add (a NaN addend
 *   is returned also when the product is infinity times zero).
 *
 * Flags: fflags are not maintained (parity with the A64 lowering). The compare
 * boolean is the same for the quiet and the signaling forms, so feq, flt and
 * fle are used for both, and the signaling distinction of the behaviour is
 * not encoded.
 *
 * Compare: the boolean of each COND_FLOAT_* condition is written into t0 from
 * feq, flt and fle (their results are 0 for an unordered operand):
 *
 *   Condition                       Boolean
 *   ------------------------------  ----------------------------------------
 *   COND_FLOAT_ORDERED              feq(a,a) & feq(b,b)
 *   COND_FLOAT_UNORDERED            not ORDERED
 *   COND_FLOAT_EQUAL                feq(a,b)
 *   COND_FLOAT_NOT_EQUAL            not feq(a,b)
 *   COND_FLOAT_LESS                 flt(a,b)
 *   COND_FLOAT_LESS_EQUAL           fle(a,b)
 *   COND_FLOAT_GREATER              flt(b,a)
 *   COND_FLOAT_GREATER_EQUAL        fle(b,a)
 *   COND_FLOAT_UNORDERED_OR_EQUAL   not (flt(a,b) or flt(b,a))
 *   COND_FLOAT_UNORDERED_OR_LESS    not (feq(a,b) or flt(b,a))
 *   COND_FLOAT_UNORDERED_OR_LESS_EQUAL  not flt(b,a)
 *
 * Coverage of the IR operations (any other operation of the target is refused
 * by the driver with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD SUBTRACT MULTIPLY     DONE   f32, f64; fadd fsub fmul; rm; NaN policy
 *   OP_FLOAT_DIVIDE                    DONE   f32, f64; fdiv; rm; NaN policy
 *   OP_FLOAT_SQUARE_ROOT               DONE   f32, f64; fsqrt; rm; NaN policy
 *   OP_FLOAT_ABSOLUTE OP_FLOAT_NEGATE  DONE   f32, f64; fsgnjx, fsgnjn (exact)
 *   OP_FLOAT_MULTIPLY_ADD              DONE   f32, f64; fmadd (one rounding); rm; NaN policy
 *   OP_COMPARE (float)                 DONE   f32, f64; the 11 COND_FLOAT_* conditions, ALWAYS, NEVER
 *   OP_SELECT (float)                  DONE   f32, f64; integer select of the bits (branch free)
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: f0, f1, f2 are the operands and f3 the
 * result of the arithmetic; a0, a1, a2 are the integer scratch of the operand
 * loads; t0, t1 the compare boolean and the select; t2, t3, t4 and a3 the
 * NaN selection; t6 the constant scratch of the NaN selection. Nothing is kept
 * between IR instructions.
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

// The fclass bits of the classes the NaN selection and the invalid product use
const uint32 CLASS_INFINITY = 0x81;     // -infinity (bit 0) and +infinity (bit 7)
const uint32 CLASS_ZERO = 0x18;         // -zero (bit 3) and +zero (bit 4)
const uint32 CLASS_SIGNALING = 0x100;   // a signaling NaN (bit 8)
const uint32 CLASS_QUIET = 0x200;       // a quiet NaN (bit 9)
const uint32 CLASS_NAN = 0x300;         // a signaling or a quiet NaN (bits 8, 9)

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

bool isSameFloat(const SemanticOperand& operand, uint bits)
{
    return scalarFloatBits(operand.getType()) == bits;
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

// The default NaN of the ARM guests: positive, quiet, zero payload
uint64 defaultNanOf(uint bits)
{
    return (bits == 64) ? (uint64)0x7FF8000000000000ULL : (uint64)0x7FC00000ULL;
}

// The default NaN of the IA-32 and AMD64 guests: negative, quiet, zero payload
uint64 x86DefaultNanOf(uint bits)
{
    return (bits == 64) ? (uint64)0xFFF8000000000000ULL : (uint64)0xFFC00000ULL;
}

// The rounding field of an operation: the mode, or DYN for ROUND_DYNAMIC
rv64::Rounding roundingOf(SemanticOperation::RoundingMode mode)
{
    if (mode == SemanticOperation::ROUND_DYNAMIC)
        return rv64::DYN;
    if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
        (mode == SemanticOperation::ROUND_TO_ODD))
        XSTL_THROW(cException,
                   cString("RV64 lowering: the rounding mode has no rm field "
                           "for this float operation").getBuffer(),
                   EXCEPTION_FAILED);
    return rv64lowering::getRoundingField(mode);
}

// The boolean of a float condition into t0 (t1 is scratch). False for a
// condition which is not a float compare
bool emitCompare(rv64::RV64Emitter& e, rv64::FpFormat fmt,
                 SemanticOperation::Condition condition)
{
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
    case SemanticOperation::COND_FLOAT_UNORDERED:
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F0);
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T1, rv64::F1, rv64::F1);
        e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_EQUAL:
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_LESS:
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
        e.fcmp(rv64::FCmpOp::FLE, fmt, rv64::T0, rv64::F0, rv64::F1);
        break;
    case SemanticOperation::COND_FLOAT_GREATER:
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
        e.fcmp(rv64::FCmpOp::FLE, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        // not (less or greater)
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F0, rv64::F1);
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T1, rv64::F1, rv64::F0);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        // not (equal or greater)
        e.fcmp(rv64::FCmpOp::FEQ, fmt, rv64::T0, rv64::F0, rv64::F1);
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T1, rv64::F1, rv64::F0);
        e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        // not greater
        e.fcmp(rv64::FCmpOp::FLT, fmt, rv64::T0, rv64::F1, rv64::F0);
        break;
    default:
        return false;
    }
    // The conditions which are negations of a test above
    if ((condition == SemanticOperation::COND_FLOAT_UNORDERED) ||
        (condition == SemanticOperation::COND_FLOAT_NOT_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL))
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
    return true;
}

} // namespace

namespace rv64lowering {

/*
 * The ARM NaN selection of an ARM guest after the hardware operation wrote f3.
 * 'count' sources are in f0..f2 (in source order) and 'order' is the order of
 * the selection.
 * 'isFused' is the multiply-add: its invalid product (infinity times zero)
 * keeps the hardware default NaN unless the addend (source 2) is a signaling
 * NaN. Clobbers t0-t4, t6 and a3.
 */
void emitNanPropagation(rv64::RV64Emitter& e, uint bits, uint count,
                        const uint* order, bool isFused)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    // The class of source s is in classes[s]
    const rv64::Reg classes[3] = { rv64::T2, rv64::T3, rv64::T4 };
    for (uint s = 0; s < count; s++)
        e.fclass(fmt, classes[s], (rv64::FReg)s);

    const rv64::Label done = e.newLabel();
    if (isFused)
    {
        // (inf * 0) or (0 * inf) in a3 (nonzero). Each class test is made a
        // boolean (snez) before the logical and: the masked bits of two operands
        // are never the same bit
        const rv64::Label cascade = e.newLabel();
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, rv64::T2, CLASS_INFINITY);
        e.snez(rv64::A3, rv64::A3);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T3, CLASS_ZERO);
        e.snez(rv64::T0, rv64::T0);
        e.op(rv64::RegOp::AND, rv64::A3, rv64::A3, rv64::T0);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_ZERO);
        e.snez(rv64::T0, rv64::T0);
        e.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::T3, CLASS_INFINITY);
        e.snez(rv64::T1, rv64::T1);
        e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
        e.op(rv64::RegOp::OR, rv64::A3, rv64::A3, rv64::T0);
        e.branch(rv64::BranchOp::BEQ, rv64::A3, rv64::ZERO, cascade);
        // The default NaN, unless the addend is a signaling NaN. It is written
        // here, not left to the operation: the result is the same NaN on every
        // guest, whatever payload the operation's NaN takes
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, rv64::T4, CLASS_SIGNALING);
        e.branch(rv64::BranchOp::BNE, rv64::A3, rv64::ZERO, cascade);
        e.moveImmediate(rv64::T0, defaultNanOf(bits), rv64::T6);
        e.fmvFromInt(fmt, rv64::F3, rv64::T0);
        e.j(done);
        e.bind(cascade);
    }

    // The first signaling NaN of the order, else the first NaN, is picked
    rv64::Label picks[3];
    for (uint k = 0; k < count; k++)
        picks[k] = e.newLabel();
    for (uint k = 0; k < count; k++)
    {
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, classes[order[k]], CLASS_SIGNALING);
        e.branch(rv64::BranchOp::BNE, rv64::A3, rv64::ZERO, picks[order[k]]);
    }
    for (uint k = 0; k < count; k++)
    {
        e.opImm(rv64::ImmOp::ANDI, rv64::A3, classes[order[k]], CLASS_QUIET);
        e.branch(rv64::BranchOp::BNE, rv64::A3, rv64::ZERO, picks[order[k]]);
    }
    // No NaN operand: the hardware result stands
    e.j(done);

    // The chosen operand, quieted, is written over the result
    const rv64::Label merge = e.newLabel();
    for (uint k = 0; k < count; k++)
    {
        e.bind(picks[k]);
        e.fmvToInt(fmt, rv64::T0, (rv64::FReg)k);
        e.j(merge);
    }
    e.bind(merge);
    e.moveImmediate(rv64::T1, quietBitOf(bits), rv64::T6);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.bind(done);
}

/*
 * The x86 NaN selection (IA-32 and AMD64) after the hardware operation wrote f3
 * from f0 and, when count is 2 or 3, f1 and f2. The first operand that is a NaN
 * (in source order) is chosen and quieted: the operands are tested first, so a
 * NaN result without a NaN operand (an invalid operation) is the negative
 * default NaN. count 3 is the fused multiply-add: a NaN addend (f2) is chosen
 * also when the product is invalid (infinity times zero). Clobbers t0-t4 and t6.
 */
void emitX86Nan(rv64::RV64Emitter& e, uint bits, uint count)
{
    const rv64::FpFormat fmt = fmtOf(bits);
    const rv64::Label pickFirst = e.newLabel();
    const rv64::Label pickSecond = e.newLabel();
    const rv64::Label pickThird = e.newLabel();
    const rv64::Label merge = e.newLabel();
    const rv64::Label done = e.newLabel();
    e.fclass(fmt, rv64::T2, rv64::F0);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_NAN);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickFirst);
    if (count >= 2)
    {
        e.fclass(fmt, rv64::T3, rv64::F1);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T3, CLASS_NAN);
        e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickSecond);
    }
    if (count == 3)
    {
        e.fclass(fmt, rv64::T4, rv64::F2);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T4, CLASS_NAN);
        e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, pickThird);
    }

    // No NaN operand: a NaN result is the invalid operation's default NaN
    e.fclass(fmt, rv64::T2, rv64::F3);
    e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T2, CLASS_NAN);
    e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, done);
    e.moveImmediate(rv64::T0, x86DefaultNanOf(bits), rv64::T6);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.j(done);

    if (count == 3)
    {
        e.bind(pickThird);
        e.fmvToInt(fmt, rv64::T0, rv64::F2);
        e.j(merge);
    }
    if (count >= 2)
    {
        e.bind(pickSecond);
        e.fmvToInt(fmt, rv64::T0, rv64::F1);
        e.j(merge);
    }
    e.bind(pickFirst);
    e.fmvToInt(fmt, rv64::T0, rv64::F0);
    e.bind(merge);
    e.moveImmediate(rv64::T1, quietBitOf(bits), rv64::T6);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
    e.fmvFromInt(fmt, rv64::F3, rv64::T0);
    e.bind(done);
}

bool isSupportedFloat(SemanticOperation::Operation operation,
                      const SemanticType& type)
{
    if (scalarFloatBits(type) == 0)
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:
    case SemanticOperation::OP_FLOAT_SUBTRACT:
    case SemanticOperation::OP_FLOAT_MULTIPLY:
    case SemanticOperation::OP_FLOAT_DIVIDE:
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
    case SemanticOperation::OP_FLOAT_ABSOLUTE:
    case SemanticOperation::OP_FLOAT_NEGATE:
    case SemanticOperation::OP_FLOAT_MULTIPLY_ADD:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        return true;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerFloat(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedFloat(operation, instruction.getType()))
        return false;

    const uint bits = scalarFloatBits(instruction.getType());
    const rv64::FpFormat fmt = fmtOf(bits);
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperation::Behavior behavior = instruction.getBehavior();

    if (operation == SemanticOperation::OP_COMPARE)
    {
        if ((behavior != SemanticOperation::BEHAVIOR_DEFAULT) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_QUIET) &&
            (behavior != SemanticOperation::BEHAVIOR_COMPARE_SIGNALING))
            fail("this behavior of the float compare is not implemented");
        if (destination.getType().getTotalBits() != 1)
            fail("the result of a float compare is a single boolean");
        if (!isSameFloat(instruction.getSource(0), bits) ||
            !isSameFloat(instruction.getSource(1), bits))
            fail("the operands of a float compare have different widths");

        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            m_emitter.moveImmediate(rv64::T0,
                (condition == SemanticOperation::COND_ALWAYS) ? 1 : 0);
            storeDestination(rv64::T0, 8);
            return true;
        }
        // The operands are loaded first (through a0 and a1 for constants)
        loadOperandFp(instruction.getSource(0), rv64::F0, bits, rv64::A0);
        loadOperandFp(instruction.getSource(1), rv64::F1, bits, rv64::A1);
        if (!emitCompare(m_emitter, fmt, condition))
            fail("this condition is not a float compare");
        storeDestination(rv64::T0, 8);
        return true;
    }

    if (operation == SemanticOperation::OP_SELECT)
    {
        const SemanticOperand& condition = instruction.getSource(0);
        if (condition.getType().getTotalBits() != 1)
            fail("the condition of a float select is a boolean");
        if ((scalarFloatBits(destination.getType()) != bits) ||
            !isSameFloat(instruction.getSource(1), bits) ||
            !isSameFloat(instruction.getSource(2), bits))
            fail("a value of the select is not of the width of the destination");

        // The bits of the chosen value: the select is exact (no NaN rule)
        if (isConstant(condition))
        {
            loadOperand((getConstant(condition, 1) != 0) ? instruction.getSource(1) :
                        instruction.getSource(2), rv64::A1, bits);
            storeDestination(rv64::A1, bits);
            return true;
        }
        // m = -c (all ones when c is set), d = b ^ ((a ^ b) & m)
        loadOperand(condition, rv64::A0, 1);
        loadOperand(instruction.getSource(1), rv64::A1, bits);
        loadOperand(instruction.getSource(2), rv64::A2, bits);
        m_emitter.neg(rv64::T0, rv64::A0);
        m_emitter.op(rv64::RegOp::XOR, rv64::T1, rv64::A1, rv64::A2);
        m_emitter.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
        m_emitter.op(rv64::RegOp::XOR, rv64::A1, rv64::A2, rv64::T1);
        storeDestination(rv64::A1, bits);
        return true;
    }

    // The arithmetic: the sources are the operands f0 to f2
    if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of the float operation is not implemented");
    if (destination.getType().getTotalBits() != bits)
        fail("the destination is not of the width of the operation");

    const bool isFused = (operation == SemanticOperation::OP_FLOAT_MULTIPLY_ADD);
    const bool isUnary = (operation == SemanticOperation::OP_FLOAT_SQUARE_ROOT) ||
                         (operation == SemanticOperation::OP_FLOAT_ABSOLUTE) ||
                         (operation == SemanticOperation::OP_FLOAT_NEGATE);
    const uint sources = isFused ? 3 : (isUnary ? 1 : 2);
    for (uint s = 0; s < sources; s++)
    {
        if (!isSameFloat(instruction.getSource(s), bits))
            fail("a source is not of the width of the destination");
        loadOperandFp(instruction.getSource(s), (rv64::FReg)s, bits,
                      (rv64::Reg)(rv64::A0 + s));
    }

    // The sign operations are exact: fsgnjx (absolute) and fsgnjn (negate)
    if ((operation == SemanticOperation::OP_FLOAT_ABSOLUTE) ||
        (operation == SemanticOperation::OP_FLOAT_NEGATE))
    {
        m_emitter.fsgnj((operation == SemanticOperation::OP_FLOAT_ABSOLUTE) ?
                            rv64::SgnjOp::JX : rv64::SgnjOp::JN,
                        fmt, rv64::F3, rv64::F0, rv64::F0);
        storeDestinationFp(rv64::F3, bits);
        return true;
    }

    const rv64::Rounding rm = roundingOf(instruction.getRoundingMode());
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:
        m_emitter.fop(rv64::FpOp2::FADD, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
        break;
    case SemanticOperation::OP_FLOAT_SUBTRACT:
        m_emitter.fop(rv64::FpOp2::FSUB, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
        break;
    case SemanticOperation::OP_FLOAT_MULTIPLY:
        m_emitter.fop(rv64::FpOp2::FMUL, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
        break;
    case SemanticOperation::OP_FLOAT_DIVIDE:
        m_emitter.fop(rv64::FpOp2::FDIV, fmt, rv64::F3, rv64::F0, rv64::F1, rm);
        break;
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
        m_emitter.fsqrt(fmt, rv64::F3, rv64::F0, rm);
        break;
    case SemanticOperation::OP_FLOAT_MULTIPLY_ADD:
        // a * b + c, one rounding
        m_emitter.fma(rv64::FmaOp::FMADD, fmt, rv64::F3, rv64::F0, rv64::F1,
                      rv64::F2, rm);
        break;
    default:
        fail("the float operation is not implemented");
    }

    // The NaN policy of the guest: RISC-V keeps the canonical NaN. The IA-32 and
    // AMD64 rule covers the add, subtract, multiply, divide, square root and
    // fused multiply-add
    const GuestFloatRules rules = getGuestFloatRules(getBlock().getArchitecture());
    if (rules.m_nan != GuestFloatRules::NAN_RISCV)
    {
        const uint order2[2] = { 0, 1 };
        const uint order3[3] = { 2, 0, 1 };   // the addend first (ARM FMADD)
        const uint order1[1] = { 0 };
        if (rules.m_nan == GuestFloatRules::NAN_IA32)
            rv64lowering::emitX86Nan(m_emitter, bits, sources);
        else if (isFused)
            rv64lowering::emitNanPropagation(m_emitter, bits, 3, order3, true);
        else if (isUnary)
            rv64lowering::emitNanPropagation(m_emitter, bits, 1, order1, false);
        else
            rv64lowering::emitNanPropagation(m_emitter, bits, 2, order2, false);
    }
    storeDestinationFp(rv64::F3, bits);
    return true;
}
