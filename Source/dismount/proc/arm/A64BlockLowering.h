#ifndef __TBA_DISMOUNT_PROC_ARM_A64BLOCKLOWERING_H
#define __TBA_DISMOUNT_PROC_ARM_A64BLOCKLOWERING_H

/*
 * A64BlockLowering.h
 *
 * The private part of the A64 lowering: the lowering of one block (the walk
 * of BlockLoweringBase, the emitter, the register roles) and the coverage
 * predicates of the groups. Not installed: the public interface is
 * A64Lowering.h.
 *
 * The groups are written in separate files (A64Lowering.cpp for the core and
 * the driver, A64LoweringModule.cpp, A64LoweringAlu.cpp, ...). Each group
 * defines its isSupported<Group>() predicate and its lower<Group>() method,
 * and these methods are declared here so that the groups don't depend on each
 * other. A lower<Group>() returns true when it wrote the instruction, and
 * false when the operation is not one of its group.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/array.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticLoweringSupport.h"

/*
 * The coverage predicates, one per group. The parameters are those of
 * ArchitectureDescription::isSupported(); the target's isSupported() is the
 * OR of them (A64TargetArchitecture.cpp). Each is defined in its group's file:
 *   isSupportedCore       A64Lowering.cpp      NOP, HINT, LABEL, branches,
 *                                              calls, returns, traps, helpers
 *   isSupportedMemory     A64LoweringMemory.cpp  moves, extensions, loads, stores,
 *                                              fences (8 to 64 bits)
 *   isSupportedModule     A64LoweringModule.cpp MODULE_RELATIVE constants
 *   isSupportedAlu        A64LoweringAlu.cpp    add, sub, logic, multiply,
 *                                              shifts, rotates, compare, select
 *   isSupportedInteger    A64LoweringInteger.cpp divide, counts, swaps, carry,
 *                                              min and max, saturation
 *   isSupportedFloat      A64LoweringFloat.cpp  scalar float arithmetic, compare,
 *                                              select, fused multiply-add
 *   isSupportedConvert    A64LoweringConvert.cpp rounding and conversions
 *   isSupportedFloatRules A64LoweringFloatRules.cpp min and max by NaN rule,
 *                                              classify
 *   isSupportedWide       A64LoweringWide.cpp   128 bit and vector integer
 *   isSupportedVector     A64LoweringVector.cpp vector float
 *   isSupportedAtomic     A64LoweringAtomic.cpp atomic operations
 * The data movement of integers of 8 to 64 bits (moves, loads, stores, fences)
 * is the memory group's; the 128 bit forms are the wide group's.
 */
namespace a64lowering {

bool isSupportedCore(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedMemory(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedModule(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedAlu(SemanticOperation::Operation operation,
                    const SemanticType& type);
bool isSupportedInteger(SemanticOperation::Operation operation,
                        const SemanticType& type);
bool isSupportedFloat(SemanticOperation::Operation operation,
                      const SemanticType& type);
bool isSupportedConvert(SemanticOperation::Operation operation,
                        const SemanticType& type);
bool isSupportedFloatRules(SemanticOperation::Operation operation,
                           const SemanticType& type);
bool isSupportedWide(SemanticOperation::Operation operation,
                     const SemanticType& type);
bool isSupportedVector(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedAtomic(SemanticOperation::Operation operation,
                       const SemanticType& type);
bool isSupportedX87(SemanticOperation::Operation operation,
                    const SemanticType& type);

/*
 * The checks of a pinned slot configuration (A64Lowering::setPinnedSlots):
 * a register is x0..x8 or x19..x26, no two slots share a register, and the
 * slots don't overlap. Throw exception otherwise (A64BlockLowering.cpp)
 */
void checkPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots);

/*
 * The checks of a temporary pool (A64Lowering::setTemporaryRegisters): the
 * registers are x0..x8 and x19..x26. Throw exception otherwise
 */
void checkTemporaryRegisters(uint32 registers);

/*
 * The RMode field (bits 23:22 of FPCR) of a rounding mode: nearest even 0,
 * toward +infinity 1, toward -infinity 2, toward zero 3, as the field itself
 * (not shifted). Throw exception for a mode without the field (ROUND_NEAREST_AWAY,
 * ROUND_TO_ODD, ROUND_DYNAMIC)
 */
uint getRoundingField(SemanticOperation::RoundingMode mode);

} // namespace a64lowering

/*
 * The lowering of one block. The walk is the one of BlockLoweringBase (the
 * B_ labels, the fall-through, the local label definitions); the code is
 * written through m_emitter, and the hooks below dispatch the IR operations
 * to the group methods.
 *
 * Use:
 *     BlockLowering lowering(block, map, result, features, relative, symbol);
 *     lowering.lower();          // BlockLoweringBase: the walk
 *     lowering.finishBlock();    // resolves the local labels, fills result
 *
 * Register roles (see A64Lowering.h): m_state is the state register, m_base
 * the memory base (both validated by the constructor); x9..x15 and v0..v7,
 * v16..v31 are scratch. x16 and x17 are the IP registers, used only by the
 * helpers below and named in each one's contract.
 *
 * Errors: a helper that can't encode an operand throws with the failure text
 * of the base (fail()), and the emitter throws for an encoding it refuses.
 */
class BlockLowering : public BlockLoweringBase {
public:
    /*
     * block, registerMap, result - As BlockLoweringBase
     * features                   - The optional features (A64Lowering::setFeatures)
     * isModuleRelative           - The mode of A64Lowering::setModuleRelative
     * moduleBaseSymbol           - The symbol of the module base
     * pinnedSlots                - The pinned slots (A64Lowering::setPinnedSlots)
     * temporaryRegisters         - The pool of the temporaries (setTemporaryRegisters)
     *
     * Throw exception if the state or memory base register is not one of
     * x19..x28, or they are equal, a guest register is in a target register,
     * a pinned slot is in the state or memory base register, or a register of
     * the pool is the state, the memory base or a pinned register
     */
    BlockLowering(const SemanticBlock& block,
                  const SemanticRegisterMap& registerMap,
                  SemanticLoweredBlock& result,
                  const ArmFeatureSet& features,
                  bool isModuleRelative,
                  const cString& moduleBaseSymbol,
                  const cArray<A64Lowering::PinnedSlot>& pinnedSlots,
                  uint32 temporaryRegisters = 0);

    /*
     * Call once, after lower(): resolves the local labels of the emitter
     * (a branch to a label the block doesn't define throws), copies the words
     * into the result's code, and turns the emitter's symbol references into
     * the result's dependencies (addDependency, with the FixupKind).
     */
    void finishBlock();

protected:
    // BlockLoweringBase hooks (see SemanticLoweringSupport.h)
    virtual bool lowerOperation(const SemanticInstruction& instruction);
    virtual void emitFallThroughJump(uint64 address);
    virtual uint getCodeOffset() const;
    // Binds the emitter label of an OP_LABEL (called after every IR instruction)
    virtual void finishOperation(const SemanticInstruction& instruction);
    // True when the operation lowers a MODULE_RELATIVE source (A64LoweringModule.cpp)
    virtual bool hasModuleRelativeForm(const SemanticInstruction& instruction) const;

    // The IR instruction being lowered by a group (valid inside lower<Group>())
    const SemanticInstruction& getInstruction() const;

    // The register roles, as emitter registers
    a64::Reg getStateReg() const;
    a64::Reg getBaseReg() const;

    // The register width of an integer value: a64::Width::X for 64 bits, W for
    // the others. (Not 'getWidth': the base class has one)
    static a64::Width widthOf(uint bits);
    // The access size of a value: SZ8 for 1 and 8 bits, SZ16, SZ32, SZ64, SZ128
    static a64::MemSize memSizeOf(uint bits);

    /*
     * ---- Slots (core group; the offset forms of the slots) ----
     * A slot access is LDR/STR of the slot at getStateReg() + offset. The
     * scaled or unscaled immediate form is used when the offset encodes; any
     * other offset goes into x17 and a register offset access is used.
     * Clobbers: x17 (only for an offset that doesn't encode), rt.
     *
     * accessSlot        - integer, of the size, sign extended into 'width'
     *                     (signExtend: the load sign extends, a store must not).
     *                     A pinned slot at offset is a register move (see
     *                     A64Lowering::setPinnedSlots); the memory form otherwise
     * accessSlotFp      - SIMD and FP register v, of the size (SZ8..SZ128). It
     *                     throws for a pinned slot unless the operation is
     *                     bracketed (see lowerOperation)
     * loadSlot/storeSlot - zero extended integer load, or store, of 'bits' bits
     */
    void accessSlot(a64::MemOp op, uint rt, uint offset, a64::MemSize size,
                    bool signExtend, a64::Width width);
    void accessSlotFp(a64::MemOp op, uint v, uint offset, a64::MemSize size);
    void loadSlot(uint rt, uint offset, uint bits);
    void storeSlot(uint rt, uint offset, uint bits);

    /*
     * ---- Pinned slots (see A64Lowering::setPinnedSlots) ----
     * accessSlotMemory   - the memory form of accessSlot (no pinned slot)
     * accessPinned       - the register move of an access of the pinned register
     *                      'pin' of the slot at its start
     * findPinned         - the index of the pinned slot an access of 'bytes' at
     *                      offset overlaps, false when none does
     * isBracketed        - true for an operation of the groups which address the
     *                      state directly (float, convert, wide, vector, x87 and
     *                      atomic): it works on the memory of the slots
     * storePinnedSlots / loadPinnedSlots - all pinned registers to their slots,
     *                      and back (the bracket of such an operation)
     */
    void accessSlotMemory(a64::MemOp op, uint rt, uint offset, a64::MemSize size,
                          bool signExtend, a64::Width width);
    void accessPinned(a64::MemOp op, uint rt, uint pin, a64::MemSize size,
                      bool signExtend, a64::Width width);
    bool findPinned(uint offset, uint bytes, uint& index) const;

    /*
     * ---- Temporaries in registers (see A64Lowering::setTemporaryRegisters) ----
     * findTemporary      - the index (in m_temporaries) of the register temporary
     *                      whose slot an access of 'bytes' at offset overlaps; false
     *                      when none does. A temporary slot is 16 bytes; its
     *                      register holds 8
     * assignTemporaries  - the pre-pass of the constructor: the intervals, the
     *                      eligibility and the linear scan over the pool
     *                      (A64LoweringTemporaries.cpp)
     * isEligibleTemporary - true when the instruction mentions the temporary of
     *                      'operand' in a way the register can serve
     */
    bool findTemporary(uint offset, uint bytes, uint& index) const;
    void assignTemporaries(const SemanticRegisterMap& registerMap, uint32 pool);
    bool isEligibleTemporary(const SemanticInstruction& instruction,
                             const SemanticOperand& operand) const;
    bool isBracketed(const SemanticInstruction& instruction) const;
    void storePinnedSlots();
    void loadPinnedSlots();

    /*
     * ---- Compare and branch fusion (A64LoweringAlu.cpp) ----
     * An integer OP_COMPARE whose boolean result is read once, by the conditional
     * branch right after it (or by a NOT or MOVE of the boolean, and then the
     * branch), is fused with that branch: the compare sets the flags and writes no
     * boolean, the NOT or MOVE writes nothing, and the branch is a b.cond (the
     * condition inverted by a NOT). The operands are loaded as ever, so a
     * temporary in a register or a pinned slot fuses too.
     * planCompareBranches - the pre-pass of the constructor: the fusions of the block
     * findFusedCompare   - the fusion of the instruction at 'position' (its compare,
     *                      its NOT or MOVE, or its branch); NULL when there is none
     * emitFusedBranch    - the branch of a fusion (getIndex()): b.cond to a label; for
     *                      a constant target the inverted b.cond skips the
     *                      unconditional jump, as emitJumpIf does. False when the
     *                      branch at getIndex() is not fused
     */
    struct FusedCompare {
        static const uint NONE = 0xFFFFFFFF;
        uint m_compare;     // index of the OP_COMPARE
        uint m_pass;        // index of the NOT or MOVE between them, or NONE
        uint m_branch;      // index of the conditional branch
        a64::Cond m_cond;   // the condition of the flags which takes the branch
    };
    void planCompareBranches();
    const FusedCompare* findFusedCompare(uint position) const;
    bool emitFusedBranch(const SemanticOperand& target);

    /*
     * ---- Guest memory (data movement group) ----
     * The guest address is in x9 when these are called (computed by the
     * caller, which may use x9 and x10..x15 for it). The access is
     * [getBaseReg(), x9]: the register offset form, no clobber.
     *
     * accessGuest   - integer, of the size, sign extended into 'width'
     * accessGuestFp - SIMD and FP register v, of the size
     * computeGuestBase - rd = getBaseReg() + x9 (a plain address for an exclusive,
     *                 an atomic or an acquire or release access). Clobbers rd only.
     */
    void accessGuest(a64::MemOp op, uint rt, a64::MemSize size,
                     bool signExtend, a64::Width width);
    void accessGuestFp(a64::MemOp op, uint v, a64::MemSize size);
    void computeGuestBase(uint rd);

    /*
     * ---- Constants and operands (core group) ----
     * loadConstant  - rd = value truncated to 'bits'. Clobbers rd only (the
     *                 shortest movz/movn/orr-bitmask/movk form, see the emitter).
     * loadOperand   - rd = the integer operand (a slot, a constant, or a
     *                 MODULE_RELATIVE constant), zero extended to 'bits'. Clobbers
     *                 rd, and x17 for an offset that doesn't encode; for a
     *                 MODULE_RELATIVE constant x16 and x17 too. rd must not be
     *                 x16 or x17.
     * loadOperandFp - v = the scalar float operand of 'bits' (32 or 64). A
     *                 constant goes through 'scratch' (an integer register
     *                 x9..x15) and fmov. Clobbers v, scratch, x17.
     * loadOperandVector - v = the 128 bit operand (a slot only). Clobbers x17.
     * storeDestination - the destination of the instruction (a slot) gets the
     *                 low 'bits' of rs. Clobbers x17. The destination must not
     *                 be a constant.
     * storeDestinationFp / storeDestinationVector - the same with v (of 'bits'
     *                 32 or 64 / 128). Clobber x17.
     */
    void loadConstant(uint rd, uint64 value, uint bits);
    void loadOperand(const SemanticOperand& operand, uint rd, uint bits);
    void loadOperandFp(const SemanticOperand& operand, uint v, uint bits,
                       uint scratch);
    void loadOperandVector(const SemanticOperand& operand, uint v);
    void storeDestination(uint rs, uint bits);
    void storeDestinationFp(uint v, uint bits);
    void storeDestinationVector(uint v);

    /*
     * ---- Labels and references (core group) ----
     * getLocalEmitterLabel - the emitter label of a local label name ("L_<n>"),
     *                 created on first use: a forward branch is written before
     *                 its label is defined. Use it with the emitter's b/bcond/
     *                 cbz/cbnz/tbz/tbnz. The label is bound by the walk when the
     *                 OP_LABEL is reached (finishOperation()).
     */
    a64::Label getLocalEmitterLabel(const cString& name);

    /*
     * ---- Control flow and exits (core group) ----
     * emitJump      - b B_<guest address> (a branch26 reference). Clobbers nothing.
     * emitJumpIf    - the guest jump taken when reg (of 'bits', an integer)
     *                 is non-zero (jumpIfNonZero) or zero. Written as the test
     *                 over the unconditional jump: cbz/cbnz skip; b B_<va>; skip.
     *                 Clobbers nothing.
     * emitExit      - leaves the code: pcRegister (a guest address, not x10) is
     *                 stored in the program counter slot, 'reason' (the exit
     *                 reason, SemanticExit) in the exit reason slot, then b to the
     *                 exit label. Clobbers x10 and x17.
     * emitExitConstant - the same with the constant guest address 'pc', which is
     *                 stored as the module base plus pc in a module relative block
     *                 (loadModuleBase(x16) is used). Clobbers x9, x10, x16, x17.
     */
    void emitJump(uint64 guestAddress);
    void emitJumpIf(uint reg, uint bits, bool jumpIfNonZero, uint64 guestAddress);
    void emitExit(uint pcRegister, uint reason);
    void emitExitConstant(uint64 pc, uint reason);

    /*
     * ---- Module relative base (module group) ----
     * loadModuleBase - rd = the module base: adrp rd, <symbol>; ldr rd, [rd, lo12]
     *                  (FIXUP_ADRP21 and FIXUP_LDST64_LO12). Clobbers rd only.
     */
    void loadModuleBase(uint rd);

    /*
     * ---- Static rounding (float and convert groups) ----
     * beginStaticRounding - saves FPCR in x16 and writes the FPCR of the block
     *                 with the RMode field of 'mode' (x17 is used). The operands
     *                 must be loaded before, and the result stored after.
     * endStaticRounding   - writes FPCR back from x16. Clobbers nothing.
     * Between the two only the FP operation itself is written: no slot access,
     * which uses x17.
     */
    void beginStaticRounding(SemanticOperation::RoundingMode mode);
    void endStaticRounding();

    /*
     * ---- Group methods (each returns true when it wrote the instruction) ----
     * lowerCore      A64Lowering.cpp (control flow, exits)
     * lowerMemory    A64LoweringMemory.cpp (data movement, fences)
     * lowerModule    A64LoweringModule.cpp
     * lowerAlu       A64LoweringAlu.cpp
     * lowerInteger   A64LoweringInteger.cpp
     * lowerFloat     A64LoweringFloat.cpp
     * lowerConvert   A64LoweringConvert.cpp
     * lowerFloatRules A64LoweringFloatRules.cpp
     * lowerWide      A64LoweringWide.cpp
     * lowerVector    A64LoweringVector.cpp
     * lowerAtomic    A64LoweringAtomic.cpp
     * A group which leaves the block (a branch, a call, a return, a trap, a
     * helper) sets m_leaves before it returns true.
     */
    bool lowerCore(const SemanticInstruction& instruction);
    bool lowerMemory(const SemanticInstruction& instruction);
    bool lowerModule(const SemanticInstruction& instruction);
    bool lowerAlu(const SemanticInstruction& instruction);
    bool lowerInteger(const SemanticInstruction& instruction);
    bool lowerFloat(const SemanticInstruction& instruction);
    bool lowerConvert(const SemanticInstruction& instruction);
    bool lowerFloatRules(const SemanticInstruction& instruction);
    bool lowerWide(const SemanticInstruction& instruction);
    bool lowerVector(const SemanticInstruction& instruction);
    bool lowerAtomic(const SemanticInstruction& instruction);
    bool lowerX87(const SemanticInstruction& instruction);

    // The x87 helpers of lowerX87() (A64LoweringX87.cpp): the 10 bytes of a
    // slot to x10 (the qword) and x11 (the word), and back; the address of
    // ST(index) into x14 (x13 and x15 are used)
    void loadExtended(uint offset);
    void storeExtended(uint offset);
    void x87RegisterAddress(const SemanticOperand& file,
                            const SemanticOperand& index,
                            const SemanticOperand& count);

    // The emitter: every instruction word of the block
    a64::A64Emitter m_emitter;

private:
    // A local label of the emitter, by the name "L_<n>"
    struct EmitterLabel {
        cString m_name;
        a64::Label m_label;
    };

    // The IR instruction being lowered (set by lowerOperation())
    const SemanticInstruction* m_instruction;
    // Set by a group which leaves the block (see lowerOperation())
    bool m_leaves;
    // True while a bracketed operation is lowered: the pinned slots are in the
    // memory, so the accesses of the slots are the memory forms
    bool m_pinsBypassed;
    // The register roles
    a64::Reg m_state;
    a64::Reg m_base;
    // The emitter labels of the local labels
    cList<EmitterLabel> m_emitterLabels;
    // The optional features, the module mode and the module base symbol
    ArmFeatureSet m_features;
    bool m_isModuleRelative;
    cString m_moduleBaseSymbol;
    // The pinned slots (A64Lowering::setPinnedSlots)
    cArray<A64Lowering::PinnedSlot> m_pinnedSlots;
    // A temporary which lives in a register: the offset of its slot and the register
    // m_whole: every mention of the temporary has the same width, so a store writes
    // the whole value and needs no merge with the old register contents (a value's
    // bytes above its width are not defined, see A64Lowering); otherwise a store keeps
    // the bytes above its width, as the memory store does
    struct TemporaryRegister {
        uint m_offset;
        uint m_register;
        bool m_whole;
    };
    // The temporaries in registers (see assignTemporaries())
    cArray<TemporaryRegister> m_temporaries;
    // The compares fused with their branches (see planCompareBranches())
    cArray<FusedCompare> m_fusedCompares;
};

#endif // __TBA_DISMOUNT_PROC_ARM_A64BLOCKLOWERING_H
