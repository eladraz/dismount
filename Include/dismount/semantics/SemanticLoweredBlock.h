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
        // bits 8-15 are the trap kind, bits 16-63 the trap number
        EXIT_TRAP = 4,
        // A runtime helper: the program counter slot holds the guest address
        // after the helper; bits 16-63 are the helper number
        EXIT_HELPER = 5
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
