/*
 * RV64TargetArchitecture.cpp
 *
 * Implementation file
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "dismount/proc/riscv/RV64TargetArchitecture.h"
#include "RV64BlockLowering.h"

RV64TargetArchitecture::RV64TargetArchitecture() :
    m_riscv(RiscvInstructionSet::RISCV_RV64, 128)
{
}

OpcodeSubsystems::DisassemblerType RV64TargetArchitecture::getType() const
{
    return m_riscv.getType();
}

uint RV64TargetArchitecture::getAddressBits() const
{
    return m_riscv.getAddressBits();
}

uint RV64TargetArchitecture::getNativeIntegerBits() const
{
    return m_riscv.getNativeIntegerBits();
}

uint RV64TargetArchitecture::getMaximumVectorBits() const
{
    return 128;
}

bool RV64TargetArchitecture::isVectorLengthScalable() const
{
    return false;
}

bool RV64TargetArchitecture::isLittleEndian() const
{
    return m_riscv.isLittleEndian();
}

// A block reads the rounding mode (frm) and never writes it: the lowering
// takes the float environment from the entry state of the block
bool RV64TargetArchitecture::takesFloatEnvironmentAtEntry() const
{
    return true;
}

ArchitectureDescription::MemoryModel RV64TargetArchitecture::getMemoryModel() const
{
    return m_riscv.getMemoryModel();
}

uint RV64TargetArchitecture::getRegistersCount() const
{
    return m_riscv.getRegistersCount();
}

const ArchitectureRegister& RV64TargetArchitecture::getRegister(
                                                    uint registerId) const
{
    return m_riscv.getRegister(registerId);
}

bool RV64TargetArchitecture::findRegister(const cString& name,
                                          uint& registerId) const
{
    return m_riscv.findRegister(name, registerId);
}

uint RV64TargetArchitecture::getStackPointer() const
{
    return m_riscv.getStackPointer();
}

uint RV64TargetArchitecture::getProgramCounter() const
{
    return m_riscv.getProgramCounter();
}

bool RV64TargetArchitecture::getModeRegister(uint& registerId) const
{
    return m_riscv.getModeRegister(registerId);
}

bool RV64TargetArchitecture::getFlagRegister(uint32 flag,
                                             uint& registerId) const
{
    return m_riscv.getFlagRegister(flag, registerId);
}

bool RV64TargetArchitecture::isCarryInvertedOnSubtract() const
{
    return m_riscv.isCarryInvertedOnSubtract();
}

bool RV64TargetArchitecture::getFloatEnvironment(
                                    uint32 attributes,
                                    FloatEnvironment& environment) const
{
    return m_riscv.getFloatEnvironment(attributes, environment);
}

bool RV64TargetArchitecture::isSupported(SemanticOperation::Operation operation,
                                         const SemanticType& type) const
{
    return rv64lowering::isSupportedCore(operation, type) ||
           rv64lowering::isSupportedMemory(operation, type) ||
           rv64lowering::isSupportedModule(operation, type) ||
           rv64lowering::isSupportedAlu(operation, type) ||
           rv64lowering::isSupportedShift(operation, type) ||
           rv64lowering::isSupportedInteger(operation, type) ||
           rv64lowering::isSupportedBits(operation, type) ||
           rv64lowering::isSupportedFloat(operation, type) ||
           rv64lowering::isSupportedConvert(operation, type) ||
           rv64lowering::isSupportedFloatRules(operation, type) ||
           rv64lowering::isSupportedWide(operation, type) ||
           rv64lowering::isSupportedLanes(operation, type) ||
           rv64lowering::isSupportedSimd(operation, type) ||
           rv64lowering::isSupportedVector(operation, type) ||
           rv64lowering::isSupportedAtomic(operation, type);
}
