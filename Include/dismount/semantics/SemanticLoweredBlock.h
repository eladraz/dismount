#ifndef __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWEREDBLOCK_H
#define __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWEREDBLOCK_H

/*
 * SemanticLoweredBlock.h
 *
 * The target-neutral result of lowering a semantic block onto a processor:
 * the encoded code, the labels the code defines and the references the code
 * leaves for the translator to link. Also the exit reasons of translated
 * code and the names of the labels every lowering uses.
 *
 * The fixup kind of a dependency is defined by the target that wrote it:
 * 0 is a 32 bit PC relative field (the target minus the address after the
 * field), the form AMD64 and the branch fields of the other targets use.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "dismount/assembler/BinaryDependencies.h"

// The result of a lowering of one block
struct SemanticLoweredBlock {
    // A label the code defines: B_<guest address> or a local label
    struct LabelDefinition {
        LabelDefinition() : m_offset(0) {}
        // The name of the label
        cString m_name;
        // The offset in the code where the label is
        uint m_offset;
    };

    // A reference of the code to a label which is not resolved by the block
    struct LabelDependency {
        LabelDependency() : m_offset(0), m_size(4),
                            m_kind(BinaryDependencies::DEP_RELATIVE),
                            m_fixup(0) {}
        // The name of the label (B_<guest address> or the exit label)
        cString m_name;
        // The offset in the code of the field to patch
        uint m_offset;
        // The size of the field in bytes
        uint m_size;
        // How the field is computed from the address of the label
        BinaryDependencies::DependencyType m_kind;
        // The target-defined kind of the field (0: see the file comment)
        uint m_fixup;
    };

    // The encoded bytes (position independent but for the dependencies)
    cBuffer m_code;
    // The labels the code defines, by offset order
    cList<LabelDefinition> m_labels;
    // The references to resolve, by offset order
    cList<LabelDependency> m_dependencies;
};

/*
 * The exits of translated code which the runtime completes, for a lowering
 * which emits them (the A64 lowering, shown here for x86 guests)
 *
 * The lowered code writes a guest address into the program counter slot and
 * the exit reason into its slot, then leaves through the exit label. It passes
 * no arguments: the runtime reads and writes the guest state (and memory) in
 * place and continues the guest. In the module relative mode the slot holds
 * the module base plus the address.
 *
 * EXIT_HELPER | (n << 16): n is a helper number of the guest
 * (ia32dis::IA32_HELPER_*; the numbers are only ever appended), and the
 * program counter is the address AFTER the guest instruction.
 *
 *    n   name            reads                      writes
 *    0   CPUID           eax, ecx                   eax, ebx, ecx, edx
 *    1   RDTSC           -                          edx:eax
 *    5   X87_F2XM1       st0                        st0 = 2^st0 - 1
 *    6   X87_FYL2X       st0, st1                   st1 = st1 * log2(st0), pop
 *    7   X87_FYL2XP1     st0, st1                   st1 = st1 * log2(st0 + 1), pop
 *    8   X87_FPATAN      st0, st1                   st1 = atan2(st1, st0), pop
 *    9   X87_FPTAN       st0                        st0 = tan(st0), push 1.0
 *    10  X87_FSIN        st0                        st0 = sin(st0)
 *    11  X87_FCOS        st0                        st0 = cos(st0)
 *    12  X87_FSINCOS     st0                        st0 = sin(st0), push cos(st0)
 *    15  RDTSCP          -                          edx:eax, ecx (IA32_TSC_AUX)
 *
 * The x87 ones also read the control word, the tags and the top of the stack,
 * and update the status word (exception flags, C1, and C2 for an argument of
 * fptan / fsin / fcos / fsincos out of range), the tags and the top. The other
 * numbers (IN, OUT, the reciprocal estimates) have operands, and the A64
 * lowering refuses them; it never emits 4.
 *
 * EXIT_INSTRUCTION: the program counter is the address OF a guest instruction
 * which was not run at all, and there is no number. The runtime runs that one
 * instruction over the guest state, continues after it, and handles the trap
 * or memory fault it may raise. A translator which has the block can use
 * SemanticInterpreter::runGuestInstruction with the index of the instruction
 * at that address. The A64 lowering uses it for an x87 instruction with an
 * 80-bit operation which is not inline (arithmetic, conversions, compares,
 * classification). Bits 8-63 of the reason are zero.
 *
 * Where the execution continues after EXIT_HELPER and EXIT_INSTRUCTION
 *
 * A lowered block is entered only at its first guest instruction. The labels
 * B_<va> inside a block are NOT entry points: the code after an instruction
 * may use temporaries and fused flags which earlier instructions of the block
 * computed, and which an exit never wrote. So the runtime continues at the
 * start of a block: it takes the next guest address (for EXIT_HELPER the
 * program counter slot; for EXIT_INSTRUCTION the address the run of the
 * instruction gives) and runs a block which was lowered to begin there,
 * translating one if it has none, or interprets up to such a start. At the
 * exit the guest registers, memory and flags are exact: a flag which is read
 * later or is live out was written, and the block which continues computes
 * the others again.
 */

/*
 * Why translated code returned to the runtime. The values are written to the
 * exit reason slot of the guest state, and they are the values of
 * AMD64Lowering::ExitReason, which a target must keep.
 */
class SemanticExit {
public:
    enum ExitReason {
        // Not an exit
        EXIT_NONE = 0,
        // A branch to the guest address in the program counter slot
        EXIT_BRANCH = 1,
        // A call to the guest address in the program counter slot
        EXIT_CALL = 2,
        // A return to the guest address in the program counter slot
        EXIT_RETURN = 3,
        // A trap: the program counter slot holds the trapping instruction;
        // bits 8-15 are the trap kind, bits 16-63 the trap number (the A64
        // lowering keeps the reason in 32 bits and refuses a larger number)
        EXIT_TRAP = 4,
        // A runtime helper: the program counter slot holds the guest address
        // after the helper; bits 16-63 are the helper number
        EXIT_HELPER = 5,
        // A guest instruction the runtime runs: the program counter slot holds
        // the address of the instruction, which was not run. AMD64Lowering
        // does not emit it
        EXIT_INSTRUCTION = 6
    };

    // The shifts of the fields of the exit reason
    enum {
        EXIT_TRAP_KIND_SHIFT = 8,
        EXIT_TRAP_NUMBER_SHIFT = 16,
        EXIT_HELPER_NUMBER_SHIFT = 16
    };
};

/*
 * The names of the labels of lowered code. A block label is B_ and the guest
 * address in lowercase hexadecimal without 0x; a local label is L_ and its
 * number. The exit label is the neutral name "dismount_exit"; a target which
 * published an older name keeps it in its own getter (AMD64Lowering).
 */
class SemanticLabel {
public:
    // Return the name of the label of a guest address ("B_140001000")
    static cString getBlockLabel(uint64 guestAddress);

    // Return the name of the label of the exit code ("dismount_exit")
    static cString getExitLabel();

    // Return true if the name is "L_" followed by decimal digits
    static bool isLocalLabelName(const cString& name);

    // Return true if the name is "B_" followed by lowercase hexadecimal digits
    static bool isBlockLabelName(const cString& name);
};

#endif // __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWEREDBLOCK_H
