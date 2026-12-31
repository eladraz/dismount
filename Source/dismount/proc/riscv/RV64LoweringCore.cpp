/*
 * RV64LoweringCore.cpp
 *
 * The core group of the RV64 lowering: the operations without data movement
 * (NOP, HINT, LABEL), the control flow (BRANCH, BRANCH_CONDITIONAL,
 * BRANCH_INDIRECT, CALL, RETURN), the traps and helpers, the fall-through of a
 * block, and the exits. The conventions are documented in RV64Lowering.h.
 *
 * Coverage of the IR operations of this file (an operation which is not DONE
 * throws "RV64 lowering: operation <name> at guest 0x<va>: ..."):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_NOP                             DONE   nothing
 *   OP_HINT                            DONE   nothing
 *   OP_PREFETCH                        DONE   nothing (a hint, not observable by a single processor)
 *   OP_CACHE_MAINTENANCE (flush)       DONE   nothing: a line flush is not observable here, and the
 *                                             interpreter does not fault on it. CACHE_ZERO refused
 *   OP_LABEL                           DONE   local label, bound by finishOperation()
 *   OP_BRANCH                          DONE   label: beq zero, zero to L_<n>; constant: auipc+jalr B_<va>;
 *                                             register: exit EXIT_BRANCH
 *   OP_BRANCH_CONDITIONAL              DONE   label: bne to L_<n>; constant: inverted test over the jump;
 *                                             register: refused
 *   OP_BRANCH_INDIRECT                 DONE   constant: auipc+jalr B_<va>; register: exit EXIT_BRANCH
 *   OP_CALL                            DONE   constant: auipc+jalr B_<va>; register: exit EXIT_CALL
 *   OP_RETURN                          DONE   constant: auipc+jalr B_<va>; register: exit EXIT_RETURN
 *   OP_TRAP                            DONE   exit EXIT_TRAP, pc = the trapping instruction
 *   OP_HELPER                          DONE   exit EXIT_HELPER, pc = after the guest instruction
 *   fall-through                       DONE   auipc+jalr to the next guest instruction
 *   other operations                   TODO   the groups of the other files
 *
 * The jump to a guest address is the far form (auipc t6 + jalr zero,
 * FIXUP_PCREL_JALR), or the near form (jal, FIXUP_JAL20) after setNearLinks().
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "RV64BlockLowering.h"

namespace {

// The exit reason: it must fit the 32 bit reason of the exit slot
uint exitReason(uint64 reason)
{
    if ((reason >> 32) != 0)
        XSTL_THROW(cException,
                   cString("RV64 lowering: the number doesn't fit the exit "
                           "reason").getBuffer(),
                   EXCEPTION_FAILED);
    return (uint)reason;
}

} // namespace

namespace rv64lowering {

bool isSupportedCore(SemanticOperation::Operation operation, const SemanticType&)
{
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_PREFETCH:
    case SemanticOperation::OP_CACHE_MAINTENANCE:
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

} // namespace rv64lowering

void RV64BlockLowering::emitFallThroughJump(uint64 address)
{
    emitJump(address);
}

// auipc t6, 0 ; jalr zero, 0(t6): the reference is B_<va> (FIXUP_PCREL_JALR),
// or with near links jal zero, B_<va> (FIXUP_JAL20)
void RV64BlockLowering::emitJump(uint64 guestAddress)
{
    if (m_nearLinks)
    {
        m_emitter.jumpExternalNear(SemanticLabel::getBlockLabel(guestAddress));
        return;
    }
    m_emitter.jumpExternal(SemanticLabel::getBlockLabel(guestAddress), rv64::T6);
}

// The jump is taken when reg is not zero (jumpIfNonZero) or zero. The test is
// inverted over the jump, so the skip is the branch of the inverted sense
void RV64BlockLowering::emitJumpIf(rv64::Reg reg, uint bits, bool jumpIfNonZero,
                                   uint64 guestAddress)
{
    zeroExtend(reg, bits);
    const rv64::Label skip = m_emitter.newLabel();
    if (jumpIfNonZero)
        m_emitter.branch(rv64::BranchOp::BEQ, reg, rv64::ZERO, skip);
    else
        m_emitter.branch(rv64::BranchOp::BNE, reg, rv64::ZERO, skip);
    emitJump(guestAddress);
    m_emitter.bind(skip);
}

// The guest address is in pcRegister (not t6, not a1). The reason goes to a1;
// the code then jumps to the exit label, the only place which restores the host
void RV64BlockLowering::emitExit(rv64::Reg pcRegister, uint reason)
{
    storeSlot(pcRegister, getRegisterMap().getProgramCounterOffset(), 64);
    loadConstant(rv64::A1, reason, 64);
    storeSlot(rv64::A1, getRegisterMap().getExitReasonOffset(), 64);
    m_emitter.jumpExternal(SemanticLabel::getExitLabel(), rv64::T6);
}

// The constant guest address goes through a2 (a module relative address is
// the module base plus the offset, through t5)
void RV64BlockLowering::emitExitConstant(uint64 pc, uint reason)
{
    loadConstant(rv64::A2, pc, 64);
    if (m_isModuleRelative)
    {
        loadModuleBase(rv64::T5);
        m_emitter.op(rv64::RegOp::ADD, rv64::A2, rv64::A2, rv64::T5);
    }
    emitExit(rv64::A2, reason);
}

bool RV64BlockLowering::lowerCore(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_PREFETCH:
    case SemanticOperation::OP_LABEL:
        return true;

    case SemanticOperation::OP_CACHE_MAINTENANCE:
        // A flush of a line is nothing a single processor can observe (the
        // interpreter reads no value and does not fault); zeroing a line is a store
        if (instruction.getKind() == SemanticOperation::CACHE_ZERO)
            fail("the zeroing of a cache line is not implemented");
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
                // An unconditional branch: beq zero, zero (B-type, or the long form)
                emitLocalBranch(rv64::BranchOp::BEQ, rv64::ZERO, rv64::ZERO,
                                getLocalLabel(target));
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
            loadOperand(target, rv64::A2, target.getType().getTotalBits());
            emitExit(rv64::A2, reason);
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
                    {
                        emitLocalBranch(rv64::BranchOp::BEQ, rv64::ZERO, rv64::ZERO,
                                        getLocalLabel(target));
                    } else
                    {
                        emitJump((uint64)target.getValue());
                        m_leaves = true;
                    }
                }
                return true;
            }
            loadOperand(condition, rv64::A0, 1);
            if (isLabel)
                emitLocalBranch(rv64::BranchOp::BNE, rv64::A0, rv64::ZERO,
                                getLocalLabel(target));
            else
                emitJumpIf(rv64::A0, 1, true, (uint64)target.getValue());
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
