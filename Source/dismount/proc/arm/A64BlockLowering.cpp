/*
 * A64BlockLowering.cpp
 *
 * The lowering of one block (the class is declared in A64BlockLowering.h):
 * the constructor, which validates the register roles, the dispatch of the IR
 * operations to the group methods, the labels, the slots, the constants and
 * operands, the emitters of the jumps and exits, and the static rounding.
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

// The bytes of an access size, and its bits
uint accessBytes(a64::MemSize size)
{
    switch (size)
    {
    case a64::MemSize::SZ8:   return 1;
    case a64::MemSize::SZ16:  return 2;
    case a64::MemSize::SZ32:  return 4;
    case a64::MemSize::SZ64:  return 8;
    case a64::MemSize::SZ128: return 16;
    default:
        XSTL_THROW(cException,
                   cString("A64 lowering: no access size of this width").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

uint accessBits(a64::MemSize size)
{
    return accessBytes(size) * 8;
}

} // namespace

namespace a64lowering {

void checkPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots)
{
    uint32 used = 0;
    for (uint i = 0; i < slots.getSize(); i++)
    {
        const uint reg = slots[i].hostRegister;
        if ((reg > 8) && ((reg < 19) || (reg > 26)))
        {
            XSTL_THROW(cException,
                       cString("A64 lowering: a pinned slot is in a register which "
                               "is not x0-x8 or x19-x26").getBuffer(),
                       EXCEPTION_FAILED);
        }
        if (used & (1u << reg))
        {
            XSTL_THROW(cException,
                       cString("A64 lowering: two pinned slots are in one "
                               "register").getBuffer(),
                       EXCEPTION_FAILED);
        }
        used |= 1u << reg;
        for (uint j = 0; j < i; j++)
        {
            const uint first = slots[j].stateOffset;
            const uint second = slots[i].stateOffset;
            if ((second < first + 8) && (first < second + 8))
            {
                XSTL_THROW(cException,
                           cString("A64 lowering: two pinned slots overlap").getBuffer(),
                           EXCEPTION_FAILED);
            }
        }
    }
}

void checkTemporaryRegisters(uint32 registers)
{
    // x0..x8 (bits 0..8) and x19..x26 (bits 19..26)
    const uint32 allowed = 0x000001FFu | 0x07F80000u;
    if (registers & ~allowed)
    {
        XSTL_THROW(cException,
                   cString("A64 lowering: a temporary register is not x0-x8 or "
                           "x19-x26").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

} // namespace a64lowering

BlockLowering::BlockLowering(const SemanticBlock& block,
                             const SemanticRegisterMap& registerMap,
                             SemanticLoweredBlock& result,
                             const ArmFeatureSet& features,
                             bool isModuleRelative,
                             const cString& moduleBaseSymbol,
                             const cArray<A64Lowering::PinnedSlot>& pinnedSlots,
                             uint32 temporaryRegisters) :
    BlockLoweringBase(block, registerMap, result, cString("A64")),
    m_instruction(NULL),
    m_leaves(false),
    m_pinsBypassed(false),
    m_state(a64::X28),
    m_base(a64::X27),
    m_features(features),
    m_isModuleRelative(isModuleRelative),
    m_moduleBaseSymbol(moduleBaseSymbol),
    m_pinnedSlots(pinnedSlots),
    m_temporaries()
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

    // Never written: x18, x19..x26 (but the state, the base and the pinned
    // registers), x29, x30 and sp
    a64lowering::checkPinnedSlots(m_pinnedSlots);
    uint32 pinned = 0;
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
    {
        const uint reg = m_pinnedSlots[i].hostRegister;
        if ((reg == state) || (reg == base))
        {
            XSTL_THROW(cException,
                       cString("A64 lowering: a pinned slot is in the state or the "
                               "memory base register").getBuffer(),
                       EXCEPTION_FAILED);
        }
        pinned |= 1u << reg;
    }
    // A temporary register is neither the state, the base nor a pinned register
    a64lowering::checkTemporaryRegisters(temporaryRegisters);
    if (temporaryRegisters & ((1u << state) | (1u << base) | pinned))
    {
        XSTL_THROW(cException,
                   cString("A64 lowering: a temporary register is the state, the "
                           "memory base or a pinned slot's register").getBuffer(),
                   EXCEPTION_FAILED);
    }
    uint32 reserved = 0x00040000u | 0x07F80000u | 0xE0000000u;
    reserved &= ~((1u << state) | (1u << base) | pinned | temporaryRegisters);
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
    assignTemporaries(registerMap, temporaryRegisters);
    planCompareBranches();
}

bool BlockLowering::lowerOperation(const SemanticInstruction& instruction)
{
    m_instruction = &instruction;
    m_leaves = false;
    // The NOT or MOVE between a fused compare and its branch writes nothing: the
    // flags of the compare are the branch's (see planCompareBranches())
    const FusedCompare* fused = findFusedCompare(getIndex());
    if ((fused != NULL) && (fused->m_pass == getIndex()))
        return false;
    // A bracketed operation addresses the state in the memory: every pinned
    // register is stored to its slot before it, and reloaded after it (unless it
    // leaves the block: the exit reloads them, see emitExit)
    const bool bracketed = !m_pinnedSlots.isEmpty() && isBracketed(instruction);
    if (bracketed)
    {
        storePinnedSlots();
        m_pinsBypassed = true;
    }
    // lowerX87 first: a guest instruction with an 80-bit operation which is not
    // inline is one instruction exit, and no other group may lower its operations
    if (!(lowerX87(instruction) || lowerCore(instruction) || lowerMemory(instruction) ||
          lowerModule(instruction) ||
          lowerAlu(instruction) || lowerInteger(instruction) ||
          lowerFloat(instruction) || lowerConvert(instruction) ||
          lowerFloatRules(instruction) || lowerWide(instruction) ||
          lowerVector(instruction) || lowerAtomic(instruction)))
    {
        fail("the operation is not implemented");
    }
    m_pinsBypassed = false;
    if (bracketed && !m_leaves)
        loadPinnedSlots();
    return m_leaves;
}

bool BlockLowering::isBracketed(const SemanticInstruction& instruction) const
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    const SemanticType& type = instruction.getType();
    return a64lowering::isSupportedFloat(operation, type) ||
           a64lowering::isSupportedConvert(operation, type) ||
           a64lowering::isSupportedFloatRules(operation, type) ||
           a64lowering::isSupportedWide(operation, type) ||
           a64lowering::isSupportedVector(operation, type) ||
           a64lowering::isSupportedAtomic(operation, type) ||
           a64lowering::isSupportedX87(operation, type);
}

void BlockLowering::storePinnedSlots()
{
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
        accessSlotMemory(a64::MemOp::STORE, m_pinnedSlots[i].hostRegister,
                         m_pinnedSlots[i].stateOffset, a64::MemSize::SZ64, false,
                         a64::Width::X);
}

void BlockLowering::loadPinnedSlots()
{
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
        accessSlotMemory(a64::MemOp::LOAD, m_pinnedSlots[i].hostRegister,
                         m_pinnedSlots[i].stateOffset, a64::MemSize::SZ64, false,
                         a64::Width::X);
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
    uint index = 0;
    uint temporary = 0;
    if (findTemporary(offset, accessBytes(size), temporary))
    {
        // The register of a temporary is the access of its low 8 bytes, as a pinned slot
        if ((offset != m_temporaries[temporary].m_offset) || (accessBytes(size) > 8))
            fail("an access starts inside a temporary, but not at its start");
        if ((op == a64::MemOp::STORE) && m_temporaries[temporary].m_whole)
        {
            m_emitter.movReg(a64::Width::X, (a64::Reg)m_temporaries[temporary].m_register,
                             (a64::Reg)rt);
            return;
        }
        accessPinned(op, rt, m_temporaries[temporary].m_register, size, signExtend, width);
        return;
    }
    if (!m_pinsBypassed && !m_pinnedSlots.isEmpty() &&
        findPinned(offset, accessBytes(size), index))
    {
        // Only an access at the start of a slot, of the slot's 8 bytes or fewer,
        // is the register; any other one can't be the register
        if ((offset != m_pinnedSlots[index].stateOffset) || (accessBytes(size) > 8))
            fail("an access starts inside a pinned slot, but not at its start");
        accessPinned(op, rt, m_pinnedSlots[index].hostRegister, size, signExtend, width);
        return;
    }
    accessSlotMemory(op, rt, offset, size, signExtend, width);
}

void BlockLowering::accessSlotMemory(a64::MemOp op, uint rt, uint offset,
                                     a64::MemSize size, bool signExtend,
                                     a64::Width width)
{
    if (m_emitter.ldst(op, size, signExtend, width, (a64::Reg)rt, m_state, offset))
        return;
    m_emitter.moveImmediate(a64::Width::X, a64::X17, offset);
    m_emitter.ldstReg(op, size, signExtend, width, (a64::Reg)rt, m_state, a64::X17);
}

void BlockLowering::accessPinned(a64::MemOp op, uint rt, uint pin, a64::MemSize size,
                                 bool signExtend, a64::Width width)
{
    const uint bits = accessBits(size);
    if (op == a64::MemOp::STORE)
    {
        // The low bits of rt into the low bits of the register; the other bytes
        // of the slot keep their value, as the memory store does
        if (bits == 64)
            m_emitter.movReg(a64::Width::X, (a64::Reg)pin, (a64::Reg)rt);
        else
            m_emitter.bfi(a64::Width::X, (a64::Reg)pin, (a64::Reg)rt, 0, bits);
        return;
    }
    // The load of the access size, extended to the width: uxtb, uxth, sxtb,
    // sxth; uxtw is the move of w (it zeroes the top), sxtw the signed 32 bit one
    switch (size)
    {
    case a64::MemSize::SZ8:
    case a64::MemSize::SZ16:
        if (signExtend)
            m_emitter.sbfx(width, (a64::Reg)rt, (a64::Reg)pin, 0, bits);
        else
            m_emitter.ubfx(width, (a64::Reg)rt, (a64::Reg)pin, 0, bits);
        return;
    case a64::MemSize::SZ32:
        if (signExtend && (width == a64::Width::X))
            m_emitter.sbfx(a64::Width::X, (a64::Reg)rt, (a64::Reg)pin, 0, 32);
        else
            m_emitter.movReg(a64::Width::W, (a64::Reg)rt, (a64::Reg)pin);
        return;
    case a64::MemSize::SZ64:
        m_emitter.movReg(a64::Width::X, (a64::Reg)rt, (a64::Reg)pin);
        return;
    default:
        fail("a pinned slot is accessed with a size it can't hold");
    }
}

bool BlockLowering::findPinned(uint offset, uint bytes, uint& index) const
{
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
    {
        const uint start = m_pinnedSlots[i].stateOffset;
        if ((offset < start + 8) && (start < offset + bytes))
        {
            index = i;
            return true;
        }
    }
    return false;
}

void BlockLowering::accessSlotFp(a64::MemOp op, uint v, uint offset,
                                 a64::MemSize size)
{
    uint index = 0;
    uint temporary = 0;
    if (findTemporary(offset, accessBytes(size), temporary))
        fail("a temporary in a register is accessed by a vector or float operation");
    if (!m_pinsBypassed && !m_pinnedSlots.isEmpty() &&
        findPinned(offset, accessBytes(size), index))
    {
        fail("a pinned slot is accessed by a vector or float operation outside a bracket");
    }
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
    // A bracketed operation which jumps would leave its pinned registers unloaded
    if (m_pinsBypassed)
        fail("a jump inside a bracketed operation");
    m_emitter.bExternal(SemanticLabel::getBlockLabel(guestAddress));
}

void BlockLowering::emitJumpIf(uint reg, uint bits, bool jumpIfNonZero,
                               uint64 guestAddress)
{
    if (m_pinsBypassed)
        fail("a jump inside a bracketed operation");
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
    // A bracketed operation leaves with its results in the memory: the pinned
    // registers are reloaded before the client stores them at the exit
    if (m_pinsBypassed)
        loadPinnedSlots();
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
