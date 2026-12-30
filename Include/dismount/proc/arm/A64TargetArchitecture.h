#ifndef __TBA_DISMOUNT_PROC_ARM_A64TARGETARCHITECTURE_H
#define __TBA_DISMOUNT_PROC_ARM_A64TARGETARCHITECTURE_H

/*
 * A64TargetArchitecture.h
 *
 * The description of the AArch64 (A64) processor as a lowering target: the
 * registers, the memory model and the floating point environment are the ones
 * of the A64 description (Arm64Architecture), and isSupported() answers for
 * the IR operations the A64 lowering covers. The description of the guest
 * (Arm64Architecture) is not changed by it.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/proc/arm/Arm64Architecture.h"

/*
 * The A64 target. isSupported() is the OR of the coverage of the groups of the
 * lowering (see A64BlockLowering.h), so the legalizer refuses an operation
 * that the lowering does not write yet.
 */
class A64TargetArchitecture : public ArchitectureDescription {
public:
    // Constructor
    A64TargetArchitecture();

    // See ArchitectureDescription
    virtual OpcodeSubsystems::DisassemblerType getType() const;
    virtual uint getAddressBits() const;
    virtual uint getNativeIntegerBits() const;
    virtual uint getMaximumVectorBits() const;
    virtual bool isVectorLengthScalable() const;
    virtual bool isLittleEndian() const;
    virtual MemoryModel getMemoryModel() const;
    virtual uint getRegistersCount() const;
    virtual const ArchitectureRegister& getRegister(uint registerId) const;
    virtual bool findRegister(const cString& name, uint& registerId) const;
    virtual uint getStackPointer() const;
    virtual uint getProgramCounter() const;
    virtual bool getModeRegister(uint& registerId) const;
    virtual bool getFlagRegister(uint32 flag, uint& registerId) const;
    virtual bool isCarryInvertedOnSubtract() const;
    virtual bool getFloatEnvironment(uint32 attributes,
                                     FloatEnvironment& environment) const;
    // True: the lowering takes the rounding mode and the flush to zero from the
    // entry FPCR of the block (see A64Lowering.h)
    virtual bool takesFloatEnvironmentAtEntry() const;
    // True for the operations and types of the lowering's groups
    virtual bool isSupported(SemanticOperation::Operation operation,
                             const SemanticType& type) const;

private:
    // The A64 description, which answers for the registers and the rest
    Arm64Architecture m_arm64;
};

#endif // __TBA_DISMOUNT_PROC_ARM_A64TARGETARCHITECTURE_H
