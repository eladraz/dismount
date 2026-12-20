#ifndef __TBA_DISMOUNT_SEMANTICS_SEMANTICLEGALIZER_H
#define __TBA_DISMOUNT_SEMANTICS_SEMANTICLEGALIZER_H

/*
 * SemanticLegalizer.h
 *
 * Rewrite a semantic block so that every operation is one the target
 * processor supports: split the values which are too wide for it, widen the
 * ones which are too narrow, and expand the operations it doesn't have.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/ArchitectureDescription.h"

/*
 * Rewrite a semantic block for a target processor.
 *
 * The rules, applied until every operation passes
 * ArchitectureDescription::isSupported() of the target:
 *
 *   Split    A value wider than the target is split into parts:
 *              64 bit OP_ADD on a 32 bit target -> OP_ADD + OP_ADD_CARRY
 *              512 bit vector on 128 bit NEON   -> 4 operations of 128 bit
 *   Widen    A value narrower than the target's operations is computed in
 *            a wider one and truncated:
 *              8 bit OP_ADD on ARM -> 32 bit OP_ADD + OP_TRUNCATE
 *   Expand   An operation the target doesn't have becomes a sequence:
 *              OP_POPULATION_COUNT  -> shifts, masks and additions
 *              OP_ROTATE_LEFT       -> OP_ROTATE_RIGHT by (size - count)
 *              vector OP_DIVIDE_*   -> one scalar operation per lane
 *              OP_FLOAT_* on f80    -> OP_HELPER (software x87)
 *   Flags    OP_SET_FLAGS is expanded into IR which writes the flag registers
 *            from the recipe (integer recipes, the conditional form of ccmp),
 *            and OP_TEST_FLAGS into the boolean IR of its condition. The
 *            expansion computes what the SemanticInterpreter computes.
 *   Alias    Reading a guest sub-register (w0, s0, ah) is a shift and a
 *            truncate of its parent register; writing one that zero extends
 *            its parent (w0 zeroes x0[32..63]) is a zero extend of the value
 *            into the parent; writing one that keeps the rest of its parent
 *            (IA-32 al, ah) is an insert: the parent is masked and or-ed with
 *            the value shifted to the offset. The zero registers (xzr, wzr)
 *            read as 0 and drop their writes.
 *   Memory   The guest memory model is kept on the target: an IA-32 (total
 *            store order) guest on a weak ARM target gets the fences or the
 *            acquire/release accesses that TSO implies.
 *
 * NOTE: This class is not thread-safe
 */
class SemanticLegalizer {
public:
    /*
     * The flags (SemanticFlags::Flag bits) that the successors of a block may read: every
     * flag. A flag write which no later instruction of the block reads, and which is not live
     * out, is removed by the flags rule (see liveOutFlags below).
     */
    static const uint32 ALL_FLAGS = 0x7F;

    /*
     * Constructor
     *
     * guest  - The processor the block was lifted from
     * target - The processor the block will run on
     */
    SemanticLegalizer(const ArchitectureDescriptionPtr& guest,
                      const ArchitectureDescriptionPtr& target);

    /*
     * Rewrite a block in place for the target. The registers of the block
     * are still the guest's: mapping them is the lowering's job.
     *
     * block        - A block lifted from the guest processor
     * liveOutFlags - The flags that the successors of the block may read (ALL_FLAGS keeps
     *                every flag write of the block; see expandFlags)
     *
     * Throw exception if an operation can't be legalized for the target
     * (that's a bug in the target's isSupported() or in an expansion rule)
     */
    void legalize(SemanticBlock& block, uint32 liveOutFlags = ALL_FLAGS);

    /*
     * The sub-register rule alone, exposed for the differential tests of the
     * rule (tests/TestSemanticLegalizerArm64.cpp: the rule runs on the flag
     * rows, which legalize() refuses until the flags rule is in). Rewrite a
     * block in place: a read of a sub-register is a truncate of its parent, a
     * write of one that zero extends its parent (ARM64 w0 and x0) is computed
     * in a temporary and written back, a zero register reads as 0 and its
     * writes go to a temporary nobody reads. The guest instructions keep
     * their addresses. A sub-register write which keeps the rest of its parent
     * is an insert into the parent (see below).
     *
     * RISC-V has sub-registers too: fflags (bits 0-4 of fcsr) and vxsat (bit
     * 0 of vcsr) are read as a truncate of their parent, and the writes of
     * them are refused (no zero extension), as are frm (fcsr bits 5-7) and
     * vxrm (vcsr bits 1-2), which have a bit offset. RISC-V x0 is a zero
     * register, so it reads as 0 and its writes are dropped.
     *
     * IA-32 has the sub-registers which keep the rest of their parent (al,
     * ah, ax): a write of one is an insert, parent = (parent & ~(m << o)) |
     * (zext(value) << o), with m the field mask and o its bit offset. The
     * insert covers a field of 8, 16 or 32 bits in a parent of at most 64
     * bits. The fields of other widths (RISC-V fflags, vxsat, frm, vxrm), the
     * flags, and the x87 fields (IA-32 fpu_top, fpu_c0..3, mm0..7) are refused
     * for writes; reads of a field of a width other than 8, 16, 32 or 64 are
     * refused too.
     *
     * block - A block lifted from the guest processor
     *
     * Throw exception for a sub-register which is not a plain part of a full
     * register (a parent of its own), and for a sub-register write which the
     * insert does not cover. The block is unchanged then.
     */
    void expandSubRegisters(SemanticBlock& block);

    /*
     * The flags rule alone, exposed for the same reason. Rewrite a
     * block in place: every OP_SET_FLAGS becomes IR which writes the flag
     * registers of the architecture from the recipe (see
     * SemanticOperation::FlagRecipe), every OP_TEST_FLAGS becomes the boolean
     * IR of its condition. The flags which the architecture has no register
     * for are constants (ARM has no parity flag): they are not written and
     * they read as 0. The other instructions, and the numbering of the
     * temporaries and labels, are kept. A block without flag operations is
     * unchanged.
     *
     * The recipes expanded are ADD, SUBTRACT, LOGIC, SHIFT_LEFT,
     * SHIFT_RIGHT_LOGICAL, SHIFT_RIGHT_ARITHMETIC, ROTATE_LEFT, ROTATE_RIGHT,
     * MULTIPLY_UNSIGNED, MULTIPLY_SIGNED, EXPLICIT and FLOAT_COMPARE;
     * FLAGS_PREDICATE_TEST is refused.
     *
     * The emitted IR uses the integer compare, the boolean and integer logic,
     * the shifts, the moves and the truncations and extensions; a float compare
     * recipe emits OP_COMPARE on the float type with the COND_FLOAT conditions
     * (the target must lower them, see SemanticOperation::Condition).
     *
     * The fusion (fuse = true, the default): a test of the flags which
     * follows an unconditional OP_SET_FLAGS of all of N Z C V (the A64 compare
     * and the plain add, or a logic result) computes its condition from the
     * operands with a compare, not from the flag registers, when that flag
     * write is overwritten by a later write of all of N Z C V before any join,
     * branch or effect of the block. The operands must hold the same values
     * at the test (the registers they read are checked). A flag write which a
     * later write overwrites before any read is removed. fuse = false gives
     * the expansion alone, which the tests compare the fused block with.
     *
     * The dead flag writes (an OP_MOVE of a flag register that no later instruction reads
     * before it writes it again) are removed when the block is fused, and always when
     * liveOutFlags is not ALL_FLAGS. A flag write which is not read in the block and not in
     * liveOutFlags is removed too, up to the end of the block or a branch that leaves it. A
     * flag write of DF is never removed. With a memory access (or a fault) in between, the
     * write is kept while setPreciseFlagsAtFaults is true, which is the default.
     *
     * block        - A block lifted from the guest processor
     * fuse         - The fusion described above
     * liveOutFlags - The flags that the successors may read (ALL_FLAGS: all of them)
     *
     * Throw exception for a recipe or a condition the rule doesn't expand
     * yet, and for a flag operation at a width the rule doesn't handle. The
     * block is unchanged then.
     */
    void expandFlags(SemanticBlock& block, bool fuse = true,
                     uint32 liveOutFlags = ALL_FLAGS);

    /*
     * False: a memory access (or an instruction that may fault) is not a barrier of the dead
     * flag removal, so the guest flags need not be exact at a fault. Used for IA-32 guests,
     * where a hardware fault is fatal (phase six). Default true: exact flags at a fault.
     */
    void setPreciseFlagsAtFaults(bool precise);

private:
    // Remove OP_SET_FLAGS whose flags are not read before they are written
    // again, and the temporaries which are not read
    void removeDeadValues(SemanticBlock& block);
    // Split values which are wider than the target supports
    void splitWideValues(SemanticBlock& block);
    // Widen values which are narrower than the target supports
    void widenNarrowValues(SemanticBlock& block);
    // Expand the operations the target doesn't support
    void expandOperations(SemanticBlock& block);
    // Add the fences that the guest memory model needs on the target
    void enforceMemoryModel(SemanticBlock& block);

    // The processor the block was lifted from
    ArchitectureDescriptionPtr m_guest;
    // The processor the block will run on
    ArchitectureDescriptionPtr m_target;
    // The flags are exact at a memory access or a fault (see setPreciseFlagsAtFaults)
    bool m_preciseFlagsAtFaults;
};

#endif // __TBA_DISMOUNT_SEMANTICS_SEMANTICLEGALIZER_H
