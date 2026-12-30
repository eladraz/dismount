/*
 * LoweringBackendRv64.h
 *
 * The RV64 targets of the lowering tests (the RV64 counterparts of the A64 backends
 * in LoweringDifferential.h). The lowered blocks of the RV64 target are placed with
 * an entry stub (void entry(state, bias)), the block, an exit stub, one stub per
 * label the block refers to, and the module base slot. The state register is s11
 * (x27), holding the state plus the bias of the lowering contract; the memory base
 * is s10 (x26).
 *   - RV64NativeBackend runs the code on a riscv64 Linux host. Elsewhere it is
 *     unavailable and says why. Its faults go through cFaultCatcher.
 *   - RV64LiftBackBackend runs the words through the generic lift-back loop
 *     (LoweringLiftBack.h) on every host. It is never counted as a native run.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGBACKENDRV64_H
#define __TBA_DISMOUNT_TESTS_LOWERINGBACKENDRV64_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "LoweringDifferential.h"

namespace loweringdiff {

// The state layout of the RV64 target: the state register is s11 and the memory
// base s10 (the lowering contract). The slots are the RISC-V guest's layout
class RiscvRv64StateLayout : public RiscvStateLayout {
public:
    virtual uint getStateRegister() const { return 27; }
    virtual uint getMemoryBaseRegister() const { return 26; }
};

// The slots of the ARM64 guest on the RV64 target (state s11, base s10)
class ArmRv64StateLayout : public ArmStateLayout {
public:
    virtual uint getStateRegister() const { return 27; }
    virtual uint getMemoryBaseRegister() const { return 26; }
};

// The backend of the RV64 target on riscv64 Linux: the lowered block runs as the
// machine code of the host, in a code region. The features of the lowering are
// set by setFeatures() (the default is the base RV64GC)
class RV64NativeBackend : public LoweringBackend {
public:
    RV64NativeBackend();
    virtual ~RV64NativeBackend();
    virtual cString name() const;
    virtual ArchitectureDescriptionPtr target() const;
    virtual bool available(cString& whyNot) const;
    virtual uint stateRegister() const;
    virtual uint memoryBaseRegister() const;
    virtual void setModuleRelative(bool moduleRelative);
    virtual void setGuest(OpcodeSubsystems::DisassemblerType guest);
    // The dynamic rounding mode the entry frm is built with (the default is
    // ROUND_NEAREST_EVEN); see LoweringBackend::setDynamicRounding
    virtual void setDynamicRounding(SemanticOperation::RoundingMode mode);
    void setFeatures(const RiscvFeatureSet& features);
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal);
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory);

    /*
     * Fault repair of the tests: a fault (SIGSEGV or SIGBUS) at an address in
     * [base, base + size) maps a zero page over the faulting page, so the access
     * retries and reads zero, and is counted. Other faults end the process (the
     * default action). size 0 repairs nothing
     */
    static void allowFaultRepair(uint64 base, uint64 size);
    static uint64 repairedFaultCount();

private:
    RunResult execute(const SemanticLoweredBlock& code, uint8* state, RowMemory& memory);
    bool link(const SemanticLoweredBlock& code);
    void unlink();

    bool m_moduleRelative;
    OpcodeSubsystems::DisassemblerType m_guest;
    SemanticOperation::RoundingMode m_dynamicMode;
    RiscvFeatureSet m_features;
    uint m_pcSlot;
    uint m_exitSlot;
    bool m_linked;
    SemanticLoweredBlock m_linkedBlock;
    uint m_linkedPcSlot;
    uint m_linkedExitSlot;
    OpcodeSubsystems::DisassemblerType m_linkedGuest;
    SemanticOperation::RoundingMode m_linkedDynamicMode;
    uint m_slotOffset;
    cVirtualMemory* m_region;
    void (*m_function)(void* state, void* bias);
    bool m_catching;
};

// The backend of the RV64 target run by the lift-back loop, on every host. The
// words of the block are decoded with RiscvStreamDisassembler (RiscvFeatureSet::all())
// and lifted by the RISC-V lifter; the state is s11 = state + 2048 at the state
// base, the memory base s10 is the window bias, and FCSR holds the entry frm
class RV64LiftBackBackend : public LoweringBackend {
public:
    RV64LiftBackBackend();
    virtual ~RV64LiftBackBackend();
    virtual cString name() const;
    virtual ArchitectureDescriptionPtr target() const;
    virtual bool available(cString& whyNot) const;
    virtual uint stateRegister() const;
    virtual uint memoryBaseRegister() const;
    virtual void setModuleRelative(bool moduleRelative);
    virtual void setGuest(OpcodeSubsystems::DisassemblerType guest);
    // The dynamic rounding mode of the entry frm (as RV64NativeBackend)
    virtual void setDynamicRounding(SemanticOperation::RoundingMode mode);
    void setFeatures(const RiscvFeatureSet& features);
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal);
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory);

private:
    RunResult execute(const SemanticLoweredBlock& code, uint8* state, RowMemory& memory);
    bool m_moduleRelative;
    OpcodeSubsystems::DisassemblerType m_guest;
    SemanticOperation::RoundingMode m_dynamicMode;
    RiscvFeatureSet m_features;
    uint m_pcSlot;
    uint m_exitSlot;
    bool m_linked;
    SemanticLoweredBlock m_linkedBlock;
    uint m_linkedPcSlot;
    uint m_linkedExitSlot;
    OpcodeSubsystems::DisassemblerType m_linkedGuest;
    SemanticOperation::RoundingMode m_linkedDynamicMode;
    // The image of the last block: the code, the exit and the slot offsets
    cBuffer m_image;
    uint m_blockOffset;
    uint m_exitOffset;
    uint m_slotOffset;
    // The text of the last run failure (RunResult::m_error points here)
    char m_failure[320];
};

} // namespace loweringdiff

#endif // __TBA_DISMOUNT_TESTS_LOWERINGBACKENDRV64_H
