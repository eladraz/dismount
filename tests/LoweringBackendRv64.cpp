/*
 * LoweringBackendRv64.cpp
 *
 * The RV64 targets of the lowering tests (see LoweringBackendRv64.h).
 *
 * The image of a block, from its first byte (every reference is PC relative, so the
 * layout does not depend on the place):
 *
 *   entry stub | block | exit stub | one stub per B_ label | (pad) | module slot
 *
 * The entry stub follows the register contract of RV64Lowering.h: it saves ra, s10,
 * s11 and the host frm on its stack, sets s11 = state + 2048 and s10 = bias, writes
 * the entry frm and jumps to the block. The exit stub restores them and returns. A
 * label stub stores its address into the pc slot and REASON_LABEL into the exit
 * reason slot, then leaves through the exit stub. The module slot is a page of its
 * own (aligned to 64 KiB, a multiple of every page size) which stays writable.
 *
 * The encodings are those of the RV64Emitter (RISC-V unprivileged specification),
 * and the references are resolved by RV64Lowering::patchFixup() and
 * RV64Emitter::patch().
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/os/os.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/os/virtualMemory.h"
#include "xStl/os/faultCatcher.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "LoweringBackendRv64.h"
#include "LoweringLiftBack.h"

#if defined(__riscv) && (__riscv_xlen == 64) && defined(__linux__)
#define LOWERINGDIFF_RV64_NATIVE 1
#include <sys/mman.h>
#endif

namespace loweringdiff {

namespace {

using rv64::RV64Emitter;
using rv64::FixupKind;

// The reason the label stubs store (not an exit reason of the lowering)
const uint64 REASON_LABEL = 0x1000ULL;
// The offset of frm in the CSR space (the unprivileged specification, Zicsr)
const uint RV64_CSR_FRM = 0x002;
// The module base slot starts a 64 KiB page of its own (see the file comment)
const uint RV64_SLOT_ALIGN = 0x10000;
// The places of the lift-back image and of its state, and the window bias
const uint64 RV64_LIFT_CODE_BASE = 0x60000000ULL;
const uint64 RV64_LIFT_STATE_BASE = 0x70000000ULL;
const uint64 RV64_LIFT_BIAS = 0x300000000000ULL;
// The most instructions a lift-back run may take before it is a failure
const uint RV64_STEP_LIMIT = 100000;
// The registers of the contract: the state s11 (x27) and the base s10 (x26)
const uint RV64_STATE_REGISTER = 27;
const uint RV64_BASE_REGISTER = 26;
// The size of the state buffer the lift-back run maps (see STATE_BUFFER_SIZE)
const uint RV64_STATE_BUFFER = STATE_BUFFER_SIZE;

uint alignUp(uint value, uint alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

// The imm12 of a slot of the state (the slot at off is at off - bias from s11)
int slotImm(uint offset)
{
    const int imm = (int)offset - (int)RV64Lowering::getStateBias();
    if (!RV64Emitter::fitsImm12(imm))
    {
        XSTL_THROW(cException, XSTL_STRING("RV64 image: a state slot is out of the reach of s11"));
    }
    return imm;
}

// The places of one reference of the image: an emitter's externals, resolved by
// the offset of their own stub (the externals are patched as PC relative values)
void resolveExternals(cBuffer& image, uint start,
                      const cList<RV64Emitter::External>& externals, uint target)
{
    for (cList<RV64Emitter::External>::iterator e = externals.begin(); e != externals.end(); e++)
    {
        const uint field = start + (*e).m_offset;
        RV64Emitter::patch(image, field, (*e).m_kind, (int64)target - (int64)field);
    }
}

// The image of a lowered block placed at base (the address of its first byte)
struct Rv64ImageLayout {
    Rv64ImageLayout() : m_blockOffset(0), m_exitOffset(0), m_slotOffset(0), m_size(0) {}
    uint m_blockOffset;
    uint m_exitOffset;
    uint m_slotOffset;
    uint m_size;
};

// Build the image of a lowered block placed at base. Return false and the reason
// when the block can't be placed (an operand, or a reference out of its range)
bool buildRv64Image(const SemanticLoweredBlock& code, uint64 base, uint32 entryFrm,
                    uint pcSlot, uint exitSlot, const cString& moduleSymbol,
                    cBuffer& image, Rv64ImageLayout& layout, cString& error)
{
    using namespace rv64;
    try
    {
        // The entry: the host state, then the state and base registers and the frm
        RV64Emitter entry((RiscvFeatureSet()));
        entry.opImm(ImmOp::ADDI, SP, SP, -32);
        entry.store(WD, RA, SP, 24);
        entry.store(WD, S11, SP, 16);
        entry.store(WD, S10, SP, 8);
        entry.csr(CsrOp::RS, T0, RV64_CSR_FRM, ZERO);
        entry.store(WD, T0, SP, 0);
        entry.opImm(ImmOp::ADDI, S11, A0, 2047);
        entry.opImm(ImmOp::ADDI, S11, S11, 1);
        entry.mv(S10, A1);
        entry.moveImmediate(T0, entryFrm);
        entry.csr(CsrOp::RW, ZERO, RV64_CSR_FRM, T0);
        entry.jumpExternal(cString("block"), T6);
        entry.finish();
        const uint entrySize = entry.getCode().getSize();

        // The block, then the exit: restore the frm and the saved registers, return
        const uint blockOffset = entrySize;
        const uint exitOffset = blockOffset + code.m_code.getSize();
        RV64Emitter exitStub((RiscvFeatureSet()));
        exitStub.load(WD, false, T0, SP, 0);
        exitStub.csr(CsrOp::RW, ZERO, RV64_CSR_FRM, T0);
        exitStub.load(WD, false, S10, SP, 8);
        exitStub.load(WD, false, S11, SP, 16);
        exitStub.load(WD, false, RA, SP, 24);
        exitStub.opImm(ImmOp::ADDI, SP, SP, 32);
        exitStub.ret();
        exitStub.finish();
        const uint exitSize = exitStub.getCode().getSize();

        // The label stubs: one for each B_ label the block refers to, in order
        cList<cString> labels;
        for (cList<SemanticLoweredBlock::LabelDependency>::iterator d =
                code.m_dependencies.begin(); d != code.m_dependencies.end(); d++)
        {
            if (((*d).m_name == SemanticLabel::getExitLabel()) || ((*d).m_name == moduleSymbol))
                continue;
            bool known = false;
            for (cList<cString>::iterator n = labels.begin(); n != labels.end(); n++)
                known = known || (*n == (*d).m_name);
            if (!known)
                labels.append((*d).m_name);
        }
        cSArray<uint> stubOffsets(labels.length());
        cList<cBuffer> stubCodes;
        cList<cList<RV64Emitter::External> > stubExternals;
        uint offset = exitOffset + exitSize;
        uint index = 0;
        for (cList<cString>::iterator n = labels.begin(); n != labels.end(); n++, index++)
        {
            // The label is B_<hex>: its address is stored as the program counter
            cSArray<char> text = (*n).getASCIIstring();
            RV64Emitter stub((RiscvFeatureSet()));
            stub.moveImmediate(T0, strtoull(text.getBuffer() + 2, NULL, 16));
            stub.store(WD, T0, S11, slotImm(pcSlot));
            stub.moveImmediate(T0, REASON_LABEL);
            stub.store(WD, T0, S11, slotImm(exitSlot));
            stub.jumpExternal(SemanticLabel::getExitLabel(), T6);
            stub.finish();
            stubOffsets[index] = offset;
            stubCodes.append(stub.getCode());
            stubExternals.append(stub.getExternals());
            offset += stub.getCode().getSize();
        }

        // The module slot starts a 64 KiB page of its own
        layout.m_blockOffset = blockOffset;
        layout.m_exitOffset = exitOffset;
        layout.m_slotOffset = alignUp(offset, RV64_SLOT_ALIGN);
        layout.m_size = layout.m_slotOffset + RV64_SLOT_ALIGN;

        image = cBuffer(layout.m_size);
        for (uint i = 0; i < layout.m_size; i++)
            image[i] = 0;
        for (uint i = 0; i < entrySize; i++)
            image[i] = entry.getCode()[i];
        resolveExternals(image, 0, entry.getExternals(), blockOffset);

        // The block, with each reference resolved to its stub, the exit or the slot
        cBuffer block(code.m_code);
        for (cList<SemanticLoweredBlock::LabelDependency>::iterator d =
                code.m_dependencies.begin(); d != code.m_dependencies.end(); d++)
        {
            uint64 target = base + exitOffset;
            if ((*d).m_name == moduleSymbol)
                target = base + layout.m_slotOffset;
            else if (!((*d).m_name == SemanticLabel::getExitLabel()))
            {
                uint k = 0;
                for (cList<cString>::iterator n = labels.begin(); n != labels.end(); n++, k++)
                {
                    if (*n == (*d).m_name)
                        target = base + stubOffsets[k];
                }
            }
            // The field gets the value of its fixup kind (RV64Emitter::patch), at the
            // address of its first word; this is what RV64Lowering::patchFixup does
            const uint64 place = base + blockOffset + (*d).m_offset;
            RV64Emitter::patch(block, (*d).m_offset, (FixupKind)(*d).m_fixup,
                               (int64)(target - place));
        }
        for (uint i = 0; i < block.getSize(); i++)
            image[blockOffset + i] = block[i];

        for (uint i = 0; i < exitSize; i++)
            image[exitOffset + i] = exitStub.getCode()[i];

        index = 0;
        cList<cList<RV64Emitter::External> >::iterator se = stubExternals.begin();
        for (cList<cBuffer>::iterator s = stubCodes.begin(); s != stubCodes.end(); s++, se++, index++)
        {
            const cBuffer& stub = *s;
            for (uint i = 0; i < stub.getSize(); i++)
                image[stubOffsets[index] + i] = stub[i];
            resolveExternals(image, stubOffsets[index], *se, exitOffset);
        }
    } catch (cException& exception)
    {
        error = cString(exception.getMessage());
        return false;
    }
    return true;
}

// Is the reference an exit, the module base, or a B_ label
bool isRv64Reference(const cString& name, const cString& moduleSymbol)
{
    if ((name == SemanticLabel::getExitLabel()) || (name == moduleSymbol))
        return true;
    cSArray<char> text = name.getASCIIstring();
    return strncmp(text.getBuffer(), "B_", 2) == 0;
}

// Lower a block for the RV64 target: the state is s11 and the base s10 (the
// contract), the image of the block must place, and every reference is an exit, the
// module base or a label
bool lowerRv64(const SemanticBlock& block, const SemanticRegisterMap& registerMap,
               bool moduleRelative, const RiscvFeatureSet& features,
               OpcodeSubsystems::DisassemblerType guest,
               SemanticLoweredBlock& out, cString& refusal)
{
    if ((registerMap.getStateRegister() != RV64_STATE_REGISTER) ||
        (registerMap.getMemoryBaseRegister() != RV64_BASE_REGISTER))
    {
        refusal = "the register map uses other host registers for the state and the memory base";
        return false;
    }
    RV64Lowering lowering;
    lowering.setModuleRelative(moduleRelative);
    lowering.setFeatures(features);
    try
    {
        lowering.lowerBlock(block, registerMap, out);
    } catch (cException& exception)
    {
        refusal = cString(exception.getMessage());
        return false;
    }
    const cString moduleSymbol = lowering.getModuleBaseSymbol();
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = out.m_dependencies.begin();
         d != out.m_dependencies.end(); d++)
    {
        if (!isRv64Reference((*d).m_name, moduleSymbol))
        {
            refusal = cString("RV64 lowering: a reference is neither a label, the exit nor the module base");
            return false;
        }
    }
    const uint32 entryFrm = RV64Lowering::getEntryFrm(guest, SemanticOperation::ROUND_NEAREST_EVEN);
    cBuffer image;
    Rv64ImageLayout layout;
    return buildRv64Image(out, 0, entryFrm, registerMap.getProgramCounterOffset(),
                          registerMap.getExitReasonOffset(), moduleSymbol, image, layout, refusal);
}

// Read the outcome of a run from the state slots (see LoweringDifferential.cpp)
RunResult decodeExit(const uint8* state, uint pcSlot, uint exitSlot, uint64 moduleBase)
{
    RunResult result;
    const uint64 exitReason = *(const uint64*)(state + exitSlot);
    const uint64 pc = *(const uint64*)(state + pcSlot);
    result.m_ran = true;
    result.m_address = pc;
    if (exitReason == REASON_LABEL)
    {
        result.m_kind = RUN_LABEL;
        result.m_address = pc + moduleBase;
    } else if (exitReason == SemanticExit::EXIT_BRANCH)
        result.m_kind = RUN_BRANCH;
    else if (exitReason == SemanticExit::EXIT_CALL)
        result.m_kind = RUN_CALL;
    else if (exitReason == SemanticExit::EXIT_RETURN)
        result.m_kind = RUN_RETURN;
    else if ((exitReason & 0xFF) == SemanticExit::EXIT_TRAP)
    {
        result.m_kind = RUN_TRAP;
        result.m_trapKind = (exitReason >> SemanticExit::EXIT_TRAP_KIND_SHIFT) & 0xFF;
        result.m_trapNumber = exitReason >> SemanticExit::EXIT_TRAP_NUMBER_SHIFT;
    }
    return result;
}

// Do two lowered blocks hold the same code and references
bool sameBlock(const SemanticLoweredBlock& a, const SemanticLoweredBlock& b)
{
    if (a.m_code.getSize() != b.m_code.getSize())
        return false;
    for (uint i = 0; i < a.m_code.getSize(); i++)
    {
        if (a.m_code[i] != b.m_code[i])
            return false;
    }
    cList<SemanticLoweredBlock::LabelDependency>::iterator x = a.m_dependencies.begin();
    cList<SemanticLoweredBlock::LabelDependency>::iterator y = b.m_dependencies.begin();
    for (; (x != a.m_dependencies.end()) && (y != b.m_dependencies.end()); x++, y++)
    {
        if (!((*x).m_name == (*y).m_name) || (*x).m_offset != (*y).m_offset ||
            (*x).m_size != (*y).m_size || (*x).m_kind != (*y).m_kind ||
            (*x).m_fixup != (*y).m_fixup)
            return false;
    }
    return (x == a.m_dependencies.end()) && (y == b.m_dependencies.end());
}

// The RISC-V decode and lift steps of the lift-back loop
class Rv64LiftTarget : public LiftBackTarget {
public:
    Rv64LiftTarget() :
        m_architecture(new RiscvArchitecture(RiscvInstructionSet::RISCV_RV64, 128, false)),
        m_lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64, m_architecture)
    {
    }

    virtual ArchitectureDescriptionPtr architecture() const { return m_architecture; }

    virtual bool liftWord(uint32 word, uint64 address, SemanticBlock& block,
                          cString& failure) const
    {
        RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(
                RiscvInstructionSet::RISCV_RV64, word, 4, address, RiscvFeatureSet::all());
        if (decoded.getPointer() == NULL)
        {
            failure = cString("lift-back: a word of the code doesn't decode");
            return false;
        }
        OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
        if (!m_lifter.lift(opcode, block))
        {
            failure = cString("lift-back: a word of the code doesn't lift");
            return false;
        }
        return true;
    }

private:
    ArchitectureDescriptionPtr m_architecture;
    RiscvSemanticLifter m_lifter;
};

#ifdef LOWERINGDIFF_RV64_NATIVE
// The fault repair of the tests (see RV64NativeBackend::allowFaultRepair)
volatile uint64 gRepairBase = 0;
volatile uint64 gRepairSize = 0;
volatile uint64 gRepairedFaults = 0;
volatile uint64 gPageSize = 4096;

// The fault callback: a fault in the repair range maps a zero page over the faulting
// page and retries the access. mmap is async-signal-safe; anything else ends the process
bool faultHandler(const sFault& fault, void* context)
{
    (void)context;
    if ((fault.kind != FAULT_KIND_SEGV) && (fault.kind != FAULT_KIND_BUS))
        return false;
    if ((gRepairSize == 0) || (fault.address < gRepairBase) ||
        (fault.address - gRepairBase >= gRepairSize))
        return false;
    const uint64 page = fault.address & ~(gPageSize - 1);
    void* mapped = mmap((void*)(uintptr_t)page, (size_t)gPageSize, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (mapped == MAP_FAILED)
        return false;
    gRepairedFaults = gRepairedFaults + 1;
    return true;
}
#endif

} // namespace

// ----------------------------------------------------------------------
// The trace of a run (RV64DIFF_VERBOSE=1)
// ----------------------------------------------------------------------

namespace {

// The bytes of the state the trace prints (the guest registers, the pc and the exit
// slots, and the temporaries of the layouts)
const uint TRACE_STATE_BYTES = 0x240;

// The text of one 32 bit word at address, by the stream disassembler of the RV64
// instruction set (every feature). A word it can't decode gives "(invalid)"
cString rv64WordText(uint32 word, uint64 address)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    try
    {
        RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false,
            RiscvFeatureSet::all());
        OpcodePtr opcode = disassembler.next();
        DefaultOpcodeDataFormatter formatter(1);
        OpcodeFormatterPtr format = disassembler.getOpcodeFormat(opcode, formatter, 0);
        return format->string();
    } catch (cException&)
    {
        return cString("(invalid)");
    }
}

// True when RV64DIFF_VERBOSE is set: the runs print their code and states
bool traceEnabled()
{
    cString value;
    return cOS::getEnvironmentVariable("RV64DIFF_VERBOSE", value);
}

// Print a run: the lowered words (disassembled), the inputs (the state before the
// run) and the states after it, for the slots that hold a value in either
void printTrace(const char* backend, const SemanticLoweredBlock& code,
                const uint8* before, const uint8* after, const RunResult& result)
{
    printf("RV64DIFF %s: %u bytes lowered\n", backend, (unsigned)code.m_code.getSize());
    for (uint i = 0; i + 4 <= code.m_code.getSize(); i += 4)
    {
        const uint32 word = (uint32)code.m_code[i] | ((uint32)code.m_code[i + 1] << 8) |
                            ((uint32)code.m_code[i + 2] << 16) | ((uint32)code.m_code[i + 3] << 24);
        cSArray<char> text = rv64WordText(word, i).getASCIIstring();
        printf("  %04x: %08x  %s\n", (unsigned)i, (unsigned)word, text.getBuffer());
    }
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = code.m_dependencies.begin();
         d != code.m_dependencies.end(); d++)
    {
        cSArray<char> name = (*d).m_name.getASCIIstring();
        printf("  reference %s at %04x (fixup %u)\n", name.getBuffer(), (unsigned)(*d).m_offset,
               (unsigned)(*d).m_fixup);
    }
    for (uint off = 0; off < TRACE_STATE_BYTES; off += 8)
    {
        const uint64 in = *(const uint64*)(before + off);
        const uint64 out = *(const uint64*)(after + off);
        if ((in != 0) || (out != 0))
            printf("  slot %03x: in %016llx out %016llx\n", (unsigned)off,
                   (unsigned long long)in, (unsigned long long)out);
    }
    printf("  exit: ran %d kind %d address %016llx trap %llu/%llu%s%s\n", result.m_ran ? 1 : 0,
           (int)result.m_kind, (unsigned long long)result.m_address,
           (unsigned long long)result.m_trapKind, (unsigned long long)result.m_trapNumber,
           (result.m_error != NULL) ? " error: " : "", (result.m_error != NULL) ? result.m_error : "");
}

// The trace of one run: the state before it is kept when the trace is enabled
class RunTrace {
public:
    RunTrace(const char* backend, const SemanticLoweredBlock& code, const uint8* state) :
        m_enabled(traceEnabled()), m_backend(backend), m_code(code), m_state(state)
    {
        if (m_enabled)
            memcpy(m_before, state, TRACE_STATE_BYTES);
    }

    // Print the run when it is traced (the state after the run is m_state)
    void finish(const RunResult& result) const
    {
        if (m_enabled)
            printTrace(m_backend, m_code, m_before, m_state, result);
    }

private:
    bool m_enabled;
    const char* m_backend;
    const SemanticLoweredBlock& m_code;
    const uint8* m_state;
    uint8 m_before[TRACE_STATE_BYTES];
};

} // namespace

// ----------------------------------------------------------------------
// The native backend
// ----------------------------------------------------------------------

RV64NativeBackend::RV64NativeBackend() :
    m_moduleRelative(false), m_guest(OpcodeSubsystems::DISASSEMBLER_RISCV_64),
    m_dynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_pcSlot(0x100),
    m_exitSlot(0x110), m_linked(false), m_linkedPcSlot(0), m_linkedExitSlot(0),
    m_linkedGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64),
    m_linkedDynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_slotOffset(0),
    m_region(NULL), m_function(NULL), m_catching(false)
{
}

RV64NativeBackend::~RV64NativeBackend()
{
    unlink();
#ifdef LOWERINGDIFF_RV64_NATIVE
    if (m_catching)
        cFaultCatcher::uninstall();
#endif
}

cString RV64NativeBackend::name() const
{
    return cString("RV64 native");
}

ArchitectureDescriptionPtr RV64NativeBackend::target() const
{
    return RV64Lowering().getTarget();
}

bool RV64NativeBackend::available(cString& whyNot) const
{
#ifdef LOWERINGDIFF_RV64_NATIVE
    (void)whyNot;
    return true;
#else
    whyNot = "the native runs need a riscv64 Linux host";
    return false;
#endif
}

uint RV64NativeBackend::stateRegister() const
{
    return RV64_STATE_REGISTER;
}

uint RV64NativeBackend::memoryBaseRegister() const
{
    return RV64_BASE_REGISTER;
}

void RV64NativeBackend::setModuleRelative(bool moduleRelative)
{
    m_moduleRelative = moduleRelative;
}

void RV64NativeBackend::setGuest(OpcodeSubsystems::DisassemblerType guest)
{
    m_guest = guest;
}

void RV64NativeBackend::setDynamicRounding(SemanticOperation::RoundingMode mode)
{
    m_dynamicMode = mode;
}

void RV64NativeBackend::setFeatures(const RiscvFeatureSet& features)
{
    m_features = features;
}

bool RV64NativeBackend::lower(const SemanticBlock& block,
                              const SemanticRegisterMap& registerMap,
                              SemanticLoweredBlock& out, cString& refusal)
{
    if (!lowerRv64(block, registerMap, m_moduleRelative, m_features, m_guest, out, refusal))
        return false;
    m_pcSlot = registerMap.getProgramCounterOffset();
    m_exitSlot = registerMap.getExitReasonOffset();
    return true;
}

void RV64NativeBackend::allowFaultRepair(uint64 base, uint64 size)
{
#ifdef LOWERINGDIFF_RV64_NATIVE
    gRepairBase = base;
    gRepairSize = size;
#else
    (void)base;
    (void)size;
#endif
}

uint64 RV64NativeBackend::repairedFaultCount()
{
#ifdef LOWERINGDIFF_RV64_NATIVE
    return gRepairedFaults;
#else
    return 0;
#endif
}

RunResult RV64NativeBackend::run(const SemanticLoweredBlock& code, uint8* state,
                                 RowMemory& memory)
{
    RunTrace trace("RV64 native", code, state);
    const RunResult result = execute(code, state, memory);
    trace.finish(result);
    return result;
}

RunResult RV64NativeBackend::execute(const SemanticLoweredBlock& code, uint8* state,
                                     RowMemory& memory)
{
    RunResult result;
#ifdef LOWERINGDIFF_RV64_NATIVE
    if (!m_linked || (m_linkedPcSlot != m_pcSlot) || (m_linkedExitSlot != m_exitSlot) ||
        (m_linkedGuest != m_guest) || (m_linkedDynamicMode != m_dynamicMode) ||
        !sameBlock(m_linkedBlock, code))
    {
        unlink();
        if (!link(code))
            return result;
    }
    // The module base slot of the linked code (a write of the slot's own page)
    uint8* base = m_region->getBase();
    uint64 slotValue = 0;
    memcpy(&slotValue, base + m_slotOffset, 8);
    if (slotValue != memory.m_moduleBase)
    {
        m_region->beginCodeWrite(m_slotOffset, RV64_SLOT_ALIGN);
        memcpy(base + m_slotOffset, &memory.m_moduleBase, 8);
        m_region->endCodeWrite(m_slotOffset, RV64_SLOT_ALIGN);
    }
    // The window bias: the guest address g is at bias + g (s10)
    const void* bias = reinterpret_cast<const void*>(
            (uintptr_t)memory.m_bytes - (uintptr_t)memory.m_base);
    m_function(state, const_cast<void*>(bias));
    return decodeExit(state, m_linkedPcSlot, m_linkedExitSlot, memory.m_moduleBase);
#else
    (void)code;
    (void)state;
    (void)memory;
    // The link state is used by the native runs only
    (void)m_linkedPcSlot;
    (void)m_linkedExitSlot;
    (void)m_linkedGuest;
    (void)m_slotOffset;
    (void)m_catching;
#endif
    return result;
}

bool RV64NativeBackend::link(const SemanticLoweredBlock& code)
{
#ifdef LOWERINGDIFF_RV64_NATIVE
    const cString moduleSymbol = RV64Lowering().getModuleBaseSymbol();
    const uint32 entryFrm = RV64Lowering::getEntryFrm(m_guest, m_dynamicMode);
    // The layout depends on the block only: it is sized at base 0, then placed
    cBuffer image;
    cString error;
    Rv64ImageLayout layout;
    if (!buildRv64Image(code, 0, entryFrm, m_pcSlot, m_exitSlot, moduleSymbol, image,
                        layout, error))
        return false;
    cVirtualMemory* region = NULL;
    try
    {
        region = cVirtualMemory::reserveCode(layout.m_size);
        const uint64 placed = (uint64)(uintptr_t)region->getBase();
        if (!buildRv64Image(code, placed, entryFrm, m_pcSlot, m_exitSlot, moduleSymbol, image,
                            layout, error))
        {
            delete region;
            return false;
        }
        // The code is written, then sealed (read and execute); the module slot
        // stays a writable page of its own
        region->beginCodeWrite(0, layout.m_slotOffset);
        memcpy(region->getBase(), image.getBuffer(), layout.m_slotOffset);
        region->endCodeWrite(0, layout.m_slotOffset);
    } catch (cException&)
    {
        delete region;
        return false;
    }
    if (!m_catching)
    {
        gPageSize = cVirtualMemory::getPageSize();
        m_catching = (cFaultCatcher::install(faultHandler, NULL) == 0);
        if (!m_catching)
        {
            delete region;
            return false;
        }
    }
    m_region = region;
    m_slotOffset = layout.m_slotOffset;
    m_function = reinterpret_cast<void (*)(void*, void*)>(
            static_cast<void*>(region->getBase()));
    m_linked = true;
    m_linkedBlock = code;
    m_linkedPcSlot = m_pcSlot;
    m_linkedExitSlot = m_exitSlot;
    m_linkedGuest = m_guest;
    m_linkedDynamicMode = m_dynamicMode;
    return true;
#else
    (void)code;
    return false;
#endif
}

void RV64NativeBackend::unlink()
{
    delete m_region;
    m_region = NULL;
    m_function = NULL;
    m_linked = false;
}

// ----------------------------------------------------------------------
// The lift-back backend
// ----------------------------------------------------------------------

RV64LiftBackBackend::RV64LiftBackBackend() :
    m_moduleRelative(false), m_guest(OpcodeSubsystems::DISASSEMBLER_RISCV_64),
    m_dynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_pcSlot(0x100),
    m_exitSlot(0x110), m_linked(false), m_linkedPcSlot(0), m_linkedExitSlot(0),
    m_linkedGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64),
    m_linkedDynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_blockOffset(0),
    m_exitOffset(0), m_slotOffset(0)
{
    m_failure[0] = 0;
}

RV64LiftBackBackend::~RV64LiftBackBackend()
{
}

cString RV64LiftBackBackend::name() const
{
    return cString("RV64 lift-back");
}

ArchitectureDescriptionPtr RV64LiftBackBackend::target() const
{
    return RV64Lowering().getTarget();
}

bool RV64LiftBackBackend::available(cString& whyNot) const
{
    (void)whyNot;
    return true;
}

uint RV64LiftBackBackend::stateRegister() const
{
    return RV64_STATE_REGISTER;
}

uint RV64LiftBackBackend::memoryBaseRegister() const
{
    return RV64_BASE_REGISTER;
}

void RV64LiftBackBackend::setModuleRelative(bool moduleRelative)
{
    m_moduleRelative = moduleRelative;
}

void RV64LiftBackBackend::setGuest(OpcodeSubsystems::DisassemblerType guest)
{
    m_guest = guest;
}

void RV64LiftBackBackend::setDynamicRounding(SemanticOperation::RoundingMode mode)
{
    m_dynamicMode = mode;
}

void RV64LiftBackBackend::setFeatures(const RiscvFeatureSet& features)
{
    m_features = features;
}

bool RV64LiftBackBackend::lower(const SemanticBlock& block,
                                const SemanticRegisterMap& registerMap,
                                SemanticLoweredBlock& out, cString& refusal)
{
    if (!lowerRv64(block, registerMap, m_moduleRelative, m_features, m_guest, out, refusal))
        return false;
    m_pcSlot = registerMap.getProgramCounterOffset();
    m_exitSlot = registerMap.getExitReasonOffset();
    return true;
}

RunResult RV64LiftBackBackend::run(const SemanticLoweredBlock& code, uint8* state,
                                   RowMemory& memory)
{
    RunTrace trace("RV64 lift-back", code, state);
    const RunResult result = execute(code, state, memory);
    trace.finish(result);
    return result;
}

RunResult RV64LiftBackBackend::execute(const SemanticLoweredBlock& code, uint8* state,
                                       RowMemory& memory)
{
    // The lift-back runs every block it is given: its failures are case failures
    RunResult result;
    result.m_ran = true;
    const uint32 entryFrm = RV64Lowering::getEntryFrm(m_guest, m_dynamicMode);
    if (!m_linked || (m_linkedPcSlot != m_pcSlot) || (m_linkedExitSlot != m_exitSlot) ||
        (m_linkedGuest != m_guest) || (m_linkedDynamicMode != m_dynamicMode) ||
        !sameBlock(m_linkedBlock, code))
    {
        m_linked = false;
        const cString moduleSymbol = RV64Lowering().getModuleBaseSymbol();
        cString error;
        Rv64ImageLayout layout;
        if (!buildRv64Image(code, RV64_LIFT_CODE_BASE, entryFrm, m_pcSlot, m_exitSlot,
                            moduleSymbol, m_image, layout, error))
        {
            cSArray<char> text = cString("RV64 lift-back: the image of the block does not place").getASCIIstring();
            strncpy(m_failure, text.getBuffer(), sizeof(m_failure) - 1);
            m_failure[sizeof(m_failure) - 1] = 0;
            result.m_error = m_failure;
            return result;
        }
        m_blockOffset = layout.m_blockOffset;
        m_exitOffset = layout.m_exitOffset;
        m_slotOffset = layout.m_slotOffset;
        m_linkedBlock = code;
        m_linkedPcSlot = m_pcSlot;
        m_linkedExitSlot = m_exitSlot;
        m_linkedGuest = m_guest;
    m_linkedDynamicMode = m_dynamicMode;
        m_linked = true;
    }
    // The module base slot of the image (the run's module base)
    memcpy(&m_image[m_slotOffset], &memory.m_moduleBase, 8);

    // The registers of the contract: s11 = state + 2048, s10 = the bias, FCSR = entry frm
    using namespace riscvdis;
    LiftBackRegister registers[3];
    registers[0].m_id = RISCV_REG_X0 + RV64_STATE_REGISTER;
    registers[0].m_value = RV64_LIFT_STATE_BASE + RV64Lowering::getStateBias();
    registers[1].m_id = RISCV_REG_X0 + RV64_BASE_REGISTER;
    registers[1].m_value = RV64_LIFT_BIAS;
    registers[2].m_id = RISCV_REG_FCSR;
    registers[2].m_value = (uint64)entryFrm << 5;

    LiftBackRun run;
    run.m_code = LiftBackRegion(RV64_LIFT_CODE_BASE, m_image.getSize(), &m_image[0]);
    run.m_entry = RV64_LIFT_CODE_BASE + m_blockOffset;
    run.m_exit = RV64_LIFT_CODE_BASE + m_exitOffset;
    run.m_registers = registers;
    run.m_registerCount = 3;
    run.m_data[0] = LiftBackRegion(RV64_LIFT_STATE_BASE, RV64_STATE_BUFFER, state);
    run.m_data[1] = LiftBackRegion(RV64_LIFT_BIAS + memory.m_base, memory.m_size, memory.m_bytes);
    run.m_dataCount = 2;
    run.m_stepLimit = RV64_STEP_LIMIT;

    Rv64LiftTarget target;
    cString failure;
    if (!runLiftBack(target, run, failure))
    {
        cSArray<char> text = failure.getASCIIstring();
        strncpy(m_failure, text.getBuffer(), sizeof(m_failure) - 1);
        m_failure[sizeof(m_failure) - 1] = 0;
        result.m_error = m_failure;
        return result;
    }
    return decodeExit(state, m_linkedPcSlot, m_linkedExitSlot, memory.m_moduleBase);
}

} // namespace loweringdiff
