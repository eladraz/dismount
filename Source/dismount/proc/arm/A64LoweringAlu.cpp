/*
 * A64LoweringAlu.cpp
 *
 * The ALU operations of integers of 8 to 64 bits: add, subtract, logic,
 * multiply, shifts, rotates, compare and select. The logic operations, the
 * compares and the selects also take booleans (1 bit, a byte in the slot).
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by lowerOperation() with "the operation is not implemented"):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ADD                             DONE   8..64; add imm12 (shifted 12) for a constant
 *   OP_SUBTRACT                        DONE   8..64; sub imm12 (shifted 12) for a constant
 *   OP_AND OP_OR OP_XOR                DONE   1..64; logic immediate for an encodable constant
 *   OP_NOT                             DONE   1..64; eor #1 for a boolean, orn with ZR otherwise
 *   OP_NEGATE                          DONE   8..64; neg
 *   OP_AND_NOT                         DONE   8..64; bic (~s0 & s1 is s1 & ~s0)
 *   OP_MULTIPLY                        DONE   8..64; madd with ZR (the low half)
 *   OP_MULTIPLY_HIGH_SIGNED            DONE   8..64; smulh; 8, 16, 32 by smull and asr
 *   OP_MULTIPLY_HIGH_UNSIGNED          DONE   8..64; umulh; 8, 16, 32 by umull and lsr
 *   OP_SHIFT_LEFT                      DONE   8..64; count >= width gives 0 (lslv + csel)
 *   OP_SHIFT_RIGHT_LOGICAL             DONE   8..64; count >= width gives 0 (lsrv + csel)
 *   OP_SHIFT_RIGHT_ARITHMETIC          DONE   8..64; count >= width gives the sign (clamped)
 *   OP_ROTATE_LEFT OP_ROTATE_RIGHT     DONE   8..64; count modulo the width; 32, 64 by rorv/extr,
 *                                              8, 16 by shifts and orr
 *   OP_COMPARE                         DONE   integer operands 1..64; the 10 integer conditions,
 *                                              ALWAYS and NEVER; cmp + cset (AMD64 widths), or
 *                                              cmp + b.cond when the branch after it is its only
 *                                              reader (planCompareBranches)
 *   OP_SELECT                          DONE   integer values 1..64; cmp #0 + csel (a constant
 *                                              condition is folded)
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: x9 is the first operand and the result, x10 the
 * second operand (or the count), x11 and x12 temporaries. x16 and x17 are used only
 * by loadOperand (MODULE_RELATIVE constants and slot offsets). Nothing is kept
 * between IR instructions.
 *
 * Widths: the operations on 8, 16 and 32 bits are done in W registers, the 64 bit
 * ones in X registers. The operands are loaded zero extended to the width, and the
 * result is stored at the width of the destination (a boolean is one byte).
 * Flags are neither read nor written.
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

// The bits of a scalar integer of 1, 8, 16, 32 or 64 bits, 0 for the other types
uint scalarIntegerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

// True for a constant of the guest (a MODULE_RELATIVE constant is an address)
bool isPlainConstant(const SemanticOperand& operand)
{
    return ((operand.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
            (operand.getKind() == SemanticOperand::KIND_GUEST_ADDRESS)) &&
           !operand.isModuleRelative();
}

} // namespace

namespace a64lowering {
namespace alu {

// Sign extends the low 1, 8 or 16 bits of a register to 32 bits. A boolean is
// its bit 0, and the bit 0 set is -1 (the interpreter's sign extension). The 32
// and 64 bit values are already in their register
void extendSigned(a64::A64Emitter& emitter, uint bits, a64::Reg reg)
{
    switch (bits)
    {
    case 1:  emitter.sbfx(a64::Width::W, reg, reg, 0, 1); break;
    case 8:  emitter.sxtb(a64::Width::W, reg, reg); break;
    case 16: emitter.sxth(a64::Width::W, reg, reg); break;
    default: break;
    }
}

} // namespace alu
} // namespace a64lowering

namespace {

// The operand of a compare, as the relation of its bits: the sign extension of
// a signed relation, the bit 0 of a boolean for the others
void normalizeCompareOperand(a64::A64Emitter& emitter, uint bits, bool isSigned,
                             a64::Reg reg)
{
    if (isSigned)
        extendSigned(emitter, bits, reg);
    else if (bits == 1)
        emitter.ubfx(a64::Width::W, reg, reg, 0, 1);
}

// The condition of an integer OP_COMPARE, and whether it is a signed relation.
// Return false for the conditions which are not an integer relation
bool integerCondition(SemanticOperation::Condition condition, a64::Cond& cond,
                      bool& isSigned)
{
    isSigned = false;
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:                  cond = a64::Cond::EQ; break;
    case SemanticOperation::COND_NOT_EQUAL:              cond = a64::Cond::NE; break;
    case SemanticOperation::COND_SIGNED_LESS:            cond = a64::Cond::LT; break;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:      cond = a64::Cond::LE; break;
    case SemanticOperation::COND_SIGNED_GREATER:         cond = a64::Cond::GT; break;
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL:   cond = a64::Cond::GE; break;
    case SemanticOperation::COND_UNSIGNED_LESS:          cond = a64::Cond::LO; break;
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:    cond = a64::Cond::LS; break;
    case SemanticOperation::COND_UNSIGNED_GREATER:       cond = a64::Cond::HI; break;
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL: cond = a64::Cond::HS; break;
    default:
        return false;
    }
    isSigned = (condition == SemanticOperation::COND_SIGNED_LESS) ||
               (condition == SemanticOperation::COND_SIGNED_LESS_EQUAL) ||
               (condition == SemanticOperation::COND_SIGNED_GREATER) ||
               (condition == SemanticOperation::COND_SIGNED_GREATER_EQUAL);
    return true;
}

// The condition which is false when 'cond' is true: the A64 conditions come in
// pairs that differ in the lowest bit (EQ/NE, HS/LO, ..., GE/LT, GT/LE)
a64::Cond invertCondition(a64::Cond cond)
{
    return (a64::Cond)((int)cond ^ 1);
}

// True when 'instruction' is a conditional branch whose condition is the temporary t
bool isBranchOn(const SemanticInstruction& instruction, uint t)
{
    if (instruction.getOperation() != SemanticOperation::OP_BRANCH_CONDITIONAL)
        return false;
    const SemanticOperand& condition = instruction.getSource(0);
    return (condition.getKind() == SemanticOperand::KIND_TEMPORARY) &&
           (condition.getIndex() == t);
}

// An add or subtract immediate: imm12, or imm12 shifted by 12 when the low
// 12 bits of the value are zero. Return false when the value has no encoding
bool encodeAddImmediate(uint64 value, uint& imm12, bool& lsl12)
{
    if (value < 4096)
    {
        imm12 = (uint)value;
        lsl12 = false;
        return true;
    }
    if (((value & 0xFFF) == 0) && ((value >> 12) < 4096))
    {
        imm12 = (uint)(value >> 12);
        lsl12 = true;
        return true;
    }
    return false;
}

} // namespace

namespace a64lowering {

bool isSupportedAlu(SemanticOperation::Operation operation,
                    const SemanticType& type)
{
    const uint bits = scalarIntegerBits(type);
    if (bits == 0)
        return false;
    switch (operation)
    {
    // The logic operations, the compares and the selects also take booleans
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        return true;
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_NEGATE:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_MULTIPLY:
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
        return bits != 1;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerAlu(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedAlu(operation, instruction.getType()))
        return false;

    // The width of the operation is the width of the operands. For a compare
    // that is the compared width (the instruction type), not the boolean result
    const uint bits = scalarIntegerBits(instruction.getType());
    const a64::Width width = registerWidth(bits);
    const SemanticOperand& destination = instruction.getDestination();
    const uint destinationBits = scalarIntegerBits(destination.getType());
    if (destinationBits == 0)
        fail("the destination is not an integer of 1, 8, 16, 32 or 64 bits");
    if ((operation != SemanticOperation::OP_COMPARE) && (destinationBits != bits))
        fail("the destination is not of the width of the operands");

    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);
    switch (operation)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    {
        loadOperand(s0, 9, bits);
        uint imm12 = 0;
        bool lsl12 = false;
        if (isPlainConstant(s1) &&
            encodeAddImmediate(getConstant(s1, bits), imm12, lsl12))
        {
            if (operation == SemanticOperation::OP_ADD)
                m_emitter.addImm(width, a64::X9, a64::X9, imm12, lsl12);
            else
                m_emitter.subImm(width, a64::X9, a64::X9, imm12, lsl12);
        } else
        {
            loadOperand(s1, 10, bits);
            if (operation == SemanticOperation::OP_ADD)
                m_emitter.addReg(width, a64::X9, a64::X9, a64::X10);
            else
                m_emitter.subReg(width, a64::X9, a64::X9, a64::X10);
        }
        break;
    }
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    {
        const a64::LogicOp logic = (operation == SemanticOperation::OP_AND) ?
                a64::LogicOp::AND : ((operation == SemanticOperation::OP_OR) ?
                a64::LogicOp::ORR : a64::LogicOp::EOR);
        loadOperand(s0, 9, bits);
        if (!(isPlainConstant(s1) &&
              m_emitter.logicImm(logic, width, a64::X9, a64::X9, getConstant(s1, bits))))
        {
            loadOperand(s1, 10, bits);
            m_emitter.logicReg(logic, width, a64::X9, a64::X9, a64::X10);
        }
        break;
    }
    case SemanticOperation::OP_NOT:
        loadOperand(s0, 9, bits);
        if (bits == 1)
        {
            // A boolean flips its only bit
            if (!m_emitter.logicImm(a64::LogicOp::EOR, width, a64::X9, a64::X9, 1))
                fail("the boolean mask has no encoding");
        } else
        {
            // ~x = ORN with ZR
            m_emitter.logicReg(a64::LogicOp::ORN, width, a64::X9, a64::ZR, a64::X9);
        }
        break;
    case SemanticOperation::OP_NEGATE:
        loadOperand(s0, 9, bits);
        m_emitter.negReg(width, a64::X9, a64::X9);
        break;
    case SemanticOperation::OP_AND_NOT:
        // d = ~s0 & s1 = s1 & ~s0: BIC with s0 as the mask (Rn = s1, Rm = s0)
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        m_emitter.logicReg(a64::LogicOp::BIC, width, a64::X10, a64::X10, a64::X9);
        // The result is in x10
        storeDestination(10, destinationBits);
        return true;
    case SemanticOperation::OP_MULTIPLY:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        m_emitter.madd(width, a64::X9, a64::X9, a64::X10, a64::ZR);
        break;
    case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
    case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
        loadOperand(s0, 9, bits);
        loadOperand(s1, 10, bits);
        emitMultiplyHigh(m_emitter, bits,
                         operation == SemanticOperation::OP_MULTIPLY_HIGH_SIGNED);
        break;
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    {
        const uint countBits = scalarIntegerBits(s1.getType());
        if (countBits == 0)
            fail("the shift count is not an integer of 1, 8, 16, 32 or 64 bits");
        loadOperand(s0, 9, bits);
        if (isPlainConstant(s1))
        {
            emitConstantShift(m_emitter, operation, bits, getConstant(s1, countBits));
        } else
        {
            loadOperand(s1, 10, countBits);
            emitVariableShift(m_emitter, operation, bits);
        }
        break;
    }
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
    {
        const bool isLeft = (operation == SemanticOperation::OP_ROTATE_LEFT);
        const uint countBits = scalarIntegerBits(s1.getType());
        if (countBits == 0)
            fail("the rotate count is not an integer of 1, 8, 16, 32 or 64 bits");
        loadOperand(s0, 9, bits);
        if (isPlainConstant(s1))
        {
            emitConstantRotate(m_emitter, bits, getConstant(s1, countBits), isLeft);
        } else
        {
            loadOperand(s1, 10, countBits);
            emitVariableRotate(m_emitter, bits, isLeft);
        }
        break;
    }
    case SemanticOperation::OP_COMPARE:
    {
        const SemanticOperation::Condition condition = instruction.getCondition();
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            m_emitter.moveImmediate(a64::Width::W, a64::X9,
                (condition == SemanticOperation::COND_ALWAYS) ? 1 : 0);
            break;
        }
        a64::Cond cond = a64::Cond::EQ;
        bool isSigned = false;
        if (!integerCondition(condition, cond, isSigned))
            fail("this condition is not an integer compare");
        // The operands are compared as their bits (the sign extended ones for a
        // signed relation); a constant is an immediate when it is below 4096 and,
        // for a signed relation, below the sign bit (so it is its own extension)
        loadOperand(s0, 9, bits);
        normalizeCompareOperand(m_emitter, bits, isSigned, a64::X9);
        const uint64 value = isPlainConstant(s1) ? getConstant(s1, bits) : 0;
        if (isPlainConstant(s1) && (value < 4096) &&
            (!isSigned || (value < ((uint64)1 << (bits - 1)))))
        {
            m_emitter.cmpImm(width, a64::X9, (uint)value);
        } else
        {
            loadOperand(s1, 10, bits);
            normalizeCompareOperand(m_emitter, bits, isSigned, a64::X10);
            m_emitter.cmpReg(width, a64::X9, a64::X10);
        }
        // A fused compare: the flags are the branch's (emitFusedBranch)
        const FusedCompare* fused = findFusedCompare(getIndex());
        if ((fused != NULL) && (fused->m_compare == getIndex()))
            return true;
        m_emitter.cset(a64::Width::W, a64::X9, cond);
        break;
    }
    case SemanticOperation::OP_SELECT:
    {
        // d = s0 ? s1 : s2, the condition is a boolean (a byte, any nonzero is true)
        if (isPlainConstant(s0))
        {
            loadOperand((getConstant(s0, 1) != 0) ? instruction.getSource(1) :
                        instruction.getSource(2), 9, bits);
            break;
        }
        loadOperand(s0, 9, 1);
        loadOperand(instruction.getSource(1), 10, bits);
        loadOperand(instruction.getSource(2), 11, bits);
        m_emitter.cmpImm(a64::Width::W, a64::X9, 0);
        m_emitter.csel(width, a64::X9, a64::X10, a64::X11, a64::Cond::NE);
        break;
    }
    default:
        return false;
    }
    storeDestination(9, destinationBits);
    return true;
}

void BlockLowering::planCompareBranches()
{
    const SemanticBlock& block = getBlock();
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    const uint length = instructions.length();
    const uint count = block.getTemporariesCount();
    if ((count == 0) || (length < 2))
        return;

    // The instructions by index, and the reads of each temporary in the block
    cArray<const SemanticInstruction*> items(length);
    cArray<uint> reads(count);
    for (uint t = 0; t < count; t++)
        reads[t] = 0;
    uint position = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, position++)
    {
        items[position] = &(*i);
        for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
        {
            const SemanticOperand& source = (*i).getSource(s);
            if ((source.getKind() == SemanticOperand::KIND_TEMPORARY) &&
                (source.getIndex() < count))
                reads[source.getIndex()]++;
        }
    }

    // Each compare is looked at with the instructions right after it: its boolean
    // is read once, by the branch (p + 1), or by a NOT or MOVE (p + 1) and the
    // branch after it (p + 2). The walk of the block is in order, so the fusion
    // is the instructions p..branch and the branch's flags are the compare's
    for (uint p = 0; p + 1 < length; p++)
    {
        const SemanticInstruction& compare = *items[p];
        if (compare.getOperation() != SemanticOperation::OP_COMPARE)
            continue;
        a64::Cond cond = a64::Cond::EQ;
        bool isSigned = false;
        if (!integerCondition(compare.getCondition(), cond, isSigned) ||
            (scalarIntegerBits(compare.getType()) == 0))
            continue;
        const SemanticOperand& result = compare.getDestination();
        if ((result.getKind() != SemanticOperand::KIND_TEMPORARY) ||
            (result.getIndex() >= count) || (reads[result.getIndex()] != 1) ||
            (scalarIntegerBits(result.getType()) != 1))
            continue;
        const uint t = result.getIndex();

        FusedCompare entry;
        entry.m_compare = p;
        entry.m_pass = FusedCompare::NONE;
        entry.m_branch = p + 1;
        entry.m_cond = cond;
        const SemanticInstruction& next = *items[p + 1];
        if (isBranchOn(next, t))
        {
            // The branch right after the compare
        } else if ((p + 2 < length) &&
                   ((next.getOperation() == SemanticOperation::OP_NOT) ||
                    (next.getOperation() == SemanticOperation::OP_MOVE)))
        {
            // The NOT or MOVE of the boolean (its own temporary, read once by the branch)
            const SemanticOperand& input = next.getSource(0);
            const SemanticOperand& output = next.getDestination();
            if ((input.getKind() != SemanticOperand::KIND_TEMPORARY) ||
                (input.getIndex() != t) ||
                (output.getKind() != SemanticOperand::KIND_TEMPORARY) ||
                (output.getIndex() >= count) || (reads[output.getIndex()] != 1) ||
                (scalarIntegerBits(output.getType()) != 1) ||
                (scalarIntegerBits(next.getType()) != 1) ||
                !isBranchOn(*items[p + 2], output.getIndex()))
                continue;
            entry.m_pass = p + 1;
            entry.m_branch = p + 2;
            if (next.getOperation() == SemanticOperation::OP_NOT)
                entry.m_cond = invertCondition(cond);
        } else
        {
            continue;
        }
        m_fusedCompares.append(entry);
        p = entry.m_branch;
    }
}

const BlockLowering::FusedCompare* BlockLowering::findFusedCompare(uint position) const
{
    for (uint i = 0; i < m_fusedCompares.getSize(); i++)
    {
        const FusedCompare& fused = m_fusedCompares[i];
        if ((fused.m_compare == position) || (fused.m_pass == position) ||
            (fused.m_branch == position))
            return &fused;
    }
    return NULL;
}

bool BlockLowering::emitFusedBranch(const SemanticOperand& target)
{
    const FusedCompare* fused = findFusedCompare(getIndex());
    if ((fused == NULL) || (fused->m_branch != getIndex()))
        return false;
    if (target.getKind() == SemanticOperand::KIND_LABEL)
    {
        m_emitter.bcond(fused->m_cond, getLocalEmitterLabel(getLocalLabel(target)));
        return true;
    }
    // A guest address: the inverted condition skips the unconditional jump (emitJumpIf)
    const a64::Label skip = m_emitter.newLabel();
    m_emitter.bcond(invertCondition(fused->m_cond), skip);
    emitJump((uint64)target.getValue());
    m_emitter.bind(skip);
    return true;
}
