#ifndef __TBA_DISMOUNT_PROC_ARM_A64LOWERING_H
#define __TBA_DISMOUNT_PROC_ARM_A64LOWERING_H

/*
 * A64Lowering.h
 *
 * The lowering of the semantic IR onto the AArch64 (A64) processor: every IR
 * instruction of a legalized block is written as A64 instruction words through
 * the typed emitter (a64::A64Emitter).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/array.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/assembler/AssemblerInterface.h"
#include "dismount/assembler/BinaryDependencies.h"

/*
 * The A64 lowering. The code generated for a block follows these rules (the
 * "register contract"). The translator which links the blocks and the code
 * which runs them rely on every one of them.
 *
 *  Guest state and the register map
 *    The guest state is a memory block which the state register points to.
 *    Every guest register lives in it at getStateOffset(id), and every IR
 *    temporary at getTemporaryOffset(n). A value of N bits occupies the low
 *    N/8 bytes of its slot (an i1 is a byte holding 0 or 1); the other bytes
 *    are not defined, so a value is always read with its own width. A 128 bit
 *    value is 16 bytes at a 16 byte aligned slot. The slots are the same as
 *    the ones of the AMD64 lowering.
 *
 *  Registers (a64::Reg numbers; the ids of SemanticRegisterMap are the
 *  ARM64_REG_X0 + n ids of the A64 description)
 *    state register  getStateRegister(), x28 by convention. Points to the
 *                    guest state. It is validated to be one of x19..x28.
 *    memory base     getMemoryBaseRegister(), x27 by convention. The bias of
 *                    the guest memory: a guest address g is at base + g, so
 *                    a guest access is [x27, x9] with the guest address in
 *                    x9. The base is validated to be one of x19..x28, other
 *                    than the state register.
 *    integer scratch x9..x15. They are free at the start of every IR
 *                    instruction and dead after it: nothing is kept in them
 *                    between two IR instructions. x9 holds the guest address
 *                    of a memory access and the program counter of an exit.
 *    IP registers    x16 and x17 (IP0 and IP1). The address of the module
 *                    base (x16), the offset of a slot or a constant which
 *                    doesn't fit an immediate (x17), the FPCR save of a static
 *                    rounding mode (x16 and x17), and the new FPCR value of a
 *                    static rounding mode (x17).
 *    FP scratch      v0..v7 and v16..v31, free like the integer scratch. The
 *                    registers v8..v15 are never written or read by the code,
 *                    so the callee saved halves d8..d15 need no saving.
 *    pinned slots    the host registers of setPinnedSlots(), chosen from
 *                    x0..x8 and x19..x26. The client loads them at entry and
 *                    stores them at exit; the lowering keeps them live across
 *                    the whole block (and across its internal loops). Inside
 *                    a block they hold their slots: an access to the slot is
 *                    a register move (see setPinnedSlots). The client keeps
 *                    the callee saved ones (x19..x26) across its own calls.
 *    temporary       the host registers of setTemporaryRegisters(), x0..x8 and
 *                    x19..x26: the block writes them, and the temporaries of the
 *                    pool live in them (see setTemporaryRegisters).
 *    never touched   x18 (the platform register of Apple and Windows, not
 *                    used on any host), x19..x26 except the state, memory
 *                    base, pinned and temporary registers (left to the
 *                    runtime and to a future register allocator), the state
 *                    and memory base
 *                    registers (x28 and x27 by convention), x29 (frame
 *                    pointer), x30 (no BL is emitted), sp (the code never uses
 *                    the host stack, there is no red zone to rely on, and no
 *                    push or pop).
 *    The emitter refuses any of these registers as an operand: the reserved
 *    mask of a block is x18, x19..x26, x29, x30 and sp, without the state,
 *    memory base and pinned registers (the only ones of x19..x28 in use).
 *    A guest register in a target register (SemanticRegisterMap::
 *    getTargetRegister() true) is refused.
 *
 *  Flags
 *    The guest flags are not a concern of the lowering: the legalizer turns
 *    every flag read and write into plain IR (compares, logic and moves into
 *    the flag registers). The NZCV flags of the host are scratch inside one IR
 *    instruction. The one exception is an integer compare fused with the branch
 *    that reads it: the compare sets NZCV and the branch consumes it, with no
 *    instruction that writes NZCV between them.
 *
 *  Floating point environment
 *    FPCR. At block entry it equals getEntryFpcr(guest, dynamic mode):
 *      RMode (bits 23:22) is the rounding mode of the guest in its dynamic
 *        mode: nearest even 00, toward +inf 01, toward -inf 10, toward zero 11.
 *      DN (bit 25) is 1 for a RISC-V guest (the default NaN is the canonical
 *        one, which is bit exact with the RISC-V result), and 0 for an ARM or
 *        an IA-32 guest (the NaN propagates its payload, as the guest does).
 *      FZ (bit 24) is 0 (denormals are not flushed) and AH (bit 1) is 0, or 1
 *        for an IA-32 or AMD64 guest when FEAT_AFP is in the features
 *        (getEntryFpcr(guest, mode, features)): the default NaN is the x86 one
 *        in hardware. The rounding bracket below saves and restores FPCR as a
 *        whole, so AH is kept inside the block.
 *    An IR instruction whose rounding mode is static and has no encoded form
 *    saves FPCR in x16, writes its RMode into x17, runs, and restores FPCR
 *    from x16 (beginStaticRounding() and endStaticRounding()). No other FPCR
 *    write is made. FPSR is not maintained: the cumulative exception flags
 *    are not set by the code (the same as the AMD64 lowering).
 *
 *    The guest float control register (ARM FPCR, RISC-V fcsr, IA-32 MXCSR) is
 *    not propagated into FPCR inside a block: the target takes its float
 *    environment from the entry state of the block
 *    (ArchitectureDescription::takesFloatEnvironmentAtEntry() is true for
 *    A64). The translator obeys three rules:
 *
 *    (i) It ends a block after any write of the guest float control register.
 *        The legalizer backs this up: a float operation which depends on the
 *        environment (ROUND_DYNAMIC, or a guest control field: flush to zero,
 *        DAZ, DN, AH, FZ16, precision, exception masks) that follows such a
 *        write in the same block is refused, with the text "the float control
 *        register is written inside the block" (SemanticLegalizer::legalize).
 *        A write followed only by other operations, or a write at the end of
 *        the block, is accepted.
 *    (ii) It builds the entry FPCR from the guest register at every block
 *        entry, or caches one translation per control value, and passes the
 *        dynamic rounding mode of the register to getEntryFpcr(guest,
 *        dynamicMode).
 *    (iii) Only the fields of getEntryFpcr() are taken from the guest: RMode
 *        from the dynamic rounding mode, DN for RISC-V only, FZ = 0 and AH = 0
 *        (AH = 1 for the IA-32 and AMD64 guests with FEAT_AFP, see above).
 *        The guest's flush to zero (ARM FZ, MXCSR FTZ), denormals are zero
 *        (MXCSR DAZ), FZ16, AH and the ARM DN bit are not propagated: a block
 *        whose entry state sets one of them runs in the interpreter. A RISC-V
 *        dynamic mode of RMM (frm = 4, no RMode field) runs in the interpreter
 *        too: getEntryFpcr() throws for it.
 *
 *  Control flow
 *    The code of a block is a sequence of instructions which falls through
 *    to its end or leaves with a jump. A jump to a guest address is
 *        b  B_<lowercase hex guest address, no 0x prefix>
 *    a branch26 reference (FIXUP_BRANCH26, see A64Emitter::patch). A
 *    conditional jump to a guest address is the inverted test over the
 *    unconditional one:
 *        cbz  w9, skip   (or cbnz: the test of the IR condition)
 *        b    B_<guest address>
 *      skip:
 *    so every reference which leaves the block is a branch26. The names are
 *    SemanticLabel::getBlockLabel() names. The lowering never defines a B_
 *    label: the translator places label B_<va> at the start of the code it
 *    generated for the block (or the guest instruction) at <va>.
 *    The local labels of a block (OP_LABEL, L_<n>) are resolved inside
 *    lowerBlock() with b.cond, cbz/cbnz and tbz/tbnz, and their range is
 *    checked. lower() refuses a block which has them.
 *    A block which doesn't end with a branch, a call, a return or a trap ends
 *    with a jump to its fall-through address (SemanticBlock::
 *    getFallThroughAddress(); when the lifter left it unset, the address after
 *    the last guest instruction of the block).
 *    A branch, a call or a return to a register or a temporary value leaves
 *    the translated code through the exit below, with the exit reason of
 *    SemanticExit. A call to a constant address is a plain jump: the return
 *    address is written to the link register by the IR itself. The link
 *    register x30 is never written by the code.
 *
 *  Exits
 *    The program counter and the exit reason are stored in the guest state
 *    (getProgramCounterOffset(), getExitReasonOffset()), and the code jumps to
 *    the exit label, a branch26 reference too:
 *        str  x9, [state, #pc]
 *        movz/movk x10, #reason
 *        str  x10, [state, #reason]
 *        b    <SemanticLabel::getExitLabel()>
 *    The exit label is the only place where the host state is restored (the
 *    entry stub below). The exit reasons and their shifts are the values of
 *    SemanticExit, identical to the AMD64 lowering. A trap stores the address of
 *    the trapping instruction; a helper stores the address after it. In a
 *    module relative block (setModuleRelative()) the trap and the helper exits
 *    store the module base plus the guest offset, and the branch exits store
 *    the guest address they were given.
 *
 *  Entry and exit of the host code
 *    The lowered code never calls out, and never returns on its own. The code
 *    is entered from a stub, which the translator or the test harness writes,
 *    with the C signature
 *        void entry(void* state, void* memoryBias);
 *    (AAPCS64: x0 is the state, x1 the memory bias, the same on every host).
 *    The stub saves the host registers it uses, sets the state and the memory
 *    base registers, writes getEntryFpcr() to FPCR, and branches to the block;
 *    the exit label restores the saved FPCR and the saved registers, and
 *    returns. The stub, with the state and memory base in x28 and x27:
 *
 *        stp  x29, x30, [sp, #-48]!     ; a 48 byte frame, 16 byte aligned
 *        mov  x29, sp
 *        stp  x27, x28, [sp, #16]       ; the callee saved registers used
 *        mrs  x9, fpcr
 *        str  x9, [sp, #32]             ; the host FPCR
 *        mov  x28, x0                   ; the state
 *        mov  x27, x1                   ; the memory base
 *        movz/movk x9, #entry FPCR
 *        msr  fpcr, x9
 *        b    <entry block>
 *      exit:                            ; SemanticLabel::getExitLabel()
 *        ldr  x9, [sp, #32]
 *        msr  fpcr, x9
 *        ldp  x27, x28, [sp, #16]
 *        ldp  x29, x30, [sp], #48
 *        ret
 *
 *    The entry FPCR is the one of getEntryFpcr(). The stub writes the entry
 *    FPCR once: the blocks change FPCR only for a static rounding mode (see
 *    Floating point environment), never the dynamic one.
 *    Apple notes: x18 is never used, the caller extends no argument (the
 *    generated code makes no call to a host function), so the differences of
 *    the variadic calls do not arise.
 *
 *  Labels and dependencies of the lowered bytes
 *    lowerBlock() fills a SemanticLoweredBlock:
 *      m_code          the encoded words (little endian, 4 bytes each), with
 *                      the fields of the references zero filled
 *      m_labels        the definitions B_<va>: the offset in m_code where the
 *                      code of each guest instruction starts
 *      m_dependencies  the references to resolve (name, the offset of the 4
 *                      byte field, DEP_RELATIVE, and the FixupKind in m_fixup:
 *                      the kind of the instruction field, see A64Emitter)
 *    To link, the translator places the code at some address P, and for each
 *    dependency d whose label is at address T:
 *        patchFixup(code, d, P, T)
 *    writes the field (branch distance, page distance, or low 12 bits).
 *    A branch distance outside +-128 MiB, a page distance outside +-4 GiB, and
 *    any distance the kind doesn't encode, are refused. The translator keeps
 *    every code region within these distances of its link targets.
 *
 *  Memory access and synchronisation
 *    A plain load or store is [base, x9] (LDR/STR with the register offset,
 *    the guest address in x9). An acquire load is ldar (ldapr when the
 *    FEAT_LRCPC flag is set); a release store is stlr. The memory base plus
 *    the guest address without an index is 'add x16, base, x9' where an
 *    address without a register offset is needed (exclusives, atomics). A
 *    fence is a dmb of its domain. The ordered accesses of the ARM and RISC-V
 *    guests are lowered as ldar, ldapr (with FEAT_LRCPC) and stlr by
 *    A64LoweringMemory.cpp. A guest with the x86 total store order gets its
 *    order from the OP_FENCE instructions the legalizer inserts, lowered as
 *    dmb barriers. A fence which orders instruction fetch
 *    (OP_FENCE_INSTRUCTION) produces no code: guest code which rewrites itself
 *    is run by the interpreter.
 *
 *  Module relative constants
 *    A MODULE_RELATIVE constant is an offset in the image of a module. Its
 *    value is the module base plus the offset, and the base is read from an
 *    8 byte slot that the client defines at the symbol set with
 *    setModuleBaseSymbol() (default "dismount_module_base"):
 *        adrp x16, <symbol>             ; FIXUP_ADRP21
 *        ldr  x16, [x16, #<symbol>]     ; FIXUP_LDST64_LO12
 *    then the offset is added. The symbol must not start with "B_" or "L_",
 *    and must not be the exit label.
 *
 *  Features
 *    setFeatures() chooses the instructions of the atomics and of the
 *    acquire loads: FEAT_LSE (the atomic memory operations), FEAT_LRCPC (ldapr),
 *    FEAT_FP16 (half precision), and FEAT_AFP (the NaN policy of the IA-32 and
 *    AMD64 guests, see getEntryFpcr and A64LoweringFloat.cpp: without it the
 *    NaN results are made exact in software). The default depends on the host:
 *    FEAT_AFP when the processor implements FPCR.AH, FEAT_LSE when
 *    the processor this process runs on implements it (cProcessorFeatures
 *    ARM64_ATOMICS), else none, and then the baseline ARMv8.0 forms
 *    (load-exclusive and store-exclusive loops, ldar and stlr). Code lowered
 *    for another host, or words that must not depend on the host, set the
 *    features explicitly.
 *
 *  NaN policy of the IA-32 and AMD64 guests
 *    The NaN results of the x86 guests (the NaN operand, its quiet form and
 *    its sign, the default NaN and the choice between two NaN operands):
 *      with FEAT_AFP they are exact for every operation of the lowering,
 *        packed float and fused multiply-add included (the hardware has the
 *        x86 rules);
 *      without FEAT_AFP (the software NaN path) they are exact for the scalar
 *        add, subtract, multiply, divide and square root only. The packed
 *        float and the fused multiply-add follow the ARM rule: the choice
 *        between two NaN operands is the ARM one (the addend first), and the
 *        default NaN of an infinity times zero with a quiet NaN addend is the
 *        default NaN. The NaN class is the x86 one in all these cases, and a
 *        single NaN operand is exact (its sign included, for the negated
 *        forms).
 *    The vfmadd, vfmsub, vfnmadd and vfnmsub negations keep the sign of a NaN
 *    operand on both paths.
 *
 *  Errors
 *    Any IR operation, width, operand or register map the lowering can't do
 *    throws cException naming the target ("A64"), the operation and the guest
 *    address: nothing is skipped or approximated. The coverage of the IR
 *    operations is the table at the top of each A64Lowering*.cpp file, and the
 *    target description (getTarget()) answers the legalizer with the same
 *    coverage.
 *
 *  How a block is lowered: lowerBlock()
 *    The block must be legalized for the A64 target first (SemanticLegalizer)
 *    with the target from getTarget().
 *
 *    SemanticLoweredBlock result;
 *    A64Lowering lowering;
 *    lowering.lowerBlock(block, registerMap, result);
 *
 * NOTE: This class is not thread-safe. Only one thread can work on a single
 *       instance.
 */
class A64Lowering : public SemanticLowering {
public:
    // Constructor: the default features and the default module base symbol
    A64Lowering();

    /*
     * The position independent form of the MODULE_RELATIVE constants (see the
     * file comment). The symbol is a dependency name like the block labels.
     *
     * Throw exception if the symbol is empty, starts with "B_" or "L_", or is
     * the exit label (SemanticLabel::getExitLabel())
     */
    void setModuleBaseSymbol(const cString& symbol);
    const cString& getModuleBaseSymbol() const;
    /*
     * The mode of a position independent block: the trap and the helper exits
     * store the module base plus the guest offset, instead of the offset. The
     * default is off
     */
    void setModuleRelative(bool isModuleRelative);
    bool isModuleRelative() const;

    /*
     * An 8 byte guest state slot kept in a host register for the whole block.
     * stateOffset is the offset of the slot in the guest state (from the state
     * register), hostRegister the number of the host register (0..8 or 19..26).
     *
     * The client loads the register from the slot at entry and stores it at
     * exit (the code does neither). Inside a block the register is the slot:
     * an access of up to 8 bytes that starts at stateOffset is a register move
     * with the width and the sign of the access (an 8 bit load is uxtb or sxtb,
     * a store is bfi #0, #8 into the register, so the other bytes keep their
     * value as in memory). An access which starts inside the slot but not at its
     * start, or which crosses it, throws. A group which reads or writes the
     * state directly (the 128 bit, vector, float, x87 and atomic groups) works
     * on the memory: the registers are stored before its instruction and
     * reloaded after it (and before any exit it takes).
     *
     * The slots must not overlap each other. A register number is refused
     * when it is 9..17 (the scratch and IP registers), 18, 27..31 (state,
     * memory base, frame, link and stack), or the register of another slot.
     * The state and memory base registers are refused by lowerBlock(), which
     * knows them. An empty array (the default) gives the same words as before.
     *
     * Throw exception for a configuration the rules above refuse
     */
    struct PinnedSlot {
        uint stateOffset;
        uint hostRegister;
    };
    void setPinnedSlots(const cArray<PinnedSlot>& slots);
    const cArray<PinnedSlot>& getPinnedSlots() const;

    /*
     * A pool of host registers in which the temporaries of a block live (the
     * bit n of the mask is the register xn; the pool is x0..x8 and x19..x26).
     * A temporary of the pool lives in its register instead of its slot, for the
     * whole of its life inside the block: a pre-pass over the block gives each
     * temporary its interval (from its first to its last mention, extended over
     * every loop of the block, a backward branch to a local label), and a linear
     * scan gives it the lowest register of the pool which is free over that
     * interval. A temporary which gets no register stays in its slot.
     *
     * Only an integer temporary of 64 bits or less is eligible, and only when
     * every instruction which mentions it is lowered by the core, memory, ALU or
     * integer groups: a temporary of another instruction (a float, a vector, a
     * 128 bit or a bracketed operation) stays in its slot. An access of a register
     * temporary is the register move of a pinned slot (see setPinnedSlots), except
     * that a store of a temporary whose mentions all have one width is a plain move
     * of the whole register: a value is read with its own width, so the bytes above
     * it need no merge. A temporary with mixed widths keeps the merge of a pinned slot.
     *
     * The temporaries are dead at the exits of a block: a value that the client
     * needs leaves through the state, and the lowering stores only the program
     * counter and the exit reason. The registers of the pool are written by the
     * block, so the client keeps the callee saved ones (x19..x26) across it.
     * A pool register which is also the state, the memory base or a pinned
     * register is refused by lowerBlock(); a register outside the pool is
     * refused here. The default (the empty pool) gives the same words as before.
     *
     * Throw exception for a register outside x0..x8 and x19..x26
     */
    void setTemporaryRegisters(uint32 registers);
    uint32 getTemporaryRegisters() const;

    /*
     * The optional features of the target (see the file comment). The default
     * is ArmFeatureSet() plus FEAT_LSE when the host implements the atomics
     * (see the file comment); none of FEAT_LRCPC or FEAT_FP16
     */
    void setFeatures(const ArmFeatureSet& features);
    const ArmFeatureSet& getFeatures() const;

    /*
     * Lower a legalized block into A64 words. See the file comment.
     *
     * block       - The block, legalized for the A64 target
     * registerMap - Where the guest registers and the temporaries live
     * result      - Replaced with the encoded block
     *
     * Throw exception if an operation can't be lowered
     */
    void lowerBlock(const SemanticBlock& block,
                    const SemanticRegisterMap& registerMap,
                    SemanticLoweredBlock& result);

    // See SemanticLowering::getTarget(): the A64 target description
    virtual ArchitectureDescriptionPtr getTarget() const;

    /*
     * See SemanticLowering::lower(). The same code as lowerBlock(), written
     * through the assembler: the words are raw bytes, and each reference is a
     * DEP_RELATIVE dependency of 4 bytes. A block with local labels is refused
     * (lowerBlock() resolves them). MODULE_RELATIVE constants are lowered with
     * the module base symbol, as in the AMD64 lowering's lower().
     */
    virtual void lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       AssemblerInterface& assembler);

    /*
     * Return the value of FPCR at the entry of a block of a guest, from the
     * guest's dynamic rounding mode (see the file comment). The rounding mode
     * is the RMode field: nearest even, toward +infinity, toward -infinity or
     * toward zero. RMode is 0 for nearest even (00), 1 for +infinity (01), 2
     * for -infinity (10) and 3 for zero (11). DN is set for the RISC-V guests
     * (DISASSEMBLER_RISCV_32 and DISASSEMBLER_RISCV_64) only, FZ and AH are 0.
     * The guest's own FZ, FZ16, AH, DAZ and DN bits are not read: the
     * translator runs such a block in the interpreter (see Floating point
     * environment).
     *
     * guest       - DISASSEMBLER_ARM_64_LE, DISASSEMBLER_INTEL_32,
     *               DISASSEMBLER_AMD_64, DISASSEMBLER_RISCV_32 or
     *               DISASSEMBLER_RISCV_64
     * dynamicMode - ROUND_NEAREST_EVEN, ROUND_TOWARD_ZERO,
     *               ROUND_TOWARD_POSITIVE or ROUND_TOWARD_NEGATIVE
     *
     * Throw exception for a guest not in the list above, and for a mode which has
     * no RMode field (ROUND_NEAREST_AWAY, ROUND_TO_ODD, ROUND_DYNAMIC): the
     * translator checks the mode first and interprets the block then.
     */
    static uint32 getEntryFpcr(OpcodeSubsystems::DisassemblerType guest,
                               SemanticOperation::RoundingMode dynamicMode);

    /*
     * The same, for the features of the lowering (setFeatures). With
     * FEAT_AFP, the IA-32 and AMD64 guests get AH (bit 1) set: the default NaN
     * of an invalid operation is then the negative one of those guests, in
     * hardware. The other guests keep AH clear. Only a host which implements
     * FEAT_AFP may run such code (the bit is RES0 elsewhere, and the default
     * NaN is then the A64 one)
     *
     * Throw exception as getEntryFpcr(guest, dynamicMode)
     */
    static uint32 getEntryFpcr(OpcodeSubsystems::DisassemblerType guest,
                               SemanticOperation::RoundingMode dynamicMode,
                               const ArmFeatureSet& features);

    /*
     * Write one reference of lowered code: the field at dep.m_offset of 'code'
     * gets the value for the fixup kind dep.m_fixup (see A64Emitter::patch).
     * 'place' is the address of the first byte of the code (the address the
     * translator placed it at), and 'target' the address of the label. Throw
     * exception if the distance doesn't fit the kind, or the field isn't zero
     */
    static void patchFixup(cBuffer& code,
                           const SemanticLoweredBlock::LabelDependency& dep,
                           uint64 place, uint64 target);

private:
    // The description of the target
    ArchitectureDescriptionPtr m_target;
    // See setFeatures()
    ArmFeatureSet m_features;
    // See setModuleBaseSymbol()
    cString m_moduleBaseSymbol;
    // See setModuleRelative()
    bool m_isModuleRelative;
    // See setPinnedSlots()
    cArray<PinnedSlot> m_pinnedSlots;
    // See setTemporaryRegisters()
    uint32 m_temporaryRegisters;
};

#endif // __TBA_DISMOUNT_PROC_ARM_A64LOWERING_H
