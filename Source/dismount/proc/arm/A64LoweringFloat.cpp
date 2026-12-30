/*
 * A64LoweringFloat.cpp
 *
 * The scalar floating point operations of single and double precision:
 * arithmetic, square root, sign, the fused multiply-add, the compare and the
 * select, and the select of half precision (a move of the 16 bits). The
 * operations are the A64 instructions of the same names (FADD, FSUB, FMUL,
 * FDIV, FSQRT, FABS, FNEG, FMADD, FCMP / FCMPE, FCSEL), so a result is bit
 * identical to the interpreter's for the default NaN rules of the
 * guest (the entry FPCR of the block carries the guest's NaN mode: FPCR.DN is
 * set for RISC-V by A64Lowering::getEntryFpcr). The vector floats and the
 * conversions are the other groups'.
 *
 * NaN policy of the IA-32 and AMD64 guests: an invalid operation gives the
 * negative quiet NaN (0xFFF8000000000000, 0xFFC00000), and a NaN operand
 * propagates with the first operand taking precedence (quieted). The A64
 * default NaN is positive and, with FPCR.DN = 0, a pair of NaN operands gives
 * the larger significand. For ADD, SUB, MUL, DIV and SQRT the result is made
 * exact here, in one of two ways (the feature set, see A64Lowering::setFeatures):
 *   FEAT_AFP  The entry FPCR sets AH (A64Lowering::getEntryFpcr), which gives
 *             the negative default NaN in hardware. Only the first operand
 *             is selected here: a quiet copy of v0 (a + a) is taken when v0
 *             is a NaN.
 *   software  Without FEAT_AFP, the NaN flags of the operands are taken with
 *             cset and the result is the default NaN when it is a NaN and no
 *             operand is one; the first operand is selected as above.
 *             A square root needs no first operand copy (the hardware quiets
 *             its NaN operand as the x86 one).
 * FMA and the other operations keep the A64 rule (their tests compare the NaN
 * class). See emitX86NanBefore() and emitX86NanAfter().
 *
 * Rounding: ROUND_DYNAMIC uses the FPCR of the block as it is. A static mode
 * (nearest even, toward +infinity, -infinity, zero) brackets the one FP
 * operation with beginStaticRounding() / endStaticRounding(); the operands are
 * loaded before and the result stored after the bracket, because the bracket
 * uses x16 and x17 and a slot access uses x17. Nearest away and round to odd
 * have no FPCR field and are refused. The sign operations (ABS, NEG) are exact
 * and never change the FPCR.
 *
 * Compare: the flags of FCMP are unordered NZCV 0011, equal 0110, less 1000,
 * greater 0010. Each condition is one flag test of cset, or the or of two
 * (the unordered relation joined with the relation test, as for
 * COND_FLOAT_UNORDERED_OR_LESS):
 *
 *   Condition                       cset                  unordered?
 *   ------------------------------  --------------------  ----------
 *   COND_FLOAT_ORDERED              VC                    false
 *   COND_FLOAT_UNORDERED            VS                    true
 *   COND_FLOAT_EQUAL                EQ                    false
 *   COND_FLOAT_NOT_EQUAL            NE                    true
 *   COND_FLOAT_LESS                 MI                    false
 *   COND_FLOAT_LESS_EQUAL           LS                    false
 *   COND_FLOAT_GREATER              GT                    false
 *   COND_FLOAT_GREATER_EQUAL        GE                    false
 *   COND_FLOAT_UNORDERED_OR_EQUAL   VS | EQ               true
 *   COND_FLOAT_UNORDERED_OR_LESS    VS | MI               true
 *   COND_FLOAT_UNORDERED_OR_LE      VS | LS               true
 *
 * The signaling form (FCMPE) is the one the interpreter takes: the behavior
 * BEHAVIOR_COMPARE_SIGNALING or BEHAVIOR_COMPARE_QUIET decides, else every
 * condition but the quiet ones (ORDERED, UNORDERED, EQUAL, NOT_EQUAL and
 * UNORDERED_OR_EQUAL) signals. The boolean is the same either way.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD SUBTRACT MULTIPLY     DONE   f32, f64; fadd fsub fmul; static rounding; x86 NaN
 *   OP_FLOAT_DIVIDE                    DONE   f32, f64; fdiv; static rounding; x86 NaN
 *   OP_FLOAT_SQUARE_ROOT               DONE   f32, f64; fsqrt; static rounding; x86 NaN
 *   OP_FLOAT_ABSOLUTE OP_FLOAT_NEGATE  DONE   f32, f64; fabs, fneg (exact)
 *   OP_FLOAT_MULTIPLY_ADD              DONE   f32, f64; fmadd, one rounding; static rounding
 *   OP_COMPARE (float)                 DONE   f32, f64; the 11 COND_FLOAT_* conditions, ALWAYS, NEVER
 *   OP_SELECT (float)                  DONE   f32, f64; cmp #0 + fcsel (a constant condition is folded)
 *   OP_SELECT (half)                   DONE   f16 only: the 16 bits, ldrh + cmp #0 + csel + strh (no NaN rule)
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: v0, v1, v2 are the operands and the result,
 * x9, x10, x11 the scratch of the constants and the condition (loadOperandFp
 * and loadOperand); x16 and x17 only inside the rounding bracket and the slot
 * accesses (see A64BlockLowering.h). Nothing is kept between IR instructions.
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

// A scalar float of half precision (its select is lowered as the 16 bits)
bool isHalfFloat(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_FLOAT) && !type.isVector() &&
           !type.isScalable() && (type.getFloatFormat() == SemanticType::FLOAT_HALF);
}

bool isSameFloat(const SemanticOperand& operand, uint bits)
{
    return scalarFloatBits(operand.getType()) == bits;
}

a64::FpType fpTypeOf(uint bits)
{
    return (bits == 64) ? a64::FpType::D64 : a64::FpType::S32;
}

// The conditions which don't signal for a quiet NaN (the interpreter's table)
bool isQuietCondition(SemanticOperation::Condition condition)
{
    return (condition == SemanticOperation::COND_FLOAT_ORDERED) ||
           (condition == SemanticOperation::COND_FLOAT_UNORDERED) ||
           (condition == SemanticOperation::COND_FLOAT_EQUAL) ||
           (condition == SemanticOperation::COND_FLOAT_NOT_EQUAL) ||
           (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL);
}

// The cset conditions of a float compare: 'first', or 'first' or 'second'
// when isOr. Return false for a condition which is not a float compare
bool floatCondition(SemanticOperation::Condition condition, a64::Cond& first,
                    a64::Cond& second, bool& isOr)
{
    isOr = false;
    second = a64::Cond::AL;
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:          first = a64::Cond::VC; break;
    case SemanticOperation::COND_FLOAT_UNORDERED:        first = a64::Cond::VS; break;
    case SemanticOperation::COND_FLOAT_EQUAL:            first = a64::Cond::EQ; break;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:        first = a64::Cond::NE; break;
    case SemanticOperation::COND_FLOAT_LESS:             first = a64::Cond::MI; break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:       first = a64::Cond::LS; break;
    case SemanticOperation::COND_FLOAT_GREATER:          first = a64::Cond::GT; break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:    first = a64::Cond::GE; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        first = a64::Cond::VS; second = a64::Cond::EQ; isOr = true; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        first = a64::Cond::VS; second = a64::Cond::MI; isOr = true; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        first = a64::Cond::VS; second = a64::Cond::LS; isOr = true; break;
    default:
        return false;
    }
    return true;
}

// Is the guest an IA-32 or an AMD64 one (the x86 NaN policy of the file comment)
bool isX86Guest(OpcodeSubsystems::DisassemblerType guest)
{
    return (guest == OpcodeSubsystems::DISASSEMBLER_INTEL_32) ||
           (guest == OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

/*
 * The x86 NaN policy around an arithmetic operation (see the file comment).
 * The operands are in v0 (first) and v1 (second), the result is in v0, and
 * the scratch are x10 (first operand NaN), x11 (second operand NaN), x12, x13
 * (the software policy) and x14 (the default NaN), v2 (the quiet first operand)
 * and v3 (the default NaN). Nothing is kept after the operation. The 'before'
 * part is emitted before the operation and the 'after' part after it, outside
 * a static rounding bracket. Nothing is emitted for a square root under
 * FEAT_AFP: the hardware gives both results.
 *
 * The flags of fcmp are unordered (VS) for a NaN operand, and FP arithmetic
 * doesn't change NZCV, so the flags of the 'before' part are not needed after
 * the operation.
 */
void emitX86NanBefore(a64::A64Emitter& e, a64::FpType type, bool isBinary,
                      bool isSoftware)
{
    if (!isBinary && !isSoftware)
        return;
    e.fcmp(type, 0, 0, false);
    e.cset(a64::Width::W, a64::X10, a64::Cond::VS);
    if (isBinary)
    {
        if (isSoftware)
        {
            e.fcmp(type, 1, 1, false);
            e.cset(a64::Width::W, a64::X11, a64::Cond::VS);
        }
        // v2 = the first operand quieted (a + a is the quiet form of a NaN a)
        e.fpArith(a64::FpOp2::FADD, type, 2, 0, 0);
    }
}

void emitX86NanAfter(a64::A64Emitter& e, a64::FpType type, uint bits,
                     bool isBinary, bool isSoftware)
{
    if (!isBinary && !isSoftware)
        return;
    if (isSoftware)
    {
        // x12 = a NaN from operands that are not NaNs (an invalid operation):
        // it is replaced by the x86 default NaN, negative and quiet
        const a64::Width width = (bits == 64) ? a64::Width::X : a64::Width::W;
        e.fcmp(type, 0, 0, false);
        e.cset(a64::Width::W, a64::X12, a64::Cond::VS);
        if (isBinary)
            e.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X13, a64::X10, a64::X11);
        e.logicReg(a64::LogicOp::BIC, a64::Width::W, a64::X12, a64::X12,
                   isBinary ? a64::X13 : a64::X10);
        e.moveImmediate(width, a64::X14, (bits == 64) ? 0xFFF8000000000000ULL : 0xFFC00000ULL);
        e.fmovFromGp(width, type, 3, a64::X14);
        e.cmpImm(a64::Width::W, a64::X12, 0);
        e.fcsel(type, 0, 3, 0, a64::Cond::NE);
    }
    if (isBinary)
    {
        // A first operand NaN is the quiet copy of it (v2), which wins over all
        e.cmpImm(a64::Width::W, a64::X10, 0);
        e.fcsel(type, 0, 2, 0, a64::Cond::NE);
    }
}

// The FP operation of a two source arithmetic operation
bool binaryArithmetic(SemanticOperation::Operation operation, a64::FpOp2& op)
{
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:      op = a64::FpOp2::FADD; return true;
    case SemanticOperation::OP_FLOAT_SUBTRACT: op = a64::FpOp2::FSUB; return true;
    case SemanticOperation::OP_FLOAT_MULTIPLY: op = a64::FpOp2::FMUL; return true;
    case SemanticOperation::OP_FLOAT_DIVIDE:   op = a64::FpOp2::FDIV; return true;
    default: return false;
    }
}

} // namespace

namespace a64lowering {

bool isSupportedFloat(SemanticOperation::Operation operation,
                      const SemanticType& type)
{
    // A half precision float is only selected: the arithmetic is refused
    if (isHalfFloat(type))
        return operation == SemanticOperation::OP_SELECT;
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

} // namespace a64lowering

bool BlockLowering::lowerFloat(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedFloat(operation, instruction.getType()))
        return false;

    if (isHalfFloat(instruction.getType()))
    {
        // d = s0 ? s1 : s2 on the 16 bits: a pure bit selection, so the values are
        // loaded as integers (ldrh) and the result is stored as 16 bits (strh)
        const SemanticOperand& condition = instruction.getSource(0);
        const SemanticOperand& first = instruction.getSource(1);
        const SemanticOperand& second = instruction.getSource(2);
        if (condition.getType().getTotalBits() != 1)
            fail("the condition of a float select is a boolean");
        if (!isHalfFloat(instruction.getDestination().getType()) ||
            !isHalfFloat(first.getType()) || !isHalfFloat(second.getType()))
            fail("a value of the half precision select is not a half precision float");

        if (isConstant(condition))
        {
            loadOperand((getConstant(condition, 1) != 0) ? first : second, 9, 16);
        } else
        {
            loadOperand(condition, 9, 1);
            loadOperand(first, 10, 16);
            loadOperand(second, 11, 16);
            m_emitter.cmpImm(a64::Width::W, a64::X9, 0);
            m_emitter.csel(a64::Width::W, a64::X9, a64::X10, a64::X11, a64::Cond::NE);
        }
        storeDestination(9, 16);
        return true;
    }

    const uint bits = scalarFloatBits(instruction.getType());
    const a64::FpType type = fpTypeOf(bits);
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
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
            m_emitter.moveImmediate(a64::Width::W, a64::X9,
                (condition == SemanticOperation::COND_ALWAYS) ? 1 : 0);
            storeDestination(9, 8);
            return true;
        }
        a64::Cond first = a64::Cond::EQ;
        a64::Cond second = a64::Cond::AL;
        bool isOr = false;
        if (!floatCondition(condition, first, second, isOr))
            fail("this condition is not a float compare");

        // The operands are loaded before the compare; the boolean is one byte
        loadOperandFp(instruction.getSource(0), 0, bits, 9);
        loadOperandFp(instruction.getSource(1), 1, bits, 10);
        const bool signaling =
            (behavior == SemanticOperation::BEHAVIOR_COMPARE_SIGNALING) ||
            ((behavior != SemanticOperation::BEHAVIOR_COMPARE_QUIET) &&
             !isQuietCondition(condition));
        m_emitter.fcmp(type, 0, 1, signaling);
        m_emitter.cset(a64::Width::W, a64::X9, first);
        if (isOr)
        {
            m_emitter.cset(a64::Width::W, a64::X10, second);
            m_emitter.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X9, a64::X9,
                               a64::X10);
        }
        storeDestination(9, 8);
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

        if (isConstant(condition))
        {
            // The chosen value only (the condition is a constant)
            loadOperandFp((getConstant(condition, 1) != 0) ? instruction.getSource(1) :
                          instruction.getSource(2), 0, bits, 9);
        } else
        {
            loadOperand(condition, 9, 1);
            loadOperandFp(instruction.getSource(1), 0, bits, 10);
            loadOperandFp(instruction.getSource(2), 1, bits, 11);
            m_emitter.cmpImm(a64::Width::W, a64::X9, 0);
            m_emitter.fcsel(type, 0, 0, 1, a64::Cond::NE);
        }
        storeDestinationFp(0, bits);
        return true;
    }

    // The arithmetic: the sources are the operands, v0 to v2, loaded before any
    // rounding bracket
    if (behavior != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of the float operation is not implemented");
    if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
        (mode == SemanticOperation::ROUND_TO_ODD))
        fail("the rounding mode has no FPCR RMode field");
    if ((scalarFloatBits(destination.getType()) != bits))
        fail("the destination is not of the width of the operation");

    const bool isMultiplyAdd = (operation == SemanticOperation::OP_FLOAT_MULTIPLY_ADD);
    a64::FpOp2 binary = a64::FpOp2::FADD;
    const bool isBinary = binaryArithmetic(operation, binary);
    const uint sources = isMultiplyAdd ? 3 : (isBinary ? 2 : 1);
    for (uint s = 0; s < sources; s++)
    {
        if (!isSameFloat(instruction.getSource(s), bits))
            fail("a source is not of the width of the destination");
    }
    for (uint s = 0; s < sources; s++)
        loadOperandFp(instruction.getSource(s), s, bits, 9 + s);

    // The x86 NaN policy (the file comment) of the operations which can make
    // a NaN from non-NaN operands; FEAT_AFP selects the hardware default NaN
    const bool isX86 = isX86Guest(getBlock().getArchitecture());
    const bool isSquareRoot = (operation == SemanticOperation::OP_FLOAT_SQUARE_ROOT);
    const bool isNanPolicy = isX86 && (isBinary || isSquareRoot);
    const bool isSoftwareNan = !m_features.has(ArmFeatures::FEAT_AFP);
    if (isNanPolicy && ((instruction.getAttributes() &
            (SemanticInstruction::ATTRIBUTE_FLOAT_DEFAULT_NAN |
             SemanticInstruction::ATTRIBUTE_FLOAT_STANDARD)) != 0))
        fail("the NaN mode of the instruction is not the x86 one");
    if (isNanPolicy)
        emitX86NanBefore(m_emitter, type, isBinary, isSoftwareNan);

    // The operations which round take the mode; a static one is the bracket
    const bool isRounding = (operation != SemanticOperation::OP_FLOAT_ABSOLUTE) &&
                            (operation != SemanticOperation::OP_FLOAT_NEGATE);
    const bool isBracketed = isRounding && (mode != SemanticOperation::ROUND_DYNAMIC);
    if (isBracketed)
        beginStaticRounding(mode);
    if (isBinary)
        m_emitter.fpArith(binary, type, 0, 0, 1);
    else if (isMultiplyAdd)
        m_emitter.fpFused(a64::FpOp3::FMADD, type, 0, 0, 1, 2);
    else if (isSquareRoot)
        m_emitter.fpUnary(a64::FpOp1::FSQRT, type, 0, 0);
    else if (operation == SemanticOperation::OP_FLOAT_ABSOLUTE)
        m_emitter.fpUnary(a64::FpOp1::FABS, type, 0, 0);
    else
        m_emitter.fpUnary(a64::FpOp1::FNEG, type, 0, 0);
    if (isBracketed)
        endStaticRounding();
    if (isNanPolicy)
        emitX86NanAfter(m_emitter, type, bits, isBinary, isSoftwareNan);
    storeDestinationFp(0, bits);
    return true;
}
