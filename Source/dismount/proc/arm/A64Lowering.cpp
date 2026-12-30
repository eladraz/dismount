/*
 * A64Lowering.cpp
 *
 * The driver of the A64 lowering: the public class, the register validation,
 * the walk of a block (BlockLowering), the slots, constants and operands, the
 * labels, the exits and the core group (control flow, exits, traps, helpers).
 * The conventions are documented in A64Lowering.h.
 *
 * Coverage of the IR operations of this file (an operation which is not DONE
 * throws "A64 lowering: operation <name> at guest 0x<va>: ..."):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_NOP                             DONE   nothing
 *   OP_HINT                            DONE   nothing
 *   OP_LABEL                           DONE   local label L_<n>, bound by finishOperation()
 *   OP_BRANCH                          DONE   b B_<va>; label: b L_<n>; register: exit EXIT_BRANCH
 *   OP_BRANCH_CONDITIONAL              DONE   cbnz over b B_<va>; label: cbnz L_<n>; register: refused
 *   OP_BRANCH_INDIRECT                 DONE   constant: b B_<va>; register: exit EXIT_BRANCH
 *   OP_CALL                            DONE   constant: b B_<va>; register: exit EXIT_CALL
 *   OP_RETURN                          DONE   constant: b B_<va>; register: exit EXIT_RETURN
 *   OP_TRAP                            DONE   exit EXIT_TRAP, pc = the trapping instruction
 *   OP_HELPER                          DONE   exit EXIT_HELPER, pc = after the guest instruction
 *   other operations                   TODO   the groups of the other files (data movement: A64LoweringMemory.cpp)
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/os/processorFeatures.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/proc/arm/A64TargetArchitecture.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "A64BlockLowering.h"

namespace {

// The integer value truncated to 'bits' (an i1 is 0 or 1)
uint64 truncateTo(uint64 value, uint bits)
{
    if (bits == 1)
        return value & 1;
    if (bits < 64)
        return value & (((uint64)1 << bits) - 1);
    return value;
}

// The number of the general register of a target register id, when it is one of x19..x28
bool getStateOrBaseNumber(uint id, uint& number)
{
    const uint x0 = (uint)armdis::ARM64_REG_X0;
    if ((id < x0) || (id > x0 + 30))
        return false;
    number = id - x0;
    return (number >= 19) && (number <= 28);
}

// The exit reason of a trap or a helper, which the exit stores as 32 bits
uint exitReason(uint64 reason)
{
    if ((reason >> 32) != 0)
        XSTL_THROW(cException,
                   cString("A64 lowering: the number doesn't fit the exit "
                           "reason").getBuffer(),
                   EXCEPTION_FAILED);
    return (uint)reason;
}

} // namespace

namespace a64lowering {

bool isSupportedCore(SemanticOperation::Operation operation, const SemanticType&)
{
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_LABEL:
    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_CONDITIONAL:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
    case SemanticOperation::OP_TRAP:
    case SemanticOperation::OP_HELPER:
        return true;
    default:
        return false;
    }
}

uint getRoundingField(SemanticOperation::RoundingMode mode)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_NEAREST_EVEN:
        return 0;
    case SemanticOperation::ROUND_TOWARD_POSITIVE:
        return 1;
    case SemanticOperation::ROUND_TOWARD_NEGATIVE:
        return 2;
    case SemanticOperation::ROUND_TOWARD_ZERO:
        return 3;
    default:
        XSTL_THROW(cException,
                   cString("A64 lowering: the rounding mode has no FPCR "
                           "RMode field").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

} // namespace a64lowering

BlockLowering::BlockLowering(const SemanticBlock& block,
                             const SemanticRegisterMap& registerMap,
                             SemanticLoweredBlock& result,
                             const ArmFeatureSet& features,
                             bool isModuleRelative,
                             const cString& moduleBaseSymbol) :
    BlockLoweringBase(block, registerMap, result, cString("A64")),
    m_instruction(NULL),
    m_leaves(false),
    m_state(a64::X28),
    m_base(a64::X27),
    m_features(features),
    m_isModuleRelative(isModuleRelative),
    m_moduleBaseSymbol(moduleBaseSymbol)
{
    // The state and the memory base: distinct, and in x19..x28
    uint state = 0;
    uint base = 0;
    if (!getStateOrBaseNumber(registerMap.getStateRegister(), state) ||
        !getStateOrBaseNumber(registerMap.getMemoryBaseRegister(), base))
    {
        XSTL_THROW(cException,
                   cString("A64 lowering: the state and the memory base must "
                           "be x19-x28").getBuffer(),
                   EXCEPTION_FAILED);
    }
    if (state == base)
    {
        XSTL_THROW(cException,
                   cString("A64 lowering: the state and the memory base are "
                           "the same register").getBuffer(),
                   EXCEPTION_FAILED);
    }
    m_state = (a64::Reg)state;
    m_base = (a64::Reg)base;

    // Never written: x18, x19..x26 (but the state and base), x29, x30 and sp
    uint32 reserved = 0x00040000u | 0x07F80000u | 0xE0000000u;
    reserved &= ~((1u << state) | (1u << base));
    m_emitter.setReservedRegisters(reserved);

    // A guest register which lives in a target register is refused
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        for (uint s = 0; s <= SemanticInstruction::MAX_SOURCES; s++)
        {
            const SemanticOperand& operand = (s == 0) ? (*i).getDestination() :
                                                        (*i).getSource(s - 1);
            uint targetRegister = 0;
            if ((operand.getKind() == SemanticOperand::KIND_REGISTER) &&
                registerMap.getTargetRegister(operand.getIndex(), targetRegister))
            {
                XSTL_THROW(cException,
                           cString("A64 lowering: a guest register which lives "
                                   "in a target register is not implemented").getBuffer(),
                           EXCEPTION_FAILED);
            }
        }
    }
}

bool BlockLowering::lowerOperation(const SemanticInstruction& instruction)
{
    m_instruction = &instruction;
    m_leaves = false;
    // lowerX87 first: a guest instruction with an 80-bit operation which is not
    // inline is one helper exit, and no other group may lower its operations
    if (lowerX87(instruction) || lowerCore(instruction) || lowerMemory(instruction) ||
        lowerModule(instruction) ||
        lowerAlu(instruction) || lowerInteger(instruction) ||
        lowerFloat(instruction) || lowerConvert(instruction) ||
        lowerFloatRules(instruction) || lowerWide(instruction) ||
        lowerVector(instruction) || lowerAtomic(instruction))
    {
        return m_leaves;
    }
    fail("the operation is not implemented");
    return false;
}

void BlockLowering::emitFallThroughJump(uint64 address)
{
    emitJump(address);
}

uint BlockLowering::getCodeOffset() const
{
    return m_emitter.getOffset();
}

void BlockLowering::finishOperation(const SemanticInstruction& instruction)
{
    if (instruction.getOperation() != SemanticOperation::OP_LABEL)
        return;
    m_emitter.bind(getLocalEmitterLabel(getLocalLabel(instruction.getSource(0))));
}

void BlockLowering::finishBlock()
{
    // Every label used or bound by the block must be defined by the block
    for (cList<EmitterLabel>::iterator l = m_emitterLabels.begin();
         l != m_emitterLabels.end(); l++)
    {
        uint offset = 0;
        if (!lookupLocalLabel((*l).m_name, offset))
            XSTL_THROW(cException,
                       cString("A64 lowering: a branch to a label which the "
                               "block doesn't define").getBuffer(),
                       EXCEPTION_FAILED);
    }
    m_emitter.finish();

    SemanticLoweredBlock& result = getResult();
    const cBuffer& code = m_emitter.getCode();
    result.m_code = cBuffer(code.getSize());
    for (uint i = 0; i < code.getSize(); i++)
        result.m_code[i] = code[i];
    const cList<a64::A64Emitter::External>& externals = m_emitter.getExternals();
    for (cList<a64::A64Emitter::External>::iterator e = externals.begin();
         e != externals.end(); e++)
    {
        addDependency((*e).m_name, (*e).m_offset, 4,
                      BinaryDependencies::DEP_RELATIVE, (uint)(*e).m_kind);
    }
}

a64::Label BlockLowering::getLocalEmitterLabel(const cString& name)
{
    for (cList<EmitterLabel>::iterator l = m_emitterLabels.begin();
         l != m_emitterLabels.end(); l++)
    {
        if ((*l).m_name == name)
            return (*l).m_label;
    }
    EmitterLabel entry;
    entry.m_name = name;
    entry.m_label = m_emitter.newLabel();
    m_emitterLabels.append(entry);
    return entry.m_label;
}

const SemanticInstruction& BlockLowering::getInstruction() const
{
    return *m_instruction;
}

a64::Reg BlockLowering::getStateReg() const
{
    return m_state;
}

a64::Reg BlockLowering::getBaseReg() const
{
    return m_base;
}

a64::Width BlockLowering::widthOf(uint bits)
{
    return (bits == 64) ? a64::Width::X : a64::Width::W;
}

a64::MemSize BlockLowering::memSizeOf(uint bits)
{
    switch (bits)
    {
    case 1:
    case 8:   return a64::MemSize::SZ8;
    case 16:  return a64::MemSize::SZ16;
    case 32:  return a64::MemSize::SZ32;
    case 64:  return a64::MemSize::SZ64;
    case 128: return a64::MemSize::SZ128;
    default:
        XSTL_THROW(cException,
                   cString("A64 lowering: no access size of this width").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

void BlockLowering::accessSlot(a64::MemOp op, uint rt, uint offset,
                               a64::MemSize size, bool signExtend,
                               a64::Width width)
{
    if (m_emitter.ldst(op, size, signExtend, width, (a64::Reg)rt, m_state, offset))
        return;
    m_emitter.moveImmediate(a64::Width::X, a64::X17, offset);
    m_emitter.ldstReg(op, size, signExtend, width, (a64::Reg)rt, m_state, a64::X17);
}

void BlockLowering::accessSlotFp(a64::MemOp op, uint v, uint offset,
                                 a64::MemSize size)
{
    if (m_emitter.ldstFp(op, size, v, m_state, offset))
        return;
    m_emitter.moveImmediate(a64::Width::X, a64::X17, offset);
    m_emitter.ldstFpReg(op, size, v, m_state, a64::X17);
}

void BlockLowering::loadSlot(uint rt, uint offset, uint bits)
{
    accessSlot(a64::MemOp::LOAD, rt, offset, memSizeOf(bits), false, widthOf(bits));
}

void BlockLowering::storeSlot(uint rt, uint offset, uint bits)
{
    accessSlot(a64::MemOp::STORE, rt, offset, memSizeOf(bits), false, widthOf(bits));
}

void BlockLowering::loadConstant(uint rd, uint64 value, uint bits)
{
    m_emitter.moveImmediate(widthOf(bits), (a64::Reg)rd, truncateTo(value, bits));
}

void BlockLowering::loadOperand(const SemanticOperand& operand, uint rd, uint bits)
{
    if (isModuleRelative(operand))
    {
        // The value is the module base plus the offset: x16 holds the base, and
        // x17 the offset when it doesn't fit the add immediate
        if ((rd == 16) || (rd == 17))
            fail("a module relative constant is not loaded into x16 or x17");
        loadModuleBase(16);
        const uint64 offset = getConstant(operand, 64);
        if (offset < 4096)
        {
            m_emitter.addImm(a64::Width::X, (a64::Reg)rd, a64::X16, (uint)offset);
        } else
        {
            m_emitter.moveImmediate(a64::Width::X, a64::X17, offset);
            m_emitter.addReg(a64::Width::X, (a64::Reg)rd, a64::X16, a64::X17);
        }
        // Zero extended to the width (the sum is 64 bits)
        if ((bits < 64) && !m_emitter.logicImm(a64::LogicOp::AND, a64::Width::X,
                                               (a64::Reg)rd, (a64::Reg)rd,
                                               truncateTo(~(uint64)0, bits)))
            fail("the width has no mask encoding");
        return;
    }
    if (isConstant(operand))
    {
        loadConstant(rd, getConstant(operand, bits), bits);
        return;
    }
    loadSlot(rd, getSlotOffset(operand), bits);
}

void BlockLowering::loadOperandFp(const SemanticOperand& operand, uint v,
                                  uint bits, uint scratch)
{
    if ((bits != 32) && (bits != 64))
        fail("a scalar float of this width is not implemented");
    if (isModuleRelative(operand))
    {
        // The integer value (x9..x15 scratch), then the move to the FP register
        loadOperand(operand, scratch, bits);
        m_emitter.fmovFromGp(widthOf(bits), (bits == 64) ? a64::FpType::D64 :
                             a64::FpType::S32, v, (a64::Reg)scratch);
        return;
    }
    if (isConstant(operand))
    {
        loadConstant(scratch, getConstant(operand, bits), bits);
        m_emitter.fmovFromGp(widthOf(bits), (bits == 64) ? a64::FpType::D64 :
                             a64::FpType::S32, v, (a64::Reg)scratch);
        return;
    }
    accessSlotFp(a64::MemOp::LOAD, v, getSlotOffset(operand), memSizeOf(bits));
}

void BlockLowering::loadOperandVector(const SemanticOperand& operand, uint v)
{
    if (isConstant(operand))
        fail("a 128 bit constant is not implemented");
    accessSlotFp(a64::MemOp::LOAD, v, getSlotOffset(operand), a64::MemSize::SZ128);
}

void BlockLowering::storeDestination(uint rs, uint bits)
{
    storeSlot(rs, getSlotOffset(getInstruction().getDestination()), bits);
}

void BlockLowering::storeDestinationFp(uint v, uint bits)
{
    accessSlotFp(a64::MemOp::STORE, v, getSlotOffset(getInstruction().getDestination()),
                 memSizeOf(bits));
}

void BlockLowering::storeDestinationVector(uint v)
{
    accessSlotFp(a64::MemOp::STORE, v, getSlotOffset(getInstruction().getDestination()),
                 a64::MemSize::SZ128);
}

void BlockLowering::emitJump(uint64 guestAddress)
{
    m_emitter.bExternal(SemanticLabel::getBlockLabel(guestAddress));
}

void BlockLowering::emitJumpIf(uint reg, uint bits, bool jumpIfNonZero,
                               uint64 guestAddress)
{
    // The guest jump is over the inverted test: skip when it is not taken
    const a64::Label skip = m_emitter.newLabel();
    if (jumpIfNonZero)
        m_emitter.cbz(widthOf(bits), (a64::Reg)reg, skip);
    else
        m_emitter.cbnz(widthOf(bits), (a64::Reg)reg, skip);
    emitJump(guestAddress);
    m_emitter.bind(skip);
}

void BlockLowering::emitExit(uint pcRegister, uint reason)
{
    storeSlot(pcRegister, getRegisterMap().getProgramCounterOffset(), 64);
    loadConstant(10, reason, 64);
    storeSlot(10, getRegisterMap().getExitReasonOffset(), 64);
    m_emitter.bExternal(SemanticLabel::getExitLabel());
}

void BlockLowering::emitExitConstant(uint64 pc, uint reason)
{
    loadConstant(9, pc, 64);
    if (m_isModuleRelative)
    {
        loadModuleBase(16);
        m_emitter.addReg(a64::Width::X, a64::X9, a64::X9, a64::X16);
    }
    emitExit(9, reason);
}

void BlockLowering::beginStaticRounding(SemanticOperation::RoundingMode mode)
{
    const uint field = a64lowering::getRoundingField(mode);
    m_emitter.mrsFpcr(a64::X16);
    m_emitter.movReg(a64::Width::X, a64::X17, a64::X16);
    // RMode is bits 23:22: cleared, then the field of the mode
    if (!m_emitter.logicImm(a64::LogicOp::AND, a64::Width::X, a64::X17, a64::X17,
                            ~(uint64)0xC00000))
        fail("the rounding field has no encoding");
    if ((field != 0) && !m_emitter.logicImm(a64::LogicOp::ORR, a64::Width::X,
                                            a64::X17, a64::X17, (uint64)field << 22))
        fail("the rounding field has no encoding");
    m_emitter.msrFpcr(a64::X17);
}

void BlockLowering::endStaticRounding()
{
    m_emitter.msrFpcr(a64::X16);
}

bool BlockLowering::lowerCore(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    switch (operation)
    {
    case SemanticOperation::OP_NOP:
    case SemanticOperation::OP_HINT:
    case SemanticOperation::OP_LABEL:
        return true;

    case SemanticOperation::OP_BRANCH:
    case SemanticOperation::OP_BRANCH_INDIRECT:
    case SemanticOperation::OP_CALL:
    case SemanticOperation::OP_RETURN:
        {
            const SemanticOperand& target = instruction.getSource(0);
            if (target.getKind() == SemanticOperand::KIND_LABEL)
            {
                if (operation != SemanticOperation::OP_BRANCH)
                    fail("only a branch can go to a label of the block");
                m_emitter.b(getLocalEmitterLabel(getLocalLabel(target)));
                return true;
            }
            // A constant is a plain jump (a call writes its return address in the IR)
            if (isConstant(target))
            {
                emitJump((uint64)target.getValue());
                m_leaves = true;
                return true;
            }
            uint reason = SemanticExit::EXIT_BRANCH;
            if (operation == SemanticOperation::OP_CALL)
                reason = SemanticExit::EXIT_CALL;
            else if (operation == SemanticOperation::OP_RETURN)
                reason = SemanticExit::EXIT_RETURN;
            loadOperand(target, 9, target.getType().getTotalBits());
            emitExit(9, reason);
            m_leaves = true;
            return true;
        }

    case SemanticOperation::OP_BRANCH_CONDITIONAL:
        {
            const SemanticOperand& condition = instruction.getSource(0);
            const SemanticOperand& target = instruction.getSource(1);
            const bool isLabel = (target.getKind() == SemanticOperand::KIND_LABEL);
            if (!isLabel && !isConstant(target))
                fail("a conditional branch to a register is not implemented");
            if (isConstant(condition))
            {
                if (getConstant(condition, 1) != 0)
                {
                    if (isLabel)
                        m_emitter.b(getLocalEmitterLabel(getLocalLabel(target)));
                    else
                        emitJump((uint64)target.getValue());
                }
                return true;
            }
            loadOperand(condition, 9, 1);
            if (isLabel)
                m_emitter.cbnz(a64::Width::W, a64::X9,
                               getLocalEmitterLabel(getLocalLabel(target)));
            else
                emitJumpIf(9, 1, true, (uint64)target.getValue());
            return true;
        }

    case SemanticOperation::OP_TRAP:
        {
            const SemanticOperand& number = instruction.getSource(0);
            if (!isConstant(number))
                fail("the trap number is not a constant");
            // The program counter of a trap is the trapping instruction
            const uint64 reason = (uint64)SemanticExit::EXIT_TRAP |
                ((uint64)instruction.getKind() << SemanticExit::EXIT_TRAP_KIND_SHIFT) |
                ((uint64)number.getValue() << SemanticExit::EXIT_TRAP_NUMBER_SHIFT);
            emitExitConstant(getGuestAddress(), exitReason(reason));
            m_leaves = true;
            return true;
        }

    case SemanticOperation::OP_HELPER:
        {
            const SemanticOperand& number = instruction.getSource(0);
            if (!isConstant(number))
                fail("the helper number is not a constant");
            if ((instruction.getDestination().getKind() != SemanticOperand::KIND_NONE) ||
                (instruction.getSource(1).getKind() != SemanticOperand::KIND_NONE) ||
                (instruction.getSource(2).getKind() != SemanticOperand::KIND_NONE))
            {
                fail("a helper with operands is not implemented");
            }
            // The guest instruction of the helper: it must end after the helper
            const cList<SemanticBlock::GuestInstruction>& guests =
                                            getBlock().getGuestInstructions();
            const SemanticBlock::GuestInstruction* current = NULL;
            uint end = getBlock().getInstructions().length();
            for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
                 g != guests.end(); g++)
            {
                if ((*g).m_firstInstruction <= getIndex())
                    current = &(*g);
                else if ((*g).m_firstInstruction < end)
                    end = (*g).m_firstInstruction;
            }
            if (current == NULL)
                fail("the helper is not inside a guest instruction");
            const cList<SemanticInstruction>& instructions = getBlock().getInstructions();
            uint position = 0;
            for (cList<SemanticInstruction>::iterator i = instructions.begin();
                 i != instructions.end(); i++, position++)
            {
                const SemanticOperation::Operation after = (*i).getOperation();
                if ((position > getIndex()) && (position < end) &&
                    (after != SemanticOperation::OP_NOP) &&
                    (after != SemanticOperation::OP_LABEL))
                {
                    fail("a helper must end its guest instruction");
                }
            }
            // The exit resumes at the next guest instruction
            const uint64 resume = current->m_address.getAddress() + current->m_size;
            const uint64 reason = (uint64)SemanticExit::EXIT_HELPER |
                ((uint64)number.getValue() << SemanticExit::EXIT_HELPER_NUMBER_SHIFT);
            emitExitConstant(resume, exitReason(reason));
            m_leaves = true;
            return true;
        }

    default:
        return false;
    }
}

// The default features: FEAT_LSE when the host processor implements it (the
// atomics of the lowered code then run on the host the code is for), and
// FEAT_AFP when it implements FPCR.AH (the x86 NaN policy then uses it), else
// none. Code lowered for another host sets its features explicitly
static ArmFeatureSet hostFeatures()
{
    ArmFeatureSet features;
    if (cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
        features.add(ArmFeatures::FEAT_LSE);
    if (cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_AFP))
        features.add(ArmFeatures::FEAT_AFP);
    return features;
}

A64Lowering::A64Lowering() :
    m_target(new A64TargetArchitecture()),
    m_features(hostFeatures()),
    m_moduleBaseSymbol("dismount_module_base"),
    m_isModuleRelative(false)
{
}

void A64Lowering::setModuleBaseSymbol(const cString& symbol)
{
    // The symbol is a dependency name: a block or a local label, or the exit,
    // would be resolved as one of those and not as the module base slot
    if (symbol.length() == 0)
        XSTL_THROW(cException,
                   cString("A64 lowering: the module base symbol is empty").getBuffer(),
                   EXCEPTION_FAILED);
    const cSArray<char> ascii = symbol.getASCIIstring();
    const char* name = ascii.getBuffer();
    if ((symbol.length() >= 2) && (name[1] == '_') && ((name[0] == 'B') || (name[0] == 'L')))
        XSTL_THROW(cException,
                   cString("A64 lowering: the module base symbol starts with B_ or L_").getBuffer(),
                   EXCEPTION_FAILED);
    if (symbol == SemanticLabel::getExitLabel())
        XSTL_THROW(cException,
                   cString("A64 lowering: the module base symbol is the exit label").getBuffer(),
                   EXCEPTION_FAILED);
    m_moduleBaseSymbol = symbol;
}

const cString& A64Lowering::getModuleBaseSymbol() const
{
    return m_moduleBaseSymbol;
}

void A64Lowering::setModuleRelative(bool isModuleRelative)
{
    m_isModuleRelative = isModuleRelative;
}

bool A64Lowering::isModuleRelative() const
{
    return m_isModuleRelative;
}

void A64Lowering::setFeatures(const ArmFeatureSet& features)
{
    m_features = features;
}

const ArmFeatureSet& A64Lowering::getFeatures() const
{
    return m_features;
}

ArchitectureDescriptionPtr A64Lowering::getTarget() const
{
    return m_target;
}

void A64Lowering::lowerBlock(const SemanticBlock& block,
                             const SemanticRegisterMap& registerMap,
                             SemanticLoweredBlock& result)
{
    SemanticLoweredBlock lowered;
    BlockLowering lowering(block, registerMap, lowered, m_features,
                           m_isModuleRelative, m_moduleBaseSymbol);
    lowering.lower();
    lowering.finishBlock();
    result = lowered;
}

void A64Lowering::lower(const SemanticBlock& block,
                        const SemanticRegisterMap& registerMap,
                        AssemblerInterface& assembler)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if ((*i).getOperation() == SemanticOperation::OP_LABEL)
            XSTL_THROW(cException,
                       cString("A64 lowering: a block with local labels is "
                               "lowered with lowerBlock()").getBuffer(),
                       EXCEPTION_FAILED);
    }
    SemanticLoweredBlock lowered;
    lowerBlock(block, registerMap, lowered);
    const cList<SemanticLoweredBlock::LabelDependency>& list = lowered.m_dependencies;
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = list.begin();
         d != list.end(); d++)
    {
        if ((*d).m_fixup != (uint)a64::FIXUP_BRANCH26)
            XSTL_THROW(cException,
                       cString("A64 lowering: only branch references can be "
                               "written through an assembler").getBuffer(),
                       EXCEPTION_FAILED);
    }

    // The words, then the references as branch26 dependencies (ArmAssembler's form)
    FirstPassBinaryPtr binary = assembler.getFirstPass();
    const uint start = binary->getCurrentBlockData().getSize();
    for (uint i = 0; i < lowered.m_code.getSize(); i++)
        binary->appendUint8(lowered.m_code[i]);
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = list.begin();
         d != list.end(); d++)
    {
        binary->getCurrentDependecies().addDependency((*d).m_name, start + (*d).m_offset,
                                                      4, BinaryDependencies::DEP_RELATIVE, 2);
    }
}

uint32 A64Lowering::getEntryFpcr(OpcodeSubsystems::DisassemblerType guest,
                                 SemanticOperation::RoundingMode dynamicMode)
{
    return getEntryFpcr(guest, dynamicMode, ArmFeatureSet());
}

uint32 A64Lowering::getEntryFpcr(OpcodeSubsystems::DisassemblerType guest,
                                 SemanticOperation::RoundingMode dynamicMode,
                                 const ArmFeatureSet& features)
{
    uint32 dn = 0;
    switch (guest)
    {
    case OpcodeSubsystems::DISASSEMBLER_ARM_64_LE:
    case OpcodeSubsystems::DISASSEMBLER_INTEL_32:
    case OpcodeSubsystems::DISASSEMBLER_AMD_64:
        dn = 0;
        break;
    case OpcodeSubsystems::DISASSEMBLER_RISCV_32:
    case OpcodeSubsystems::DISASSEMBLER_RISCV_64:
        dn = 1u << 25;
        break;
    default:
        XSTL_THROW(cException,
                   cString("A64 lowering: the guest has no entry FPCR").getBuffer(),
                   EXCEPTION_FAILED);
    }
    // AH (bit 1) only for the IA-32 and AMD64 guests, with FEAT_AFP
    uint32 ah = 0;
    if (features.has(ArmFeatures::FEAT_AFP) &&
        ((guest == OpcodeSubsystems::DISASSEMBLER_INTEL_32) ||
         (guest == OpcodeSubsystems::DISASSEMBLER_AMD_64)))
        ah = 1u << 1;
    // RMode in bits 23:22; FZ (bit 24) stays 0
    return (a64lowering::getRoundingField(dynamicMode) << 22) | dn | ah;
}

void A64Lowering::patchFixup(cBuffer& code,
                             const SemanticLoweredBlock::LabelDependency& dep,
                             uint64 place, uint64 target)
{
    if ((dep.m_kind != BinaryDependencies::DEP_RELATIVE) || (dep.m_size != 4))
    {
        XSTL_THROW(cException,
                   cString("A64 lowering: a reference is not a 4 byte "
                           "relative field").getBuffer(),
                   EXCEPTION_FAILED);
    }
    // The address of the word of the field: the code starts at 'place'
    a64::A64Emitter::patch(code, dep.m_offset,
                           (a64::FixupKind)dep.m_fixup,
                           place + dep.m_offset, target);
}
