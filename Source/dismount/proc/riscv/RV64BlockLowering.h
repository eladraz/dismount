#ifndef __TBA_DISMOUNT_PROC_RISCV_RV64BLOCKLOWERING_H
#define __TBA_DISMOUNT_PROC_RISCV_RV64BLOCKLOWERING_H

/*
 * RV64BlockLowering.h
 *
 * The private part of the RV64 lowering: the lowering of one block (the walk
 * of BlockLoweringBase, the emitter, the register roles), the slot, operand
 * and exit helpers, the group methods and the coverage predicates. Not
 * installed: the public interface is RV64Lowering.h.
 *
 * The groups are written in separate files. Each group defines its
 * rv64lowering::isSupported<Group>() predicate and its lower<Group>() method;
 * a lower<Group>() returns true when it wrote the instruction, and false when
 * the operation is not one of its group. A group which leaves the block sets
 * m_leaves before it returns true.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticLoweringSupport.h"

/*
 * The coverage predicates, one per group (the parameters of
 * ArchitectureDescription::isSupported()). The target's isSupported() is the
 * OR of them (RV64TargetArchitecture.cpp). All are defined in RV64Lowering.cpp
 * until their group file exists; each group file then moves its own.
 *   isSupportedCore     control flow, exits, traps, helpers
 *   isSupportedMemory   moves, extensions, loads, stores, fences (8 to 64 bits)
 *   isSupportedModule   MODULE_RELATIVE constants
 *   isSupportedAlu      add, sub, logic, multiply, compare, select
 *   isSupportedShift    shifts and rotates
 *   isSupportedInteger  divide, carries, min and max, saturation
 *   isSupportedBits     counts, byte swap, bit reverse
 *   isSupportedFloat    scalar float arithmetic, compare, select, fused multiply-add
 *   isSupportedConvert  rounding and conversions
 *   isSupportedFloatRules min and max by NaN rule, classify
 *   isSupportedWide     128 bit integer values
 *   isSupportedLanes    vector integer lanes (scalar expansion)
 *   isSupportedVector   vector float lanes (scalar expansion)
 *   isSupportedAtomic   atomic operations
 */
namespace rv64lowering {

bool isSupportedCore(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedMemory(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedModule(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedAlu(SemanticOperation::Operation operation,
                    const SemanticType& type);
bool isSupportedShift(SemanticOperation::Operation operation,
                      const SemanticType& type);
bool isSupportedInteger(SemanticOperation::Operation operation,
                        const SemanticType& type);
bool isSupportedBits(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedFloat(SemanticOperation::Operation operation,
                      const SemanticType& type);
bool isSupportedConvert(SemanticOperation::Operation operation,
                        const SemanticType& type);
bool isSupportedFloatRules(SemanticOperation::Operation operation,
                           const SemanticType& type);
bool isSupportedWide(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedLanes(SemanticOperation::Operation operation,
                      const SemanticType& type);
bool isSupportedSimd(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedVector(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedAtomic(SemanticOperation::Operation operation,
                       const SemanticType& type);

/*
 * The rm field of a static rounding mode: nearest even 0, toward zero 1,
 * toward -infinity 2, toward +infinity 3, nearest away 4 (RMM). Throw
 * exception for a mode without an rm field (ROUND_TO_ODD, ROUND_DYNAMIC)
 */
rv64::Rounding getRoundingField(SemanticOperation::RoundingMode mode);

} // namespace rv64lowering

/*
 * The lowering of one block. The walk is the one of BlockLoweringBase; the
 * code is written through m_emitter, and the hooks dispatch the IR operations
 * to the group methods.
 *
 * Register roles (see RV64Lowering.h): m_state is the state register (s11 by
 * convention) and m_base the memory base (s10); both are validated by the
 * constructor. a0-a7 and t0-t4 are scratch; t5 and t6 are reserved scratch.
 *
 * Errors: a helper that can't encode an operand throws with the failure text
 * of the base (fail()); the emitter throws for an encoding it refuses.
 */
class RV64BlockLowering : public BlockLoweringBase {
public:
    /*
     * block, registerMap, result - As BlockLoweringBase
     * features                   - The optional features (RV64Lowering::setFeatures)
     * isModuleRelative           - The mode of RV64Lowering::setModuleRelative
     * moduleBaseSymbol           - The symbol of the module base
     *
     * Throw exception if the state or the memory base is not one of s1-s11,
     * or they are equal, or a guest register lives in a target register
     */
    RV64BlockLowering(const SemanticBlock& block,
                  const SemanticRegisterMap& registerMap,
                  SemanticLoweredBlock& result,
                  const RiscvFeatureSet& features,
                  bool isModuleRelative,
                  const cString& moduleBaseSymbol);

    // Call once after lower(): resolves the local labels and fills the result
    void finishBlock();

    // The form of the local branches: false (short, B-type) or true (inverted
    // branch over a jal). See emitLocalBranch()
    void setLongLocalBranches(bool longLocalBranches);

    // The jump to another guest block: false (auipc+jalr, +-2 GiB) or true
    // (jal, +-1 MiB). See RV64Lowering::setNearLinks()
    void setNearLinks(bool nearLinks);

protected:
    // BlockLoweringBase hooks (see SemanticLoweringSupport.h)
    virtual bool lowerOperation(const SemanticInstruction& instruction);
    virtual void emitFallThroughJump(uint64 address);
    virtual uint getCodeOffset() const;
    virtual void finishOperation(const SemanticInstruction& instruction);
    virtual bool hasModuleRelativeForm(const SemanticInstruction& instruction) const;

    // The IR instruction being lowered (valid inside a group method)
    const SemanticInstruction& getInstruction() const;
    // The register roles, as emitter registers
    rv64::Reg getStateReg() const;
    rv64::Reg getBaseReg() const;

    // The access width of an integer of 'bits' bits (1 and 8 bits are bytes)
    static rv64::Width widthOf(uint bits);

    /*
     * ---- Slots (core group) ----
     * A slot is at getStateReg() + (offset - getStateBias()). An offset which
     * doesn't fit the 12 bit immediate goes through t6 (lui + add).
     * Clobbers t6 (only for an offset that doesn't fit).
     * loadSlot/storeSlot - zero extended integer load, or store, of 'bits' bits
     * loadSlotFp/storeSlotFp - the f register, of 32 or 64 bits (flw/fld, fsw/fsd)
     */
    void loadSlot(rv64::Reg rd, uint offset, uint bits);
    void storeSlot(rv64::Reg rs, uint offset, uint bits);
    void loadSlotFp(rv64::FReg fd, uint offset, uint bits);
    void storeSlotFp(rv64::FReg fs, uint offset, uint bits);

    /*
     * ---- Guest memory (memory group) ----
     * The guest address is in a0 when these are called. The access is at the
     * host address a0 + getBaseReg(): computeGuestBase(a0) first, then the
     * load or store at 0(a0). Clobbers a0.
     */
    void computeGuestBase(rv64::Reg rd);
    void loadGuest(rv64::Reg rd, uint bits, bool isUnsigned);
    void storeGuest(rv64::Reg rs, uint bits);

    /*
     * ---- Constants and operands (core group) ----
     * loadConstant  - rd = value truncated to 'bits' (moveImmediate, t6 scratch)
     * loadOperand   - rd = the integer operand (slot, constant, or the
     *                 MODULE_RELATIVE constant), zero extended to 'bits'.
     *                 rd must not be t5 or t6
     * loadOperandFp - f = the scalar float operand of 32 or 64 bits; a constant
     *                 goes through 'scratch' (an integer register) and fmv
     * storeDestination / storeDestinationFp - the destination slot gets the low
     *                 'bits' of rs (or fs). Clobbers t6 (far offsets)
     */
    void loadConstant(rv64::Reg rd, uint64 value, uint bits);
    void loadOperand(const SemanticOperand& operand, rv64::Reg rd, uint bits);
    void loadOperandFp(const SemanticOperand& operand, rv64::FReg fd, uint bits,
                       rv64::Reg scratch);
    void storeDestination(rv64::Reg rs, uint bits);
    void storeDestinationFp(rv64::FReg fs, uint bits);

    /*
     * ---- Labels and exits (core group) ----
     * getLocalEmitterLabel - the emitter label of a local label "L_<n>",
     *                 created on first use (a forward branch precedes its label)
     * emitJump      - jal/auipc+jalr to B_<guest address> (FIXUP_PCREL_JALR, or
     *                 FIXUP_JAL20 with near links). Clobbers t6 (not in near mode)
     * emitJumpIf    - the jump taken when reg (of 'bits') is non-zero or zero,
     *                 written as the inverted test over emitJump()
     * emitExit      - pcRegister (a guest address, not a1 or t6) goes to the program
     *                 counter slot, 'reason' (SemanticExit) to the reason slot,
     *                 then a jump to getExitLabel(). Clobbers a1 and t6 (a2 for a constant pc)
     * emitExitConstant - the same with the constant guest address 'pc' (the
     *                 module base plus pc in a module relative block)
     */
    rv64::Label getLocalEmitterLabel(const cString& name);
    void emitJump(uint64 guestAddress);
    void emitJumpIf(rv64::Reg reg, uint bits, bool jumpIfNonZero, uint64 guestAddress);
    void emitExit(rv64::Reg pcRegister, uint reason);
    void emitExitConstant(uint64 pc, uint reason);
    /*
     * emitLocalBranch - the branch op on a and b to the local label 'name'. The
     *                 short form is one B-type word; the long form (set by
     *                 setLongLocalBranches) is the inverted branch over a jal,
     *                 which reaches +-1 MiB. Clobbers nothing.
     */
    void emitLocalBranch(rv64::BranchOp op, rv64::Reg a, rv64::Reg b,
                         const cString& name);

    /*
     * ---- Vector lanes (lanes and simd groups) ----
     * loadLane  - rd = lane 'lane' of 'bits' bits of the operand, zero extended:
     *             a slot, or a constant (the lane of its 64 bit value and sign).
     *             Clobbers t6 (constants and far offsets). rd is not t5 or t6
     * storeLane - lane 'lane' of 'bits' bits of the destination gets rs
     */
    void loadLane(const SemanticOperand& operand, uint lane, uint bits, rv64::Reg rd);
    void storeLane(rv64::Reg rs, uint lane, uint bits);

    /*
     * ---- Module relative base (module group) ----
     * loadModuleBase - rd = the module base: auipc rd + ld rd (FIXUP_PCREL_LD of
     *                  the module base symbol). Clobbers rd only.
     */
    void loadModuleBase(rv64::Reg rd);

    /*
     * ---- Group methods (each returns true when it wrote the instruction) ----
     * lowerCore      RV64Lowering.cpp      lowerMemory   RV64LoweringMemory.cpp
     * lowerModule    RV64LoweringModule.cpp lowerAlu     RV64LoweringAlu.cpp
     * lowerShift     RV64LoweringShift.cpp lowerInteger  RV64LoweringInteger.cpp
     * lowerBits      RV64LoweringBits.cpp  lowerFloat    RV64LoweringFloat.cpp
     * lowerConvert   RV64LoweringConvert.cpp lowerFloatRules RV64LoweringFloatRules.cpp
     * lowerWide      RV64LoweringWide.cpp  lowerLanes    RV64LoweringLanes.cpp
     * lowerVector    RV64LoweringVector.cpp lowerAtomic  RV64LoweringAtomic.cpp
     */
    bool lowerCore(const SemanticInstruction& instruction);
    bool lowerMemory(const SemanticInstruction& instruction);
    bool lowerModule(const SemanticInstruction& instruction);
    bool lowerAlu(const SemanticInstruction& instruction);
    bool lowerShift(const SemanticInstruction& instruction);
    bool lowerInteger(const SemanticInstruction& instruction);
    bool lowerBits(const SemanticInstruction& instruction);
    bool lowerFloat(const SemanticInstruction& instruction);
    bool lowerConvert(const SemanticInstruction& instruction);
    bool lowerFloatRules(const SemanticInstruction& instruction);
    bool lowerWide(const SemanticInstruction& instruction);
    bool lowerLanes(const SemanticInstruction& instruction);
    bool lowerSimd(const SemanticInstruction& instruction);
    bool lowerVector(const SemanticInstruction& instruction);
    bool lowerAtomic(const SemanticInstruction& instruction);

    // The emitter: every instruction word of the block
    rv64::RV64Emitter m_emitter;

private:
    // A local label of the emitter, by the name "L_<n>"
    struct EmitterLabel {
        cString m_name;
        rv64::Label m_label;
    };

    // The IR instruction being lowered (set by lowerOperation())
    const SemanticInstruction* m_instruction;
    // The base register of a slot access: the state register, or t6 after
    // lui and add for a displacement which doesn't fit 12 bits. 'displacement'
    // is the 12 bit immediate of the access
    rv64::Reg slotBase(uint offset, int& displacement);
    // Zero extend rd from 'bits' (1, 8, 16, 32 or 64) to 64 bits
    void zeroExtend(rv64::Reg rd, uint bits);
    // Set by a group which leaves the block (see lowerOperation())
    bool m_leaves;
    // The register roles
    rv64::Reg m_state;
    rv64::Reg m_base;
    // The emitter labels of the local labels
    cList<EmitterLabel> m_emitterLabels;
    // The optional features, the module mode and the module base symbol
    RiscvFeatureSet m_features;
    bool m_isModuleRelative;
    cString m_moduleBaseSymbol;
    // See setLongLocalBranches()
    bool m_longLocalBranches;
    // See setNearLinks()
    bool m_nearLinks;
};

#endif // __TBA_DISMOUNT_PROC_RISCV_RV64BLOCKLOWERING_H
