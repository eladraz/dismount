/*
 * RV64Lowering.cpp
 *
 * The public class of the RV64 lowering, the coverage predicates, the
 * rounding fields, and the block walk's hooks of RV64BlockLowering. The lowering
 * writes no IR operation yet: every operation is refused, naming the operation
 * and the guest address ("RV64 lowering: operation ...").
 * The conventions are documented in RV64Lowering.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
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

} // namespace

namespace rv64lowering {

// No group writes code yet: each predicate answers false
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
    m_moduleBaseSymbol(moduleBaseSymbol)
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

bool RV64BlockLowering::lowerOperation(const SemanticInstruction& instruction)
{
    // The group dispatch is added with the groups; until then every operation is refused
    m_instruction = &instruction;
    m_leaves = false;
    fail("the operation is not implemented");
    return false;
}

void RV64BlockLowering::emitFallThroughJump(uint64)
{
    fail("the fall-through jump is not implemented");
}

uint RV64BlockLowering::getCodeOffset() const
{
    return m_emitter.getOffset();
}

void RV64BlockLowering::finishOperation(const SemanticInstruction&)
{
    // The local labels are bound with the groups (their emitter labels come with the emitter)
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
                              SemanticLoweredBlock&)
{
    SemanticLoweredBlock lowered;
    RV64BlockLowering lowering(block, registerMap, lowered, m_features,
                               m_isModuleRelative, m_moduleBaseSymbol);
    // lower() throws at the first IR operation (every group is still to be
    // written); a block without IR is refused below
    lowering.lower();
    XSTL_THROW(cException,
               cString("RV64 lowering: the block has no instruction the lowering "
                       "writes yet").getBuffer(),
               EXCEPTION_FAILED);
}

void RV64Lowering::lower(const SemanticBlock& block,
                         const SemanticRegisterMap& registerMap,
                         AssemblerInterface&)
{
    SemanticLoweredBlock lowered;
    lowerBlock(block, registerMap, lowered);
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
