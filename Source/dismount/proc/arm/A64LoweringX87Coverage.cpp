/*
 * A64LoweringX87Coverage.cpp
 *
 * The coverage of the x87 group of the A64 lowering (see A64LoweringX87.cpp):
 * the 80-bit operations which are inline, the ones which leave to the runtime, and
 * the finder of the guest instructions which are one instruction exit.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

// True for an 80-bit scalar: an integer of 80 bits or a FLOAT_EXTENDED (no vectors)
bool isExtendedType(const SemanticType& type)
{
    if (type.isVector() || type.isScalable() || (type.getTotalBits() != 80))
        return false;
    return (type.getKind() == SemanticType::KIND_INTEGER) ||
           ((type.getKind() == SemanticType::KIND_FLOAT) &&
            (type.getFloatFormat() == SemanticType::FLOAT_EXTENDED));
}

// True for an operand which holds a value of 80 bits (a register, a temporary)
bool isExtendedOperand(const SemanticOperand& operand)
{
    return (operand.getKind() != SemanticOperand::KIND_NONE) &&
           isExtendedType(operand.getType());
}

// The operations lowered inline (the DONE rows of the file comment)
static bool isInlineX87(SemanticOperation::Operation operation)
{
    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_BITCAST:
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
    case SemanticOperation::OP_CONCAT:
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SELECT:
    case SemanticOperation::OP_READ_REGISTER_INDEXED:
    case SemanticOperation::OP_WRITE_REGISTER_INDEXED:
    case SemanticOperation::OP_FLOAT_NEGATE:
    case SemanticOperation::OP_FLOAT_ABSOLUTE:
        return true;
    default:
        return false;
    }
}

// True for an operation which doesn't compute a value: a branch, a trap, a
// helper, a label or a nop
static bool isControlX87(SemanticOperation::Operation operation)
{
    switch (operation)
    {
    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_CONDITIONAL:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
    case SemanticOperation::OP_TRAP:
    case SemanticOperation::OP_HELPER:
    case SemanticOperation::OP_LABEL:
    case SemanticOperation::OP_NOP:
        return true;
    default:
        return false;
    }
}

// True when an operand or the result of the instruction is an 80-bit value
static bool isExtendedInstruction(const SemanticInstruction& instruction)
{
    if (isExtendedOperand(instruction.getDestination()))
        return true;
    const uint count = SemanticOperation::getSourcesCount(instruction.getOperation());
    for (uint i = 0; i < count; i++)
    {
        if (isExtendedOperand(instruction.getSource(i)))
            return true;
    }
    return false;
}

bool isSupportedX87(SemanticOperation::Operation operation,
                    const SemanticType& type)
{
    return isExtendedType(type) && !isControlX87(operation);
}

bool findX87Exit(const SemanticBlock& block, uint index, uint& guest,
                   uint& first, uint& end)
{
    // The guest instruction which starts at or before 'index' (the last one
    // of them), its first IR instruction, and the first IR instruction of the
    // next guest instruction (or the end of the block)
    const cList<SemanticBlock::GuestInstruction>& guests = block.getGuestInstructions();
    const uint count = block.getInstructions().length();
    bool isFound = false;
    uint number = 0;
    for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
         g != guests.end(); g++, number++)
    {
        if ((*g).m_firstInstruction <= index)
        {
            guest = number;
            first = (*g).m_firstInstruction;
            isFound = true;
        }
    }
    if (!isFound)
        return false;
    end = count;
    number = 0;
    for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
         g != guests.end(); g++, number++)
    {
        if ((number > guest) && ((*g).m_firstInstruction > first) &&
            ((*g).m_firstInstruction < end))
            end = (*g).m_firstInstruction;
    }
    // The instruction exit when an operation of the guest instruction is an 80-bit
    // one which is not inline
    uint position = 0;
    for (cList<SemanticInstruction>::iterator i = block.getInstructions().begin();
         i != block.getInstructions().end(); i++, position++)
    {
        if ((position < first) || (position >= end))
            continue;
        const SemanticInstruction& instruction = *i;
        if (!isControlX87(instruction.getOperation()) &&
            !isInlineX87(instruction.getOperation()) &&
            isExtendedInstruction(instruction))
            return true;
    }
    return false;
}

} // namespace a64lowering
