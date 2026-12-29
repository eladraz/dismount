#ifndef __TBA_DISMOUNT_PROC_RISCV_RV64TARGETARCHITECTURE_H
#define __TBA_DISMOUNT_PROC_RISCV_RV64TARGETARCHITECTURE_H

/*
 * RV64TargetArchitecture.h
 *
 * The description of the RISC-V 64 bit processor as a lowering target: the
 * registers, the endianness, the memory model and the floating point
 * environment are the ones of the RISC-V description (RiscvArchitecture), and
 * isSupported() answers for the IR operations the RV64 lowering covers. The
 * description of the guest (RiscvArchitecture) is not changed by it.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"

/*
 * The RV64 target. isSupported() is the OR of the coverage of the groups of
 * the lowering (see RV64BlockLowering.h), so the legalizer refuses an operation
 * that the lowering does not write yet. The vectors are 128 bits: the vector
 * and 128 bit operations are expanded by the lowering into scalar code.
 */
class RV64TargetArchitecture : public ArchitectureDescription {
public:
    // Constructor
    RV64TargetArchitecture();

    // See ArchitectureDescription
    virtual OpcodeSubsystems::DisassemblerType getType() const;
    virtual uint getAddressBits() const;
    virtual uint getNativeIntegerBits() const;
    virtual uint getMaximumVectorBits() const;
    virtual bool isVectorLengthScalable() const;
    virtual bool isLittleEndian() const;
    virtual bool takesFloatEnvironmentAtEntry() const;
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
    // True for the operations and types of the lowering's groups
    virtual bool isSupported(SemanticOperation::Operation operation,
                             const SemanticType& type) const;

private:
    // The RISC-V description (RV64), which answers for the registers and the rest
    RiscvArchitecture m_riscv;
};

#endif // __TBA_DISMOUNT_PROC_RISCV_RV64TARGETARCHITECTURE_H
