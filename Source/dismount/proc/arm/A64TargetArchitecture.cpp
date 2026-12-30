/*
 * A64TargetArchitecture.cpp
 *
 * Implementation file
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "dismount/proc/arm/A64TargetArchitecture.h"
#include "A64BlockLowering.h"

A64TargetArchitecture::A64TargetArchitecture() :
    m_arm64(128, 128)
{
}

OpcodeSubsystems::DisassemblerType A64TargetArchitecture::getType() const
{
    return m_arm64.getType();
}

uint A64TargetArchitecture::getAddressBits() const
{
    return m_arm64.getAddressBits();
}

uint A64TargetArchitecture::getNativeIntegerBits() const
{
    return m_arm64.getNativeIntegerBits();
}

uint A64TargetArchitecture::getMaximumVectorBits() const
{
    return m_arm64.getMaximumVectorBits();
}

bool A64TargetArchitecture::isVectorLengthScalable() const
{
    return m_arm64.isVectorLengthScalable();
}

bool A64TargetArchitecture::isLittleEndian() const
{
    return m_arm64.isLittleEndian();
}

ArchitectureDescription::MemoryModel A64TargetArchitecture::getMemoryModel() const
{
    return m_arm64.getMemoryModel();
}

uint A64TargetArchitecture::getRegistersCount() const
{
    return m_arm64.getRegistersCount();
}

const ArchitectureRegister& A64TargetArchitecture::getRegister(
                                                    uint registerId) const
{
    return m_arm64.getRegister(registerId);
}

bool A64TargetArchitecture::findRegister(const cString& name,
                                         uint& registerId) const
{
    return m_arm64.findRegister(name, registerId);
}

uint A64TargetArchitecture::getStackPointer() const
{
    return m_arm64.getStackPointer();
}

uint A64TargetArchitecture::getProgramCounter() const
{
    return m_arm64.getProgramCounter();
}

bool A64TargetArchitecture::getModeRegister(uint& registerId) const
{
    return m_arm64.getModeRegister(registerId);
}

bool A64TargetArchitecture::getFlagRegister(uint32 flag,
                                            uint& registerId) const
{
    return m_arm64.getFlagRegister(flag, registerId);
}

bool A64TargetArchitecture::isCarryInvertedOnSubtract() const
{
    return m_arm64.isCarryInvertedOnSubtract();
}

bool A64TargetArchitecture::getFloatEnvironment(
                                    uint32 attributes,
                                    FloatEnvironment& environment) const
{
    return m_arm64.getFloatEnvironment(attributes, environment);
}

bool A64TargetArchitecture::takesFloatEnvironmentAtEntry() const
{
    return true;
}

bool A64TargetArchitecture::isSupported(SemanticOperation::Operation operation,
                                        const SemanticType& type) const
{
    return a64lowering::isSupportedCore(operation, type) ||
           a64lowering::isSupportedMemory(operation, type) ||
           a64lowering::isSupportedModule(operation, type) ||
           a64lowering::isSupportedAlu(operation, type) ||
           a64lowering::isSupportedInteger(operation, type) ||
           a64lowering::isSupportedFloat(operation, type) ||
           a64lowering::isSupportedConvert(operation, type) ||
           a64lowering::isSupportedFloatRules(operation, type) ||
           a64lowering::isSupportedWide(operation, type) ||
           a64lowering::isSupportedVector(operation, type) ||
           a64lowering::isSupportedAtomic(operation, type) ||
           a64lowering::isSupportedX87(operation, type);
}
