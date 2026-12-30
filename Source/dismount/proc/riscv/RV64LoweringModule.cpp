/*
 * RV64LoweringModule.cpp
 *
 * MODULE_RELATIVE constants: the module base (auipc + ld, loadModuleBase) and
 * the position independent form of the operations that read such a constant.
 * The group has no operations of its own: a MODULE_RELATIVE constant is an
 * operand, and it is loaded by the operand loaders of the other groups
 * (BlockLowering::loadOperand, in RV64Lowering.cpp). The forms are the ones of
 * the AMD64 and A64 lowerings (hasModuleRelativeForm).
 *
 * Coverage (an operation which is not DONE throws "RV64 lowering: ..." naming
 * the operation and the guest address):
 *
 *   Item                                   State  Note
 *   -------------------------------------  -----  -----------------------------------
 *   loadModuleBase(rd)                     DONE   auipc rd + ld rd (FIXUP_PCREL_LD, +-2 GiB)
 *   MODULE_RELATIVE operand (loadOperand)  DONE   loadModuleBase(t5) + offset, zero
 *                                                 extended. The groups read their
 *                                                 operands through loadOperand
 *   module relative trap and helper exits  DONE   RV64LoweringCore.cpp (emitExitConstant)
 *   isSupportedModule / lowerModule        NONE   no operation of its own: both false
 *   hasModuleRelativeForm()                DONE   the AMD64 and A64 set; the operation
 *                                                 is lowered by the group of its kind
 *
 * A displacement beyond +-2 GiB is refused by RV64Lowering::patchFixup (the
 * emitter's range check of FIXUP_PCREL_LD).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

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

namespace rv64lowering {

bool isSupportedModule(SemanticOperation::Operation, const SemanticType&)
{
    // No operation of its own: see the file comment
    return false;
}

} // namespace rv64lowering

bool RV64BlockLowering::hasModuleRelativeForm(const SemanticInstruction& instruction) const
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

bool RV64BlockLowering::lowerModule(const SemanticInstruction&)
{
    // No operation of its own: the module form is written by the operand loaders
    return false;
}

void RV64BlockLowering::loadModuleBase(rv64::Reg rd)
{
    // auipc rd, hi20 ; ld rd, lo12(rd): one 8 byte reference to the module base slot
    m_emitter.loadExternal64(rd, m_moduleBaseSymbol);
}
