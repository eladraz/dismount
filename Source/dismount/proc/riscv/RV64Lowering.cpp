/*
 * RV64Lowering.cpp
 *
 * The public class of the RV64 lowering and the driver of its block lowering:
 * the register map validation, the slots (with the state bias), the constants
 * and operands, the local labels with the relaxation of their branches, the
 * finish of a block, and the patch of its references. The coverage predicates
 * and the rounding fields are here too. The group methods are refusals until
 * their group files exist: each group file defines its own and removes the
 * stub from this file. The conventions are documented in RV64Lowering.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/proc/riscv/RV64TargetArchitecture.h"
#include "RV64BlockLowering.h"

namespace {

// The number of a RISC-V register id when it is one of s1-s11 (x9, x18-x27)
bool getSavedNumber(uint id, uint& number)
{
    const uint x0 = (uint)riscvdis::RISCV_REG_X0;
    if ((id < x0) || (id > x0 + 31))
        return false;
    number = id - x0;
    return (number == 9) || ((number >= 18) && (number <= 27));
}

// The integer value truncated to 'bits' (an i1 is 0 or 1)
uint64 truncateTo(uint64 value, uint bits)
{
    if (bits == 1)
        return value & 1;
    if (bits < 64)
        return value & (((uint64)1 << bits) - 1);
    return value;
}

// The inverse of a branch: the funct3 differs in bit 0 (BEQ/BNE, BLT/BGE, BLTU/BGEU)
rv64::BranchOp invertBranch(rv64::BranchOp op)
{
    return static_cast<rv64::BranchOp>(static_cast<int>(op) ^ 1);
}

// The size of the field of a fixup kind: a jal is one word, a pair is two
uint fixupSize(rv64::FixupKind kind)
{
    return ((kind == rv64::FIXUP_JAL20) || (kind == rv64::FIXUP_BRANCH12)) ? 4 : 8;
}

// Lower the block once. The local branches are the short form, or the long
// form when 'longLocalBranches' is set. The result is written only when the
// whole block is encoded, so a retry starts from an empty result
void lowerOnce(const SemanticBlock& block, const SemanticRegisterMap& registerMap,
               const RiscvFeatureSet& features, bool isModuleRelative,
               const cString& moduleBaseSymbol, bool longLocalBranches,
               SemanticLoweredBlock& result)
{
    SemanticLoweredBlock lowered;
    RV64BlockLowering lowering(block, registerMap, lowered, features,
                               isModuleRelative, moduleBaseSymbol);
    lowering.setLongLocalBranches(longLocalBranches);
    lowering.lower();
    lowering.finishBlock();
    result = lowered;
}

} // namespace

namespace rv64lowering {

// The coverage of the groups which are not written yet answers false
bool isSupportedCore(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedMemory(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedModule(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedAlu(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedShift(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedInteger(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedBits(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedFloat(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedConvert(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedFloatRules(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedWide(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedLanes(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedVector(SemanticOperation::Operation, const SemanticType&) { return false; }
bool isSupportedAtomic(SemanticOperation::Operation, const SemanticType&) { return false; }

rv64::Rounding getRoundingField(SemanticOperation::RoundingMode mode)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_NEAREST_EVEN:     return rv64::RNE;
    case SemanticOperation::ROUND_TOWARD_ZERO:      return rv64::RTZ;
    case SemanticOperation::ROUND_TOWARD_NEGATIVE:  return rv64::RDN;
    case SemanticOperation::ROUND_TOWARD_POSITIVE:  return rv64::RUP;
    case SemanticOperation::ROUND_NEAREST_AWAY:     return rv64::RMM;
    default:
        XSTL_THROW(cException,
                   cString("RV64 lowering: the rounding mode has no rm "
                           "field").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

} // namespace rv64lowering

RV64BlockLowering::RV64BlockLowering(const SemanticBlock& block,
                                     const SemanticRegisterMap& registerMap,
                                     SemanticLoweredBlock& result,
                                     const RiscvFeatureSet& features,
                                     bool isModuleRelative,
                                     const cString& moduleBaseSymbol) :
    BlockLoweringBase(block, registerMap, result, cString("RV64")),
    m_emitter(features),
    m_instruction(NULL),
    m_leaves(false),
    m_state(rv64::S11),
    m_base(rv64::S10),
    m_features(features),
    m_isModuleRelative(isModuleRelative),
    m_moduleBaseSymbol(moduleBaseSymbol),
    m_longLocalBranches(false)
{
    // The state and the memory base: distinct, and in s1-s11
    uint state = 0;
    uint base = 0;
    if (!getSavedNumber(registerMap.getStateRegister(), state) ||
        !getSavedNumber(registerMap.getMemoryBaseRegister(), base))
        XSTL_THROW(cException,
                   cString("RV64 lowering: the state and memory base must "
                           "be s1-s11").getBuffer(),
                   EXCEPTION_FAILED);
    if (state == base)
        XSTL_THROW(cException,
                   cString("RV64 lowering: the state and the memory base are "
                           "the same register").getBuffer(),
                   EXCEPTION_FAILED);
    m_state = (rv64::Reg)state;
    m_base = (rv64::Reg)base;

    // Never written: ra, sp, gp, tp, s0, s1 and s2-s11 (the state and the base
    // are removed). x0 is not checked by the emitter
    uint32 reserved = 0x0000031Eu | 0x0FFC0000u;
    reserved &= ~((1u << state) | (1u << base));
    m_emitter.setReservedRegisters(reserved);
    // The floating point callee-saved registers: fs0-fs1 and fs2-fs11 (f8, f9,
    // f18-f27) are never written
    m_emitter.setReservedFpRegisters(0x0FFC0300u);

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
                           cString("RV64 lowering: a guest register which lives "
                                   "in a target register is not implemented").getBuffer(),
                           EXCEPTION_FAILED);
            }
        }
    }
}

void RV64BlockLowering::setLongLocalBranches(bool longLocalBranches)
{
    m_longLocalBranches = longLocalBranches;
}

bool RV64BlockLowering::lowerOperation(const SemanticInstruction& instruction)
{
    m_instruction = &instruction;
    m_leaves = false;
    if (lowerCore(instruction) || lowerMemory(instruction) ||
        lowerModule(instruction) || lowerAlu(instruction) ||
        lowerShift(instruction) || lowerInteger(instruction) ||
        lowerBits(instruction) || lowerFloat(instruction) ||
        lowerConvert(instruction) || lowerFloatRules(instruction) ||
        lowerWide(instruction) || lowerLanes(instruction) ||
        lowerVector(instruction) || lowerAtomic(instruction))
    {
        return m_leaves;
    }
    fail("the operation is not implemented");
    return false;
}

// The group methods: each answers false until its group file is written. The
// group file defines the method and removes the stub from this file
bool RV64BlockLowering::lowerCore(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerMemory(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerModule(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerAlu(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerShift(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerInteger(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerBits(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerFloat(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerConvert(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerFloatRules(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerWide(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerLanes(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerVector(const SemanticInstruction&) { return false; }
bool RV64BlockLowering::lowerAtomic(const SemanticInstruction&) { return false; }

// Until the module group is written, a module relative constant is refused
void RV64BlockLowering::loadModuleBase(rv64::Reg)
{
    fail("the module base is not implemented");
}

void RV64BlockLowering::emitFallThroughJump(uint64)
{
    fail("the fall-through jump is not implemented");
}

uint RV64BlockLowering::getCodeOffset() const
{
    return m_emitter.getOffset();
}

void RV64BlockLowering::finishOperation(const SemanticInstruction& instruction)
{
    if (instruction.getOperation() != SemanticOperation::OP_LABEL)
        return;
    m_emitter.bind(getLocalEmitterLabel(getLocalLabel(instruction.getSource(0))));
}

void RV64BlockLowering::finishBlock()
{
    // Every label used by the block must be defined by the block
    for (cList<EmitterLabel>::iterator l = m_emitterLabels.begin();
         l != m_emitterLabels.end(); l++)
    {
        uint offset = 0;
        if (!lookupLocalLabel((*l).m_name, offset))
            XSTL_THROW(cException,
                       cString("RV64 lowering: a branch to a label which the "
                               "block doesn't define").getBuffer(),
                       EXCEPTION_FAILED);
    }
    // Resolves the local branches; throws RV64RangeError for one out of its field
    m_emitter.finish();

    SemanticLoweredBlock& result = getResult();
    const cBuffer& code = m_emitter.getCode();
    result.m_code = cBuffer(code.getSize());
    for (uint i = 0; i < code.getSize(); i++)
        result.m_code[i] = code[i];
    const cList<rv64::RV64Emitter::External>& externals = m_emitter.getExternals();
    for (cList<rv64::RV64Emitter::External>::iterator e = externals.begin();
         e != externals.end(); e++)
    {
        addDependency((*e).m_name, (*e).m_offset, fixupSize((*e).m_kind),
                      BinaryDependencies::DEP_RELATIVE, (uint)(*e).m_kind);
    }
}

bool RV64BlockLowering::hasModuleRelativeForm(const SemanticInstruction&) const
{
    return false;
}

const SemanticInstruction& RV64BlockLowering::getInstruction() const
{
    return *m_instruction;
}

rv64::Reg RV64BlockLowering::getStateReg() const
{
    return m_state;
}

rv64::Reg RV64BlockLowering::getBaseReg() const
{
    return m_base;
}

rv64::Width RV64BlockLowering::widthOf(uint bits)
{
    switch (bits)
    {
    case 1:
    case 8:   return rv64::WB;
    case 16:  return rv64::WH;
    case 32:  return rv64::WW;
    case 64:  return rv64::WD;
    default:
        XSTL_THROW(cException,
                   cString("RV64 lowering: no access width of this size").getBuffer(),
                   EXCEPTION_FAILED);
    }
}

rv64::Reg RV64BlockLowering::slotBase(uint offset, int& displacement)
{
    const int64 disp = (int64)offset - (int64)RV64Lowering::getStateBias();
    if (rv64::RV64Emitter::fitsImm12(disp))
    {
        displacement = (int)disp;
        return m_state;
    }
    // The upper part is rounded so that the signed low 12 bits of the
    // displacement are its remainder (a low part of 0x800 or more is negative)
    const int64 hi = (disp + 0x800) >> 12;
    if ((hi < -524288) || (hi > 524287))
        fail("the slot offset is out of the range of lui and add");
    m_emitter.lui(rv64::T6, (uint32)hi & 0xFFFFFu);
    m_emitter.op(rv64::RegOp::ADD, rv64::T6, rv64::T6, m_state);
    displacement = (int)(disp - hi * 4096);
    return rv64::T6;
}

void RV64BlockLowering::loadSlot(rv64::Reg rd, uint offset, uint bits)
{
    // A 64 bit load has no unsigned form (there is no ldu): it is ld
    const rv64::Width width = widthOf(bits);
    int displacement = 0;
    const rv64::Reg base = slotBase(offset, displacement);
    m_emitter.load(width, width != rv64::WD, rd, base, displacement);
}

void RV64BlockLowering::storeSlot(rv64::Reg rs, uint offset, uint bits)
{
    // t6 is the address register of a far slot
    if (rs == rv64::T6)
        fail("a slot is stored from t6, the scratch of the address");
    int displacement = 0;
    const rv64::Reg base = slotBase(offset, displacement);
    m_emitter.store(widthOf(bits), rs, base, displacement);
}

void RV64BlockLowering::loadSlotFp(rv64::FReg fd, uint offset, uint bits)
{
    if ((bits != 32) && (bits != 64))
        fail("a float slot of this width is not implemented");
    int displacement = 0;
    const rv64::Reg base = slotBase(offset, displacement);
    m_emitter.fload((bits == 32) ? rv64::FMT_S : rv64::FMT_D, fd,
                    base, displacement);
}

void RV64BlockLowering::storeSlotFp(rv64::FReg fs, uint offset, uint bits)
{
    if ((bits != 32) && (bits != 64))
        fail("a float slot of this width is not implemented");
    int displacement = 0;
    const rv64::Reg base = slotBase(offset, displacement);
    m_emitter.fstore((bits == 32) ? rv64::FMT_S : rv64::FMT_D, fs,
                     base, displacement);
}

void RV64BlockLowering::zeroExtend(rv64::Reg rd, uint bits)
{
    const rv64::Reg r = rd;
    switch (bits)
    {
    case 1:
        m_emitter.opImm(rv64::ImmOp::ANDI, r, r, 1);
        break;
    case 8:
        m_emitter.opImm(rv64::ImmOp::ANDI, r, r, 0xFF);
        break;
    case 16:
        m_emitter.shiftImm(rv64::ShiftOp::SLLI, r, r, 48);
        m_emitter.shiftImm(rv64::ShiftOp::SRLI, r, r, 48);
        break;
    case 32:
        m_emitter.zextW(r, r);
        break;
    case 64:
        break;
    default:
        fail("the width of a zero extension is not an integer width");
    }
}

void RV64BlockLowering::loadConstant(rv64::Reg rd, uint64 value, uint bits)
{
    m_emitter.moveImmediate(rd, truncateTo(value, bits), rv64::T6);
}

void RV64BlockLowering::loadOperand(const SemanticOperand& operand, rv64::Reg rd, uint bits)
{
    if ((rd == rv64::T5) || (rd == rv64::T6))
        fail("an operand is loaded into t5 or t6, the reserved scratch");
    if (isModuleRelative(operand))
    {
        // The module base plus the offset: t5 holds the base, the sum is 64 bits
        loadModuleBase(rv64::T5);
        const uint64 offset = getConstant(operand, 64);
        if (rv64::RV64Emitter::fitsImm12((int64)offset))
        {
            m_emitter.opImm(rv64::ImmOp::ADDI, rd, rv64::T5,
                            (int)(int64)offset);
        } else
        {
            m_emitter.moveImmediate(rv64::T6, offset);
            m_emitter.op(rv64::RegOp::ADD, rd, rv64::T5, rv64::T6);
        }
        zeroExtend(rd, bits);
        return;
    }
    if (isConstant(operand))
    {
        loadConstant(rd, getConstant(operand, bits), bits);
        return;
    }
    loadSlot(rd, getSlotOffset(operand), bits);
}

void RV64BlockLowering::loadOperandFp(const SemanticOperand& operand, rv64::FReg fd,
                                      uint bits, rv64::Reg scratch)
{
    if ((bits != 32) && (bits != 64))
        fail("a scalar float of this width is not implemented");
    if ((scratch == rv64::T5) || (scratch == rv64::T6))
        fail("the integer scratch of a float operand is t5 or t6");
    if (isModuleRelative(operand) || isConstant(operand))
    {
        // The bits through the integer scratch. A 32 bit float is moved with
        // fmv.w.x only: fmv.d.x is never written for it
        loadOperand(operand, scratch, bits);
        m_emitter.fmvFromInt((bits == 32) ? rv64::FMT_S : rv64::FMT_D,
                             fd, scratch);
        return;
    }
    loadSlotFp(fd, getSlotOffset(operand), bits);
}

void RV64BlockLowering::storeDestination(rv64::Reg rs, uint bits)
{
    storeSlot(rs, getSlotOffset(getInstruction().getDestination()), bits);
}

void RV64BlockLowering::storeDestinationFp(rv64::FReg fs, uint bits)
{
    storeSlotFp(fs, getSlotOffset(getInstruction().getDestination()), bits);
}

rv64::Label RV64BlockLowering::getLocalEmitterLabel(const cString& name)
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

void RV64BlockLowering::emitLocalBranch(rv64::BranchOp op, rv64::Reg a,
                                        rv64::Reg b, const cString& name)
{
    const rv64::Label target = getLocalEmitterLabel(name);
    if (!m_longLocalBranches)
    {
        m_emitter.branch(op, a, b, target);
        return;
    }
    // The inverted test skips the jal, which reaches the label (+-1 MiB)
    const rv64::Label skip = m_emitter.newLabel();
    m_emitter.branch(invertBranch(op), a, b, skip);
    m_emitter.jal(rv64::ZERO, target);
    m_emitter.bind(skip);
}

RV64Lowering::RV64Lowering() :
    m_target(new RV64TargetArchitecture()),
    m_moduleBaseSymbol("dismount_module_base"),
    m_isModuleRelative(false),
    m_nearLinks(false)
{
    // The base: RV64GC (the M, A, F and D extensions and Zicsr, Zifencei)
    m_features.parse("rv64gc");
}

void RV64Lowering::setModuleBaseSymbol(const cString& symbol)
{
    // The symbol is a dependency name: a block or a local label, or the exit,
    // would be resolved as one of those and not as the module base slot
    if (symbol.length() == 0)
        XSTL_THROW(cException,
                   cString("RV64 lowering: the module base symbol is empty").getBuffer(),
                   EXCEPTION_FAILED);
    const cSArray<char> ascii = symbol.getASCIIstring();
    const char* name = ascii.getBuffer();
    if ((symbol.length() >= 2) && (name[1] == '_') && ((name[0] == 'B') || (name[0] == 'L')))
        XSTL_THROW(cException,
                   cString("RV64 lowering: the module base symbol starts with B_ or L_").getBuffer(),
                   EXCEPTION_FAILED);
    if (symbol == SemanticLabel::getExitLabel())
        XSTL_THROW(cException,
                   cString("RV64 lowering: the module base symbol is the exit label").getBuffer(),
                   EXCEPTION_FAILED);
    m_moduleBaseSymbol = symbol;
}

const cString& RV64Lowering::getModuleBaseSymbol() const
{
    return m_moduleBaseSymbol;
}

void RV64Lowering::setModuleRelative(bool isModuleRelative)
{
    m_isModuleRelative = isModuleRelative;
}

bool RV64Lowering::isModuleRelative() const
{
    return m_isModuleRelative;
}

void RV64Lowering::setFeatures(const RiscvFeatureSet& features)
{
    m_features = features;
}

const RiscvFeatureSet& RV64Lowering::getFeatures() const
{
    return m_features;
}

void RV64Lowering::setNearLinks(bool nearLinks)
{
    m_nearLinks = nearLinks;
}

bool RV64Lowering::isNearLinks() const
{
    return m_nearLinks;
}

ArchitectureDescriptionPtr RV64Lowering::getTarget() const
{
    return m_target;
}

void RV64Lowering::lowerBlock(const SemanticBlock& block,
                              const SemanticRegisterMap& registerMap,
                              SemanticLoweredBlock& result)
{
    XSTL_TRY
    {
        lowerOnce(block, registerMap, m_features, m_isModuleRelative,
                  m_moduleBaseSymbol, false, result);
    }
    XSTL_CATCH(rv64::RV64RangeError&)
    {
        // A local branch is beyond its +-4 KiB field (only finish() throws
        // this): the block is lowered again with the long form of the branches
        lowerOnce(block, registerMap, m_features, m_isModuleRelative,
                  m_moduleBaseSymbol, true, result);
    }
}

void RV64Lowering::lower(const SemanticBlock& block,
                         const SemanticRegisterMap& registerMap,
                         AssemblerInterface& assembler)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if ((*i).getOperation() == SemanticOperation::OP_LABEL)
            XSTL_THROW(cException,
                       cString("RV64 lowering: a block with local labels is "
                               "lowered with lowerBlock()").getBuffer(),
                       EXCEPTION_FAILED);
    }
    SemanticLoweredBlock lowered;
    lowerBlock(block, registerMap, lowered);

    // The words, then the references at their field (8 bytes for a pair)
    FirstPassBinaryPtr binary = assembler.getFirstPass();
    const uint start = binary->getCurrentBlockData().getSize();
    for (uint i = 0; i < lowered.m_code.getSize(); i++)
        binary->appendUint8(lowered.m_code[i]);
    const cList<SemanticLoweredBlock::LabelDependency>& list = lowered.m_dependencies;
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = list.begin();
         d != list.end(); d++)
    {
        binary->getCurrentDependecies().addDependency((*d).m_name, start + (*d).m_offset,
                                                      (*d).m_size, BinaryDependencies::DEP_RELATIVE, 0);
    }
}

uint RV64Lowering::getEntryFrm(OpcodeSubsystems::DisassemblerType guest,
                               SemanticOperation::RoundingMode dynamicMode)
{
    switch (guest)
    {
    case OpcodeSubsystems::DISASSEMBLER_RISCV_32:
    case OpcodeSubsystems::DISASSEMBLER_RISCV_64:
    case OpcodeSubsystems::DISASSEMBLER_ARM_64_LE:
    case OpcodeSubsystems::DISASSEMBLER_INTEL_32:
    case OpcodeSubsystems::DISASSEMBLER_AMD_64:
        break;
    default:
        XSTL_THROW(cException,
                   cString("RV64 lowering: the guest has no entry frm").getBuffer(),
                   EXCEPTION_FAILED);
    }
    // frm 4 is RMM on a RISC-V guest. The ARM and IA-32 control registers have
    // no such field, so the mode is refused for them
    if ((dynamicMode == SemanticOperation::ROUND_NEAREST_AWAY) &&
        (guest != OpcodeSubsystems::DISASSEMBLER_RISCV_32) &&
        (guest != OpcodeSubsystems::DISASSEMBLER_RISCV_64))
        XSTL_THROW(cException,
                   cString("RV64 lowering: the rounding mode is not a dynamic "
                           "mode").getBuffer(),
                   EXCEPTION_FAILED);
    return (uint)rv64lowering::getRoundingField(dynamicMode);
}

uint RV64Lowering::getStateBias()
{
    return 2048;
}

void RV64Lowering::patchFixup(cBuffer& code,
                              const SemanticLoweredBlock::LabelDependency& dep,
                              uint64 place, uint64 target)
{
    // A local branch is resolved by the emitter, never by a reference
    if ((dep.m_kind != BinaryDependencies::DEP_RELATIVE) ||
        (dep.m_fixup > (uint)rv64::FIXUP_PCREL_ADDI) ||
        (dep.m_fixup == (uint)rv64::FIXUP_BRANCH12) ||
        (dep.m_size != fixupSize((rv64::FixupKind)dep.m_fixup)))
    {
        XSTL_THROW(cException,
                   cString("RV64 lowering: a reference is not a relative field "
                           "of its kind and size").getBuffer(),
                   EXCEPTION_FAILED);
    }
    // The field is in the word group which starts at dep.m_offset of the code,
    // and the code is at 'place'
    rv64::RV64Emitter::patch(code, dep.m_offset, (rv64::FixupKind)dep.m_fixup,
                             (int64)(target - (place + dep.m_offset)));
}
