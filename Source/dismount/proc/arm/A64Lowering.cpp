/*
 * A64Lowering.cpp
 *
 * The public class of the A64 lowering: the constructor, the features, the
 * module base symbol, lowerBlock(), lower(), the entry FPCR and the fixup
 * patch. The lowering of one block is in A64BlockLowering.cpp, and its core
 * group (control flow, exits, traps, helpers) in A64LoweringCore.cpp. The
 * conventions are documented in A64Lowering.h.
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
    m_isModuleRelative(false),
    m_temporaryRegisters(0)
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

void A64Lowering::setPinnedSlots(const cArray<PinnedSlot>& slots)
{
    // The configuration is checked before it is kept (see A64BlockLowering.cpp)
    a64lowering::checkPinnedSlots(slots);
    m_pinnedSlots = slots;
}

const cArray<A64Lowering::PinnedSlot>& A64Lowering::getPinnedSlots() const
{
    return m_pinnedSlots;
}

void A64Lowering::setTemporaryRegisters(uint32 registers)
{
    // The registers are checked here: x0..x8 and x19..x26 only (A64BlockLowering.cpp)
    a64lowering::checkTemporaryRegisters(registers);
    m_temporaryRegisters = registers;
}

uint32 A64Lowering::getTemporaryRegisters() const
{
    return m_temporaryRegisters;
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
                           m_isModuleRelative, m_moduleBaseSymbol, m_pinnedSlots,
                           m_temporaryRegisters);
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
