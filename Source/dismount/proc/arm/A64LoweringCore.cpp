/*
 * A64LoweringCore.cpp
 *
 * The core group of the A64 lowering: NOP, HINT, LABEL, the branches, calls,
 * returns, traps and helpers. isSupportedCore() is its coverage table and
 * lowerCore() its lowering. getRoundingField() gives the RMode field of a
 * rounding mode for the rounding brackets of A64BlockLowering.cpp.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/os/processorFeatures.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/proc/arm/A64TargetArchitecture.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "A64BlockLowering.h"

namespace {

// The exit reason of a trap or a helper, which the exit stores as 32 bits
uint exitReason(uint64 reason)
{
    if ((reason >> 32) != 0)
        XSTL_THROW(cException,
                   cString("A64 lowering: the number doesn't fit the exit "
                           "reason").getBuffer(),
                   EXCEPTION_FAILED);
    return (uint)reason;
}

} // namespace

namespace a64lowering {

bool isSupportedCore(SemanticOperation::Operation operation, const SemanticType&)
{
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_LABEL:
    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_CONDITIONAL:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
    case SemanticOperation::OP_TRAP:
    case SemanticOperation::OP_HELPER:
        return true;
    default:
        return false;
    }
}

uint getRoundingField(SemanticOperation::RoundingMode mode)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_NEAREST_EVEN:
        return 0;
    case SemanticOperation::ROUND_TOWARD_POSITIVE:
        return 1;
    case SemanticOperation::ROUND_TOWARD_NEGATIVE:
        return 2;
    case SemanticOperation::ROUND_TOWARD_ZERO:
        return 3;
    default:
        XSTL_THROW(cException,
                   cString("A64 lowering: the rounding mode has no FPCR "
                           "RMode field").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

} // namespace a64lowering

bool BlockLowering::lowerCore(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_LABEL:
        return true;

    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
        {
            const SemanticOperand& target = instruction.getSource(0);
            if (target.getKind() == SemanticOperand::KIND_LABEL)
            {
                if (operation != SemanticOperation::OP_BRANCH)
                    fail("only a branch can go to a label of the block");
                m_emitter.b(getLocalEmitterLabel(getLocalLabel(target)));
                return true;
            }
            // A constant is a plain jump (a call writes its return address in the IR)
            if (isConstant(target))
            {
                emitJump((uint64)target.getValue());
                m_leaves = true;
                return true;
            }
            uint reason = SemanticExit::EXIT_BRANCH;
            if (operation == SemanticOperation::OP_CALL)
                reason = SemanticExit::EXIT_CALL;
            else if (operation == SemanticOperation::OP_RETURN)
                reason = SemanticExit::EXIT_RETURN;
            loadOperand(target, 9, target.getType().getTotalBits());
            emitExit(9, reason);
            m_leaves = true;
            return true;
        }

    case SemanticOperation::OP_BRANCH_CONDITIONAL:
        {
            const SemanticOperand& condition = instruction.getSource(0);
            const SemanticOperand& target = instruction.getSource(1);
            const bool isLabel = (target.getKind() == SemanticOperand::KIND_LABEL);
            if (!isLabel && !isConstant(target))
                fail("a conditional branch to a register is not implemented");
            if (isConstant(condition))
            {
                if (getConstant(condition, 1) != 0)
                {
                    if (isLabel)
                        m_emitter.b(getLocalEmitterLabel(getLocalLabel(target)));
                    else
                        emitJump((uint64)target.getValue());
                }
                return true;
            }
            // A compare fused with this branch: its flags are the condition
            if (emitFusedBranch(target))
                return true;
            loadOperand(condition, 9, 1);
            if (isLabel)
                m_emitter.cbnz(a64::Width::W, a64::X9,
                               getLocalEmitterLabel(getLocalLabel(target)));
            else
                emitJumpIf(9, 1, true, (uint64)target.getValue());
            return true;
        }

    case SemanticOperation::OP_TRAP:
        {
            const SemanticOperand& number = instruction.getSource(0);
            if (!isConstant(number))
                fail("the trap number is not a constant");
            // The program counter of a trap is the trapping instruction
            const uint64 reason = (uint64)SemanticExit::EXIT_TRAP |
                ((uint64)instruction.getKind() << SemanticExit::EXIT_TRAP_KIND_SHIFT) |
                ((uint64)number.getValue() << SemanticExit::EXIT_TRAP_NUMBER_SHIFT);
            emitExitConstant(getGuestAddress(), exitReason(reason));
            m_leaves = true;
            return true;
        }

    case SemanticOperation::OP_HELPER:
        {
            const SemanticOperand& number = instruction.getSource(0);
            if (!isConstant(number))
                fail("the helper number is not a constant");
            if ((instruction.getDestination().getKind() != SemanticOperand::KIND_NONE) ||
                (instruction.getSource(1).getKind() != SemanticOperand::KIND_NONE) ||
                (instruction.getSource(2).getKind() != SemanticOperand::KIND_NONE))
            {
                fail("a helper with operands is not implemented");
            }
            // The guest instruction of the helper: it must end after the helper
            const cList<SemanticBlock::GuestInstruction>& guests =
                                            getBlock().getGuestInstructions();
            const SemanticBlock::GuestInstruction* current = NULL;
            uint end = getBlock().getInstructions().length();
            for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
                 g != guests.end(); g++)
            {
                if ((*g).m_firstInstruction <= getIndex())
                    current = &(*g);
                else if ((*g).m_firstInstruction < end)
                    end = (*g).m_firstInstruction;
            }
            if (current == NULL)
                fail("the helper is not inside a guest instruction");
            const cList<SemanticInstruction>& instructions = getBlock().getInstructions();
            uint position = 0;
            for (cList<SemanticInstruction>::iterator i = instructions.begin();
                 i != instructions.end(); i++, position++)
            {
                const SemanticOperation::Operation after = (*i).getOperation();
                if ((position > getIndex()) && (position < end) &&
                    (after != SemanticOperation::OP_NOP) &&
                    (after != SemanticOperation::OP_LABEL))
                {
                    fail("a helper must end its guest instruction");
                }
            }
            // The exit resumes at the next guest instruction
            const uint64 resume = current->m_address.getAddress() + current->m_size;
            const uint64 reason = (uint64)SemanticExit::EXIT_HELPER |
                ((uint64)number.getValue() << SemanticExit::EXIT_HELPER_NUMBER_SHIFT);
            emitExitConstant(resume, exitReason(reason));
            m_leaves = true;
            return true;
        }

    default:
        return false;
    }
}
