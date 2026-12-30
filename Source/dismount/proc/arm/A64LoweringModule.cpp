/*
 * A64LoweringModule.cpp
 *
 * MODULE_RELATIVE constants: the module base (adrp + ldr, loadModuleBase) and
 * the position independent form of the operations that read such a constant.
 * The group has no operations of its own: a MODULE_RELATIVE constant is an
 * operand, and it is loaded by the operand loaders of the other groups
 * (BlockLowering::loadOperand, in A64Lowering.cpp). The forms are the ones of
 * the AMD64 lowering (AMD64Lowering.cpp, hasModuleRelativeForm).
 *
 * Coverage (an operation which is not DONE throws "A64 lowering: ..." naming the
 * operation and the guest address):
 *
 *   Item                                 State  Note
 *   -----------------------------------  -----  -----------------------------------
 *   loadModuleBase(rd)                   DONE   adrp rd, <symbol>; ldr rd, [rd, #lo12]
 *   MODULE_RELATIVE operand (loadOperand) DONE  loadModuleBase(x16) + offset, zero
 *                                             extended. No lowered operation reads a
 *                                             constant operand through it yet: the
 *                                             memory and ALU groups do
 *   module relative trap and helper exits DONE  A64Lowering.cpp (emitExitConstant)
 *   isSupportedModule / lowerModule      NONE  no operation of its own: both false
 *   hasModuleRelativeForm()              DONE  the AMD64 set; the operation is
 *                                             lowered by the group of its kind
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace {

// True when every operand of the instruction which is present is an integer of at most 64 bits
bool isIntegerUpTo64(const SemanticInstruction& instruction)
{
    const SemanticOperand& destination = instruction.getDestination();
    if ((destination.getKind() != SemanticOperand::KIND_NONE) &&
        ((destination.getType().getKind() != SemanticType::KIND_INTEGER) ||
         (destination.getType().getTotalBits() > 64)))
        return false;
    for (uint source = 0; source < SemanticInstruction::MAX_SOURCES; source++)
    {
        const SemanticOperand& operand = instruction.getSource(source);
        if ((operand.getKind() != SemanticOperand::KIND_NONE) &&
            ((operand.getType().getKind() != SemanticType::KIND_INTEGER) ||
             (operand.getType().getTotalBits() > 64)))
            return false;
    }
    return true;
}

} // namespace

namespace a64lowering {

bool isSupportedModule(SemanticOperation::Operation, const SemanticType&)
{
    // No operation of its own: see the file comment
    return false;
}

} // namespace a64lowering

bool BlockLowering::hasModuleRelativeForm(const SemanticInstruction& instruction) const
{
    switch (instruction.getOperation())
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_CONDITIONAL:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
        return true;
    case SemanticOperation::OP_COMPARE:
    case SemanticOperation::OP_SELECT:
        // The integer forms only: a float compare or select has no form
        for (uint source = 0; source < SemanticInstruction::MAX_SOURCES; source++)
        {
            const SemanticOperand& operand = instruction.getSource(source);
            if ((operand.getKind() != SemanticOperand::KIND_NONE) &&
                (operand.getType().getKind() != SemanticType::KIND_INTEGER))
                return false;
        }
        return true;
    case SemanticOperation::OP_TRUNCATE:
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SIGN_EXTEND:
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_SHIFT_LEFT:
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
        return isIntegerUpTo64(instruction);
    default:
        return false;
    }
}

bool BlockLowering::lowerModule(const SemanticInstruction&)
{
    // No operation of its own: the module form is written by the operand loaders
    return false;
}

void BlockLowering::loadModuleBase(uint rd)
{
    // The page of the slot, then the slot's 8 bytes at its low 12 bits: both
    // words are references to the symbol, the second one is the LO12 field
    m_emitter.adrp((a64::Reg)rd, m_moduleBaseSymbol);
    m_emitter.addExternal(m_moduleBaseSymbol, a64::FIXUP_LDST64_LO12);
    if (!m_emitter.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X,
                        (a64::Reg)rd, (a64::Reg)rd, 0))
        fail("the module base slot has no encoding");
}
