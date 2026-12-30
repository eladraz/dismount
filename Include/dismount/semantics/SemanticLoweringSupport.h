#ifndef __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWERINGSUPPORT_H
#define __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWERINGSUPPORT_H

/*
 * SemanticLoweringSupport.h
 *
 * The target-neutral part of a block lowering: the walk over the IR of a
 * block, the guest labels, the fall-through, the failure text, the local
 * label table, the operand helpers, and the float policy of the guests.
 * A target derives from BlockLoweringBase and writes only the code of each
 * IR operation.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/assembler/BinaryDependencies.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

/*
 * The walk of the IR of one block, and the services of a target's lowering.
 *
 * The walk (lower(), a driver, not virtual):
 *   - for each guest instruction of the block, at the start of its first IR
 *     instruction, the label B_<guest address> is defined at getCodeOffset()
 *     (the guest instructions without IR are defined at the end of the block);
 *   - OP_LABEL defines the local label L_<n> at getCodeOffset(); the target
 *     never sees it. A local label of the block is referred to with
 *     getLocalLabel(), and looked up with lookupLocalLabel();
 *   - a MODULE_RELATIVE constant source of an operation which has no
 *     position independent form (hasModuleRelativeForm()) throws;
 *   - every other IR instruction goes to lowerOperation();
 *   - when the block doesn't end with a branch, a trap or a helper, it
 *     continues at getFallThroughAddress() through emitFallThroughJump().
 *
 * The hooks a target implements (the contract):
 *   lowerOperation(instruction)   Write the code of one IR instruction, at
 *       getCodeOffset(), and call addDependency() for each reference to a
 *       label it doesn't resolve. The context (getIndex(), getOperation(),
 *       getTypeBits(), getGuestAddress()) is the one of the instruction. It
 *       returns true when the instruction leaves the block: a branch or a call
 *       to a non-local target, a return, a trap, a helper. It returns false
 *       otherwise, and for OP_NOP. Operations without code (OP_NOP, OP_HINT,
 *       OP_FENCE_INSTRUCTION) return false and write nothing.
 *   emitFallThroughJump(address)  Write the jump to the guest address
 *       'address' (a reference to its B_ label, resolved by the translator).
 *       It is called once, only when the block doesn't end with a leaving
 *       instruction.
 *   getCodeOffset()               The offset of the next byte written to the
 *       code of the block (the code is getResult().m_code).
 *   finishOperation(instruction)  Optional. Called after the code of each IR
 *       instruction, with that instruction (labels included, which are not
 *       passed to lowerOperation()), for a target that finishes its text
 *       then. The fall-through jump is not an IR instruction and has no call.
 *   hasModuleRelativeForm(inst)   Optional. True when the operation of the
 *       instruction lowers a MODULE_RELATIVE source. The default is false, so
 *       the base refuses such a source with "no position independent form".
 *
 * Errors: fail() and failText() throw cException with the text
 *     "<targetName> lowering: operation <name><N bits> at guest 0x<va>: <reason>"
 * for the current instruction. A target throws the same way for anything it
 * can't lower: nothing is skipped or approximated.
 *
 * NOTE: This class is not thread-safe. Only one thread can work on a single
 *       instance.
 */
class BlockLoweringBase {
public:
    // The widths a value can have, as a bit mask of the widths. An i1 is a
    // byte holding 0 or 1. WIDTH_128 is a 16 byte value (a vector or a 128
    // bit integer); it is not in WIDTH_ALL
    enum {
        WIDTH_1   = 0x01,
        WIDTH_8   = 0x02,
        WIDTH_16  = 0x04,
        WIDTH_32  = 0x08,
        WIDTH_64  = 0x10,
        WIDTH_128 = 0x20,
        // The integers of the machine
        WIDTH_INTEGERS = WIDTH_8 | WIDTH_16 | WIDTH_32 | WIDTH_64,
        // The integers and the boolean
        WIDTH_ALL = WIDTH_1 | WIDTH_INTEGERS
    };

    /*
     * block       - The block, legalized for the target
     * registerMap - Where the guest registers and the temporaries live
     * result      - The code, labels and dependencies are written here
     * targetName  - The name of the target, for the failure text ("A64")
     */
    BlockLoweringBase(const SemanticBlock& block,
                      const SemanticRegisterMap& registerMap,
                      SemanticLoweredBlock& result,
                      const cString& targetName);
    virtual ~BlockLoweringBase() {}

    // Lower the block (see the file comment). Throws if an IR instruction
    // can't be lowered
    void lower();

protected:
    // The hooks (see the file comment)
    virtual bool lowerOperation(const SemanticInstruction& instruction) = 0;
    virtual void emitFallThroughJump(uint64 address) = 0;
    virtual uint getCodeOffset() const = 0;
    virtual void finishOperation(const SemanticInstruction&) {}
    virtual bool hasModuleRelativeForm(const SemanticInstruction&) const
    {
        return false;
    }

    // The context of the IR instruction being lowered
    uint getIndex() const;
    SemanticOperation::Operation getOperation() const;
    // Its type in bits (0 for the fall-through jump)
    uint getTypeBits() const;
    // Its guest address
    uint64 getGuestAddress() const;

    const cString& getTargetName() const;
    const SemanticBlock& getBlock() const;
    const SemanticRegisterMap& getRegisterMap() const;
    SemanticLoweredBlock& getResult();

    // Throw the failure text with 'reason' for the current instruction
    void fail(const char* reason) const;
    void failText(const cString& reason) const;

    // Return the width in bits of an integer type (1 for a boolean). Throw if
    // the type isn't an integer of one of the 'widths' (a WIDTH_* mask)
    uint getWidth(const SemanticType& type, uint widths) const;
    // Return the WIDTH_* bit of a width in bits, 0 for a width without one
    static uint getWidthMask(uint bits);

    // True if the operand is a constant (an immediate or a guest address)
    static bool isConstant(const SemanticOperand& operand);
    // True if the operand is a constant with the MODULE_RELATIVE flag
    static bool isModuleRelative(const SemanticOperand& operand);
    // The value of a constant, truncated to 'bits' (1 for a boolean)
    static uint64 getConstant(const SemanticOperand& operand, uint bits);
    // The offset in the guest state of a register or a temporary. Throw for a
    // guest register that the register map keeps in a target register
    uint getSlotOffset(const SemanticOperand& operand) const;

    // The local label table (OP_LABEL). defineLocalLabel() defines a label at
    // getCodeOffset() and throws if it's defined twice; lookupLocalLabel()
    // finds a label defined so far (a forward reference is the target's to
    // keep)
    void defineLocalLabel(const cString& name);
    bool lookupLocalLabel(const cString& name, uint& offset) const;
    // The name "L_<n>" of the label operand (KIND_LABEL)
    cString getLocalLabel(const SemanticOperand& label) const;

    // Record a reference to a label the lowering doesn't resolve: 'size'
    // bytes at 'offset' of the code, of the given kind and target fixup
    void addDependency(const cString& name, uint offset, uint size,
                       BinaryDependencies::DependencyType kind, uint fixup);

private:
    // Define the B_ labels of the guest instructions that start at 'index'
    void defineGuestLabels(uint index);
    // Throw for a MODULE_RELATIVE source of an operation without that form
    void checkModuleRelative(const SemanticInstruction& instruction) const;
    // The guest address of the IR instruction 'index'
    uint64 getGuestAddress(uint index) const;
    // The address where the block continues when it doesn't branch
    uint64 getFallThroughAddress() const;

    // The block and the registers of the guest
    const SemanticBlock& m_block;
    const SemanticRegisterMap& m_map;
    // The result
    SemanticLoweredBlock& m_result;
    // The name of the target, for the failure text
    cString m_targetName;
    // The local labels defined so far
    cList<SemanticLoweredBlock::LabelDefinition> m_localLabels;
    // The IR instruction being lowered and its operation and type in bits
    uint m_index;
    SemanticOperation::Operation m_operation;
    uint m_typeBits;
};

/*
 * The float policy of a guest architecture: the choices of its floating point
 * results which the processors disagree on. The values are the ones the
 * lifters write into the IR (SemanticInstruction::setBehavior), and the
 * NaN rule is the FloatEnvironment::NanRule of the guest.
 */
struct GuestFloatRules {
    // How a NaN result is chosen, see FloatEnvironment::NanRule
    enum NanRule {
        // ARM (FPCR.DN = 0): a signaling NaN first, then the first NaN
        NAN_ARM,
        // RISC-V: always the canonical NaN
        NAN_RISCV,
        // IA-32 (SSE): the first NaN operand, quieted
        NAN_IA32
    };

    GuestFloatRules() : m_nan(NAN_IA32),
                        m_convertBehavior(SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE),
                        m_minMaxBehavior(SemanticOperation::BEHAVIOR_MINMAX_SECOND)
    {
    }

    NanRule m_nan;
    // The behavior of a float to integer conversion of a NaN or of a value out
    // of range (BEHAVIOR_CONVERT_*): the indefinite value (IA-32), saturation
    // with a NaN of zero (ARM), saturation with a NaN of the maximum (RISC-V)
    SemanticOperation::Behavior m_convertBehavior;
    // The behavior of the minimum and maximum (BEHAVIOR_MINMAX_*): the second
    // operand (IA-32 minps/maxps), the NaN propagated (ARM FMIN/FMAX), the
    // number of two (RISC-V fmin/fmax, IEEE 754 minimumNumber)
    SemanticOperation::Behavior m_minMaxBehavior;
};

/*
 * Return the float policy of a guest. Throw for a guest without one.
 * ARM (A32, T32, A64) and IA-32 (DISASSEMBLER_INTEL_32, DISASSEMBLER_AMD_64)
 * and RISC-V (RV32, RV64) are the guests.
 */
GuestFloatRules getGuestFloatRules(OpcodeSubsystems::DisassemblerType guest);

#endif // __TBA_DISMOUNT_SEMANTICS_SEMANTICLOWERINGSUPPORT_H
