/*
 * RV64LoweringLanes.cpp
 *
 * The integer vector lanes: a vector of 64 or 128 bits with 8, 16, 32 or 64 bit
 * lanes, operated lane by lane. Each lane is loaded from its slot at its own
 * width (lbu, lhu, lwu or ld), the scalar operation is done in the registers, and
 * the result lane is stored at its width (sb, sh, sw or sd). Lane i is at byte
 * i * (lane bits / 8) of the slot, which is the little endian layout of the
 * slots. The lane operations are the scalar operations of the integer and ALU
 * groups, so the results are the scalar results: the wrapped sums, the signed
 * and unsigned minimum and maximum (Zbb min and max when the features have
 * them), the integer relations of OP_COMPARE and the bit select of OP_SELECT.
 * The mask of a compare has one bit per lane (bit i is lane i), and the mask
 * of a select is read the same way: bit i chooses the second source's lane i
 * when set, else the third source's.
 *
 * Coverage of the IR operations (an operation or form which is not covered is
 * left to the other groups, or refused by lowerOperation()):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ADD OP_SUBTRACT                 DONE   64 or 128 bits of 8..64 bit lanes; wrapped
 *   OP_NEGATE                          DONE   the same forms
 *   OP_MINIMUM_SIGNED, MAXIMUM_SIGNED  DONE   the same forms; sign extended lanes
 *   OP_MINIMUM_UNSIGNED, MAXIMUM_UNSIGNED  DONE  the same forms; zero extended lanes
 *   OP_COMPARE (integer)               DONE   the same forms; a mask destination of one bit
 *                                             per lane; the 10 integer conditions, ALWAYS, NEVER
 *   OP_SELECT (integer)                DONE   the same forms; a mask source (bit per lane)
 *   float compares, and the other      left   the float group, the wide group, or refused
 *   forms (a constant or module
 *   relative vector operand is refused
 *   with its name)
 *
 * Register contract of the group: a0 and a1 hold the lanes of the operands and
 * a0 the result; a2 is free. t0 and t1 are the temporaries of the relation, the
 * minimum and the select; t2 holds the mask of a select, and t4 the mask of a
 * compare (built lane by lane). Nothing is kept between IR instructions; t5 and
 * t6 are used only by the slot and operand loads (far offsets and constants).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

namespace {

// The lane bits of an integer vector of 64 or 128 bits with 8, 16, 32 or 64 bit
// lanes; 0 for the other types (and the scalars and the scalable vectors)
uint laneBitsOf(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable())
        return 0;
    const uint total = type.getTotalBits();
    const uint lane = type.getElementBits();
    if (((total != 64) && (total != 128)) ||
        ((lane != 8) && (lane != 16) && (lane != 32) && (lane != 64)))
        return 0;
    return lane;
}

// The width of the access of a mask of 'lanes' bits (one bit per lane)
uint maskWidthOf(uint lanes)
{
    if (lanes <= 8)
        return 8;
    if (lanes <= 16)
        return 16;
    return (lanes <= 32) ? 32 : 64;
}

// Sign extends the low 'bits' of rd to 64 bits (bits below 64)
void signExtendLane(rv64::RV64Emitter& e, uint bits, rv64::Reg rd)
{
    if (bits == 64)
        return;
    e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 64 - bits);
    e.shiftImm(rv64::ShiftOp::SRAI, rd, rd, 64 - bits);
}

// The integer relation of a condition, and whether it is a signed one. False
// for a condition which is not an integer relation (ALWAYS and NEVER included)
bool isIntegerRelation(SemanticOperation::Condition condition, bool& isSigned)
{
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:
    case SemanticOperation::COND_NOT_EQUAL:
    case SemanticOperation::COND_UNSIGNED_LESS:
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
    case SemanticOperation::COND_UNSIGNED_GREATER:
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL:
        isSigned = false;
        return true;
    case SemanticOperation::COND_SIGNED_LESS:
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:
    case SemanticOperation::COND_SIGNED_GREATER:
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL:
        isSigned = true;
        return true;
    default:
        return false;
    }
}

// t0 = (a0 <condition> a1) as 0 or 1, for the lanes already extended as the
// relation needs. LESS is slt(u) a, b; GREATER swaps the operands; the
// LESS_EQUAL and GREATER_EQUAL forms are the negation of the opposite strict one
void emitRelation(rv64::RV64Emitter& e, SemanticOperation::Condition condition,
                  bool isSigned)
{
    const rv64::RegOp slt = isSigned ? rv64::RegOp::SLT : rv64::RegOp::SLTU;
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::A1);
        e.seqz(rv64::T0, rv64::T0);
        break;
    case SemanticOperation::COND_NOT_EQUAL:
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::A0, rv64::A1);
        e.snez(rv64::T0, rv64::T0);
        break;
    case SemanticOperation::COND_SIGNED_LESS:
    case SemanticOperation::COND_UNSIGNED_LESS:
        e.op(slt, rv64::T0, rv64::A0, rv64::A1);
        break;
    case SemanticOperation::COND_SIGNED_GREATER:
    case SemanticOperation::COND_UNSIGNED_GREATER:
        e.op(slt, rv64::T0, rv64::A1, rv64::A0);
        break;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
        e.op(slt, rv64::T0, rv64::A1, rv64::A0);
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
        break;
    default:
        e.op(slt, rv64::T0, rv64::A0, rv64::A1);
        e.opImm(rv64::ImmOp::XORI, rv64::T0, rv64::T0, 1);
        break;
    }
}

} // namespace

namespace rv64lowering {

bool isSupportedLanes(SemanticOperation::Operation operation,
                      const SemanticType& type)
{
    if (laneBitsOf(type) == 0)
        return false;
    switch (operation)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_NEGATE:
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        return true;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerLanes(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedLanes(operation, instruction.getType()))
        return false;

    // The lanes of the instruction's type; a compare's operands are of this type
    // and its destination is the mask of one bit per lane
    const SemanticType& type = instruction.getType();
    const uint bits = laneBitsOf(type);
    const uint laneBytes = bits / 8;
    const uint lanes = type.getTotalBits() / bits;
    const SemanticOperand& destination = instruction.getDestination();
    const bool isCompare = (operation == SemanticOperation::OP_COMPARE);
    const bool isSelect = (operation == SemanticOperation::OP_SELECT);
    const uint destinationBits = isCompare ? lanes : type.getTotalBits();
    if (destination.getType().getTotalBits() != destinationBits)
        fail("the destination is not of the lanes of the operation");
    const uint sources = SemanticOperation::getSourcesCount(operation);
    for (uint s = 0; s < sources; s++)
    {
        const SemanticOperand& source = instruction.getSource(s);
        const bool isMask = isSelect && (s == 0);
        const uint expected = isMask ? lanes : type.getTotalBits();
        if (source.getType().getTotalBits() != expected)
            fail("a source is not of the lanes of the operation");
        if (isConstant(source) || isModuleRelative(source))
            fail("a constant or module relative vector operand is not implemented");
    }
    const uint destinationOffset = getSlotOffset(destination);

    if (isSelect)
    {
        // The mask is read once; each lane is the second source's or the third's
        loadOperand(instruction.getSource(0), rv64::T2, maskWidthOf(lanes));
        const uint first = getSlotOffset(instruction.getSource(1));
        const uint second = getSlotOffset(instruction.getSource(2));
        for (uint i = 0; i < lanes; i++)
        {
            loadSlot(rv64::A0, first + i * laneBytes, bits);
            loadSlot(rv64::A1, second + i * laneBytes, bits);
            // t0 = all ones when bit i of the mask is set, else zero
            m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::T2, i);
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, 1);
            m_emitter.neg(rv64::T0, rv64::T0);
            // a0 = a1 ^ ((a0 ^ a1) & mask): the second source where the mask is set
            m_emitter.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::A1);
            m_emitter.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
            m_emitter.op(rv64::RegOp::XOR, rv64::A0, rv64::T1, rv64::A1);
            storeSlot(rv64::A0, destinationOffset + i * laneBytes, bits);
        }
        return true;
    }

    if (isCompare)
    {
        const SemanticOperation::Condition condition = instruction.getCondition();
        const uint first = getSlotOffset(instruction.getSource(0));
        const uint second = getSlotOffset(instruction.getSource(1));
        uint64 mask = 0;
        if ((condition == SemanticOperation::COND_ALWAYS) ||
            (condition == SemanticOperation::COND_NEVER))
        {
            if (condition == SemanticOperation::COND_ALWAYS)
                mask = (lanes == 64) ? ~(uint64)0 : (((uint64)1 << lanes) - 1);
            m_emitter.moveImmediate(rv64::T4, mask);
        } else
        {
            bool isSigned = false;
            if (!isIntegerRelation(condition, isSigned))
                fail("the condition of an integer compare is not an integer relation");
            for (uint i = 0; i < lanes; i++)
            {
                loadSlot(rv64::A0, first + i * laneBytes, bits);
                loadSlot(rv64::A1, second + i * laneBytes, bits);
                if (isSigned)
                {
                    signExtendLane(m_emitter, bits, rv64::A0);
                    signExtendLane(m_emitter, bits, rv64::A1);
                }
                emitRelation(m_emitter, condition, isSigned);
                // t4 collects the bits: lane i is bit i
                if (i == 0)
                {
                    m_emitter.mv(rv64::T4, rv64::T0);
                } else
                {
                    m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::T0, rv64::T0, i);
                    m_emitter.op(rv64::RegOp::OR, rv64::T4, rv64::T4, rv64::T0);
                }
            }
        }
        storeSlot(rv64::T4, destinationOffset, maskWidthOf(lanes));
        return true;
    }

    // The arithmetic and the minimum and maximum: a lane at a time
    const bool isUnary = (operation == SemanticOperation::OP_NEGATE);
    const uint first = getSlotOffset(instruction.getSource(0));
    const uint second = isUnary ? 0 : getSlotOffset(instruction.getSource(1));
    const bool isSigned = (operation == SemanticOperation::OP_MINIMUM_SIGNED) ||
                          (operation == SemanticOperation::OP_MAXIMUM_SIGNED);
    const bool isMaximum = (operation == SemanticOperation::OP_MAXIMUM_SIGNED) ||
                           (operation == SemanticOperation::OP_MAXIMUM_UNSIGNED);
    const bool isMinMax = (operation == SemanticOperation::OP_MINIMUM_SIGNED) ||
                          (operation == SemanticOperation::OP_MAXIMUM_SIGNED) ||
                          (operation == SemanticOperation::OP_MINIMUM_UNSIGNED) ||
                          (operation == SemanticOperation::OP_MAXIMUM_UNSIGNED);
    for (uint i = 0; i < lanes; i++)
    {
        loadSlot(rv64::A0, first + i * laneBytes, bits);
        if (!isUnary)
            loadSlot(rv64::A1, second + i * laneBytes, bits);
        switch (operation)
        {
        case SemanticOperation::OP_ADD:
            m_emitter.op(rv64::RegOp::ADD, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_SUBTRACT:
            m_emitter.op(rv64::RegOp::SUB, rv64::A0, rv64::A0, rv64::A1);
            break;
        case SemanticOperation::OP_NEGATE:
            m_emitter.neg(rv64::A0, rv64::A0);
            break;
        default:
            break;
        }
        if (isMinMax)
        {
            if (isSigned)
            {
                signExtendLane(m_emitter, bits, rv64::A0);
                signExtendLane(m_emitter, bits, rv64::A1);
            }
            if (m_emitter.hasFeature(RiscvFeatures::FEAT_ZBB))
            {
                const rv64::MinMaxOp minMax = isSigned ?
                    (isMaximum ? rv64::MinMaxOp::MAX : rv64::MinMaxOp::MIN) :
                    (isMaximum ? rv64::MinMaxOp::MAXU : rv64::MinMaxOp::MINU);
                m_emitter.minMax(minMax, rv64::A0, rv64::A0, rv64::A1);
            } else
            {
                // t0 is one when the second operand is the result: a1 < a0 for a
                // minimum, a0 < a1 for a maximum. The result is a0 ^ ((a0 ^ a1) & -t0)
                const rv64::RegOp slt = isSigned ? rv64::RegOp::SLT : rv64::RegOp::SLTU;
                if (isMaximum)
                    m_emitter.op(slt, rv64::T0, rv64::A0, rv64::A1);
                else
                    m_emitter.op(slt, rv64::T0, rv64::A1, rv64::A0);
                m_emitter.neg(rv64::T0, rv64::T0);
                m_emitter.op(rv64::RegOp::XOR, rv64::T1, rv64::A0, rv64::A1);
                m_emitter.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
                m_emitter.op(rv64::RegOp::XOR, rv64::A0, rv64::A0, rv64::T1);
            }
        }
        storeSlot(rv64::A0, destinationOffset + i * laneBytes, bits);
    }
    return true;
}
