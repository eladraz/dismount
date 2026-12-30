/*
 * SemanticLoweringSupport.cpp
 *
 * The target-neutral walk of a block lowering and the float policy of the
 * guests (see SemanticLoweringSupport.h).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticLoweringSupport.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

BlockLoweringBase::BlockLoweringBase(const SemanticBlock& block,
                                     const SemanticRegisterMap& registerMap,
                                     SemanticLoweredBlock& result,
                                     const cString& targetName) :
    m_block(block),
    m_map(registerMap),
    m_result(result),
    m_targetName(targetName),
    m_index(0),
    m_operation(SemanticOperation::OP_NOP),
    m_typeBits(0)
{
}

void BlockLoweringBase::lower()
{
    const cList<SemanticInstruction>& instructions = m_block.getInstructions();
    bool endsTheBlock = false;
    m_index = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, m_index++)
    {
        const SemanticInstruction& instruction = *i;
        defineGuestLabels(m_index);
        m_operation = instruction.getOperation();
        m_typeBits = instruction.getType().getTotalBits();
        checkModuleRelative(instruction);

        bool leavesBlock = false;
        if (m_operation == SemanticOperation::OP_LABEL)
            defineLocalLabel(getLocalLabel(instruction.getSource(0)));
        else
            leavesBlock = lowerOperation(instruction);
        // An OP_NOP keeps the end of the block of the instruction before it
        if (m_operation != SemanticOperation::OP_NOP)
            endsTheBlock = leavesBlock;
        finishOperation(instruction);
    }

    // The guest instructions which produced no IR at the end of the block
    defineGuestLabels(m_index);

    // The block continues in the next guest instruction
    if (!endsTheBlock)
    {
        m_operation = SemanticOperation::OP_NOP;
        m_typeBits = 0;
        emitFallThroughJump(getFallThroughAddress());
    }
}

uint BlockLoweringBase::getIndex() const
{
    return m_index;
}

SemanticOperation::Operation BlockLoweringBase::getOperation() const
{
    return m_operation;
}

uint BlockLoweringBase::getTypeBits() const
{
    return m_typeBits;
}

uint64 BlockLoweringBase::getGuestAddress() const
{
    return getGuestAddress(m_index);
}

const cString& BlockLoweringBase::getTargetName() const
{
    return m_targetName;
}

const SemanticBlock& BlockLoweringBase::getBlock() const
{
    return m_block;
}

const SemanticRegisterMap& BlockLoweringBase::getRegisterMap() const
{
    return m_map;
}

SemanticLoweredBlock& BlockLoweringBase::getResult()
{
    return m_result;
}

void BlockLoweringBase::fail(const char* reason) const
{
    failText(cString(reason));
}

void BlockLoweringBase::failText(const cString& reason) const
{
    char text[200];
    snprintf(text, sizeof(text),
             "%s lowering: operation %s<%llu bits> at guest 0x%llx: ",
             m_targetName.getASCIIstring().getBuffer(),
             SemanticOperation::getName(m_operation),
             (unsigned long long)m_typeBits,
             (unsigned long long)getGuestAddress(m_index));
    cString message(text);
    message += reason;
    XSTL_THROW(cException, message.getBuffer(), EXCEPTION_FAILED);
}

uint BlockLoweringBase::getWidth(const SemanticType& type, uint widths) const
{
    const uint bits = type.getTotalBits();
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable() || ((getWidthMask(bits) & widths) == 0))
    {
        char text[100];
        snprintf(text, sizeof(text), "the type with %llu bits (kind %u) is not "
                 "supported", (unsigned long long)bits, (unsigned int)type.getKind());
        fail(text);
    }
    return bits;
}

uint BlockLoweringBase::getWidthMask(uint bits)
{
    switch (bits)
    {
    case 1:   return WIDTH_1;
    case 8:   return WIDTH_8;
    case 16:  return WIDTH_16;
    case 32:  return WIDTH_32;
    case 64:  return WIDTH_64;
    case 128: return WIDTH_128;
    default:  return 0;
    }
}

bool BlockLoweringBase::isConstant(const SemanticOperand& operand)
{
    return (operand.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
           (operand.getKind() == SemanticOperand::KIND_GUEST_ADDRESS);
}

bool BlockLoweringBase::isModuleRelative(const SemanticOperand& operand)
{
    return operand.isModuleRelative();
}

uint64 BlockLoweringBase::getConstant(const SemanticOperand& operand,
                                      uint bits)
{
    const uint64 value = (uint64)operand.getValue();
    if (bits == 1)
        return value & 1;
    if (bits < 64)
        return value & (((uint64)1 << bits) - 1);
    return value;
}

uint BlockLoweringBase::getSlotOffset(const SemanticOperand& operand) const
{
    switch (operand.getKind())
    {
    case SemanticOperand::KIND_REGISTER:
        {
            uint targetRegister = 0;
            if (m_map.getTargetRegister(operand.getIndex(), targetRegister))
            {
                fail("a guest register which lives in a target register is "
                     "not implemented");
            }
            return m_map.getStateOffset(operand.getIndex());
        }
    case SemanticOperand::KIND_TEMPORARY:
        return m_map.getTemporaryOffset(operand.getIndex());
    default:
        fail("the operand is not a register or a temporary");
        return 0;
    }
}

void BlockLoweringBase::defineLocalLabel(const cString& name)
{
    uint offset = 0;
    if (lookupLocalLabel(name, offset))
        fail("a local label is defined twice");
    SemanticLoweredBlock::LabelDefinition definition;
    definition.m_name = name;
    definition.m_offset = getCodeOffset();
    m_localLabels.append(definition);
}

bool BlockLoweringBase::lookupLocalLabel(const cString& name,
                                         uint& offset) const
{
    for (cList<SemanticLoweredBlock::LabelDefinition>::iterator l =
            m_localLabels.begin(); l != m_localLabels.end(); l++)
    {
        if ((*l).m_name == name)
        {
            offset = (*l).m_offset;
            return true;
        }
    }
    return false;
}

cString BlockLoweringBase::getLocalLabel(const SemanticOperand& label) const
{
    if (label.getKind() != SemanticOperand::KIND_LABEL)
        fail("the target is not a label of the block");
    char text[40];
    snprintf(text, sizeof(text), "L_%llu",
             (unsigned long long)label.getIndex());
    return cString(text);
}

void BlockLoweringBase::addDependency(const cString& name, uint offset,
                                      uint size,
                                      BinaryDependencies::DependencyType kind,
                                      uint fixup)
{
    SemanticLoweredBlock::LabelDependency dependency;
    dependency.m_name = name;
    dependency.m_offset = offset;
    dependency.m_size = size;
    dependency.m_kind = kind;
    dependency.m_fixup = fixup;
    m_result.m_dependencies.append(dependency);
}

void BlockLoweringBase::defineGuestLabels(uint index)
{
    const cList<SemanticBlock::GuestInstruction>& guests =
                                            m_block.getGuestInstructions();
    for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
         g != guests.end(); g++)
    {
        if ((*g).m_firstInstruction == index)
        {
            SemanticLoweredBlock::LabelDefinition definition;
            definition.m_name = SemanticLabel::getBlockLabel(
                                        (*g).m_address.getAddress());
            definition.m_offset = getCodeOffset();
            m_result.m_labels.append(definition);
        }
    }
}

void BlockLoweringBase::checkModuleRelative(
                                const SemanticInstruction& instruction) const
{
    if (hasModuleRelativeForm(instruction))
        return;
    for (uint source = 0; source < SemanticInstruction::MAX_SOURCES; source++)
    {
        if (instruction.getSource(source).isModuleRelative())
            failText("MODULE_RELATIVE constant operand: this operation has "
                     "no position independent form");
    }
}

uint64 BlockLoweringBase::getGuestAddress(uint index) const
{
    uint64 address = 0;
    const cList<SemanticBlock::GuestInstruction>& guests =
                                            m_block.getGuestInstructions();
    for (cList<SemanticBlock::GuestInstruction>::iterator i = guests.begin();
         i != guests.end(); i++)
    {
        if ((*i).m_firstInstruction <= index)
            address = (*i).m_address.getAddress();
    }
    return address;
}

uint64 BlockLoweringBase::getFallThroughAddress() const
{
    if (!(m_block.getFallThroughAddress() == gNullPointerProcessorAddress))
        return m_block.getFallThroughAddress().getAddress();

    // No address was set: the block continues after its last guest instruction
    const cList<SemanticBlock::GuestInstruction>& guests =
                                            m_block.getGuestInstructions();
    if (guests.begin() == guests.end())
        fail("the block has no fall-through address and no guest instruction");
    uint64 address = 0;
    for (cList<SemanticBlock::GuestInstruction>::iterator i = guests.begin();
         i != guests.end(); i++)
    {
        address = (*i).m_address.getAddress() + (*i).m_size;
    }
    return address;
}

GuestFloatRules getGuestFloatRules(OpcodeSubsystems::DisassemblerType guest)
{
    GuestFloatRules rules;
    switch (guest)
    {
    case OpcodeSubsystems::DISASSEMBLER_ARM_32_LE:
    case OpcodeSubsystems::DISASSEMBLER_ARM_32_BE:
    case OpcodeSubsystems::DISASSEMBLER_THUMB_LE:
    case OpcodeSubsystems::DISASSEMBLER_THUMB_BE:
    case OpcodeSubsystems::DISASSEMBLER_ARM_64_LE:
    case OpcodeSubsystems::DISASSEMBLER_ARM_64_BE:
        rules.m_nan = GuestFloatRules::NAN_ARM;
        rules.m_convertBehavior =
                    SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO;
        rules.m_minMaxBehavior =
                    SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN;
        break;
    case OpcodeSubsystems::DISASSEMBLER_RISCV_32:
    case OpcodeSubsystems::DISASSEMBLER_RISCV_64:
        rules.m_nan = GuestFloatRules::NAN_RISCV;
        rules.m_convertBehavior =
                    SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM;
        rules.m_minMaxBehavior = SemanticOperation::BEHAVIOR_MINMAX_NUMBER;
        break;
    case OpcodeSubsystems::DISASSEMBLER_INTEL_32:
    case OpcodeSubsystems::DISASSEMBLER_AMD_64:
        rules.m_nan = GuestFloatRules::NAN_IA32;
        rules.m_convertBehavior = SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE;
        rules.m_minMaxBehavior = SemanticOperation::BEHAVIOR_MINMAX_SECOND;
        break;
    default:
        XSTL_THROW(cException,
                   cString("the guest has no float rules").getBuffer(),
                   EXCEPTION_FAILED);
    }
    return rules;
}
