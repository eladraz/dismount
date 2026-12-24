#ifndef __TBA_DISMOUNT_SEMANTICS_SEMANTICOPERAND_H
#define __TBA_DISMOUNT_SEMANTICS_SEMANTICOPERAND_H

/*
 * SemanticOperand.h
 *
 * An operand of a semantic IR instruction: a register of the architecture, a
 * temporary value of the block, an immediate, a guest address or a label of
 * the block.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticOperation.h"

/*
 * An operand of a SemanticInstruction.
 *
 * There is no memory operand: memory is accessed only by OP_LOAD and OP_STORE,
 * whose address is a register, a temporary or an immediate.
 *
 * NOTE: This class is a value, it can be copied freely.
 */
class SemanticOperand {
public:
    /*
     * The flags of a constant (KIND_IMMEDIATE and KIND_GUEST_ADDRESS)
     *
     * MODULE_RELATIVE: the value is an offset in the image of a position
     * independent module (an ET_DYN object translated in its link address
     * space). The run time address is the module base + the value, and the
     * base is only known at run time. The value itself is what the
     * interpreter computes with (the base is 0). The flag is set only by
     * lifters of a position independent module; the constant folding rules
     * are in foldConstants(), and the constants which are not folded reach
     * the lowering with their flag: the operations without a position
     * independent form refuse them.
     */
    enum Flag {
        NO_FLAGS = 0,
        MODULE_RELATIVE = 1
    };

    // The kind of the operand
    enum Kind {
        // The operand is not in use
        KIND_NONE,
        // A register of the ArchitectureDescription of the block. The index
        // is the register id. Sub-registers (al, ah) are registers too
        KIND_REGISTER,
        // A temporary value of the block, written once. The index is the
        // temporary number, see SemanticBlock::newTemporary()
        KIND_TEMPORARY,
        // A constant. The value is held in 64 bits and is truncated or
        // extended to the type. A wider constant is built with OP_CONCAT
        KIND_IMMEDIATE,
        // An address of the guest program (branch targets, return
        // addresses, ip-relative data)
        KIND_GUEST_ADDRESS,
        // A label inside the block, the target of a branch which stays in
        // the block (loops of rep, conditional execution). The index is the
        // label number, see SemanticBlock::newLabel() and OP_LABEL
        KIND_LABEL
    };

    /*
     * Default constructor. Construct a KIND_NONE operand
     */
    SemanticOperand();

    // Return a register operand
    static SemanticOperand registerOperand(uint registerId,
                                           const SemanticType& type);
    // Return a temporary operand
    static SemanticOperand temporary(uint temporaryIndex,
                                     const SemanticType& type);
    // Return an immediate operand. 'flags' is a combination of Flag
    static SemanticOperand immediate(int64 value, const SemanticType& type,
                                     uint8 flags = NO_FLAGS);
    // Return a guest address operand. 'flags' is a combination of Flag
    static SemanticOperand guestAddress(uint64 address,
                                        const SemanticType& type,
                                        uint8 flags = NO_FLAGS);
    // Return a label operand
    static SemanticOperand label(uint labelIndex);

    // Return the kind of the operand
    Kind getKind() const;
    // Return the type of the operand
    const SemanticType& getType() const;
    // Return the register id, the temporary index or the label index
    uint getIndex() const;
    // Return the value of an immediate or a guest address
    int64 getValue() const;
    // Return the flags of a constant (see Flag)
    uint8 getFlags() const;
    // Return true if the operand is a constant with the MODULE_RELATIVE flag
    bool isModuleRelative() const;

    /*
     * Fold an operation over two constants when at least one of them is
     * MODULE_RELATIVE. The fold is done when the result is exact for every
     * base of the module, and the type of the operation is the type of both
     * operands:
     *
     *   rel + abs = rel      abs + rel = rel      rel - abs = rel
     *   rel - rel = abs      (the difference of two offsets of one module)
     *
     * Every other operation on a MODULE_RELATIVE constant is not folded
     * (the caller emits it): abs - rel, rel + rel, and any operation other
     * than OP_ADD and OP_SUBTRACT (the result would depend on the base). The
     * flag of a folded result is the one of the rule. The operands of a
     * non-folded operation keep their flags for the lowering.
     *
     * Return true and fill 'result' if the operation is folded. Both
     * operands are constants (KIND_IMMEDIATE or KIND_GUEST_ADDRESS) and the
     * result is a KIND_IMMEDIATE of the type of 'type'.
     */
    static bool foldConstants(SemanticOperation::Operation operation,
                              const SemanticType& type,
                              const SemanticOperand& source0,
                              const SemanticOperand& source1,
                              SemanticOperand& result);

    // Return true if the operand is in use
    bool isValid() const;

    // Compare two operands
    bool operator == (const SemanticOperand& other) const;
    bool operator != (const SemanticOperand& other) const;

private:
    // See Kind
    uint8 m_kind;
    // The type of the value
    SemanticType m_type;
    // The register id, the temporary index or the label index
    uint m_index;
    // The immediate value or the guest address
    int64 m_value;
    // The flags of a constant, see Flag
    uint8 m_flags;
};

#endif // __TBA_DISMOUNT_SEMANTICS_SEMANTICOPERAND_H
