/*
 * SemanticOperand.cpp
 *
 * Implementation file
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperand.h"

SemanticOperand::SemanticOperand() :
    m_kind(KIND_NONE),
    m_type(),
    m_index(0),
    m_value(0),
    m_flags(NO_FLAGS)
{
}

SemanticOperand SemanticOperand::registerOperand(uint registerId,
                                                 const SemanticType& type)
{
    SemanticOperand operand;
    operand.m_kind = KIND_REGISTER;
    operand.m_type = type;
    operand.m_index = registerId;
    return operand;
}

SemanticOperand SemanticOperand::temporary(uint temporaryIndex,
                                           const SemanticType& type)
{
    SemanticOperand operand;
    operand.m_kind = KIND_TEMPORARY;
    operand.m_type = type;
    operand.m_index = temporaryIndex;
    return operand;
}

SemanticOperand SemanticOperand::immediate(int64 value,
                                           const SemanticType& type,
                                           uint8 flags)
{
    SemanticOperand operand;
    operand.m_kind = KIND_IMMEDIATE;
    operand.m_type = type;
    operand.m_value = value;
    operand.m_flags = flags;
    return operand;
}

SemanticOperand SemanticOperand::guestAddress(uint64 address,
                                              const SemanticType& type,
                                              uint8 flags)
{
    SemanticOperand operand;
    operand.m_kind = KIND_GUEST_ADDRESS;
    operand.m_type = type;
    operand.m_value = (int64)address;
    operand.m_flags = flags;
    return operand;
}

SemanticOperand SemanticOperand::label(uint labelIndex)
{
    SemanticOperand operand;
    operand.m_kind = KIND_LABEL;
    operand.m_index = labelIndex;
    return operand;
}

SemanticOperand::Kind SemanticOperand::getKind() const
{
    return (Kind)m_kind;
}

const SemanticType& SemanticOperand::getType() const
{
    return m_type;
}

uint SemanticOperand::getIndex() const
{
    return m_index;
}

int64 SemanticOperand::getValue() const
{
    return m_value;
}

uint8 SemanticOperand::getFlags() const
{
    return m_flags;
}

bool SemanticOperand::isModuleRelative() const
{
    return ((m_kind == KIND_IMMEDIATE) || (m_kind == KIND_GUEST_ADDRESS)) &&
           ((m_flags & MODULE_RELATIVE) != 0);
}

namespace {

// Return true if the operand is a constant
bool isConstantOperand(const SemanticOperand& operand)
{
    return (operand.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
           (operand.getKind() == SemanticOperand::KIND_GUEST_ADDRESS);
}

} // namespace

bool SemanticOperand::foldConstants(SemanticOperation::Operation operation,
                                    const SemanticType& type,
                                    const SemanticOperand& source0,
                                    const SemanticOperand& source1,
                                    SemanticOperand& result)
{
    if (!isConstantOperand(source0) || !isConstantOperand(source1))
        return false;
    const bool isRelative0 = source0.isModuleRelative();
    const bool isRelative1 = source1.isModuleRelative();
    // Absolute constants are folded by the caller, not here
    if (!isRelative0 && !isRelative1)
        return false;
    const uint bits = type.getTotalBits();
    if ((type.getKind() != SemanticType::KIND_INTEGER) || (bits == 0) ||
        (bits > 64) || (source0.getType().getTotalBits() != bits) ||
        (source1.getType().getTotalBits() != bits))
        return false;

    const uint64 a = (uint64)source0.getValue();
    const uint64 b = (uint64)source1.getValue();
    uint64 value;
    uint8 flags;
    if (operation == SemanticOperation::OP_ADD)
    {
        // rel + abs and abs + rel. rel + rel is not an address
        if (isRelative0 && isRelative1)
            return false;
        value = a + b;
        flags = SemanticOperand::MODULE_RELATIVE;
    } else if (operation == SemanticOperation::OP_SUBTRACT)
    {
        // abs - rel is not an address; rel - rel is a distance (absolute)
        if (!isRelative0 && isRelative1)
            return false;
        value = a - b;
        flags = isRelative1 ? NO_FLAGS : SemanticOperand::MODULE_RELATIVE;
    } else
    {
        // Any other operation would depend on the base of the module
        return false;
    }
    if (bits < 64)
        value &= (((uint64)1) << bits) - 1;
    result = SemanticOperand::immediate((int64)value, type, flags);
    return true;
}

bool SemanticOperand::isValid() const
{
    return m_kind != KIND_NONE;
}

bool SemanticOperand::operator == (const SemanticOperand& other) const
{
    return (m_kind == other.m_kind) &&
           (m_type == other.m_type) &&
           (m_index == other.m_index) &&
           (m_value == other.m_value) &&
           (m_flags == other.m_flags);
}

bool SemanticOperand::operator != (const SemanticOperand& other) const
{
    return !(*this == other);
}
