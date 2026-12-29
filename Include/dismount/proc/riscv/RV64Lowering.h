#ifndef __TBA_DISMOUNT_PROC_RISCV_RV64LOWERING_H
#define __TBA_DISMOUNT_PROC_RISCV_RV64LOWERING_H

/*
 * RV64Lowering.h
 *
 * The lowering of the semantic IR onto the RISC-V 64 bit processor (RV64GC):
 * every IR instruction of a legalized block is written as RV64 instruction
 * words through the typed emitter (rv64::RV64Emitter, private).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/assembler/AssemblerInterface.h"
#include "dismount/assembler/BinaryDependencies.h"

/*
 * The RV64 lowering. The code generated for a block follows these rules (the
 * "register contract"). The translator which links the blocks and the code
 * which runs them rely on every one of them.
 *
 *  Guest state (the slots)
 *    The guest state is a memory block which the state register points to
 *    (biased, see getStateBias()). Every guest register lives in it at
 *    getStateOffset(id), every IR temporary at getTemporaryOffset(n). A value
 *    of N bits occupies the low N/8 bytes of its slot (an i1 is a byte holding
 *    0 or 1); the other bytes are not defined, so a value is read with its own
 *    width. A 128 bit value is 16 bytes at a 16 byte aligned slot. The slots
 *    are the ones of the AMD64 and A64 lowerings.
 *
 *  Registers (rv64::Reg; the ids of SemanticRegisterMap are the RISCV_REG_X0+n)
 *    state register   getStateRegister(), s11 (x27) by convention. It holds
 *                     the state plus getStateBias() (2048): the slot at offset
 *                     off is at off - 2048 (s11), so offsets 0..4095 are one
 *                     load or store. Validated to be one of s1-s11.
 *    memory base      getMemoryBaseRegister(), s10 (x26) by convention. A
 *                     guest address g is at base + g: a guest access is
 *                     'add a0, s10, a0' then 'load or store 0(a0)' with the guest
 *                     address in a0. Validated to be one of s1-s11, not the
 *                     state register.
 *    integer scratch  a0-a7 and t0-t4 (x10-x17, x5-x7, x28, x29). Free at the
 *                     start of every IR instruction and dead after it. a0
 *                     holds the guest address of an access and the program
 *                     counter of an exit.
 *    reserved scratch t5 (x30): the module base, and the auipc register of an
 *                     external jump in a module block. t6 (x31): far slot
 *                     offsets, the second register of a two-register constant,
 *                     and the auipc register of an external jump.
 *    FP scratch       ft0-ft11 (f0-f7, f28-f31) and fa0-fa7 (f10-f17), free
 *                     like the integer scratch. fs0-fs11 (f8, f9, f18-f27) are
 *                     never touched, so nothing callee saved needs saving.
 *    never touched    x0 as a destination (only as the discard of jal, jalr
 *                     and csrrw), ra (no call is emitted), sp (no host stack),
 *                     gp (the global pointer of the host's linker relaxation),
 *                     tp (the thread pointer), s0, and s1-s9 except the state
 *                     and memory base (left to a future register allocator).
 *                     The emitter refuses these as operands (its reserved
 *                     mask), and a guest register in a target register is
 *                     refused.
 *
 *  Flags
 *    RISC-V has no flags register. The legalizer turns every flag read and
 *    write into plain IR (compares and logic into the flag slots), so nothing
 *    is kept in a host register between two IR instructions.
 *
 *  Floating point environment
 *    frm. At block entry it equals getEntryFrm(guest, dynamic mode). Blocks
 *    never write frm: a static rounding mode is the rm field of its
 *    instruction (all five IEEE modes, RMM included), and ROUND_DYNAMIC is
 *    rm = DYN. fflags are not maintained (a sequence may clear and read them
 *    as scratch, as round-to-odd does). NaN results are the canonical NaN.
 *
 *  Control flow
 *    A jump to a guest address is
 *        auipc t6, 0 ; jalr zero, 0(t6)      (B_<va>, FIXUP_PCREL_JALR, +-2 GiB)
 *    or, with setNearLinks(true), 'jal zero, B_<va>' (FIXUP_JAL20, +-1 MiB).
 *    A conditional jump is the inverted test over it ('beqz a0, skip; <jump>;
 *    skip:'), so every reference which leaves the block is one kind. Local
 *    labels use the B-type branches; a block whose local branch is out of
 *    range is lowered again in the long form. The names are
 *    SemanticLabel::getBlockLabel(). The lowering never defines a B_ label:
 *    the translator places B_<va> at the code of the guest instruction at <va>.
 *    A block which doesn't end with a branch, a call, a return or a trap ends
 *    with a jump to its fall-through address. A branch, call or return to a
 *    register leaves through the exit below with the reason of SemanticExit.
 *    The link register ra is never written by the code.
 *
 *  Exits
 *    The pc and the exit reason are stored in the guest state
 *    (getProgramCounterOffset(), getExitReasonOffset()), then the code jumps
 *    to SemanticLabel::getExitLabel() ("dismount_exit"), which is the only
 *    place where the host state is restored:
 *        sd  a0, pc(s11) ; li a1, reason ; sd a1, reason(s11)
 *        jump to dismount_exit (auipc t6 + jalr, or jal)
 *    In a module relative block the trap and helper exits store the module
 *    base plus the guest offset.
 *
 *  Entry and exit of the host code
 *    The lowered code never calls out and never returns on its own. A stub
 *    (written by the translator or the harness) has the C signature
 *        void entry(void* state, void* memoryBias);      (LP64D: a0, a1)
 *    It saves ra, s10, s11 and the host frm on its stack, sets s11 = state +
 *    2048 and s10 = memoryBias, writes getEntryFrm() to frm, and jumps to the
 *    block. dismount_exit restores frm, s10, s11, ra and sp, and returns:
 *        addi sp, sp, -32 ; sd ra, 24(sp) ; sd s11, 16(sp) ; sd s10, 8(sp)
 *        frrm t0 ; sd t0, 0(sp)
 *        addi s11, a0, 2047 ; addi s11, s11, 1 ; mv s10, a1
 *        li t0, <entry frm> ; fsrm t0 ; <jump to the block>
 *      dismount_exit:
 *        ld t0, 0(sp) ; fsrm t0 ; ld s10, 8(sp) ; ld s11, 16(sp)
 *        ld ra, 24(sp) ; addi sp, sp, 32 ; ret
 *
 *  Labels and dependencies of the lowered bytes
 *    lowerBlock() fills a SemanticLoweredBlock: m_code (little endian words),
 *    m_labels (B_<va> definitions, offsets in m_code) and m_dependencies (the
 *    references, with their field offset, DEP_RELATIVE and the FixupKind of
 *    rv64::FixupKind). To link, the translator places the code at P and, for
 *    each dependency whose label is at T, calls patchFixup(code, dep, P, T).
 *
 *  Memory access and synchronisation
 *    A plain access is a load or store at the host address of the guest
 *    address (base plus address). OP_FENCE is 'fence pred, succ' of its
 *    FENCE_* sets; OP_FENCE_INSTRUCTION produces no code. Atomics use the
 *    A extension (LR/SC for 8 and 16 bits, and the compare and swap).
 *
 *  Module relative constants
 *    A MODULE_RELATIVE constant is the module base plus an offset. The base is
 *    read from an 8 byte slot which the client defines at the symbol set with
 *    setModuleBaseSymbol() (default "dismount_module_base"):
 *        auipc t5, %pcrel_hi(symbol) ; ld t5, %pcrel_lo(symbol)   (FIXUP_PCREL_LD)
 *    then the offset is added. The symbol must not start with "B_" or "L_",
 *    and must not be the exit label.
 *
 *  Features
 *    setFeatures() chooses the optional extensions (Zba, Zbb, ...). The
 *    default is the base RV64GC, so words do not depend on the build host.
 *    The lowering writes an extension's instruction only when the set has it.
 *
 *  Errors
 *    Any IR operation, width, operand or register map the lowering can't do
 *    throws cException naming the target ("RV64"), the operation and the guest
 *    address: nothing is skipped or approximated. The coverage is the table at
 *    the top of each RV64Lowering*.cpp file, and getTarget() answers the
 *    legalizer with the same coverage.
 *
 *  How a block is lowered: lowerBlock()
 *    The block must be legalized for the RV64 target first (SemanticLegalizer)
 *    with the target from getTarget().
 *
 *    SemanticLoweredBlock result;
 *    RV64Lowering lowering;
 *    lowering.lowerBlock(block, registerMap, result);
 *
 * NOTE: This class is not thread-safe. Only one thread can work on a single
 *       instance.
 */
class RV64Lowering : public SemanticLowering {
public:
    // Constructor: the base features and the default module base symbol
    RV64Lowering();

    /*
     * The position independent form of the MODULE_RELATIVE constants (see the
     * file comment). Throw exception if the symbol is empty, starts with "B_"
     * or "L_", or is the exit label (SemanticLabel::getExitLabel())
     */
    void setModuleBaseSymbol(const cString& symbol);
    const cString& getModuleBaseSymbol() const;
    // The trap and helper exits store the module base plus the guest offset
    void setModuleRelative(bool isModuleRelative);
    bool isModuleRelative() const;

    // The optional extensions of the target (see the file comment)
    void setFeatures(const RiscvFeatureSet& features);
    const RiscvFeatureSet& getFeatures() const;

    /*
     * The jump form of the guest references: false (the default) writes
     * auipc+jalr (+-2 GiB), true writes jal (+-1 MiB, one word)
     */
    void setNearLinks(bool nearLinks);
    bool isNearLinks() const;

    /*
     * Lower a legalized block into RV64 words. See the file comment.
     *
     * block       - The block, legalized for the RV64 target
     * registerMap - Where the guest registers and the temporaries live
     * result      - Replaced with the encoded block
     *
     * Throw exception if an operation can't be lowered, or the state or the
     * memory base is not one of s1-s11
     */
    void lowerBlock(const SemanticBlock& block,
                    const SemanticRegisterMap& registerMap,
                    SemanticLoweredBlock& result);

    // See SemanticLowering::getTarget(): the RV64 target description
    virtual ArchitectureDescriptionPtr getTarget() const;

    /*
     * See SemanticLowering::lower(). Through the assembler the lowering writes
     * the words of lowerBlock(), but its references are plain DEP_RELATIVE
     * dependencies: the fixup kind is dropped, so a generic linker would write
     * a raw value over a B, J or auipc+jalr word. Only lowerBlock() with
     * patchFixup() links RV64 code
     */
    virtual void lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       AssemblerInterface& assembler);

    /*
     * Return the frm value at the entry of a block of a guest, from the
     * guest's dynamic rounding mode: RNE 0, RTZ 1, RDN 2, RUP 3, and RMM 4 for
     * a RISC-V guest (the RISC-V unprivileged specification, "Floating-Point
     * Control and Status Register", the rm encodings). The same for every
     * guest, so the guest only checks that it is one of the RISC-V, ARM or
     * IA-32 processors.
     *
     * guest       - DISASSEMBLER_RISCV_32, DISASSEMBLER_RISCV_64,
     *               DISASSEMBLER_ARM_64_LE, DISASSEMBLER_INTEL_32 or
     *               DISASSEMBLER_AMD_64
     * dynamicMode - ROUND_NEAREST_EVEN, ROUND_TOWARD_ZERO, ROUND_TOWARD_NEGATIVE
     *               or ROUND_TOWARD_POSITIVE; ROUND_NEAREST_AWAY (RMM) for a
     *               RISC-V guest only
     *
     * Throw exception for another guest, for ROUND_NEAREST_AWAY with an ARM or
     * IA-32 guest (their control registers have no RMM), and for a mode which
     * is not a dynamic one (ROUND_TO_ODD, ROUND_DYNAMIC)
     */
    static uint getEntryFrm(OpcodeSubsystems::DisassemblerType guest,
                            SemanticOperation::RoundingMode dynamicMode);

    // The bias of the state register: the slot at offset off is at off - bias
    static uint getStateBias();

    /*
     * Write one reference of lowered code: the field at dep.m_offset of 'code'
     * gets the value for the fixup kind dep.m_fixup (see RV64Emitter::patch).
     * 'place' is the address of the first byte of the code, and 'target' the
     * address of the label. Throw exception if the distance doesn't fit the
     * kind, or the reference is not a relative one
     */
    static void patchFixup(cBuffer& code,
                           const SemanticLoweredBlock::LabelDependency& dep,
                           uint64 place, uint64 target);

private:
    // The description of the target
    ArchitectureDescriptionPtr m_target;
    // See setFeatures()
    RiscvFeatureSet m_features;
    // See setModuleBaseSymbol()
    cString m_moduleBaseSymbol;
    // See setModuleRelative()
    bool m_isModuleRelative;
    // See setNearLinks()
    bool m_nearLinks;
};

#endif // __TBA_DISMOUNT_PROC_RISCV_RV64LOWERING_H
