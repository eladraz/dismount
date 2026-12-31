/*
 * LoweringDifferential.cpp
 *
 * The target-neutral part of the differential tests of the lowerings, see
 * LoweringDifferential.h. The AMD64 backend lowers with AMD64Lowering and links
 * the code into executable memory (x86-64 Linux only): the prologue loads the
 * state and the window bias into r15 and r14, a stub per guest label stores
 * the label's address and the label reason, and the exit label returns.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#define LOWERINGDIFF_NATIVE 1
#endif
#if defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__))
#define LOWERINGDIFF_A64_NATIVE 1
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/os/virtualMemory.h"
#include "xStl/os/os.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/AMD64Lowering.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "LoweringDifferential.h"

namespace loweringdiff {

namespace {

// The reason the label stubs of the native code store (not an exit reason of
// the lowering, whose values are 1-4)
const uint64 REASON_LABEL = 0x1000ULL;

// The state slots of the layouts (see the header)
const uint ARM_STATE_X = 0x1000;
const uint ARM_STATE_FLAGS = 0x1100;
const uint ARM_STATE_SP = 0x1120;
const uint ARM_STATE_FPCR = 0x1128;
const uint ARM_STATE_FPSR = 0x1130;
const uint ARM_STATE_VECTOR = 0x1400;
const uint ARM_STATE_OTHER = 0x8000;
const uint ARM_STATE_TEMPORARY = 0x10000;
const uint RISCV_STATE_TEMPORARY = 0x200;
const uint RISCV_STATE_OTHER = 0x1000;

// The state buffer of the runs, 16 byte aligned (the buffer is over-allocated
// and the aligned part is used)
uint8 gStateRaw[STATE_BUFFER_SIZE + 16];

uint8* alignedState()
{
    return reinterpret_cast<uint8*>(
            (((uintptr_t)gStateRaw) + 15) & ~(uintptr_t)15);
}

// Is the lane of 'bits' bits (16, 32 or 64) at the bottom of the 128 bit value a NaN
bool isNaNLane(uint64 lo, uint bits)
{
    if (bits == 16)
        return ((lo & 0x7C00) == 0x7C00) && ((lo & 0x3FF) != 0);
    if (bits == 32)
        return ((lo & 0x7F800000ULL) == 0x7F800000ULL) && ((lo & 0x7FFFFFULL) != 0);
    return ((lo & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) &&
           ((lo & 0x000FFFFFFFFFFFFFULL) != 0);
}

// Are the bits from 'bits' up of two 128 bit values equal
bool upperEqual(uint64 expectedLo, uint64 expectedHi, uint64 actualLo,
                uint64 actualHi, uint bits)
{
    if (bits == 64)
        return expectedHi == actualHi;
    if (bits == 32)
        return ((expectedLo >> 32) == (actualLo >> 32)) && (expectedHi == actualHi);
    return ((expectedLo >> 16) == (actualLo >> 16)) && (expectedHi == actualHi);
}

// The lane 'index' of 'bits' bits (64 or 32) of a 128 bit value
uint64 vectorLane(uint64 lo, uint64 hi, uint index, uint bits)
{
    const uint64 word = (index * bits < 64) ? lo : hi;
    const uint shift = (index * bits) % 64;
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    return (word >> shift) & mask;
}

// Is a 64 bit value a NaN (double precision)
bool isNaN64(uint64 v)
{
    return ((v & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) &&
           ((v & 0x000FFFFFFFFFFFFFULL) != 0);
}

// Is a 64 bit value a single precision NaN in its NaN box (upper word all ones)
bool isBoxedNaN32(uint64 v)
{
    const uint32 low = (uint32)v;
    return ((v >> 32) == 0xFFFFFFFFULL) &&
           ((low & 0x7F800000U) == 0x7F800000U) && ((low & 0x7FFFFFU) != 0);
}

// Two 64 bit float results agree when they are equal, or both NaNs of the same
// format (the NaN sign and payload are the documented deviation)
bool agreeFloat(uint64 actual, uint64 expected)
{
    if (actual == expected)
        return true;
    return (isNaN64(actual) && isNaN64(expected)) ||
           (isBoxedNaN32(actual) && isBoxedNaN32(expected));
}

// Do two 128 bit vector results agree under the NaN rule of the row: every lane
// is equal (of the lane width), or the scalar NaN of the row is the same NaN
bool agreeVector(const NanRule& nan, uint64 actualLo, uint64 actualHi,
                 uint64 expectedLo, uint64 expectedHi)
{
    const uint laneW = nan.m_laneWidth;
    if (laneW != 0)
    {
        bool lanesOk = true;
        for (uint lane = 0; lane < 128 / laneW; lane++)
        {
            const uint64 a = vectorLane(actualLo, actualHi, lane, laneW);
            const uint64 e = vectorLane(expectedLo, expectedHi, lane, laneW);
            if ((a != e) && !(isNaNLane(a, laneW) && isNaNLane(e, laneW)))
                lanesOk = false;
        }
        if (lanesOk)
            return true;
    }
    // (a NaN result may be in any register: the rule is per register)
    const uint nanW = nan.m_scalarWidth;
    return (nanW != 0) && isNaNLane(actualLo, nanW) && isNaNLane(expectedLo, nanW) &&
           upperEqual(expectedLo, expectedHi, actualLo, actualHi, nanW);
}

// The guest memory of the interpreter: a copy of the window, which accepts the
// addresses of the window only (any other address is a memory fault, which the
// rows must not reach)
class WindowCopy : public SemanticMemory {
public:
    WindowCopy(const uint8* window, uint size, uint64 base) :
        m_size(size), m_base(base)
    {
        memcpy(m_bytes, window, size);
    }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(buffer, m_bytes + (address - m_base), size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(m_bytes + (address - m_base), buffer, size);
        return true;
    }
    uint8 m_bytes[MAX_WINDOW_SIZE];
private:
    bool inWindow(uint64 address, uint size) const
    {
        return (address >= m_base) && (address - m_base + size <= m_size);
    }
    uint m_size;
    uint64 m_base;
};

// The stack of the first pass binary of the assembler of the native code
class LoweringStack : public StackInterface {
public:
    LoweringStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source)
    {
        return source;
    }
    RegisterAllocationTable m_registers;
};

// The native function: the state in rdi, the window bias in rsi
typedef void (*NativeFunction)(void* state, void* bias);

// The prologue and the epilogue of the native function (the exit label)
const char* const PROLOGUE =
    "push rbx\npush rbp\npush r12\npush r13\npush r14\npush r15\n"
    "mov r15, rdi\nmov r14, rsi\n";
const char* const EPILOGUE =
    "pop r15\npop r14\npop r13\npop r12\npop rbp\npop rbx\nret\n";

// Assemble a text into bytes. Return false on an assembler error
bool assembleBytes(const char* text, cBuffer& code)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new LoweringStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    cStringerStreamPtr stream = assembler->getAssembler();
    *stream << cString(text);
    IA32AssemblerStream* assembly =
                dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
    if (assembly == NULL)
        return false;
    XSTL_TRY
    {
        assembly->assemble();
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    const cBuffer& data = binary->getCurrentBlockData();
    code = cBuffer(data.getSize());
    for (uint i = 0; i < data.getSize(); i++)
        code[i] = data[i];
    return true;
}

// Write a 32 bit little endian value at 'offset'
void patch32(cBuffer& code, uint offset, int32 value)
{
    for (uint b = 0; b < 4; b++)
        code[offset + b] = (uint8)((uint32)value >> (8 * b));
}

// Do two lowered blocks hold the same code and references (the link is reused)
bool sameBlock(const SemanticLoweredBlock& a, const SemanticLoweredBlock& b)
{
    if (a.m_code.getSize() != b.m_code.getSize())
        return false;
    for (uint i = 0; i < a.m_code.getSize(); i++)
    {
        if (a.m_code[i] != b.m_code[i])
            return false;
    }
    cList<SemanticLoweredBlock::LabelDependency>::iterator x =
            a.m_dependencies.begin();
    cList<SemanticLoweredBlock::LabelDependency>::iterator y =
            b.m_dependencies.begin();
    for (; (x != a.m_dependencies.end()) && (y != b.m_dependencies.end()); x++, y++)
    {
        if (!((*x).m_name == (*y).m_name) || (*x).m_offset != (*y).m_offset ||
            (*x).m_size != (*y).m_size || (*x).m_kind != (*y).m_kind ||
            (*x).m_fixup != (*y).m_fixup)
            return false;
    }
    return (x == a.m_dependencies.end()) && (y == b.m_dependencies.end());
}

// Read the outcome of a run from the state slots: the program counter and the
// exit reason the code stored. A label reason is a stub's store of the label's
// address relative to the module base (the stubs of the lowered code)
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
    else if (exitReason == SemanticExit::EXIT_INSTRUCTION)
        result.m_kind = RUN_INSTRUCTION;
    else if ((exitReason & 0xFF) == SemanticExit::EXIT_HELPER)
    {
        result.m_kind = RUN_HELPER;
        result.m_helperNumber = exitReason >> SemanticExit::EXIT_HELPER_NUMBER_SHIFT;
    }
    else if ((exitReason & 0xFF) == SemanticExit::EXIT_TRAP)
    {
        // The trapping instruction's address is the guest address the code was
        // lowered with (absolute for a module-relative lowering too)
        result.m_kind = RUN_TRAP;
        result.m_trapKind = (exitReason >> SemanticExit::EXIT_TRAP_KIND_SHIFT) & 0xFF;
        result.m_trapNumber = exitReason >> SemanticExit::EXIT_TRAP_NUMBER_SHIFT;
    }
    return result;
}

// ----------------------------------------------------------------------
// The A64 image. The lowered block of the A64 target is placed as
//   entry stub | block | exit stub | one stub per B_ label | (pad) | module slot
// where the module slot is a page of its own (aligned to 64 KiB, which is a
// multiple of every page size). The entry stub has the signature of the lowering
// contract (x0 state, x1 bias); the exit stub restores FPCR and the saved
// registers and returns. A label stub stores its label's address into the pc slot
// and REASON_LABEL into the exit reason slot, then leaves by the exit stub. The
// references are resolved with A64Lowering::patchFixup() and the branches of the
// stubs with A64Emitter::patch(), at the base the image is placed at.
// ----------------------------------------------------------------------

// The alignment of the module slot (see above)
const uint A64_SLOT_ALIGN = 0x10000;
// The places of the lift-back image and of its state, and the window bias
const uint64 A64_LIFT_CODE_BASE = 0x60000000ULL;
const uint64 A64_LIFT_STATE_BASE = 0x70000000ULL;
const uint64 A64_LIFT_BIAS = 0x300000000000ULL;
// The most instructions a lift-back run may take before it is a failure
const uint A64_STEP_LIMIT = 100000;

// The references a lowered block may have: its exit, its module base symbol, and
// a label B_<va> (the stub of the label leaves the block with its address)
bool isA64Reference(const cString& name, const cString& moduleSymbol)
{
    if ((name == SemanticLabel::getExitLabel()) || (name == moduleSymbol))
        return true;
    cSArray<char> text = name.getASCIIstring();
    return strncmp(text.getBuffer(), "B_", 2) == 0;
}

uint alignUp(uint value, uint alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

// The emitter returns false for an operand it can't encode (the image is then refused)
void mustEncode(bool encoded)
{
    if (!encoded)
    {
        XSTL_THROW(cException, XSTL_STRING("A64 image: an operand does not encode"));
    }
}

// Build the image of a lowered block placed at base (the address of its first
// byte). The layout depends on the block only. Return false and the reason when
// the block can't be placed
bool buildA64Image(const SemanticLoweredBlock& code, uint64 base, uint32 entryFpcr,
                   uint pcSlot, uint exitSlot, const cString& moduleSymbol,
                   const cArray<A64Lowering::PinnedSlot>& pins, uint32 temporaries,
                   cBuffer& image, A64ImageLayout& layout, cString& error)
{
    using namespace a64;
    try
    {
        // The pinned registers: the callee saved ones (x19..x26) are kept in the
        // frame, 16 bytes each after the 48 bytes of the frame of the stub. The
        // entry loads each pinned register from its slot, the exit stores it
        // The temporary registers of the pool are written by the block too: the
        // callee saved ones are kept with the pinned ones
        uint saveCount = 0;
        uint saveList[16];
        for (uint i = 0; i < pins.getSize(); i++)
        {
            if (pins[i].hostRegister >= 19)
                saveList[saveCount++] = pins[i].hostRegister;
        }
        for (uint r = 19; r <= 26; r++)
        {
            if (temporaries & (1u << r))
                saveList[saveCount++] = r;
        }
        const uint frame = 48 + 16 * saveCount;
        // The entry: save the host FPCR and the registers the stub uses, set the
        // state (x28) and the bias (x27), write the entry FPCR, then the block
        A64Emitter entry;
        entry.stp(Width::X, X29, X30, SP, -(int64)frame, Index::PRE);
        entry.addImm(Width::X, X29, SP, 0);
        entry.stp(Width::X, X27, X28, SP, 16, Index::OFFSET);
        entry.mrsFpcr(X9);
        mustEncode(entry.ldst(MemOp::STORE, MemSize::SZ64, false, Width::X, X9, SP, 32));
        for (uint i = 0; i < saveCount; i++)
            mustEncode(entry.ldst(MemOp::STORE, MemSize::SZ64, false, Width::X,
                                  (Reg)saveList[i], SP, 48 + 16 * i));
        entry.movReg(Width::X, X28, X0);
        entry.movReg(Width::X, X27, X1);
        for (uint i = 0; i < pins.getSize(); i++)
            mustEncode(entry.ldst(MemOp::LOAD, MemSize::SZ64, false, Width::X,
                                  (Reg)pins[i].hostRegister, X28, pins[i].stateOffset));
        entry.moveImmediate(Width::X, X9, entryFpcr);
        entry.msrFpcr(X9);
        const uint entryBranch = entry.getOffset();
        entry.bExternal(cString("block"));
        entry.finish();
        const cBuffer entryCode = entry.getCode();
        const uint blockOffset = entryCode.getSize();
        const uint exitOffset = blockOffset + code.m_code.getSize();

        // The exit: store the pinned registers to their slots, restore the host
        // FPCR and the saved registers, and return
        A64Emitter exitStub;
        for (uint i = 0; i < pins.getSize(); i++)
            mustEncode(exitStub.ldst(MemOp::STORE, MemSize::SZ64, false, Width::X,
                                     (Reg)pins[i].hostRegister, X28, pins[i].stateOffset));
        mustEncode(exitStub.ldst(MemOp::LOAD, MemSize::SZ64, false, Width::X, X9, SP, 32));
        exitStub.msrFpcr(X9);
        for (uint i = 0; i < saveCount; i++)
            mustEncode(exitStub.ldst(MemOp::LOAD, MemSize::SZ64, false, Width::X,
                                     (Reg)saveList[i], SP, 48 + 16 * i));
        exitStub.ldp(Width::X, X27, X28, SP, 16, Index::OFFSET);
        exitStub.ldp(Width::X, X29, X30, SP, (int64)frame, Index::POST);
        exitStub.ret();
        exitStub.finish();
        const cBuffer exitCode = exitStub.getCode();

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
        const uint labelCount = labels.length();
        cSArray<uint> stubOffsets(labelCount);
        cSArray<uint> stubBranches(labelCount);
        cList<cBuffer> stubCodes;
        uint offset = exitOffset + exitCode.getSize();
        uint index = 0;
        for (cList<cString>::iterator n = labels.begin(); n != labels.end(); n++, index++)
        {
            // The label is B_<hex>: its address is the value of the pc slot
            cSArray<char> text = (*n).getASCIIstring();
            A64Emitter stub;
            stub.moveImmediate(Width::X, X9, strtoull(text.getBuffer() + 2, NULL, 16));
            stub.ldst(MemOp::STORE, MemSize::SZ64, false, Width::X, X9, X28, pcSlot);
            stub.moveImmediate(Width::X, X9, REASON_LABEL);
            stub.ldst(MemOp::STORE, MemSize::SZ64, false, Width::X, X9, X28, exitSlot);
            const uint branch = stub.getOffset();
            stub.bExternal(cString("exit"));
            stub.finish();
            const cBuffer stubCode = stub.getCode();
            stubOffsets[index] = offset;
            stubBranches[index] = offset + branch;
            stubCodes.append(stubCode);
            offset += stubCode.getSize();
        }

        // The module slot starts a 64 KiB page of its own; the image is that long
        layout.m_blockOffset = blockOffset;
        layout.m_exitOffset = exitOffset;
        layout.m_slotOffset = alignUp(offset, A64_SLOT_ALIGN);
        layout.m_size = layout.m_slotOffset + A64_SLOT_ALIGN;

        image = cBuffer(layout.m_size);
        for (uint i = 0; i < layout.m_size; i++)
            image[i] = 0;
        for (uint i = 0; i < entryCode.getSize(); i++)
            image[i] = entryCode[i];
        A64Emitter::patch(image, entryBranch, FIXUP_BRANCH26, base + entryBranch,
                          base + blockOffset);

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
            A64Lowering::patchFixup(block, *d, base + blockOffset, target);
        }
        for (uint i = 0; i < block.getSize(); i++)
            image[blockOffset + i] = block[i];
        for (uint i = 0; i < exitCode.getSize(); i++)
            image[exitOffset + i] = exitCode[i];
        index = 0;
        for (cList<cBuffer>::iterator s = stubCodes.begin(); s != stubCodes.end(); s++, index++)
        {
            const cBuffer& stub = *s;
            for (uint i = 0; i < stub.getSize(); i++)
                image[stubOffsets[index] + i] = stub[i];
            A64Emitter::patch(image, stubBranches[index], FIXUP_BRANCH26,
                              base + stubBranches[index], base + exitOffset);
        }
    } catch (cException& exception)
    {
        error = cString(exception.getMessage());
        return false;
    }
    return true;
}

#ifdef LOWERINGDIFF_A64_NATIVE
// The host's floating point control register of the calling thread
uint64 readHostFpcr()
{
    uint64 value = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(value));
    return value;
}
#endif

// Lower a block for an A64 backend: the state is x28 and the memory base x27 (the
// lowering contract), and the image of the block must place (the layout is
// checked at lowering time, so the run can't refuse a lowered block)
bool lowerA64(const SemanticBlock& block, const SemanticRegisterMap& registerMap,
              bool moduleRelative, const ArmFeatureSet& features,
              OpcodeSubsystems::DisassemblerType guest,
              SemanticOperation::RoundingMode dynamicMode,
              const cArray<A64Lowering::PinnedSlot>& pins, uint32 temporaries,
              SemanticLoweredBlock& out, cString& refusal)
{
    if ((registerMap.getStateRegister() != 28) || (registerMap.getMemoryBaseRegister() != 27))
    {
        refusal = "the register map uses other host registers for the state and the memory base";
        return false;
    }
    A64Lowering lowering;
    lowering.setModuleRelative(moduleRelative);
    lowering.setFeatures(features);
    try
    {
        lowering.setPinnedSlots(pins);
        lowering.setTemporaryRegisters(temporaries);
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
        if (!isA64Reference((*d).m_name, moduleSymbol))
        {
            refusal = cString("A64 lowering: a reference is neither a label, the exit nor the module base");
            return false;
        }
    }
    const uint32 entryFpcr = A64Lowering::getEntryFpcr(guest, dynamicMode, features);
    cBuffer image;
    A64ImageLayout layout;
    if (!buildA64Image(out, 0, entryFpcr, registerMap.getProgramCounterOffset(),
                       registerMap.getExitReasonOffset(), moduleSymbol, pins, temporaries,
                       image, layout, refusal))
        return false;
    return true;
}

// The memory of the lift-back run: the state at its address, the image of the
// block at its code address, and the guest window at the guest address plus the
// bias (the state and the window are the same bytes the native run uses)
class A64LiftMemory : public SemanticMemory {
public:
    A64LiftMemory(uint8* state, cBuffer& image, RowMemory& window) :
        m_state(state), m_image(image), m_window(window) {}

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        uint8* at = locate(address, size);
        if (at == NULL)
            return false;
        memcpy(buffer, at, size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        uint8* at = locate(address, size);
        if (at == NULL)
            return false;
        memcpy(at, buffer, size);
        return true;
    }

private:
    // Does [address, address + size) lie inside [base, base + length)
    static bool inside(uint64 address, uint size, uint64 base, uint64 length)
    {
        return (address >= base) && (size <= length) && (address - base <= length - size);
    }

    uint8* locate(uint64 address, uint size)
    {
        if (inside(address, size, A64_LIFT_STATE_BASE, STATE_BUFFER_SIZE))
            return m_state + (address - A64_LIFT_STATE_BASE);
        if (inside(address, size, A64_LIFT_CODE_BASE, m_image.getSize()))
            return &m_image[(uint)(address - A64_LIFT_CODE_BASE)];
        const uint64 guest = address - A64_LIFT_BIAS;
        if (inside(guest, size, m_window.m_base, m_window.m_size))
            return m_window.m_bytes + (guest - m_window.m_base);
        return NULL;
    }

    uint8* m_state;
    cBuffer& m_image;
    RowMemory& m_window;
};

} // namespace

// ----------------------------------------------------------------------
// The register layouts
// ----------------------------------------------------------------------

uint ArmStateLayout::getStateOffset(uint guestRegister) const
{
    using namespace armdis;
    if ((guestRegister >= ARM64_REG_X0) && (guestRegister <= ARM64_REG_X30))
        return ARM_STATE_X + (guestRegister - ARM64_REG_X0) * 8;
    if ((guestRegister >= ARM64_REG_W0) && (guestRegister <= ARM64_REG_W30))
        return ARM_STATE_X + (guestRegister - ARM64_REG_W0) * 8;
    if (guestRegister == ARM64_REG_SP)
        return ARM_STATE_SP;
    if (guestRegister == ARM64_REG_N)
        return ARM_STATE_FLAGS;
    if (guestRegister == ARM64_REG_Z)
        return ARM_STATE_FLAGS + 8;
    if (guestRegister == ARM64_REG_C)
        return ARM_STATE_FLAGS + 16;
    if (guestRegister == ARM64_REG_V)
        return ARM_STATE_FLAGS + 24;
    if (guestRegister == ARM64_REG_FPCR)
        return ARM_STATE_FPCR;
    if (guestRegister == ARM64_REG_FPSR)
        return ARM_STATE_FPSR;
    // The vector registers and their views share the slot of their number
    if ((guestRegister >= ARM64_REG_Z0) && (guestRegister <= ARM64_REG_Z31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_Z0) * 16;
    if ((guestRegister >= ARM64_REG_V0) && (guestRegister <= ARM64_REG_V31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_V0) * 16;
    if ((guestRegister >= ARM64_REG_Q0) && (guestRegister <= ARM64_REG_Q31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_Q0) * 16;
    if ((guestRegister >= ARM64_REG_D0) && (guestRegister <= ARM64_REG_D31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_D0) * 16;
    if ((guestRegister >= ARM64_REG_S0) && (guestRegister <= ARM64_REG_S31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_S0) * 16;
    if ((guestRegister >= ARM64_REG_H0) && (guestRegister <= ARM64_REG_H31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_H0) * 16;
    if ((guestRegister >= ARM64_REG_B0) && (guestRegister <= ARM64_REG_B31))
        return ARM_STATE_VECTOR + (guestRegister - ARM64_REG_B0) * 16;
    return ARM_STATE_OTHER + guestRegister * 8;
}

uint ArmStateLayout::getStateRegister() const
{
    return ia32dis::AMD64_REG_R15;
}

uint ArmStateLayout::getTemporaryOffset(uint temporary) const
{
    return ARM_STATE_TEMPORARY + temporary * 16;
}

uint ArmStateLayout::getMemoryBaseRegister() const
{
    return ia32dis::AMD64_REG_R14;
}

uint RiscvStateLayout::getStateOffset(uint guestRegister) const
{
    using namespace riscvdis;
    if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
        return (guestRegister - RISCV_REG_X0) * 8;
    return RISCV_STATE_OTHER + guestRegister * 8;
}

uint RiscvStateLayout::getStateRegister() const
{
    return ia32dis::AMD64_REG_R15;
}

uint RiscvStateLayout::getTemporaryOffset(uint temporary) const
{
    return RISCV_STATE_TEMPORARY + temporary * 16;
}

uint RiscvStateLayout::getMemoryBaseRegister() const
{
    return ia32dis::AMD64_REG_R14;
}

// ----------------------------------------------------------------------
// The random inputs and the case inputs
// ----------------------------------------------------------------------

EdgeRandom::EdgeRandom(const uint64* edges, uint edgeCount) :
    m_state(0x9E3779B97F4A7C15ULL), m_edges(edges), m_edgeCount(edgeCount)
{
}

uint64 EdgeRandom::next()
{
    m_state ^= m_state << 13;
    m_state ^= m_state >> 7;
    m_state ^= m_state << 17;
    return m_state;
}

uint64 EdgeRandom::word()
{
    const uint64 r = next();
    if ((r & 3) == 0)
        return m_edges[(r >> 8) % m_edgeCount];
    return next();
}

void CaseInputs::add(uint guest, uint64 lo, uint64 hi, uint bytes)
{
    if (m_count >= MAX_CASE_INPUTS)
        return;
    RegisterInput& input = m_inputs[m_count++];
    input.m_guest = guest;
    input.m_bytes = bytes;
    input.m_lo = lo;
    input.m_hi = hi;
}

// ----------------------------------------------------------------------
// The AMD64 backend
// ----------------------------------------------------------------------

Amd64NativeBackend::Amd64NativeBackend() :
    m_moduleRelative(false), m_pcSlot(0x100), m_exitSlot(0x110),
    m_linked(false), m_linkedPcSlot(0), m_linkedExitSlot(0), m_memory(NULL),
    m_memorySize(0), m_moduleSlotOffset(0), m_function(NULL)
{
}

Amd64NativeBackend::~Amd64NativeBackend()
{
    unlink();
}

cString Amd64NativeBackend::name() const
{
    return cString("amd64-native");
}

ArchitectureDescriptionPtr Amd64NativeBackend::target() const
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

bool Amd64NativeBackend::available(cString& whyNot) const
{
#ifdef LOWERINGDIFF_NATIVE
    (void)whyNot;
    return true;
#else
    whyNot = "the native runs need an x86-64 Linux host";
    return false;
#endif
}

uint Amd64NativeBackend::stateRegister() const
{
    return ia32dis::AMD64_REG_R15;
}

uint Amd64NativeBackend::memoryBaseRegister() const
{
    return ia32dis::AMD64_REG_R14;
}

void Amd64NativeBackend::setModuleRelative(bool moduleRelative)
{
    m_moduleRelative = moduleRelative;
}

bool Amd64NativeBackend::lower(const SemanticBlock& block,
                               const SemanticRegisterMap& registerMap,
                               SemanticLoweredBlock& out, cString& refusal)
{
    if ((registerMap.getStateRegister() != stateRegister()) ||
        (registerMap.getMemoryBaseRegister() != memoryBaseRegister()))
    {
        refusal = "the register map uses other host registers for the state and the memory base";
        return false;
    }
    AMD64Lowering lowering;
    lowering.setModuleRelative(m_moduleRelative);
    AMD64Lowering::LoweredBlock lowered;
    try
    {
        lowering.lowerBlock(block, registerMap, lowered);
    } catch (cException& exception)
    {
        refusal = cString(exception.getMessage());
        return false;
    }
    out = SemanticLoweredBlock();
    out.m_code = lowered.m_code;
    for (cList<AMD64Lowering::LabelDefinition>::iterator l = lowered.m_labels.begin();
         l != lowered.m_labels.end(); l++)
    {
        SemanticLoweredBlock::LabelDefinition definition;
        definition.m_name = (*l).m_name;
        definition.m_offset = (*l).m_offset;
        out.m_labels.append(definition);
    }
    for (cList<AMD64Lowering::LabelDependency>::iterator d = lowered.m_dependencies.begin();
         d != lowered.m_dependencies.end(); d++)
    {
        SemanticLoweredBlock::LabelDependency dependency;
        dependency.m_name = (*d).m_name;
        dependency.m_offset = (*d).m_offset;
        dependency.m_size = (*d).m_size;
        dependency.m_kind = (*d).m_kind;
        dependency.m_fixup = 0;
        out.m_dependencies.append(dependency);
    }
    m_pcSlot = registerMap.getProgramCounterOffset();
    m_exitSlot = registerMap.getExitReasonOffset();
    return true;
}

RunResult Amd64NativeBackend::run(const SemanticLoweredBlock& code, uint8* state,
                                  RowMemory& memory)
{
    RunResult result;
#ifdef LOWERINGDIFF_NATIVE
    if (!m_linked || (m_linkedPcSlot != m_pcSlot) || (m_linkedExitSlot != m_exitSlot) ||
        !sameBlock(m_linkedBlock, code))
    {
        unlink();
        if (!link(code))
            return result;
    }
    // The module base slot of the linked code, then the window bias
    uint64* moduleSlot = reinterpret_cast<uint64*>((uint8*)m_memory + m_moduleSlotOffset);
    if (*moduleSlot != memory.m_moduleBase)
        *moduleSlot = memory.m_moduleBase;
    const void* bias = reinterpret_cast<const void*>(
            (uintptr_t)memory.m_bytes - (uintptr_t)memory.m_base);
    m_function(state, const_cast<void*>(bias));
    return decodeExit(state, m_linkedPcSlot, m_linkedExitSlot, memory.m_moduleBase);
#else
    (void)code;
    (void)state;
    (void)memory;
#endif
    return result;
}

bool Amd64NativeBackend::link(const SemanticLoweredBlock& code)
{
#ifdef LOWERINGDIFF_NATIVE
    // The module base symbol of the lowering (the default one: the suites
    // never set another)
    AMD64Lowering probe;
    const cString moduleSymbol = probe.getModuleBaseSymbol();

    cBuffer prologue, epilogue;
    if (!assembleBytes(PROLOGUE, prologue) || !assembleBytes(EPILOGUE, epilogue))
        return false;

    // The stubs, one for each guest label the block refers to
    cList<cString> names;
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d =
            code.m_dependencies.begin(); d != code.m_dependencies.end(); d++)
    {
        bool isKnown = (*d).m_name == AMD64Lowering::getExitLabel() ||
                       (*d).m_name == moduleSymbol;
        for (cList<cString>::iterator n = names.begin(); n != names.end(); n++)
            isKnown = isKnown || (*n == (*d).m_name);
        if (!isKnown)
            names.append((*d).m_name);
    }
    const uint codeOffset = prologue.getSize();
    uint offset = codeOffset + code.m_code.getSize();
    cList<uint> stubOffsets;
    cList<cBuffer> stubs;
    for (cList<cString>::iterator n = names.begin(); n != names.end(); n++)
    {
        // The name is B_<hex>: the next program counter, then the label reason
        cSArray<char> label = (*n).getASCIIstring();
        char text[300];
        snprintf(text, sizeof(text),
                 "mov rax, 0x%s\nmov qword [r15+0x%x], rax\n"
                 "mov qword [r15+0x%x], 0x%llx\n", label.getBuffer() + 2,
                 (unsigned)m_pcSlot, (unsigned)m_exitSlot, (unsigned long long)REASON_LABEL);
        cBuffer stub;
        if (!assembleBytes(text, stub))
            return false;
        stubOffsets.append(offset);
        stubs.append(stub);
        offset += stub.getSize() + 5;
    }
    const uint epilogueOffset = offset;
    // The module base slot: an 8 byte word after the epilogue
    const uint slotOffset = (epilogueOffset + epilogue.getSize() + 7) & ~(uint)7;

    const uint size = slotOffset + 8;
    cBuffer image(size);
    for (uint i = 0; i < codeOffset; i++)
        image[i] = prologue[i];
    for (uint i = 0; i < code.m_code.getSize(); i++)
        image[codeOffset + i] = code.m_code[i];
    cList<uint>::iterator so = stubOffsets.begin();
    for (cList<cBuffer>::iterator s = stubs.begin(); s != stubs.end(); s++, so++)
    {
        for (uint i = 0; i < (*s).getSize(); i++)
            image[*so + i] = (*s)[i];
        // jmp epilogue
        const uint jump = *so + (*s).getSize();
        image[jump] = 0xE9;
        patch32(image, jump + 1, (int32)(epilogueOffset - (jump + 5)));
    }
    for (uint i = 0; i < epilogue.getSize(); i++)
        image[epilogueOffset + i] = epilogue[i];

    // Resolve the references of the lowered code
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d =
            code.m_dependencies.begin(); d != code.m_dependencies.end(); d++)
    {
        uint target = epilogueOffset;
        if ((*d).m_name == moduleSymbol)
            target = slotOffset;
        else if (!((*d).m_name == AMD64Lowering::getExitLabel()))
        {
            target = 0;
            cList<uint>::iterator so2 = stubOffsets.begin();
            for (cList<cString>::iterator n = names.begin(); n != names.end();
                 n++, so2++)
            {
                if (*n == (*d).m_name)
                    target = *so2;
            }
        }
        const uint field = codeOffset + (*d).m_offset;
        patch32(image, field, (int32)(target - (field + 4)));
    }

    void* memory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
        return false;
    for (uint i = 0; i < size; i++)
        ((uint8*)memory)[i] = image[i];
    m_memory = memory;
    m_memorySize = size;
    m_moduleSlotOffset = slotOffset;
    m_function = reinterpret_cast<void (*)(void*, void*)>(memory);
    m_linked = true;
    m_linkedBlock = code;
    m_linkedPcSlot = m_pcSlot;
    m_linkedExitSlot = m_exitSlot;
    return true;
#else
    (void)code;
    return false;
#endif
}

void Amd64NativeBackend::unlink()
{
#ifdef LOWERINGDIFF_NATIVE
    if (m_memory != NULL)
        munmap(m_memory, m_memorySize);
#endif
    m_memory = NULL;
    m_memorySize = 0;
    m_function = NULL;
    m_linked = false;
}

// ----------------------------------------------------------------------
// The A64 backends
// ----------------------------------------------------------------------

A64NativeBackend::A64NativeBackend() :
    m_moduleRelative(false), m_guest(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE),
    m_dynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_singleThreaded(false),
    m_features(A64Lowering().getFeatures()), m_temporaries(0),
    m_pcSlot(0x100), m_exitSlot(0x110), m_linked(false), m_linkedPcSlot(0),
    m_linkedExitSlot(0), m_linkedGuest(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE),
    m_linkedDynamicMode(SemanticOperation::ROUND_NEAREST_EVEN),
    m_region(NULL), m_function(NULL)
{
}

A64NativeBackend::~A64NativeBackend()
{
    unlink();
}

cString A64NativeBackend::name() const
{
    return cString("a64-native");
}

ArchitectureDescriptionPtr A64NativeBackend::target() const
{
    A64Lowering lowering;
    return lowering.getTarget();
}

bool A64NativeBackend::available(cString& whyNot) const
{
#if defined(_M_ARM64)
    whyNot = "SKIP: no A64 native runner on Windows";
    return false;
#elif defined(LOWERINGDIFF_A64_NATIVE)
    // The executable memory must be reservable, writable and sealable on this
    // host. A failure (the system refuses the mapping) is a skip, not a crash
    cVirtualMemory* probe = NULL;
    try
    {
        probe = cVirtualMemory::reserveCode(A64_SLOT_ALIGN);
        probe->beginCodeWrite(0, A64_SLOT_ALIGN);
        probe->endCodeWrite(0, A64_SLOT_ALIGN);
        // Say once which way the code memory is written (the per-thread switch of
        // the Apple MAP_JIT region, or the write then execute protection)
        static bool reported = false;
        if (!reported)
        {
            reported = true;
            printf("A64 native code memory: %s\n", probe->isThreadSwitched() ?
                   "per-thread write switch (MAP_JIT)" : "write then execute protection");
        }
    } catch (cException&)
    {
        delete probe;
        whyNot = "SKIP: no executable memory";
        return false;
    }
    delete probe;
    return true;
#else
    whyNot = "SKIP: no A64 native runner on this host";
    return false;
#endif
}

uint A64NativeBackend::stateRegister() const
{
    return 28;
}

uint A64NativeBackend::memoryBaseRegister() const
{
    return 27;
}

void A64NativeBackend::setModuleRelative(bool moduleRelative)
{
    m_moduleRelative = moduleRelative;
}

void A64NativeBackend::setGuest(OpcodeSubsystems::DisassemblerType guest)
{
    m_guest = guest;
}

void A64NativeBackend::setDynamicRounding(SemanticOperation::RoundingMode mode)
{
    m_dynamicMode = mode;
}

void A64NativeBackend::setSingleThreadedGuest(bool singleThreaded)
{
    m_singleThreaded = singleThreaded;
}

bool A64NativeBackend::singleThreadedGuest() const
{
    return m_singleThreaded;
}

void A64NativeBackend::setFeatures(const ArmFeatureSet& features)
{
    m_features = features;
}

void A64NativeBackend::setPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots)
{
    // The stubs of a linked block load and store the pins: the next run links again
    m_pinnedSlots = slots;
    unlink();
}

void A64NativeBackend::setTemporaryRegisters(uint32 registers)
{
    // The stubs of a linked block save the callee saved registers of the pool
    m_temporaries = registers;
    unlink();
}

bool A64NativeBackend::lower(const SemanticBlock& block,
                             const SemanticRegisterMap& registerMap,
                             SemanticLoweredBlock& out, cString& refusal)
{
    if (!lowerA64(block, registerMap, m_moduleRelative, m_features, m_guest, m_dynamicMode,
                  m_pinnedSlots, m_temporaries, out, refusal))
        return false;
    m_pcSlot = registerMap.getProgramCounterOffset();
    m_exitSlot = registerMap.getExitReasonOffset();
    return true;
}

RunResult A64NativeBackend::run(const SemanticLoweredBlock& code, uint8* state,
                                RowMemory& memory)
{
    RunResult result;
    if (!m_linked || (m_linkedPcSlot != m_pcSlot) || (m_linkedExitSlot != m_exitSlot) ||
        (m_linkedGuest != m_guest) || (m_linkedDynamicMode != m_dynamicMode) ||
        !sameBlock(m_linkedBlock, code))
    {
        unlink();
        if (!link(code))
            return result;
    }
#ifdef LOWERINGDIFF_A64_NATIVE
    // The module base slot of the linked code (a write of the slot's own page)
    uint8* base = m_region->getBase();
    uint64 slotValue = 0;
    memcpy(&slotValue, base + m_layout.m_slotOffset, 8);
    if (slotValue != memory.m_moduleBase)
    {
        m_region->beginCodeWrite(m_layout.m_slotOffset, A64_SLOT_ALIGN);
        memcpy(base + m_layout.m_slotOffset, &memory.m_moduleBase, 8);
        m_region->endCodeWrite(m_layout.m_slotOffset, A64_SLOT_ALIGN);
    }
    // The window bias: the guest address g is at bias + g
    const void* bias = reinterpret_cast<const void*>(
            (uintptr_t)memory.m_bytes - (uintptr_t)memory.m_base);
    // The run must give the host FPCR back: the exit stub restores the value the
    // entry saved, so the host's rounding mode is the same after every run
    const uint64 hostFpcr = readHostFpcr();
    m_function(state, const_cast<void*>(bias));
    result.m_ran = true;
    if (readHostFpcr() != hostFpcr)
    {
        result.m_error = "the run does not restore the host FPCR";
        return result;
    }
    return decodeExit(state, m_linkedPcSlot, m_linkedExitSlot, memory.m_moduleBase);
#else
    (void)code;
    (void)state;
    (void)memory;
    return result;
#endif
}

bool A64NativeBackend::link(const SemanticLoweredBlock& code)
{
#ifdef LOWERINGDIFF_A64_NATIVE
    const cString moduleSymbol = A64Lowering().getModuleBaseSymbol();
    const uint32 entryFpcr = A64Lowering::getEntryFpcr(m_guest, m_dynamicMode, m_features);
    // The layout depends on the block only: it is sized at base 0, then placed
    cBuffer image;
    cString error;
    A64ImageLayout layout;
    if (!buildA64Image(code, 0, entryFpcr, m_pcSlot, m_exitSlot, moduleSymbol, m_pinnedSlots,
                       m_temporaries, image, layout, error))
        return false;
    cVirtualMemory* region = NULL;
    try
    {
        region = cVirtualMemory::reserveCode(layout.m_size);
        const uint64 placed = (uint64)(uintptr_t)region->getBase();
        if (!buildA64Image(code, placed, entryFpcr, m_pcSlot, m_exitSlot, moduleSymbol,
                           m_pinnedSlots, m_temporaries, image, layout, error))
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
    m_region = region;
    m_layout = layout;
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

void A64NativeBackend::unlink()
{
    delete m_region;
    m_region = NULL;
    m_function = NULL;
    m_linked = false;
}

// The features of the lift-back: the host's, without FEAT_AFP. The interpreter
// has no FPCR.AH, so the lift-back runs the software NaN policy of the lowering
static ArmFeatureSet liftBackFeatures()
{
    ArmFeatureSet features = A64Lowering().getFeatures();
    features.remove(ArmFeatures::FEAT_AFP);
    return features;
}

A64LiftBackBackend::A64LiftBackBackend() :
    m_moduleRelative(false), m_guest(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE),
    m_dynamicMode(SemanticOperation::ROUND_NEAREST_EVEN), m_singleThreaded(false),
    m_features(liftBackFeatures()), m_temporaries(0), m_pcSlot(0x100), m_exitSlot(0x110), m_linked(false), m_linkedPcSlot(0),
    m_linkedExitSlot(0), m_linkedGuest(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE),
    m_linkedDynamicMode(SemanticOperation::ROUND_NEAREST_EVEN)
{
}

A64LiftBackBackend::~A64LiftBackBackend()
{
}

cString A64LiftBackBackend::name() const
{
    return cString("a64-lift-back");
}

ArchitectureDescriptionPtr A64LiftBackBackend::target() const
{
    A64Lowering lowering;
    return lowering.getTarget();
}

bool A64LiftBackBackend::available(cString& whyNot) const
{
    (void)whyNot;
    return true;
}

uint A64LiftBackBackend::stateRegister() const
{
    return 28;
}

uint A64LiftBackBackend::memoryBaseRegister() const
{
    return 27;
}

void A64LiftBackBackend::setModuleRelative(bool moduleRelative)
{
    m_moduleRelative = moduleRelative;
}

void A64LiftBackBackend::setGuest(OpcodeSubsystems::DisassemblerType guest)
{
    m_guest = guest;
}

void A64LiftBackBackend::setDynamicRounding(SemanticOperation::RoundingMode mode)
{
    m_dynamicMode = mode;
}

void A64LiftBackBackend::setSingleThreadedGuest(bool singleThreaded)
{
    m_singleThreaded = singleThreaded;
}

bool A64LiftBackBackend::singleThreadedGuest() const
{
    return m_singleThreaded;
}

void A64LiftBackBackend::setFeatures(const ArmFeatureSet& features)
{
    m_features = features;
}

void A64LiftBackBackend::setPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots)
{
    // The stubs of a linked image load and store the pins: the next run builds it again
    m_pinnedSlots = slots;
    m_linked = false;
}

void A64LiftBackBackend::setTemporaryRegisters(uint32 registers)
{
    // The stubs of the image save the callee saved registers of the pool
    m_temporaries = registers;
    m_linked = false;
}

bool A64LiftBackBackend::lower(const SemanticBlock& block,
                               const SemanticRegisterMap& registerMap,
                               SemanticLoweredBlock& out, cString& refusal)
{
    if (!lowerA64(block, registerMap, m_moduleRelative, m_features,
                  m_guest, m_dynamicMode, m_pinnedSlots, m_temporaries, out, refusal))
        return false;
    m_pcSlot = registerMap.getProgramCounterOffset();
    m_exitSlot = registerMap.getExitReasonOffset();
    return true;
}

RunResult A64LiftBackBackend::run(const SemanticLoweredBlock& code, uint8* state,
                                  RowMemory& memory)
{
    using namespace armdis;
    // The lift-back runs every block it is given: its failures are case failures
    RunResult result;
    result.m_ran = true;
    const uint32 entryFpcr = A64Lowering::getEntryFpcr(m_guest, m_dynamicMode, m_features);
    if (!m_linked || (m_linkedPcSlot != m_pcSlot) || (m_linkedExitSlot != m_exitSlot) ||
        (m_linkedGuest != m_guest) || (m_linkedDynamicMode != m_dynamicMode) ||
        !sameBlock(m_linkedBlock, code))
    {
        m_linked = false;
        const cString moduleSymbol = A64Lowering().getModuleBaseSymbol();
        cString error;
        if (!buildA64Image(code, A64_LIFT_CODE_BASE, entryFpcr, m_pcSlot, m_exitSlot,
                           moduleSymbol, m_pinnedSlots, m_temporaries, m_image, m_layout,
                           error))
        {
            result.m_error = "A64 lift-back: the image of the block does not place";
            return result;
        }
        m_linkedBlock = code;
        m_linkedPcSlot = m_pcSlot;
        m_linkedExitSlot = m_exitSlot;
        m_linkedGuest = m_guest;
        m_linkedDynamicMode = m_dynamicMode;
        m_linked = true;
    }
    // The module base slot of the image (the run's module base)
    memcpy(&m_image[m_layout.m_slotOffset], &memory.m_moduleBase, 8);

    // The interpreter: the state at x28, the bias at x27, FPCR as the entry sets it
    ArchitectureDescriptionPtr architecture(new Arm64Architecture(128, 128));
    A64LiftMemory liftMemory(state, m_image, memory);
    SemanticInterpreter interpreter(architecture, liftMemory);
    interpreter.setRegister(ARM64_REG_X0 + 28, SemanticValue(A64_LIFT_STATE_BASE));
    interpreter.setRegister(ARM64_REG_X0 + 27, SemanticValue(A64_LIFT_BIAS));
    interpreter.setRegister(ARM64_REG_FPCR, SemanticValue((uint64)entryFpcr));
    // The entry stub is not run: the pinned registers are loaded here, as the stub loads them
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
    {
        uint64 value = 0;
        memcpy(&value, state + m_pinnedSlots[i].stateOffset, 8);
        interpreter.setRegister(ARM64_REG_X0 + m_pinnedSlots[i].hostRegister, SemanticValue(value));
    }
    ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, architecture);

    // Run instruction by instruction from the block, until the exit stub
    const uint64 exitAddress = A64_LIFT_CODE_BASE + m_layout.m_exitOffset;
    uint64 pc = A64_LIFT_CODE_BASE + m_layout.m_blockOffset;
    for (uint step = 0; (step < A64_STEP_LIMIT) && (pc != exitAddress); step++)
    {
        const uint64 offset = pc - A64_LIFT_CODE_BASE;
        if ((pc < A64_LIFT_CODE_BASE) || (offset + 4 > m_image.getSize()))
        {
            result.m_error = "A64 lift-back: the code runs out of its image";
            return result;
        }
        const uint8* at = &m_image[(uint)offset];
        const uint32 word = (uint32)at[0] | ((uint32)at[1] << 8) |
                            ((uint32)at[2] << 16) | ((uint32)at[3] << 24);
        ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
                ArmInstructionSet::ARM_A64, word, 4, pc, ArmFeatureSet::all());
        if (decoded.getPointer() == NULL)
        {
            result.m_error = "A64 lift-back: a word of the code doesn't decode";
            return result;
        }
        OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        if (!lifter.lift(opcode, block))
        {
            result.m_error = "A64 lift-back: a word of the code doesn't lift";
            return result;
        }
        block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, pc + 4));
        const SemanticInterpreter::ExitReason reason = interpreter.run(block);
        if (reason == SemanticInterpreter::EXIT_FALL_THROUGH)
            pc += 4;
        else if (reason == SemanticInterpreter::EXIT_BRANCH)
            pc = interpreter.getNextAddress();
        else
        {
            result.m_error = "A64 lift-back: the interpreter stops on an instruction";
            return result;
        }
    }
    if (pc != exitAddress)
    {
        result.m_error = "A64 lift-back: the code doesn't reach its exit";
        return result;
    }
    // The loop stops at the exit stub, before its stores: the pinned registers are
    // stored to their slots here, as the stub stores them
    for (uint i = 0; i < m_pinnedSlots.getSize(); i++)
    {
        const uint64 value = interpreter.getRegister(ARM64_REG_X0 + m_pinnedSlots[i].hostRegister).getWord(0);
        memcpy(state + m_pinnedSlots[i].stateOffset, &value, 8);
    }
    return decodeExit(state, m_linkedPcSlot, m_linkedExitSlot, memory.m_moduleBase);
}

// ----------------------------------------------------------------------
// The suite driver
// ----------------------------------------------------------------------

LoweringSuite::LoweringSuite(const SuiteConfig& config, RowSource& source,
                             LoweringBackend& backend) :
    m_config(config), m_source(source), m_backend(backend),
    m_run(0), m_failed(0), m_skipped(0), m_instructionRuns(0), m_instructionUnchecked(0),
    m_passedRows(0),
    m_passed(config.m_mnemonicCount), m_rowSkipped(config.m_mnemonicCount),
    m_roundingSkipped(config.m_mnemonicCount)
{
    // The lowering of the rows is module-relative for the module suites, and
    // its entry FPCR is the guest's
    m_backend.setModuleRelative(source.moduleRelative());
    m_backend.setGuest(source.blockArchitecture());
    for (uint i = 0; i < config.m_mnemonicCount; i++)
    {
        m_passed[i] = 0;
        m_rowSkipped[i] = 0;
        m_roundingSkipped[i] = 0;
    }
}

bool LoweringSuite::available()
{
    cString whyNot;
    if (m_backend.available(whyNot))
        return true;
    cSArray<char> why = whyNot.getASCIIstring();
    cout << m_config.m_unavailableLabel << ": 0 run, 0 failed, 0 skipped ("
         << why.getBuffer() << ")" << endl;
    return false;
}

// The number of skipped rows of each reason which are printed (the first ones)
const uint kListedSkipRows = 3;

// True when every skipped row is printed: the LOWERINGDIFF_VERBOSE variable is set
static bool listAllSkipRows()
{
    cString value;
    return cOS::getEnvironmentVariable("LOWERINGDIFF_VERBOSE", value);
}

void LoweringSuite::countSkip(const RowDesc& row, const cString& reason)
{
    static const bool listAll = listAllSkipRows();
    cSArray<char> text = reason.getASCIIstring();
    m_skipped++;
    m_rowSkipped[row.m_index]++;
    // The count of this reason, including this row
    uint seen = 0;
    for (cList<ReasonCount>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        if ((*r).m_reason == reason)
            seen = ++(*r).m_count;
    }
    if (seen == 0)
    {
        ReasonCount first;
        first.m_reason = reason;
        first.m_count = 1;
        m_reasons.append(first);
        seen = 1;
    }
    if (strncmp(text.getBuffer(), "static rounding", 15) == 0)
        m_roundingSkipped[row.m_index]++;
    if (listAll || (seen <= kListedSkipRows))
        cout << m_config.m_label << " skip: " << row.m_text << ": " << text.getBuffer() << endl;
}

void LoweringSuite::reportFailure(const RowDesc& row, const char* message)
{
    fprintf(stderr, "%s: %s: %s\n", m_config.m_tag, row.m_text, message);
}

void LoweringSuite::runRow(const RowDesc& row)
{
    cString reason;
    const RowStatus status = m_source.begin(row, reason);
    if (status == ROW_SKIPPED)
    {
        countSkip(row, reason);
        return;
    }
    if (status == ROW_FAILED)
    {
        cSArray<char> message = reason.getASCIIstring();
        reportFailure(row, message.getBuffer());
        m_run++;
        m_failed++;
        return;
    }

    // The lowering: the legalized copy of the lifted row, lowered by the backend
    SemanticBlock block(m_source.blockArchitecture());
    cString failure;
    if (!m_source.lift(row, m_source.guest(true), m_source.rowAddress(), block, failure))
    {
        cSArray<char> message = failure.getASCIIstring();
        reportFailure(row, message.getBuffer());
        m_run++;
        m_failed++;
        return;
    }
    SemanticBlock legalized(block);
    SemanticLoweredBlock lowered;
    cString refusal;
    bool accepted = false;
    try
    {
        SemanticLegalizer legalizer(m_source.guest(true), m_backend.target());
        legalizer.setSingleThreadedGuest(m_backend.singleThreadedGuest());
        legalizer.legalize(legalized);
        accepted = m_backend.lower(legalized, m_source.registerMap(), lowered, refusal);
    } catch (cException& exception)
    {
        refusal = cString(exception.getMessage());
    }
    if (!accepted)
    {
        cString skipReason;
        if (m_source.refusalSkip(row, refusal, skipReason))
        {
            countSkip(row, skipReason);
            return;
        }
        cSArray<char> message = refusal.getASCIIstring();
        reportFailure(row, message.getBuffer());
        m_run++;
        m_failed++;
        return;
    }

    // The cases at each base of the row: the oracle is the interpreter on the
    // lifted row at the base, the code runs on the lowering's state
    cList<RegisterCheck> checks;
    m_source.registerChecks(checks);
    const NanRule nan = m_source.nanRule(row);
    bool passed = true;
    const uint baseCount = m_source.moduleBaseCount();
    for (uint b = 0; (b < baseCount) && passed; b++)
    {
        const uint64 moduleBase = m_source.moduleBase(b);
        SemanticBlock oracle(m_source.blockArchitecture());
        if (!m_source.lift(row, m_source.guest(false), m_source.rowAddress() + moduleBase,
                           oracle, failure))
        {
            cSArray<char> message = failure.getASCIIstring();
            reportFailure(row, message.getBuffer());
            passed = false;
            break;
        }
        const RowStatus cases = runCases(row, moduleBase, oracle, lowered, checks, nan,
                                         reason);
        if (cases == ROW_SKIPPED)
        {
            countSkip(row, reason);
            return;
        }
        if (cases == ROW_FAILED)
            passed = false;
    }
    m_run++;
    if (passed)
    {
        m_passed[row.m_index]++;
        m_passedRows++;
    } else
        m_failed++;
}

RowStatus LoweringSuite::runCases(const RowDesc& row, uint64 moduleBase,
                                  const SemanticBlock& oracle,
                                  const SemanticLoweredBlock& lowered,
                                  const cList<RegisterCheck>& checks, NanRule nan,
                                  cString& reason)
{
    const uint64 base = m_source.windowBase(row, moduleBase);
    const uint windowSize = m_source.windowSize();
    const SemanticRegisterMap& map = m_source.registerMap();
    uint8* state = alignedState();
    for (uint c = 0; c < CASES_PER_ROW; c++)
    {
        // The inputs of the case: the state is cleared, then each input is
        // written at its slot (the interpreter gets the same values)
        CaseInputs inputs;
        m_source.makeCase(row, c, inputs);
        memset(state, 0, STATE_CLEAR_SIZE);
        for (uint i = 0; i < inputs.m_count; i++)
        {
            const RegisterInput& input = inputs.m_inputs[i];
            const uint offset = map.getStateOffset(input.m_guest);
            memcpy(state + offset, &input.m_lo, 8);
            if (input.m_bytes == 16)
                memcpy(state + offset + 8, &input.m_hi, 8);
        }

        // The native run on a copy of the window (the inputs keep the window the
        // interpreter starts from; the copy is what the native run updates)
        // 16 byte aligned: a 128 bit atomic needs an aligned host address
        uint8 nativeWindowRaw[MAX_WINDOW_SIZE + 16];
        uint8* nativeWindow = reinterpret_cast<uint8*>(
                (((uintptr_t)nativeWindowRaw) + 15) & ~(uintptr_t)15);
        memcpy(nativeWindow, inputs.m_window, windowSize);
        RowMemory memory(nativeWindow, windowSize, base, moduleBase);
        const RunResult native = m_backend.run(lowered, state, memory);
        if (!native.m_ran)
        {
            reason = "no executable memory (the host won't map it)";
            return ROW_SKIPPED;
        }
        if (native.m_error != NULL)
        {
            reportCase(row, native.m_error);
            return ROW_FAILED;
        }
        if (!compareCase(row, oracle, native, state, inputs, nativeWindow, base, moduleBase,
                         checks, nan, windowSize))
            return ROW_FAILED;
    }
    return ROW_OK;
}

bool LoweringSuite::compareCase(const RowDesc& row, const SemanticBlock& oracle,
                                const RunResult& native, const uint8* state,
                                const CaseInputs& inputs, const uint8* nativeWindow,
                                uint64 base, uint64 moduleBase,
                                const cList<RegisterCheck>& checks, NanRule nan,
                                uint windowSize)
{
    (void)moduleBase;
    WindowCopy memory(inputs.m_window, windowSize, base);
    SemanticInterpreter interpreter(m_source.guest(true), memory);
    for (uint i = 0; i < inputs.m_count; i++)
    {
        const RegisterInput& input = inputs.m_inputs[i];
        SemanticValue value(input.m_lo);
        if (input.m_bytes == 16)
            value.setWord(1, input.m_hi);
        interpreter.setRegister(input.m_guest, value);
    }
    const SemanticInterpreter::ExitReason reason = interpreter.run(oracle);
    if (native.m_kind == RUN_INSTRUCTION)
        return compareInstructionCase(row, oracle, native, state, inputs, base, checks, nan,
                                 windowSize, memory.m_bytes, interpreter, reason);

    if (!compareExit(row, interpreter, reason, native))
        return false;
    if (!compareRegisters(row, interpreter, state, checks, nan))
        return false;
    if (memcmp(nativeWindow, memory.m_bytes, windowSize) != 0)
    {
        reportCase(row, "the memory window differs");
        return false;
    }
    return true;
}

bool LoweringSuite::compareExit(const RowDesc& row, const SemanticInterpreter& interpreter,
                                SemanticInterpreter::ExitReason reason,
                                const RunResult& native)
{
    const uint64 next = interpreter.getNextAddress();
    const RunKind expected = m_source.expectedExit(row);
    // A trap is compared as a trap: its kind, its number and the trapping address
    const bool trapPath = (expected == RUN_TRAP) ||
        ((reason == SemanticInterpreter::EXIT_TRAP) && m_source.interpreterTrapIsExit());
    if (trapPath)
    {
        const bool same = (native.m_kind == RUN_TRAP) &&
            (reason == SemanticInterpreter::EXIT_TRAP) && (native.m_address == next) &&
            (native.m_trapKind == interpreter.getTrapKind()) &&
            (native.m_trapNumber == interpreter.getTrapNumber());
        if (!same)
        {
            fprintf(stderr, "%s: %s: the trap exit (kind %d, address 0x%llx, trap kind %llu, "
                    "number %llu) differs from the interpreter (reason %d, next 0x%llx, "
                    "trap kind %u, number %llu)\n", m_config.m_tag, row.m_text,
                    (int)native.m_kind, (unsigned long long)native.m_address,
                    (unsigned long long)native.m_trapKind,
                    (unsigned long long)native.m_trapNumber, (int)reason,
                    (unsigned long long)next, (unsigned)interpreter.getTrapKind(),
                    (unsigned long long)interpreter.getTrapNumber());
            return false;
        }
        return true;
    }
    if (expected == RUN_LABEL)
    {
        // a fall through or a branch to a constant address: a jump to the label
        const bool same = (native.m_kind == RUN_LABEL) && (native.m_address == next) &&
            ((reason == SemanticInterpreter::EXIT_FALL_THROUGH) ||
             (reason == SemanticInterpreter::EXIT_BRANCH));
        if (!same)
        {
            fprintf(stderr, "%s: %s: the label exit (kind %d, address 0x%llx) differs from "
                    "the interpreter (reason %d, next 0x%llx)\n", m_config.m_tag, row.m_text,
                    (int)native.m_kind, (unsigned long long)native.m_address, (int)reason,
                    (unsigned long long)next);
            return false;
        }
        return true;
    }
    // A register branch, call or return: the interpreter's branch to the same
    // address. The module code may fold a branch to a constant into a label
    const bool direct = (native.m_kind == expected) &&
        (reason == SemanticInterpreter::EXIT_BRANCH) && (native.m_address == next);
    const bool folded = m_source.foldedLabelAllowed() && (native.m_kind == RUN_LABEL) &&
        (reason == SemanticInterpreter::EXIT_BRANCH) && (native.m_address == next);
    if (!direct && !folded)
    {
        fprintf(stderr, "%s: %s: the indirect exit (kind %d, expected %d, address 0x%llx) "
                "differs from the interpreter (reason %d, next 0x%llx)\n", m_config.m_tag,
                row.m_text, (int)native.m_kind, (int)expected,
                (unsigned long long)native.m_address, (int)reason, (unsigned long long)next);
        return false;
    }
    return true;
}

// Apply the inputs of a case to an interpreter
static void applyCaseInputs(SemanticInterpreter& interpreter, const CaseInputs& inputs)
{
    for (uint i = 0; i < inputs.m_count; i++)
    {
        const RegisterInput& input = inputs.m_inputs[i];
        SemanticValue value(input.m_lo);
        if (input.m_bytes == 16)
            value.setWord(1, input.m_hi);
        interpreter.setRegister(input.m_guest, value);
    }
}

// The lowered code of a row left to an instruction exit: the runtime runs the
// guest instruction (the row is one instruction, number 0). The check is the
// lowering's part and the runtime's part: the exit state is the input state
// (nothing of the instruction ran natively before the exit; the registers are
// compared with the inputs), the exit names the address of the instruction, and
// SemanticInterpreter::runGuestInstruction over that state gives the registers,
// the exit and the memory of the oracle run. An exit of the oracle which is a
// trap or a fault is not dispatched: it is counted
bool LoweringSuite::compareInstructionCase(const RowDesc& row, const SemanticBlock& oracle,
                                      const RunResult& native, const uint8* state,
                                      const CaseInputs& inputs, uint64 base,
                                      const cList<RegisterCheck>& checks, NanRule nan,
                                      uint windowSize, const uint8* oracleWindow,
                                      const SemanticInterpreter& interpreter,
                                      SemanticInterpreter::ExitReason reason)
{
    if (!m_source.instructionExitAllowed(row))
    {
        reportCase(row, "the lowered code leaves the instruction to the runtime, which the row doesn't allow");
        return false;
    }
    if (native.m_address !=
        (*oracle.getGuestInstructions().begin()).m_address.getAddress())
    {
        reportCase(row, "the instruction exit names another address");
        return false;
    }
    if ((reason != SemanticInterpreter::EXIT_FALL_THROUGH) &&
        (reason != SemanticInterpreter::EXIT_BRANCH))
    {
        m_instructionUnchecked++;
        return true;
    }
    WindowCopy beforeMemory(inputs.m_window, windowSize, base);
    SemanticInterpreter before(m_source.guest(true), beforeMemory);
    applyCaseInputs(before, inputs);
    if (!compareRegisters(row, before, state, checks, nan))
        return false;

    WindowCopy helperMemory(inputs.m_window, windowSize, base);
    SemanticInterpreter helper(m_source.guest(true), helperMemory);
    applyCaseInputs(helper, inputs);
    const SemanticInterpreter::ExitReason helperReason = helper.runGuestInstruction(oracle, 0);
    if ((helperReason != reason) ||
        (helper.getNextAddress() != interpreter.getNextAddress()))
    {
        reportCase(row, "the instruction exit differs from the oracle run");
        return false;
    }
    for (cList<RegisterCheck>::iterator c = checks.begin(); c != checks.end(); c++)
    {
        if (helper.getRegister((*c).m_guest) != interpreter.getRegister((*c).m_guest))
        {
            reportCase(row, "the instruction exit differs from the oracle run (a register)");
            return false;
        }
    }
    if (memcmp(helperMemory.m_bytes, oracleWindow, windowSize) != 0)
    {
        reportCase(row, "the instruction exit differs from the oracle run (the memory)");
        return false;
    }
    m_instructionRuns++;
    return true;
}

bool LoweringSuite::compareRegisters(const RowDesc& row,
                                     const SemanticInterpreter& interpreter,
                                     const uint8* state,
                                     const cList<RegisterCheck>& checks, NanRule nan)
{
    char message[512];
    const SemanticRegisterMap& map = m_source.registerMap();
    for (cList<RegisterCheck>::iterator c = checks.begin(); c != checks.end(); c++)
    {
        const uint8* at = state + map.getStateOffset((*c).m_guest);
        const SemanticValue value = interpreter.getRegister((*c).m_guest);
        uint64 actualLo = 0, actualHi = 0;
        memcpy(&actualLo, at, 8);
        if ((*c).m_kind == CHECK_VECTOR)
            memcpy(&actualHi, at + 8, 8);
        else if ((*c).m_kind == CHECK_EXTENDED)
        {
            // The word of an 80 bit value (bytes 8-9); bytes 10-15 are not the value
            uint16 word = 0;
            memcpy(&word, at + 8, 2);
            actualHi = word;
        }
        const uint64 expectedLo = value.getWord(0);
        const uint64 expectedHi = value.getWord(1);
        const uint64 lowMask = ((*c).m_bits >= 64) ? ~(uint64)0 :
                               (((uint64)1 << (*c).m_bits) - 1);
        switch ((*c).m_kind)
        {
        case CHECK_INTEGER:
            if ((actualLo & lowMask) != (expectedLo & lowMask))
            {
                snprintf(message, sizeof(message), "%s differs: native 0x%llx interpreter 0x%llx",
                         (*c).m_name, (unsigned long long)actualLo,
                         (unsigned long long)expectedLo);
                reportCase(row, message);
                return false;
            }
            break;
        case CHECK_FLAG:
            if ((actualLo & 1) != (expectedLo & 1))
            {
                snprintf(message, sizeof(message), "flag %s differs: native %llu interpreter %llu",
                         (*c).m_name, (unsigned long long)(actualLo & 1),
                         (unsigned long long)(expectedLo & 1));
                reportCase(row, message);
                return false;
            }
            break;
        case CHECK_VECTOR:
            if (((actualLo != expectedLo) || (actualHi != expectedHi)) &&
                !agreeVector(nan, actualLo, actualHi, expectedLo, expectedHi))
            {
                snprintf(message, sizeof(message),
                         "%s differs: native 0x%016llx%016llx interpreter 0x%016llx%016llx",
                         (*c).m_name, (unsigned long long)actualHi,
                         (unsigned long long)actualLo, (unsigned long long)expectedHi,
                         (unsigned long long)expectedLo);
                reportCase(row, message);
                return false;
            }
            break;
        case CHECK_FLOAT:
            if (!agreeFloat(actualLo, expectedLo))
            {
                snprintf(message, sizeof(message),
                         "%s differs: native 0x%016llx interpreter 0x%016llx", (*c).m_name,
                         (unsigned long long)actualLo, (unsigned long long)expectedLo);
                reportCase(row, message);
                return false;
            }
            break;
        case CHECK_EXTENDED:
            // The significand exactly, the word as 16 bits (the NaN payloads of an
            // 80 bit value are not canonical, so the bits are compared)
            if ((actualLo != expectedLo) || (actualHi != (expectedHi & 0xFFFF)))
            {
                snprintf(message, sizeof(message),
                         "%s differs: native 0x%04llx%016llx interpreter 0x%04llx%016llx",
                         (*c).m_name, (unsigned long long)actualHi,
                         (unsigned long long)actualLo, (unsigned long long)(expectedHi & 0xFFFF),
                         (unsigned long long)expectedLo);
                reportCase(row, message);
                return false;
            }
            break;
        }
    }
    return true;
}

void LoweringSuite::reportCase(const RowDesc& row, const char* message)
{
    fprintf(stderr, "%s: %s: %s\n", m_config.m_tag, row.m_text, message);
}

void LoweringSuite::report()
{
    cout << m_config.m_rowsLabel << ": " << m_run << " run, " << m_failed << " failed, "
         << m_skipped << " skipped" << endl;
    if ((m_instructionRuns != 0) || (m_instructionUnchecked != 0))
        cout << m_config.m_rowsLabel << ": instruction exits " << m_instructionRuns << " checked, "
             << m_instructionUnchecked << " of a trap or a fault (not dispatched)" << endl;
    for (uint i = 0; i < m_config.m_mnemonicCount; i++)
    {
        cout << m_config.m_label << " coverage: " << m_config.m_mnemonics[i] << " "
             << m_passed[i] << " passed, " << m_rowSkipped[i] << " skipped";
        if (m_config.m_countsRoundingRefusals && (m_roundingSkipped[i] != 0))
            cout << " (" << m_roundingSkipped[i] << " rounding refused)";
        cout << endl;
    }
    if (m_config.m_partialLowering)
    {
        for (cList<ReasonCount>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
        {
            cSArray<char> text = (*r).m_reason.getASCIIstring();
            cout << m_config.m_label << " skip reason (" << (*r).m_count << " rows): "
                 << text.getBuffer() << endl;
        }
    }
    TESTS_ASSERT(m_failed == 0);
    for (uint i = 0; !m_config.m_partialLowering && (i < m_config.m_mnemonicCount); i++)
    {
        if (m_passed[i] == 0)
            fprintf(stderr, "%s: no passing row of %s\n", m_config.m_tag,
                    m_config.m_mnemonics[i]);
        TESTS_ASSERT(m_passed[i] != 0);
    }
    cout << m_config.m_passedLine << endl;
}

// ----------------------------------------------------------------------
// The prepared blocks (see the header)
// ----------------------------------------------------------------------

namespace {

// The memory of a prepared block: the blocks of the prepared cases access none
class NoMemory : public SemanticMemory {
public:
    virtual bool read(uint64, uint8*, uint) { return false; }
    virtual bool write(uint64, const uint8*, uint) { return false; }
};

// The memory window of a prepared run: a zeroed window at guest address 0 (the
// blocks of the prepared cases address none)
const uint PREPARED_WINDOW_SIZE = 16;

// The bits of a width as a mask
uint64 widthMask(uint bits)
{
    return (bits >= 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

} // namespace

void interpretPrepared(const ArchitectureDescriptionPtr& guest, const SemanticBlock& block,
                       const PreparedInput* inputs, uint inputCount, uint destination,
                       uint bits, PreparedOutcome& outcome)
{
    NoMemory memory;
    SemanticInterpreter interpreter(guest, memory);
    for (uint i = 0; i < inputCount; i++)
        interpreter.setRegister(inputs[i].m_guest, SemanticValue(inputs[i].m_value));
    outcome.m_reason = interpreter.run(block);
    outcome.m_next = interpreter.getNextAddress();
    outcome.m_trapKind = interpreter.getTrapKind();
    outcome.m_trapNumber = interpreter.getTrapNumber();
    outcome.m_destination = interpreter.getRegister(destination).getWord(0) & widthMask(bits);
}

bool lowerPrepared(LoweringBackend& backend, const ArchitectureDescriptionPtr& guest,
                   const SemanticBlock& block, const SemanticRegisterMap& registerMap,
                   SemanticLoweredBlock& lowered, cString& refusal)
{
    SemanticBlock legalized(block);
    try
    {
        SemanticLegalizer legalizer(guest, backend.target());
        legalizer.setSingleThreadedGuest(backend.singleThreadedGuest());
        legalizer.legalize(legalized);
    } catch (cException& exception)
    {
        refusal = cString(exception.getMessage());
        return false;
    }
    return backend.lower(legalized, registerMap, lowered, refusal);
}

PreparedStatus runPreparedCase(LoweringBackend& backend, const SemanticLoweredBlock& lowered,
                               const SemanticRegisterMap& registerMap,
                               const SemanticBlock& oracle,
                               const ArchitectureDescriptionPtr& guest,
                               const PreparedInput* inputs, uint inputCount,
                               uint destination, uint bits, cString& failure)
{
    uint8* state = alignedState();
    memset(state, 0, STATE_CLEAR_SIZE);
    for (uint i = 0; i < inputCount; i++)
        memcpy(state + registerMap.getStateOffset(inputs[i].m_guest), &inputs[i].m_value, 8);
    uint8 window[PREPARED_WINDOW_SIZE];
    memset(window, 0, sizeof(window));
    RowMemory memory(window, sizeof(window), 0, 0);
    const RunResult native = backend.run(lowered, state, memory);
    if (!native.m_ran)
    {
        failure = cString("no executable memory (the host won't map it)");
        return PREPARED_NOT_RUN;
    }
    if (native.m_error != NULL)
    {
        failure = cString(native.m_error);
        return PREPARED_FAILED;
    }

    PreparedOutcome expected;
    interpretPrepared(guest, oracle, inputs, inputCount, destination, bits, expected);
    char text[256];
    if (expected.m_reason == SemanticInterpreter::EXIT_TRAP)
    {
        const bool same = (native.m_kind == RUN_TRAP) && (native.m_address == expected.m_next) &&
                          (native.m_trapKind == expected.m_trapKind) &&
                          (native.m_trapNumber == expected.m_trapNumber);
        if (!same)
        {
            snprintf(text, sizeof(text), "the trap exit (kind %d, address 0x%llx, trap kind "
                     "%llu, number %llu) differs from the interpreter (address 0x%llx, trap "
                     "kind %llu, number %llu)", (int)native.m_kind,
                     (unsigned long long)native.m_address,
                     (unsigned long long)native.m_trapKind,
                     (unsigned long long)native.m_trapNumber,
                     (unsigned long long)expected.m_next,
                     (unsigned long long)expected.m_trapKind,
                     (unsigned long long)expected.m_trapNumber);
            failure = cString(text);
            return PREPARED_FAILED;
        }
        return PREPARED_PASSED;
    }
    const bool sameExit = (native.m_kind == RUN_LABEL) &&
        (native.m_address == expected.m_next) &&
        (expected.m_reason == SemanticInterpreter::EXIT_FALL_THROUGH);
    if (!sameExit)
    {
        snprintf(text, sizeof(text), "the label exit (kind %d, address 0x%llx) differs from "
                 "the interpreter (reason %d, next 0x%llx)", (int)native.m_kind,
                 (unsigned long long)native.m_address, (int)expected.m_reason,
                 (unsigned long long)expected.m_next);
        failure = cString(text);
        return PREPARED_FAILED;
    }
    uint64 actual = 0;
    memcpy(&actual, state + registerMap.getStateOffset(destination), 8);
    actual &= widthMask(bits);
    if (actual != expected.m_destination)
    {
        snprintf(text, sizeof(text), "the destination differs (native 0x%llx, interpreter "
                 "0x%llx)", (unsigned long long)actual,
                 (unsigned long long)expected.m_destination);
        failure = cString(text);
        return PREPARED_FAILED;
    }
    return PREPARED_PASSED;
}

} // namespace loweringdiff
