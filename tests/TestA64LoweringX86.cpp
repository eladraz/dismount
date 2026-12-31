/*
 * TestA64LoweringX86.cpp
 *
 * The x86-64 guest corpus through the A64 lowering. The rows are the lines of
 * tests/semantics/corpus/baseline64.asm, flags64.asm, segments64.asm,
 * fxsave64.asm and fma64.asm (64 bit code) and sse_edge.asm (32 bit code), read
 * at run time from the directory of this file. A line is one instruction,
 * assembled by dismount's assembler (a line which does not assemble is not a row:
 * it is counted), followed by optional '; @state: reg=hex ...' annotations. Each
 * annotation is one case state; a line without any gets random states. A line
 * with more annotations than CASES_PER_ROW is split into rows.
 *
 * The dismount assembler has no VEX encoding. A line may carry '; @bytes: XX ...'
 * before its '@state:' annotations instead: the encoding of the instruction (the
 * llvm-mc bytes). The row is then decoded from those bytes, and the decoded text
 * must equal the row text, or the file fails.
 *
 * Each row is lifted, legalized for the A64 target, lowered and run on two
 * backends, each printing its own line:
 *   - "x86-64 <file> a64 native": the lowered code runs on the host (arm64
 *     Linux and Apple). Elsewhere the backend is unavailable and says why;
 *   - "x86-64 <file> a64 lift-back": the words are decoded and lifted by the
 *     A64 lifter and interpreted (every host). It is never counted as native.
 * The oracle is the SemanticInterpreter on the lifted, unlegalized row. Each
 * case compares the exit, the general registers (8 in 32 bit code), the flags
 * CF PF AF ZF SF DF OF (the flags the instruction leaves undefined are not
 * compared: OpcodeClassification::getFlagsUndefined()), the xmm registers (their
 * 128 bits, with the NaN rule of the row) and the guest memory window. The scalar
 * add, subtract, multiply, divide and square root (ss and sd) are compared exactly:
 * their NaN results follow the x86 policy (A64LoweringFloat.cpp). The fused
 * multiply-add is compared bit for bit where the backend keeps the x86 NaN policy
 * (the A64 native run with FEAT_AFP, the AMD64 lowering); its NaN results of the
 * software NaN path and of the lift-back (which runs that path) are compared by
 * class, the ARM operand order (A64Lowering.h). The rows of fma64_nan.asm have one
 * NaN operand each and are exact on every backend. The NaN class is the rule of the
 * other rows (nanRule). MXCSR is not compared: the lowering does
 * not accumulate its exception flags (the contract of AMD64LoweringFloat.cpp,
 * which the A64 native results follow). The segment selectors and bases are
 * inputs only.
 *
 * A case state keeps the memory accesses of its row in the guest memory window
 * (16 KiB at guest address 0): a random state which would leave it is drawn
 * again, and an annotated state which would leave it has its general registers
 * drawn small. The rows the lowering refuses are skipped with the refusal text.
 * The x87 rows whose lowering is inline (the 80-bit data movement and the ST(i)
 * file, see A64LoweringX87.cpp) are compared with the x87 registers (fpr0..7,
 * fpu_status, fpu_control, fpu_tag). The other 80-bit operations (the arithmetic,
 * the conversions, fild and fistp) are one instruction exit: the lowered code
 * leaves with EXIT_INSTRUCTION and the address of the instruction, and the
 * state is checked against the inputs before the exit. The runtime's
 * result is SemanticInterpreter::runGuestInstruction over that state
 * (compareInstructionCase); this is not yet a dispatch of a state transfer from the
 * lowered state. The mm rows and the rows with x87 state tokens are skipped (the
 * state tokens are not applied yet).
 * The fence test checks the 80-bit load of 'fld tword' lowers. The structural TSO
 * check lowers three guest accesses and checks the fences around them.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/OpcodeClassification.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperation.h"
#include "LoweringDifferential.h"
#include "xStl/os/processorFeatures.h"
#include "xStl/os/thread.h"

using namespace ia32dis;
using namespace loweringdiff;

namespace {

// The rows of each corpus file the native run must pass on an arm64 host, and
// the rows the lift-back run must pass on every host. The native counts are the
// same rows as the lift-back counts (the rows, their states and their refusals
// don't depend on the host). A drop of a count fails the test
struct CorpusPin {
    const char* m_file;
    uint m_requireNative;
    uint m_requireLiftBack;
};
const CorpusPin kPins[] = {
    { "semantics/corpus/baseline64.asm", 600, 600 },
    { "semantics/corpus/flags64.asm", 3969, 3975 },
    { "semantics/corpus/sse_edge.asm", 535, 535 },
    { "semantics/corpus/segments64.asm", 177, 177 },
    { "semantics/corpus/fxsave64.asm", 15, 15 },
    { "semantics/corpus/div128_64.asm", 24, 24 },
    { "semantics/corpus/sse_int.asm", 504, 504 },
    { "semantics/corpus/sse_float.asm", 48, 48 },
    { "semantics/corpus/sse_ssse3.asm", 154, 154 },
    { "semantics/corpus/fma64.asm", 362, 362 },
    { "semantics/corpus/fma64_nan.asm", 96, 96 },
};

// The x87 corpora of the IA-32 guests, lift-back only (the rows are 16 or 32 bit). The
// refusals of the lowering: none (the 23 rows of x87.asm are skipped for the memory window)
const CorpusPin kX87Pins[] = {
    { "semantics/corpus/x87_edge.asm", 7739, 7739 },
    { "semantics/corpus/x87_16.asm", 52, 52 },
    { "ia32/corpus/x87.asm", 273, 273 },
};

// The fused multiply-add rows on the AMD64 lowering (the host runs them natively
// where it has FMA3; the lift-back is the A64 one above)
const CorpusPin kAmd64Pins[] = {
    { "semantics/corpus/fma64.asm", 339, 339 },
    { "semantics/corpus/fma64_nan.asm", 96, 96 },
};

// The single thread pass: the rows of these corpora are legalized with the single
// threaded guest option (no TSO fence, relaxed atomics) and must still equal the
// interpreter. The pins are the default pass's lift-back pins of the same rows
const CorpusPin kSingleThreadPins[] = {
    { "semantics/corpus/baseline64.asm", 600, 600 },
    { "semantics/corpus/flags64.asm", 3948, 3975 },
};

// The corpus files run with both lowerings of the atomics: the load-exclusive
// loops (LL/SC) and FEAT_LSE. The pins are the rows of each file
const CorpusPin kFeaturePins[] = {
    { "semantics/corpus/cmpxchg16b64.asm", 4, 4 },
    { "semantics/corpus/fsgs64.asm", 10, 10 },
};

// The 128 bit counter stress: each thread makes WIDE_INCREMENTS increments of the
// counter at guest WIDE_COUNTER with the lowered 'lock cmpxchg16b [rdi]'. An
// attempt stores rdx:rax + 1 in rcx:rbx; a failed attempt leaves the counter in
// rdx:rax for the next one. The state is 0x8000 bytes (the temporaries are above 0x4000)
const uint WIDE_THREADS = 2;
const uint WIDE_INCREMENTS = 100000;
const uint64 WIDE_COUNTER = 0x100;
const uint WIDE_STATE_SIZE = 0x8000;

// The cases of a row (the harness's CASES_PER_ROW), the window of the guest
// memory (the harness's largest window), the guest address of the rows (the
// code is not in the window), the tries of a case before it is given up
const uint CASES = loweringdiff::CASES_PER_ROW;
const uint WINDOW_SIZE = loweringdiff::MAX_WINDOW_SIZE;
const uint64 ROW_ADDRESS = 0x1000;
const uint TRIES = 64;
const uint MAX_SLOTS = 64;
const uint MAX_LINE = 16384;

// The fences of the TSO check: dmb ishld and dmb ishst (DDI 0487, DMB)
const uint32 DMB_ISHLD = 0xD50339BF;
const uint32 DMB_ISHST = 0xD5033ABF;

// The values of the state slots which the random states draw from
const uint64 EDGES[] = {
    0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffffULL, 0x80000000ULL,
    0xffffffffULL, 0x100000000ULL, 0x7fffffffffffffffULL, 0x8000000000000000ULL,
    0xffffffffffffffffULL, 0x3ff0000000000000ULL, 0x7ff8000000000000ULL,
    0xfff0000000000000ULL, 0x7fc00000ULL, 0x3f800000ULL, 0xffc00000ULL
};
const uint EDGE_COUNT = sizeof(EDGES) / sizeof(EDGES[0]);

const char* const NAMES64[] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
const char* const NAMES32[] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };

// The kinds of the state slots
enum SlotKind { SLOT_GPR, SLOT_FLAG, SLOT_SEGMENT, SLOT_BASE, SLOT_MXCSR, SLOT_XMM };

// One register of a state: its guest id, its width and its value
struct Slot {
    uint m_guest;
    uint m_bytes;
    uint m_kind;
    uint64 m_lo;
    uint64 m_hi;
};

// A row of the corpus: the instruction, its bytes, the states of its chunk and,
// for each case, the state it runs, its seed and whether it rebases the states
struct X86Row {
    X86Row() : m_bytes(), m_line(0), m_explicit(0), m_x87(false), m_x87State(false),
               m_mmx(false), m_atomic(false),
               m_rounding(SemanticOperation::ROUND_NEAREST_EVEN), m_flushes(false)
    {
        m_instr[0] = 0;
        m_mnemonic[0] = 0;
        for (uint c = 0; c < CASES; c++)
        {
            m_stateOf[c] = 0;
            m_seedOf[c] = 0;
            m_rebaseOf[c] = false;
            m_ok[c] = false;
        }
    }
    char m_instr[256];
    char m_mnemonic[32];
    cBuffer m_bytes;
    // The number of the line (it seeds the states)
    uint m_line;
    // The number of states of the chunk (0: random states)
    uint m_explicit;
    cList<cString> m_states;
    // An x87 row: its mnemonic or a state token is an x87 one
    bool m_x87;
    // A state of the row names an x87 register (the states are not applied)
    bool m_x87State;
    // The row names an mm register (an alias of the x87 registers: not compared)
    bool m_mmx;
    // The rounding mode of the states of the row (MXCSR.RC) and whether they
    // set FTZ or DAZ (such rows are skipped)
    SemanticOperation::RoundingMode m_rounding;
    bool m_flushes;
    // A locked or exchanging atomic row (its accesses need an aligned address natively)
    bool m_atomic;
    uint m_stateOf[CASES];
    uint64 m_seedOf[CASES];
    bool m_rebaseOf[CASES];
    bool m_ok[CASES];
};

// Counts of a corpus file
struct CorpusCounts {
    CorpusCounts() : m_lines(0), m_rows(0), m_notAssembled(0), m_x87(0) {}
    uint m_lines;
    uint m_rows;
    uint m_notAssembled;
    uint m_x87;
};

// A deterministic generator (splitmix64)
class Rng {
public:
    Rng(uint64 seed) : m_state(seed) {}
    uint64 next()
    {
        m_state += 0x9E3779B97F4A7C15ULL;
        uint64 z = m_state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
private:
    uint64 m_state;
};

// The seed of a case: the line, the state of its row, the case and the try
uint64 caseSeed(uint line, uint state, uint caseIndex, uint attempt)
{
    return ((uint64)line << 40) ^ ((uint64)state << 32) ^ ((uint64)caseIndex << 16) ^
           ((uint64)attempt * 0x100000001B3ULL) ^ 0x5DEECE66DULL;
}

// The stack of the first pass binary of the assembler (as the lowering tests use)
class X86AsmStack : public StackInterface {
public:
    X86AsmStack(FirstPassBinaryPtr& binary) : StackInterface(*binary, true, 4) {}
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

// Assemble the text (one or more instructions) with dismount's assembler
bool assembleText(OpcodeSubsystems::DisassemblerType type, const char* text, cBuffer& bytes)
{
    try
    {
        FirstPassBinaryPtr binary(new FirstPassBinary(type, false));
        binary->createNewBlockWithoutChange(0, StackInterfacePtr(new X86AsmStack(binary)));
        binary->changeBasicBlock(0);
        AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(binary, type);
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(text);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
        const cBuffer& data = binary->getCurrentBlockData();
        if (data.getSize() == 0)
            return false;
        bytes = cBuffer(data.getSize());
        for (uint i = 0; i < data.getSize(); i++)
            bytes[i] = data[i];
        return true;
    } catch (cException&)
    {
        return false;
    }
}

// The guest memory of the interpreter: the window, with the accesses outside it
// recorded as faults (a case with a fault is drawn again)
class WindowMemory : public SemanticMemory {
public:
    WindowMemory(uint8* bytes, uint size) : m_faulted(false), m_checkAlignment(false),
        m_misaligned(false), m_bytes(bytes), m_size(size) {}
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address >= m_size) || (size > m_size - address))
        {
            m_faulted = true;
            return false;
        }
        noteAlignment(address, size);
        memcpy(buffer, m_bytes + address, size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address >= m_size) || (size > m_size - address))
        {
            m_faulted = true;
            return false;
        }
        noteAlignment(address, size);
        memcpy(m_bytes + address, buffer, size);
        return true;
    }
    bool m_faulted;
    // Checked for the atomic rows: an access not aligned to its size is recorded
    bool m_checkAlignment;
    bool m_misaligned;
private:
    void noteAlignment(uint64 address, uint size)
    {
        if (m_checkAlignment && (size != 0) && ((address % size) != 0))
            m_misaligned = true;
    }
    uint8* m_bytes;
    uint m_size;
};

// The register map of the A64 target: the state is x28, the memory base x27. The
// general registers, the flags, the selectors and MXCSR at 0x1000 + 8 * id, the
// xmm registers at 0x3000 + 16 * n (AMD64_REG_XMM8.. follow the first eight), the
// x87 registers fpr0..7 at 0x5000 + 16 * n (the file must be consecutive 16 byte
// slots), the temporaries at 0x4000 + 16 * n
class X86A64Layout : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= IA32_REG_FPR0) && (guestRegister <= IA32_REG_FPR7))
            return 0x5000 + 16 * (guestRegister - IA32_REG_FPR0);
        if ((guestRegister >= IA32_REG_XMM0) && (guestRegister <= IA32_REG_XMM7))
            return 0x3000 + 16 * (guestRegister - IA32_REG_XMM0);
        if ((guestRegister >= AMD64_REG_XMM8) && (guestRegister <= AMD64_REG_XMM15))
            return 0x3000 + 16 * (8 + guestRegister - AMD64_REG_XMM8);
        return 0x1000 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x4000 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The same layout for the AMD64 native backend (Amd64NativeBackend): the state is
// r15 and the memory base r14 of the host
class X86Amd64Layout : public X86A64Layout {
public:
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
};

// The hexadecimal value of text[0..len) (at most 16 digits)
bool parseHex(const char* text, size_t len, uint64& value)
{
    if ((len == 0) || (len > 16))
        return false;
    value = 0;
    for (size_t i = 0; i < len; i++)
    {
        const char c = text[i];
        uint digit;
        if ((c >= '0') && (c <= '9'))
            digit = (uint)(c - '0');
        else if ((c >= 'a') && (c <= 'f'))
            digit = (uint)(c - 'a' + 10);
        else if ((c >= 'A') && (c <= 'F'))
            digit = (uint)(c - 'A' + 10);
        else
            return false;
        value = (value << 4) | digit;
    }
    return true;
}

// The hexadecimal value of a 128 bit number of up to 32 digits (hi, lo)
bool parseHex128(const char* text, size_t len, uint64& hi, uint64& lo)
{
    if ((len == 0) || (len > 32))
        return false;
    hi = 0;
    lo = 0;
    const size_t split = (len > 16) ? len - 16 : 0;
    uint64 high = 0;
    uint64 low = 0;
    if (!parseHex(text, split, high) && (split != 0))
        return false;
    if (!parseHex(text + split, len - split, low))
        return false;
    hi = high;
    lo = low;
    return true;
}

// The state slots of a mode: general registers (16 or 8, the 32 bit ones masked),
// the flags, the selectors, the bases, MXCSR and the xmm registers
uint buildSlots(bool is64, Rng& rng, Slot* slots)
{
    uint count = 0;
    const uint gprs = is64 ? 16 : 8;
    for (uint i = 0; i < gprs; i++)
    {
        Slot& s = slots[count++];
        s.m_guest = is64 ? (AMD64_REG_RAX + i) : (IA32_REG_EAX + i);
        s.m_bytes = 8;
        s.m_kind = SLOT_GPR;
        s.m_hi = 0;
        const uint64 r = rng.next();
        if ((r & 7) == 3)
            s.m_lo = EDGES[rng.next() % EDGE_COUNT];
        else if ((r & 7) < 3)
            s.m_lo = rng.next() % (WINDOW_SIZE - 64);
        else
            s.m_lo = rng.next();
        if (!is64)
            s.m_lo &= 0xffffffffULL;
    }
    const uint flags[] = { IA32_REG_CF, IA32_REG_PF, IA32_REG_AF, IA32_REG_ZF,
                           IA32_REG_SF, IA32_REG_DF, IA32_REG_OF };
    for (uint i = 0; i < sizeof(flags) / sizeof(flags[0]); i++)
    {
        Slot& s = slots[count++];
        s.m_guest = flags[i];
        s.m_bytes = 8;
        s.m_kind = SLOT_FLAG;
        s.m_hi = 0;
        s.m_lo = rng.next() & 1;
    }
    const uint segments[] = { IA32_REG_ES, IA32_REG_CS, IA32_REG_SS, IA32_REG_DS,
                              IA32_REG_FS, IA32_REG_GS };
    for (uint i = 0; i < sizeof(segments) / sizeof(segments[0]); i++)
    {
        Slot& s = slots[count++];
        s.m_guest = segments[i];
        s.m_bytes = 8;
        s.m_kind = SLOT_SEGMENT;
        s.m_hi = 0;
        s.m_lo = 0;
    }
    const uint bases[] = { IA32_REG_FS_BASE, IA32_REG_GS_BASE };
    for (uint i = 0; i < 2; i++)
    {
        Slot& s = slots[count++];
        s.m_guest = bases[i];
        s.m_bytes = 8;
        s.m_kind = SLOT_BASE;
        s.m_hi = 0;
        s.m_lo = 0;
    }
    // MXCSR: the masks set, round to nearest, no FZ and DAZ (the annotations set them)
    {
        Slot& s = slots[count++];
        s.m_guest = IA32_REG_MXCSR;
        s.m_bytes = 8;
        s.m_kind = SLOT_MXCSR;
        s.m_hi = 0;
        rng.next();
        s.m_lo = 0x1f80;
    }
    const uint xmms = is64 ? 16 : 8;
    for (uint i = 0; i < xmms; i++)
    {
        Slot& s = slots[count++];
        s.m_guest = (i < 8) ? (IA32_REG_XMM0 + i) : (AMD64_REG_XMM8 + (i - 8));
        s.m_bytes = 16;
        s.m_kind = SLOT_XMM;
        const uint64 r = rng.next();
        if (r % 3 == 0)
        {
            s.m_lo = EDGES[rng.next() % EDGE_COUNT];
            s.m_hi = EDGES[rng.next() % EDGE_COUNT];
        } else if (r % 3 == 1)
        {
            s.m_lo = rng.next();
            s.m_hi = rng.next();
        } else
        {
            s.m_lo = rng.next() % 256;
            s.m_hi = rng.next() % 256;
        }
    }
    return count;
}

// The slot of a guest register, or NULL
Slot* findSlot(Slot* slots, uint count, uint guest)
{
    for (uint i = 0; i < count; i++)
    {
        if (slots[i].m_guest == guest)
            return &slots[i];
    }
    return NULL;
}

// Set a flag slot from the EFLAGS bits (CF 0, PF 2, AF 4, ZF 6, SF 7, DF 10, OF 11)
void setEflags(Slot* slots, uint count, uint64 eflags)
{
    const uint bits[] = { 0, 2, 4, 6, 7, 10, 11 };
    const uint guests[] = { IA32_REG_CF, IA32_REG_PF, IA32_REG_AF, IA32_REG_ZF,
                            IA32_REG_SF, IA32_REG_DF, IA32_REG_OF };
    for (uint i = 0; i < sizeof(bits) / sizeof(bits[0]); i++)
    {
        Slot* s = findSlot(slots, count, guests[i]);
        if (s != NULL)
            s->m_lo = (eflags >> bits[i]) & 1;
    }
}

// The outcome of the state of a case
enum GenResult { GEN_OK, GEN_OUTSIDE, GEN_ERROR };

// Write the bytes of 'mem=ADDR:HEX,ADDR:HEX' into the window. A byte outside the
// window is GEN_OUTSIDE, a malformed token GEN_ERROR
GenResult applyMemory(const char* value, uint8* window, cString& reason)
{
    const char* p = value;
    while (*p != 0)
    {
        const char* colon = strchr(p, ':');
        if (colon == NULL)
        {
            reason = cString("mem token without an address");
            return GEN_ERROR;
        }
        uint64 address = 0;
        if (!parseHex(p, (size_t)(colon - p), address))
        {
            reason = cString("mem token with a bad address");
            return GEN_ERROR;
        }
        const char* end = colon + 1;
        while ((*end != 0) && (*end != ','))
            end++;
        const size_t digits = (size_t)(end - (colon + 1));
        if ((digits == 0) || (digits % 2 != 0))
        {
            reason = cString("mem token with bad bytes");
            return GEN_ERROR;
        }
        for (size_t i = 0; i < digits / 2; i++)
        {
            uint64 byte = 0;
            if (!parseHex(colon + 1 + 2 * i, 2, byte))
            {
                reason = cString("mem token with bad bytes");
                return GEN_ERROR;
            }
            if (address + i >= WINDOW_SIZE)
                return GEN_OUTSIDE;
            window[address + i] = (uint8)byte;
        }
        p = (*end == ',') ? end + 1 : end;
    }
    return GEN_OK;
}

// Apply the tokens of one annotation over the random slots. The tokens are the
// ones of the state protocol; x87 and unknown tokens are errors
GenResult applyTokens(const char* text, bool is64, bool rebase, Rng& rng, Slot* slots,
                      uint count, uint8* window, cString& reason)
{
    const char* p = text;
    while (*p != 0)
    {
        while ((*p == ' ') || (*p == '\t') || (*p == '\n') || (*p == '\r'))
            p++;
        if (*p == 0)
            break;
        const char* start = p;
        while ((*p != 0) && (*p != ' ') && (*p != '\t') && (*p != '\n') && (*p != '\r'))
            p++;
        const char* equal = start;
        while ((equal < p) && (*equal != '='))
            equal++;
        if (equal == p)
        {
            reason = cString("a state token without a value");
            return GEN_ERROR;
        }
        const size_t nameLength = (size_t)(equal - start);
        const char* value = equal + 1;
        const size_t valueLength = (size_t)(p - value);
        char name[16];
        if ((nameLength == 0) || (nameLength >= sizeof(name)))
        {
            reason = cString("a state token with a bad name");
            return GEN_ERROR;
        }
        memcpy(name, start, nameLength);
        name[nameLength] = 0;

        if (strcmp(name, "mem") == 0)
        {
            char copy[MAX_LINE];
            if (valueLength >= sizeof(copy))
                return GEN_ERROR;
            memcpy(copy, value, valueLength);
            copy[valueLength] = 0;
            const GenResult memory = applyMemory(copy, window, reason);
            if (memory != GEN_OK)
                return memory;
            continue;
        }
        uint64 number = 0;
        if (strcmp(name, "rip") == 0 || strcmp(name, "eip") == 0)
            continue;   // the row address is fixed
        if (strcmp(name, "eflags") == 0)
        {
            if (!parseHex(value, valueLength, number))
                return GEN_ERROR;
            setEflags(slots, count, number);
            continue;
        }
        if (strcmp(name, "mxcsr") == 0)
        {
            if (!parseHex(value, valueLength, number))
                return GEN_ERROR;
            findSlot(slots, count, IA32_REG_MXCSR)->m_lo = number;
            continue;
        }
        if ((strncmp(name, "xmm", 3) == 0) && (name[3] >= '0') && (name[3] <= '9'))
        {
            const uint index = (uint)atoi(name + 3);
            if ((index >= (is64 ? 16u : 8u)) || (strlen(name) > 5))
            {
                reason = cString("an xmm token out of the state");
                return GEN_ERROR;
            }
            uint64 hi = 0, lo = 0;
            if (!parseHex128(value, valueLength, hi, lo))
                return GEN_ERROR;
            Slot* s = findSlot(slots, count, (index < 8) ? (IA32_REG_XMM0 + index) :
                                                   (AMD64_REG_XMM8 + index - 8));
            if (s == NULL)
                return GEN_ERROR;
            s->m_lo = lo;
            s->m_hi = hi;
            continue;
        }
        const char* segments[] = { "cs", "ds", "es", "fs", "gs", "ss" };
        const uint segmentIds[] = { IA32_REG_CS, IA32_REG_DS, IA32_REG_ES, IA32_REG_FS,
                                    IA32_REG_GS, IA32_REG_SS };
        bool done = false;
        for (uint i = 0; i < 6 && !done; i++)
        {
            if (strcmp(name, segments[i]) == 0)
            {
                if (!parseHex(value, valueLength, number))
                    return GEN_ERROR;
                findSlot(slots, count, segmentIds[i])->m_lo = number;
                done = true;
            }
        }
        if (done)
            continue;
        if (strcmp(name, "fs_base") == 0 || strcmp(name, "gs_base") == 0)
        {
            if (!parseHex(value, valueLength, number))
                return GEN_ERROR;
            findSlot(slots, count, (name[0] == 'f') ? IA32_REG_FS_BASE : IA32_REG_GS_BASE)->m_lo =
                    number;
            continue;
        }
        // A general register: the 64 bit names in 64 bit code, the 32 bit names in both
        uint guest = 0;
        bool found = false;
        for (uint i = 0; (i < 16) && !found; i++)
        {
            if (is64 && (strcmp(name, NAMES64[i]) == 0))
            {
                guest = AMD64_REG_RAX + i;
                found = true;
            }
        }
        for (uint i = 0; (i < 8) && !found; i++)
        {
            if (strcmp(name, NAMES32[i]) == 0)
            {
                guest = is64 ? (AMD64_REG_RAX + i) : (IA32_REG_EAX + i);
                found = true;
            }
        }
        if (!found)
        {
            char message[64];
            snprintf(message, sizeof(message), "unsupported state token %s", name);
            reason = cString(message);
            return GEN_ERROR;
        }
        if (!parseHex(value, valueLength, number))
            return GEN_ERROR;
        if (!is64)
            number &= 0xffffffffULL;
        // A rebased state keeps its values inside the window (see X86RowSource::begin)
        if (rebase && (number >= WINDOW_SIZE))
            number = rng.next() % (WINDOW_SIZE - 64);
        findSlot(slots, count, guest)->m_lo = number;
    }
    return GEN_OK;
}

// The inputs of a case: the state with the random values of its seed, then the
// annotation of the state (if the row has one), and the window
GenResult generate(const X86Row& row, bool is64, uint state, uint64 seed, bool rebase,
                   CaseInputs& inputs, cString& reason)
{
    Rng rng(seed);
    Slot slots[MAX_SLOTS];
    const uint count = buildSlots(is64, rng, slots);
    for (uint i = 0; i < WINDOW_SIZE; i++)
        inputs.m_window[i] = (uint8)(rng.next() & 0xff);

    GenResult result = GEN_OK;
    if (row.m_explicit != 0)
    {
        uint index = 0;
        for (cList<cString>::iterator s = row.m_states.begin();
             s != row.m_states.end(); s++, index++)
        {
            if (index != state)
                continue;
            cSArray<char> text = (*s).getASCIIstring();
            result = applyTokens(text.getBuffer(), is64, rebase, rng, slots, count,
                                 inputs.m_window, reason);
            break;
        }
    }
    // A repeated or looped row counts a small number of times, in every state (as
    // the state protocol does): the lift-back run has a step budget
    if ((strstr(row.m_instr, "rep") != NULL) || (strstr(row.m_instr, "loop") != NULL))
    {
        Slot* counter = findSlot(slots, count, is64 ? AMD64_REG_RCX : IA32_REG_ECX);
        if (counter->m_lo > 64)
            counter->m_lo = rng.next() % 18;
    }
    inputs.m_count = 0;
    for (uint i = 0; i < count; i++)
        inputs.add(slots[i].m_guest, slots[i].m_lo, slots[i].m_hi, slots[i].m_bytes);
    return result;
}

// The exit of a lifted row: the calls, returns and indirect branches are the
// register exits, the rest a label exit
RunKind exitKind(const SemanticBlock& block)
{
    RunKind kind = loweringdiff::RUN_LABEL;
    const cList<SemanticInstruction>& list = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++)
    {
        const SemanticOperation::Operation operation = (*i).getOperation();
        if (operation == SemanticOperation::OP_CALL)
            kind = loweringdiff::RUN_CALL;
        else if (operation == SemanticOperation::OP_RETURN)
            kind = loweringdiff::RUN_RETURN;
        else if (operation == SemanticOperation::OP_BRANCH_INDIRECT)
            kind = loweringdiff::RUN_BRANCH;
    }
    return kind;
}

// The row source of the corpus: the lifter of the guest (64 or 32 bit), the
// rows' cases and the register checks
// The VEX fused multiply-add mnemonics (vfmadd, vfmsub, vfnmadd, vfnmsub)
bool isFusedMultiplyAdd(const char* mnemonic)
{
    return (strncmp(mnemonic, "vfmadd", 6) == 0) || (strncmp(mnemonic, "vfmsub", 6) == 0) ||
           (strncmp(mnemonic, "vfnmadd", 7) == 0) || (strncmp(mnemonic, "vfnmsub", 7) == 0);
}

class X86RowSource : public loweringdiff::RowSource {
public:
    // native: the rows run on the host, so an atomic row whose access is not aligned
    // is skipped (LL/SC and LSE atomics need an aligned address: risk R7); trace:
    // each native case is printed before it runs (LOWERINGDIFF_TRACE)
    // exactFma: the NaN results of the fused multiply-add are compared bit for bit
    // (the backend keeps the x86 NaN policy there), else by NaN class
    X86RowSource(bool is64, const char* file, bool native, bool amd64, bool exactFma) :
        m_is64(is64),
        m_native(native),
        m_amd64(amd64),
        m_exactFma(exactFma),
        m_trace(native && (getenv("LOWERINGDIFF_TRACE") != NULL)),
        m_type(is64 ? OpcodeSubsystems::DISASSEMBLER_AMD_64 :
                      OpcodeSubsystems::DISASSEMBLER_INTEL_32),
        m_lifter(m_type, IA32SemanticLifter::SEGMENTS_FLAT),
        m_arch(m_lifter.getArchitecture()),
        m_undefined(0),
        m_isX87Row(false),
        m_exit(loweringdiff::RUN_LABEL),
        m_skipped(0)
    {
        strncpy(m_file, file, sizeof(m_file) - 1);
        m_file[sizeof(m_file) - 1] = 0;
    }

    // The number of rows the source skipped (the reasons are the suite's)
    uint skipped() const { return m_skipped; }

    // The x87 rows may leave to an instruction exit (the lowering's inline x87 is the
    // data movement; the other 80-bit operations are one instruction exit per guest instruction)
    virtual bool instructionExitAllowed(const loweringdiff::RowDesc& row) const
    {
        return ((const X86Row*)row.m_data)->m_x87;
    }

    virtual ArchitectureDescriptionPtr guest(bool forLowering) const
    {
        (void)forLowering;
        return m_arch;
    }
    virtual OpcodeSubsystems::DisassemblerType blockArchitecture() const { return m_type; }
    virtual bool moduleRelative() const { return false; }
    virtual uint64 rowAddress() const { return ROW_ADDRESS; }
    virtual uint windowSize() const { return WINDOW_SIZE; }
    virtual uint64 windowBase(const loweringdiff::RowDesc& row, uint64 moduleBase) const
    {
        (void)row;
        (void)moduleBase;
        return 0;
    }

    virtual loweringdiff::RowStatus begin(const loweringdiff::RowDesc& row, cString& reason)
    {
        X86Row& data = *(X86Row*)row.m_data;
        if (data.m_flushes)
        {
            reason = cString("guest flush-to-zero / denormals-are-zero is not propagated to the "
                             "host FPCR (documented: such blocks run in the interpreter)");
            m_skipped++;
            return loweringdiff::ROW_SKIPPED;
        }
        // The AMD64 lowering of a dynamic rounding runs with the host's MXCSR, which this
        // backend does not set from the state: a directed mode is compared on the lift-back
        if (m_amd64 && m_native && (data.m_rounding != SemanticOperation::ROUND_NEAREST_EVEN))
        {
            reason = cString("not run natively: the AMD64 backend keeps the host's MXCSR "
                             "rounding (the directed mode of the state is on the lift-back)");
            m_skipped++;
            return loweringdiff::ROW_SKIPPED;
        }
        OpcodePtr opcode;
        if (!decode(data, ROW_ADDRESS, opcode))
        {
            reason = cString("the bytes do not decode to their own size");
            return loweringdiff::ROW_FAILED;
        }
        SemanticBlock oracle(m_type);
        if (!m_lifter.lift(opcode, oracle))
        {
            reason = cString("UNLIFTED: the IA-32 lifter does not lift the instruction");
            m_skipped++;
            return loweringdiff::ROW_SKIPPED;
        }
        if (data.m_x87)
        {
            // An mm register aliases the x87 registers, and a state token of an x87
            // register is not applied yet: such a row is skipped. Otherwise the row is
            // skipped with the refusal of the lowering, or compared (the x87 registers
            // are in the checks of an accepted row)
            if (data.m_mmx || data.m_x87State)
            {
                reason = cString("not compared: the mm registers alias the x87 registers, "
                                 "and the x87 state tokens are not applied");
                m_skipped++;
                return loweringdiff::ROW_SKIPPED;
            }
            cString refusal;
            if (lowerRefusal(oracle, refusal))
            {
                reason = refusal;
                m_skipped++;
                return loweringdiff::ROW_SKIPPED;
            }
            m_isX87Row = true;
        }
        oracle.setFallThroughAddress(ProcessorAddress(addressType(),
                                     ROW_ADDRESS + opcode->getOpcodeSize()));
        m_undefined = m_lifter.classify(opcode).getFlagsUndefined();
        m_isX87Row = false;
        m_exit = exitKind(oracle);

        // The cases: the states whose memory accesses stay in the window
        uint accepted = 0;
        for (uint c = 0; c < CASES; c++)
        {
            data.m_ok[c] = false;
            const uint state = (data.m_explicit != 0) ? (c % data.m_explicit) : 0;
            bool misaligned = false;
            for (uint t = 0; (t < TRIES) && !data.m_ok[c]; t++)
            {
                const bool rebase = (data.m_explicit != 0) && (t > 0);
                const uint64 seed = caseSeed(data.m_line, state, c, t);
                CaseInputs& inputs = m_scratch;
                cString why;
                const GenResult result = generate(data, m_is64, state, seed, rebase, inputs,
                                                  why);
                if (result == GEN_ERROR)
                {
                    reason = why;
                    m_skipped++;
                    return loweringdiff::ROW_SKIPPED;
                }
                if (result == GEN_OUTSIDE)
                    continue;
                WindowMemory memory(inputs.m_window, WINDOW_SIZE);
                memory.m_checkAlignment = m_native && data.m_atomic;
                SemanticInterpreter interpreter(m_arch, memory);
                setInputs(interpreter, inputs);
                const SemanticInterpreter::ExitReason exit = interpreter.run(oracle);
                if (memory.m_faulted || (exit == SemanticInterpreter::EXIT_MEMORY_FAULT))
                    continue;
                if (memory.m_misaligned)
                {
                    misaligned = true;
                    continue;
                }
                if ((exit == SemanticInterpreter::EXIT_UNDEFINED) ||
                    (exit == SemanticInterpreter::EXIT_HELPER))
                {
                    reason = cString("UNLIFTED: the interpreter leaves the instruction");
                    m_skipped++;
                    return loweringdiff::ROW_SKIPPED;
                }
                data.m_ok[c] = true;
                data.m_stateOf[c] = state;
                data.m_seedOf[c] = seed;
                data.m_rebaseOf[c] = rebase;
                accepted++;
            }
            if (!data.m_ok[c] && misaligned)
            {
                reason = cString("misaligned atomic access: LL/SC and LSE atomics need an "
                                 "aligned address (documented limitation R7)");
                m_skipped++;
                return loweringdiff::ROW_SKIPPED;
            }
        }
        if (accepted == 0)
        {
            reason = cString("no state keeps the memory accesses in the 16 KiB window");
            m_skipped++;
            return loweringdiff::ROW_SKIPPED;
        }
        // The cases the window refused repeat the first accepted case
        uint first = 0;
        while (!data.m_ok[first])
            first++;
        for (uint c = 0; c < CASES; c++)
        {
            if (data.m_ok[c])
                continue;
            data.m_stateOf[c] = data.m_stateOf[first];
            data.m_seedOf[c] = data.m_seedOf[first];
            data.m_rebaseOf[c] = data.m_rebaseOf[first];
        }
        return loweringdiff::ROW_OK;
    }

    virtual bool lift(const loweringdiff::RowDesc& row, const ArchitectureDescriptionPtr& guest,
                      uint64 address, SemanticBlock& block, cString& failure)
    {
        (void)guest;
        X86Row& data = *(X86Row*)row.m_data;
        OpcodePtr opcode;
        if (!decode(data, address, opcode))
        {
            failure = cString("the bytes do not decode to their own size");
            return false;
        }
        if (!m_lifter.lift(opcode, block))
        {
            failure = cString("the instruction does not lift");
            return false;
        }
        block.setFallThroughAddress(ProcessorAddress(addressType(),
                                    address + opcode->getOpcodeSize()));
        return true;
    }

    virtual void makeCase(const loweringdiff::RowDesc& row, uint caseIndex,
                          CaseInputs& inputs)
    {
        const X86Row& data = *(const X86Row*)row.m_data;
        cString why;
        if (m_trace)
            traceCase(data, row.m_text, caseIndex);
        if (generate(data, m_is64, data.m_stateOf[caseIndex], data.m_seedOf[caseIndex],
                     data.m_rebaseOf[caseIndex], inputs, why) != GEN_OK)
            fprintf(stderr, "TestA64LoweringX86: %s: the case is not reproducible\n",
                    row.m_text);
    }

    virtual loweringdiff::RunKind expectedExit(const loweringdiff::RowDesc& row) const
    {
        (void)row;
        return m_exit;
    }

    virtual loweringdiff::NanRule nanRule(const loweringdiff::RowDesc& row) const
    {
        const X86Row& data = *(const X86Row*)row.m_data;
        loweringdiff::NanRule nan;
        // The scalar arithmetic and square root follow the x86 NaN policy exactly
        // (A64LoweringFloat.cpp): their results are compared bit for bit
        static const char* const kExact[] = { "addss", "addsd", "subss", "subsd",
                                              "mulss", "mulsd", "divss", "divsd",
                                              "sqrtss", "sqrtsd" };
        for (uint i = 0; i < sizeof(kExact) / sizeof(kExact[0]); i++)
        {
            if (strcmp(data.m_mnemonic, kExact[i]) == 0)
                return nan;
        }
        // The fused multiply-add: bit for bit where the backend keeps the x86 NaN
        // policy (FEAT_AFP, the lift-back, the AMD64 lowering), else by NaN class
        // (fma64_nan.asm has one NaN operand a row: the result is exact on every backend)
        if ((m_exactFma || (strcmp(m_file, "fma64_nan.asm") == 0)) &&
            isFusedMultiplyAdd(data.m_mnemonic))
            return nan;
        const size_t n = strlen(data.m_mnemonic);
        if (n >= 2)
        {
            const char* suffix = data.m_mnemonic + n - 2;
            if (strcmp(suffix, "ps") == 0)
                nan.m_laneWidth = 32;
            else if (strcmp(suffix, "pd") == 0)
                nan.m_laneWidth = 64;
            else if (strcmp(suffix, "ss") == 0)
                nan.m_scalarWidth = 32;
            else if (strcmp(suffix, "sd") == 0)
                nan.m_scalarWidth = 64;
        }
        return nan;
    }

    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        reason = refusal;
        m_skipped++;
        return true;
    }

    virtual void registerChecks(cList<loweringdiff::RegisterCheck>& checks) const
    {
        const uint gprs = m_is64 ? 16 : 8;
        for (uint i = 0; i < gprs; i++)
            addCheck(checks, m_is64 ? (AMD64_REG_RAX + i) : (IA32_REG_EAX + i),
                     loweringdiff::CHECK_INTEGER, m_is64 ? NAMES64[i] : NAMES32[i]);
        const uint flagBits[] = { SemanticFlags::FLAG_CARRY, SemanticFlags::FLAG_PARITY,
                                  SemanticFlags::FLAG_ADJUST, SemanticFlags::FLAG_ZERO,
                                  SemanticFlags::FLAG_SIGN, SemanticFlags::FLAG_DIRECTION,
                                  SemanticFlags::FLAG_OVERFLOW };
        const uint flagIds[] = { IA32_REG_CF, IA32_REG_PF, IA32_REG_AF, IA32_REG_ZF,
                                 IA32_REG_SF, IA32_REG_DF, IA32_REG_OF };
        const char* const flagNames[] = { "CF", "PF", "AF", "ZF", "SF", "DF", "OF" };
        for (uint i = 0; i < sizeof(flagIds) / sizeof(flagIds[0]); i++)
        {
            if ((m_undefined & flagBits[i]) != 0)
                continue;
            addCheck(checks, flagIds[i], loweringdiff::CHECK_FLAG, flagNames[i]);
        }
        const uint xmms = m_is64 ? 16 : 8;
        for (uint i = 0; i < xmms; i++)
        {
            char name[16];
            snprintf(name, sizeof(name), "xmm%u", i);
            addCheck(checks, (i < 8) ? (IA32_REG_XMM0 + i) : (AMD64_REG_XMM8 + i - 8),
                     loweringdiff::CHECK_VECTOR, name);
        }
        if (!m_isX87Row)
            return;
        // The x87 state: the eight physical registers (80 bits), the status word (its
        // TOP and condition fields are bits of it), the control word and the tag word
        for (uint i = 0; i < 8; i++)
        {
            char name[16];
            snprintf(name, sizeof(name), "fpr%u", i);
            addCheck(checks, IA32_REG_FPR0 + i, loweringdiff::CHECK_EXTENDED, name, 80);
        }
        addCheck(checks, IA32_REG_FPU_STATUS, loweringdiff::CHECK_INTEGER, "fpu_status", 16);
        addCheck(checks, IA32_REG_FPU_CONTROL, loweringdiff::CHECK_INTEGER, "fpu_control", 16);
        addCheck(checks, IA32_REG_FPU_TAG, loweringdiff::CHECK_INTEGER, "fpu_tag", 8);
    }

    virtual const SemanticRegisterMap& registerMap() const
    {
        if (m_amd64)
            return m_amd64Layout;
        return m_layout;
    }
    virtual bool interpreterTrapIsExit() const { return true; }
    virtual bool foldedLabelAllowed() const { return true; }

private:
    // Print the native case about to run: the file, the line, the state and the text.
    // It goes through cout, as the harness does, so the two keep their order.
    void traceCase(const X86Row& data, const char* text, uint caseIndex) const
    {
        const uint state = data.m_stateOf[caseIndex];
        char values[512];
        values[0] = 0;
        if (data.m_explicit != 0)
        {
            uint index = 0;
            for (cList<cString>::iterator s = data.m_states.begin();
                 s != data.m_states.end(); s++, index++)
            {
                if (index != state)
                    continue;
                cSArray<char> ascii = (*s).getASCIIstring();
                strncpy(values, ascii.getBuffer(), sizeof(values) - 1);
                values[sizeof(values) - 1] = 0;
                for (char* p = values; *p != 0; p++)
                    if ((*p == '\n') || (*p == '\r'))
                        *p = ' ';
            }
        } else
            strcpy(values, "(random state)");
        cout << "x86-64 trace: " << m_file << " line " << (data.m_line / 64) << " state " << state
             << ": " << text << " " << values << endl;
    }

    // The address type of the guest (64 or 32 bit)
    ProcessorAddress::ProcessorAddressType addressType() const
    {
        return m_is64 ? ProcessorAddress::PROCESSOR_64 : ProcessorAddress::PROCESSOR_32;
    }

    // Decode the row's bytes at an address (one instruction of its size)
    bool decode(const X86Row& data, uint64 address, OpcodePtr& opcode) const
    {
        cBuffer bytes = data.m_bytes;
        cMemoryStream stream(bytes);
        StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
                m_type, BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(addressType(), address));
        opcode = disassembler->next();
        return (opcode.getPointer() != NULL) &&
               (opcode->getOpcodeSize() == bytes.getSize());
    }

    // Legalize and lower a copy of the block with the A64 lowering: true when the
    // lowering refuses it (the refusal text is set)
    bool lowerRefusal(const SemanticBlock& block, cString& refusal)
    {
        SemanticBlock copy(block);
        try
        {
            SemanticLegalizer legalizer(m_arch, m_refuser.target());
            legalizer.legalize(copy);
            SemanticLoweredBlock lowered;
            if (m_refuser.lower(copy, m_layout, lowered, refusal))
                return false;
        } catch (cException& exception)
        {
            refusal = cString(exception.getMessage());
        }
        return true;
    }

    // The inputs of a case in the interpreter
    static void setInputs(SemanticInterpreter& interpreter, const CaseInputs& inputs)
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

    static void addCheck(cList<loweringdiff::RegisterCheck>& checks, uint guest,
                         loweringdiff::CheckKind kind, const char* name, uint bits = 64)
    {
        loweringdiff::RegisterCheck check;
        check.m_guest = guest;
        check.m_kind = kind;
        check.m_bits = bits;
        strncpy(check.m_name, name, sizeof(check.m_name) - 1);
        check.m_name[sizeof(check.m_name) - 1] = 0;
        checks.append(check);
    }

    bool m_is64;
    bool m_native;
    // The rows of the AMD64 native backend use its registers (X86Amd64Layout)
    bool m_amd64;
    bool m_exactFma;
    bool m_trace;
    char m_file[128];
    OpcodeSubsystems::DisassemblerType m_type;
    IA32SemanticLifter m_lifter;
    ArchitectureDescriptionPtr m_arch;
    X86A64Layout m_layout;
    X86Amd64Layout m_amd64Layout;
    // The undefined flags of the row, and its exit
    uint32 m_undefined;
    // The row is an x87 row whose lowering is accepted: the x87 registers are compared
    bool m_isX87Row;
    loweringdiff::RunKind m_exit;
    // The case inputs of the row's search (the window is written by the search)
    CaseInputs m_scratch;
    // The A64 target of the refusals of the x87 rows
    A64LiftBackBackend m_refuser;
    mutable uint m_skipped;
};

// Open a corpus file of tests/: the directory of this file comes first (CMake
// compiles with absolute paths), then the working directory (Autotools)
FILE* openCorpusFile(const char* relative)
{
    char path[512];
    const char* file = __FILE__;
    // The directory of this source: __FILE__ has '/' separators or, with MSVC, '\\'
    const char* slash = strrchr(file, '/');
    const char* backslash = strrchr(file, '\\');
    if ((backslash != NULL) && ((slash == NULL) || (backslash > slash)))
        slash = backslash;
    if (slash != NULL)
    {
        const size_t directory = (size_t)(slash - file) + 1;
        if (directory + strlen(relative) + 1 <= sizeof(path))
        {
            memcpy(path, file, directory);
            strcpy(path + directory, relative);
            FILE* f = fopen(path, "r");
            if (f != NULL)
                return f;
        }
    }
    static const char* const prefixes[] = { "tests/", "" };
    for (uint i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
    {
        if (strlen(prefixes[i]) + strlen(relative) + 1 > sizeof(path))
            continue;
        strcpy(path, prefixes[i]);
        strcat(path, relative);
        FILE* f = fopen(path, "r");
        if (f != NULL)
            return f;
    }
    return NULL;
}

// Is the token the name of an x87 state register (fcw, fsw, ftw, r0..r7)
bool isX87Token(const char* token)
{
    if ((strncmp(token, "fcw=", 4) == 0) || (strncmp(token, "fsw=", 4) == 0) ||
        (strncmp(token, "ftw=", 4) == 0))
        return true;
    return (token[0] == 'r') && (token[1] >= '0') && (token[1] <= '7') && (token[2] == '=');
}

// The key of a state: its MXCSR.RC (bits 14:13) and whether it sets FTZ (bit 15)
// or DAZ (bit 6), key = 2 * RC + flush. An absent MXCSR is 0x1f80 (key 0)
uint stateKey(const cString& text)
{
    cSArray<char> ascii = text.getASCIIstring();
    const char* at = strstr(ascii.getBuffer(), "mxcsr=");
    uint64 value = 0x1f80;
    if (at != NULL)
    {
        const char* end = at + 6;
        while ((*end != 0) && (*end != ' ') && (*end != '\n') && (*end != '\r'))
            end++;
        if (!parseHex(at + 6, (size_t)(end - (at + 6)), value))
            value = 0x1f80;
    }
    const uint rc = (uint)((value >> 13) & 3);
    const uint flush = ((value & 0x8040) != 0) ? 1 : 0;
    return rc * 2 + flush;
}

// The rounding mode of a state key (MXCSR.RC: 0 nearest even, 1 toward -inf,
// 2 toward +inf, 3 toward zero)
SemanticOperation::RoundingMode roundingOf(uint key)
{
    switch (key / 2)
    {
    case 1: return SemanticOperation::ROUND_TOWARD_NEGATIVE;
    case 2: return SemanticOperation::ROUND_TOWARD_POSITIVE;
    case 3: return SemanticOperation::ROUND_TOWARD_ZERO;
    default: return SemanticOperation::ROUND_NEAREST_EVEN;
    }
}

// The bytes of a row's '@bytes:' annotation: the hex pairs which follow it, up
// to the first token which is not a hex pair (the '@state:' annotations). Returns
// false when the pairs are not well formed
bool parseGivenBytes(const char* text, cBuffer& bytes)
{
    uint8 values[16];
    uint count = 0;
    const char* q = text;
    for (;;)
    {
        while ((*q == ' ') || (*q == '\t'))
            q++;
        if (!isxdigit((unsigned char)q[0]))
            break;
        if ((count >= sizeof(values)) || !isxdigit((unsigned char)q[1]) ||
            (isxdigit((unsigned char)q[2])) || ((q[2] != 0) && !isspace((unsigned char)q[2])))
            return false;
        char pair[3] = { q[0], q[1], 0 };
        values[count++] = (uint8)strtoul(pair, NULL, 16);
        q += 2;
    }
    if (count == 0)
        return false;
    bytes = cBuffer(count);
    for (uint i = 0; i < count; i++)
        bytes[i] = values[i];
    return true;
}

// The text of the instruction which the disassembler decodes from 'bytes', and
// false when the instruction is not the length of 'bytes'
bool decodeText(OpcodeSubsystems::DisassemblerType type, const cBuffer& bytes,
                cString& text)
{
    cMemoryStream stream(bytes);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
                type, BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE));
    DefaultOpcodeDataFormatter formatter(1);
    OpcodePtr instruction = disassembler->next();
    if (instruction->getOpcodeSize() != bytes.getSize())
        return false;
    OpcodeFormatterPtr fr = disassembler->getOpcodeFormat(instruction, formatter);
    text = fr->string();
    return true;
}

// The instruction after its operand and address size prefixes ("o16 ", "a32 ")
static const char* skipSizePrefixes(const char* instruction)
{
    const char* p = instruction;
    while (((p[0] == 'o') || (p[0] == 'a')) && isdigit((unsigned char)p[1]) &&
           isdigit((unsigned char)p[2]) && (p[3] == ' '))
    {
        p += 4;
        while (*p == ' ')
            p++;
    }
    return p;
}

// Read one corpus file into rows. Returns false when the file is missing. The
// mode of the file is the last 'bits' line (64 bit when there is none)
bool readCorpus(const char* file, bool& is64, cList<X86Row>& rows, CorpusCounts& counts)
{
    FILE* f = openCorpusFile(file);
    if (f == NULL)
    {
        cout << "x86-64 corpus: cannot open " << file << endl;
        return false;
    }
    is64 = true;
    char* line = (char*)malloc(MAX_LINE);
    uint index = 0;
    while (fgets(line, MAX_LINE, f) != NULL)
    {
        index++;
        const char* p = line;
        while ((*p == ' ') || (*p == '\t'))
            p++;
        if ((*p == 0) || (*p == '\n') || (*p == ';'))
            continue;
        if (strncmp(p, "bits ", 5) == 0)
        {
            is64 = (strncmp(p + 5, "64", 2) == 0);
            continue;
        }
        // The instruction: the text before the annotation
        char instruction[256];
        size_t length = 0;
        while ((p[length] != 0) && (p[length] != ';') && (p[length] != '\n') &&
               (length < sizeof(instruction) - 1))
        {
            instruction[length] = p[length];
            length++;
        }
        while ((length > 0) && ((instruction[length - 1] == ' ') ||
                                (instruction[length - 1] == '\t') ||
                                (instruction[length - 1] == '\r')))
            length--;
        instruction[length] = 0;
        if (length == 0)
            continue;
        counts.m_lines++;
        cBuffer bytes;
        const OpcodeSubsystems::DisassemblerType type = is64 ?
                OpcodeSubsystems::DISASSEMBLER_AMD_64 : OpcodeSubsystems::DISASSEMBLER_INTEL_32;
        // A row can give its bytes (the encodings which the assembler doesn't
        // write, such as VEX). They must decode to the instruction of the row
        const char* given = strstr(p, "@bytes:");
        if (given != NULL)
        {
            cString decoded;
            if (!parseGivenBytes(given + 7, bytes) ||
                !decodeText(type, bytes, decoded) || (decoded != cString(instruction)))
            {
                cout << "TestA64LoweringX86: " << instruction << ": the bytes decode to '"
                     << decoded << "'" << endl;
                free(line);
                fclose(f);
                return false;
            }
        } else if (!assembleText(type, instruction, bytes))
        {
            counts.m_notAssembled++;
            continue;
        }
        X86Row row;
        row.m_line = index;
        strncpy(row.m_instr, instruction, sizeof(row.m_instr) - 1);
        row.m_instr[sizeof(row.m_instr) - 1] = 0;
        size_t m = 0;
        while ((instruction[m] != 0) && (instruction[m] != ' ') && (m < sizeof(row.m_mnemonic) - 1))
        {
            row.m_mnemonic[m] = instruction[m];
            m++;
        }
        row.m_mnemonic[m] = 0;
        row.m_bytes = bytes;
        // fwait changes no x87 state: it runs as an ordinary row
        row.m_atomic = (strstr(instruction, "lock ") != NULL) ||
                       (strstr(instruction, "cmpxchg") != NULL) ||
                       (strstr(instruction, "xadd") != NULL) ||
                       ((strncmp(instruction, "xchg ", 5) == 0) && (strchr(instruction, '[') != NULL));
        // The x87 test is on the mnemonic after the operand and address size prefixes
        // (o16 fnstenv is an x87 row too)
        const char* head = skipSizePrefixes(instruction);
        const size_t headLength = strcspn(head, " ");
        row.m_x87 = ((head[0] == 'f') && !((headLength == 5) && (strncmp(head, "fwait", 5) == 0))) ||
                    ((headLength == 4) && (strncmp(head, "emms", 4) == 0));
        // An mm register is an alias of the x87 state: the row is not compared
        for (size_t k = 0; instruction[k] != 0 && instruction[k + 1] != 0 && instruction[k + 2] != 0; k++)
        {
            const bool startsToken = (k == 0) || !isalpha((unsigned char)instruction[k - 1]);
            if (startsToken && (instruction[k] == 'm') && (instruction[k + 1] == 'm') &&
                (instruction[k + 2] >= '0') && (instruction[k + 2] <= '7'))
            {
                row.m_x87 = true;
                row.m_mmx = true;
            }
        }

        // The annotations: each '@state:' starts one state
        cList<cString> states;
        const char* annotation = strstr(p, "@state:");
        while (annotation != NULL)
        {
            const char* next = strstr(annotation + 7, "@state:");
            const size_t size = (next != NULL) ? (size_t)(next - (annotation + 7)) :
                                                 strlen(annotation + 7);
            char text[MAX_LINE];
            if (size >= sizeof(text))
            {
                fprintf(stderr, "TestA64LoweringX86: %s: a state is too long\n", instruction);
                break;
            }
            memcpy(text, annotation + 7, size);
            text[size] = 0;
            // The x87 tokens make the row an x87 row
            const char* token = text;
            while (*token != 0)
            {
                while ((*token == ' ') || (*token == '\t') || (*token == '\n') ||
                       (*token == '\r'))
                    token++;
                if (isX87Token(token))
                    row.m_x87 = row.m_x87State = true;
                while ((*token != 0) && (*token != ' ') && (*token != '\t'))
                    token++;
            }
            states.append(cString(text));
            annotation = next;
        }
        if (row.m_x87)
            counts.m_x87++;

        // The rows: the states grouped by their rounding mode and FTZ/DAZ (one
        // mode per lowering), each group in chunks of CASES. No state: one row of
        // random states (nearest, no flush)
        if (states.length() == 0)
        {
            X86Row chunk(row);
            chunk.m_line = index * 64;
            rows.append(chunk);
            counts.m_rows++;
            continue;
        }
        uint rowsOfLine = 0;
        for (uint key = 0; key < 8; key++)
        {
            X86Row chunk(row);
            uint inGroup = 0;
            uint position = 0;
            for (cList<cString>::iterator s = states.begin(); s != states.end(); s++, position++)
            {
                if (stateKey(*s) != key)
                    continue;
                chunk.m_states.append(*s);
                inGroup++;
                if (chunk.m_states.length() == CASES)
                {
                    chunk.m_explicit = chunk.m_states.length();
                    chunk.m_rounding = roundingOf(key);
                    chunk.m_flushes = (key & 1) != 0;
                    chunk.m_line = index * 64 + rowsOfLine++;
                    rows.append(chunk);
                    counts.m_rows++;
                    chunk = X86Row(row);
                }
            }
            if (chunk.m_states.length() != 0)
            {
                chunk.m_explicit = chunk.m_states.length();
                chunk.m_rounding = roundingOf(key);
                chunk.m_flushes = (key & 1) != 0;
                chunk.m_line = index * 64 + rowsOfLine++;
                rows.append(chunk);
                counts.m_rows++;
            }
            (void)inGroup;
        }
    }
    free(line);
    fclose(f);
    return true;
}

// The totals of the runs of the backends
struct Totals {
    Totals() : m_run(0), m_passed(0), m_skipped(0) {}
    uint m_run;
    uint m_passed;
    uint m_skipped;
};

// Run the rows of a corpus file on a backend, and print its line
void runFile(const char* file, bool is64, bool native, cList<X86Row>& rows, uint requirePassed,
             loweringdiff::LoweringBackend& backend, const char* label, Totals& totals,
             bool exactFma)
{
    static const char* const mnemonics[] = { "x86-64" };
    char rowsLabel[160];
    snprintf(rowsLabel, sizeof(rowsLabel), "x86-64 %s %s", file, label);
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestA64LoweringX86";
    config.m_rowsLabel = rowsLabel;
    config.m_unavailableLabel = rowsLabel;
    config.m_label = "x86-64";
    config.m_passedLine = "A64 lowering x86-64 corpus tests passed";
    config.m_mnemonics = mnemonics;
    config.m_mnemonicCount = 1;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;

    X86RowSource* source = new X86RowSource(is64, file, native,
                                            backend.stateRegister() == ia32dis::AMD64_REG_R15,
                                            exactFma);
    loweringdiff::LoweringSuite suite(config, *source, backend);
    if (suite.available())
    {
        backend.setModuleRelative(false);
        for (cList<X86Row>::iterator r = rows.begin(); r != rows.end(); r++)
        {
            loweringdiff::RowDesc desc;
            desc.m_text = (*r).m_instr;
            desc.m_index = 0;
            desc.m_variant = 0;
            desc.m_data = &(*r);
            backend.setDynamicRounding((*r).m_rounding);
            suite.runRow(desc);
        }
        suite.report();
        TESTS_ASSERT(suite.passedRows() >= requirePassed);
        totals.m_run += suite.runRows();
        totals.m_passed += suite.passedRows();
        totals.m_skipped += source->skipped();
    }
    delete source;
}

// The fence words of a guest access: a load (ldr X, or ldr X from [x27, Xm]) or
// a store, through the memory base x27 (the guest memory)
bool isGuestAccess(uint32 word, bool& isLoad)
{
    const uint rn = (word >> 5) & 31;
    if (rn != 27)
        return false;
    if (((word & 0xFFE00C00) == 0xF8600800) || ((word & 0xFFC00000) == 0xF9400000))
    {
        isLoad = true;
        return true;
    }
    if (((word & 0xFFE00C00) == 0xF8200800) || ((word & 0xFFC00000) == 0xF9000000))
    {
        isLoad = false;
        return true;
    }
    return false;
}

uint32 wordOf(const cBuffer& code, uint index)
{
    return (uint32)code[4 * index] | ((uint32)code[4 * index + 1] << 8) |
           ((uint32)code[4 * index + 2] << 16) | ((uint32)code[4 * index + 3] << 24);
}

} // namespace

// Instance test object
// The state buffers of the stress threads, and the counter's window
uint8 gWideStateRaw[WIDE_THREADS][WIDE_STATE_SIZE + 16];
uint8 gWideWindowRaw[WINDOW_SIZE + 16];
uint8 gWidePrimeRaw[WIDE_STATE_SIZE + 16];
uint8 gWidePrimeWindowRaw[WINDOW_SIZE + 16];

// The 16 byte aligned start of a state buffer
uint8* alignedState(uint8* raw)
{
    return (uint8*)(((size_t)raw + 15) & ~(size_t)15);
}

// The windows of the 128 bit atomic: the host address of an aligned guest address
// must be aligned too
uint8* wideWindow()
{
    return alignedState(gWideWindowRaw);
}
uint8* widePrimeWindow()
{
    return alignedState(gWidePrimeWindowRaw);
}

// The state of the counter's stress: rdi = the counter, the rest zero
void setWideState(uint8* bytes)
{
    X86A64Layout layout;
    memset(bytes, 0, WIDE_STATE_SIZE);
    const uint64 address = WIDE_COUNTER;
    memcpy(bytes + layout.getStateOffset(AMD64_REG_RDI), &address, 8);
}

struct WideStressJob {
    loweringdiff::LoweringBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
    uint64 m_retries;
};

// The increments of one thread (each one retried until its compare-exchange succeeds)
void* wideStressRoutine(void* argument)
{
    WideStressJob& job = *static_cast<WideStressJob*>(argument);
    X86A64Layout layout;
    uint8* bytes = alignedState(gWideStateRaw[job.m_index]);
    setWideState(bytes);
    const uint offsetRax = layout.getStateOffset(AMD64_REG_RAX);
    const uint offsetRdx = layout.getStateOffset(AMD64_REG_RDX);
    const uint offsetRbx = layout.getStateOffset(AMD64_REG_RBX);
    const uint offsetRcx = layout.getStateOffset(AMD64_REG_RCX);
    loweringdiff::RowMemory memory(wideWindow(), WINDOW_SIZE, 0);
    for (uint i = 0; i < WIDE_INCREMENTS; i++)
    {
        for (;;)
        {
            uint64 lo, hi;
            memcpy(&lo, bytes + offsetRax, 8);
            memcpy(&hi, bytes + offsetRdx, 8);
            const uint64 nextLo = lo + 1;
            const uint64 nextHi = (nextLo == 0) ? hi + 1 : hi;
            memcpy(bytes + offsetRbx, &nextLo, 8);
            memcpy(bytes + offsetRcx, &nextHi, 8);
            job.m_backend->run(*job.m_code, bytes, memory);
            // Equal: rdx:rax is unchanged (the store happened). Else it holds the counter
            uint64 newLo, newHi;
            memcpy(&newLo, bytes + offsetRax, 8);
            memcpy(&newHi, bytes + offsetRdx, 8);
            if ((newLo == lo) && (newHi == hi))
                break;
            job.m_retries++;
        }
    }
    return NULL;
}

class TestObjectTestA64LoweringX86 : public cTestObject {
public:
    // The A64 side of the VEX fused multiply-add, on the exact words. The lowering of
    // vfmadd231ss / sd is one FMADD (Arm ARM, C4.1.6 data processing, 3 source
    // floating point: 0x1F000000 | ftype << 22 | Rm << 16 | Ra << 10 | Rn << 5 | Rd)
    // over v0 = v0 * v1 + v2, the registers the lowering loads its operands into.
    // The packed form is one FMADD per lane. The expected words are the encodings
    // written out here, not the output of the A64 emitter
    void checkFusedWords()
    {
        static const uint8 scalarSingle[] = { 0xC4, 0xE2, 0x69, 0xB9, 0xCB };
        static const uint8 scalarDouble[] = { 0xC4, 0xE2, 0xE9, 0xB9, 0xCB };
        static const uint8 packedSingle[] = { 0xC4, 0xE2, 0x69, 0xB8, 0xCB };
        expectFusedWords("vfmadd231ss", scalarSingle, sizeof(scalarSingle), 0x1F010800u, 1);
        expectFusedWords("vfmadd231sd", scalarDouble, sizeof(scalarDouble), 0x1F410800u, 1);
        expectFusedWords("vfmadd231ps", packedSingle, sizeof(packedSingle), 0x1F010800u, 4);
    }

    void expectFusedWords(const char* name, const uint8* bytes, uint size,
                          uint32 expectedWord, uint expectedCount)
    {
        cBuffer code(size);
        for (uint i = 0; i < size; i++)
            code[i] = bytes[i];
        cMemoryStream stream(code);
        StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
                OpcodeSubsystems::DISASSEMBLER_AMD_64,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(ProcessorAddress::PROCESSOR_64, ROW_ADDRESS));
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        OpcodePtr opcode = disassembler->next();
        TESTS_ASSERT(opcode.getPointer() != NULL);
        TESTS_ASSERT(opcode->getOpcodeSize() == size);
        TESTS_ASSERT(lifter.lift(opcode, block));
        loweringdiff::A64LiftBackBackend backend;
        SemanticLegalizer legalizer(lifter.getArchitecture(), backend.target());
        legalizer.legalize(block);
        X86A64Layout layout;
        SemanticLoweredBlock lowered;
        cString refusal;
        TESTS_ASSERT(backend.lower(block, layout, lowered, refusal));

        // The 3 source scalar floating point words (bits 31..24 = 0x1F): the fused
        // ones. Each must be the expected word
        const uint words = lowered.m_code.getSize() / 4;
        uint fused = 0;
        uint exact = 0;
        for (uint i = 0; i < words; i++)
        {
            const uint32 word = wordOf(lowered.m_code, i);
            if ((word & 0xFF000000u) != 0x1F000000u)
                continue;
            fused++;
            if (word == expectedWord)
                exact++;
        }
        TESTS_ASSERT(fused == expectedCount);
        TESTS_ASSERT(exact == expectedCount);
        cout << "x86-64 " << name << " a64 fused words: " << exact
             << " exact (the FMADD encoding)" << endl;
    }

    // The structural TSO check: the loads of guest memory are followed by a
    // dmb ishld, the stores are preceded by a dmb ishst (the legalizer's fences)
    void checkFences()
    {
        const char* const text = "mov rax, [rbx]\nmov [rcx], rax\nmov rdx, [rsi]\n";
        cBuffer code;
        TESTS_ASSERT(assembleText(OpcodeSubsystems::DISASSEMBLER_AMD_64, text, code));
        cMemoryStream stream(code);
        StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
                OpcodeSubsystems::DISASSEMBLER_AMD_64,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(ProcessorAddress::PROCESSOR_64, ROW_ADDRESS));
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        for (uint i = 0; i < 3; i++)
        {
            OpcodePtr opcode = disassembler->next();
            TESTS_ASSERT(opcode.getPointer() != NULL);
            TESTS_ASSERT(lifter.lift(opcode, block));
        }
        loweringdiff::A64LiftBackBackend backend;
        SemanticLegalizer legalizer(lifter.getArchitecture(), backend.target());
        legalizer.legalize(block);

        X86A64Layout layout;
        SemanticLoweredBlock lowered;
        cString refusal;
        TESTS_ASSERT(backend.lower(block, layout, lowered, refusal));

        // The guest accesses in program order: load, store, load. A load is
        // followed by a dmb ishld before the next guest access (the loaded value
        // goes to the state first), a store is preceded by a dmb ishst after the
        // previous guest access
        const uint words = lowered.m_code.getSize() / 4;
        uint access[8];
        bool isLoadAt[8];
        uint accesses = 0;
        for (uint i = 0; i < words; i++)
        {
            bool isLoad = false;
            if (!isGuestAccess(wordOf(lowered.m_code, i), isLoad))
                continue;
            TESTS_ASSERT(accesses < 8);
            access[accesses] = i;
            isLoadAt[accesses] = isLoad;
            accesses++;
        }
        TESTS_ASSERT(accesses == 3);
        const bool expected[] = { true, false, true };
        uint fenced = 0;
        for (uint k = 0; k < accesses; k++)
        {
            TESTS_ASSERT(isLoadAt[k] == expected[k]);
            const uint from = isLoadAt[k] ? access[k] + 1 : (k == 0 ? 0 : access[k - 1] + 1);
            const uint to = isLoadAt[k] ? ((k + 1 < accesses) ? access[k + 1] : words) : access[k];
            const uint32 fence = isLoadAt[k] ? DMB_ISHLD : DMB_ISHST;
            bool found = false;
            for (uint i = from; i < to && !found; i++)
                found = (wordOf(lowered.m_code, i) == fence);
            TESTS_ASSERT(found);
            fenced++;
        }
        cout << "x86-64 TSO fences: 2 loads and 1 store, " << fenced << " fenced, " << words
             << " words checked" << endl;

        // A load of an 80 bit float lowers (the 10 byte move and the ST(0) push); the
        // rows that need the arithmetic are refused with their reasons (see the x87 tests)
        const char* const x87 = "fld tword [rbx]";
        cBuffer x87Bytes;
        TESTS_ASSERT(assembleText(OpcodeSubsystems::DISASSEMBLER_AMD_64, x87, x87Bytes));
        cMemoryStream x87Stream(x87Bytes);
        StreamDisassemblerPtr x87Disassembler = StreamDisassemblerFactory::disassemble(
                OpcodeSubsystems::DISASSEMBLER_AMD_64,
                BasicInputPtr(&x87Stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(ProcessorAddress::PROCESSOR_64, ROW_ADDRESS));
        SemanticBlock x87Block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        OpcodePtr x87Opcode = x87Disassembler->next();
        TESTS_ASSERT(x87Opcode.getPointer() != NULL);
        TESTS_ASSERT(lifter.lift(x87Opcode, x87Block));
        SemanticLegalizer x87Legalizer(lifter.getArchitecture(), backend.target());
        SemanticLoweredBlock x87Lowered;
        cString x87Refusal;
        bool accepted = false;
        try
        {
            x87Legalizer.legalize(x87Block);
            accepted = backend.lower(x87Block, layout, x87Lowered, x87Refusal);
        } catch (cException& exception)
        {
            x87Refusal = cString(exception.getMessage());
        }
        TESTS_ASSERT(accepted);
        TESTS_ASSERT(x87Lowered.m_code.getSize() != 0);
        cout << "x86-64 fld tword lowered: " << x87Lowered.m_code.getSize() << " bytes" << endl;
    }

    // The counter stress of the lowered 'lock cmpxchg16b [rdi]' on the host threads, with
    // the features of the lowering (the native backend only; SKIP elsewhere)
    void runWideStress(bool lse, uint& failures)
    {
        const char* label = lse ? "a64 native (LSE)" : "a64 native (LL/SC)";
        loweringdiff::A64NativeBackend backend;
        cString whyNot;
        if (!backend.available(whyNot))
        {
            cSArray<char> why = whyNot.getASCIIstring();
            cout << "x86-64 cmpxchg16b stress " << label << ": " << why.getBuffer() << endl;
            return;
        }
        if (lse && !cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
        {
            cout << "x86-64 cmpxchg16b stress " << label << ": SKIP: the host has no FEAT_LSE" << endl;
            return;
        }
        ArmFeatureSet features;
        if (lse)
            features.add(ArmFeatures::FEAT_LSE);
        backend.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        backend.setFeatures(features);
        backend.setModuleRelative(false);

        // The block: the lifted 'lock cmpxchg16b [rdi]', legalized for the target
        static const uint8 code[] = { 0xF0, 0x48, 0x0F, 0xC7, 0x0F };
        cBuffer bytes(sizeof(code));
        for (uint i = 0; i < sizeof(code); i++)
            bytes[i] = code[i];
        cMemoryStream stream(bytes);
        StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
                OpcodeSubsystems::DISASSEMBLER_AMD_64,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(ProcessorAddress::PROCESSOR_64, ROW_ADDRESS));
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(lifter.lift(disassembler->next(), block));
        SemanticLegalizer legalizer(lifter.getArchitecture(), backend.target());
        legalizer.legalize(block);
        X86A64Layout layout;
        SemanticLoweredBlock lowered;
        cString refusal;
        if (!backend.lower(block, layout, lowered, refusal))
        {
            cout << "x86-64 cmpxchg16b stress " << label << ": the lowering refuses: "
                 << refusal.getASCIIstring().getBuffer() << endl;
            failures++;
            return;
        }

        // The code is run once on this thread first, so it is linked before the threads
        uint8* prime = alignedState(gWidePrimeRaw);
        setWideState(prime);
        memset(widePrimeWindow(), 0, WINDOW_SIZE);
        loweringdiff::RowMemory primeMemory(widePrimeWindow(), WINDOW_SIZE, 0);
        backend.run(lowered, prime, primeMemory);

        memset(wideWindow(), 0, WINDOW_SIZE);
        WideStressJob jobs[WIDE_THREADS];
        cThread threads[WIDE_THREADS];
        for (uint i = 0; i < WIDE_THREADS; i++)
        {
            jobs[i].m_backend = &backend;
            jobs[i].m_code = &lowered;
            jobs[i].m_index = i;
            jobs[i].m_retries = 0;
            threads[i].execute(wideStressRoutine, &jobs[i]);
        }
        uint64 retries = 0;
        for (uint i = 0; i < WIDE_THREADS; i++)
        {
            threads[i].wait();
            retries += jobs[i].m_retries;
        }
        uint64 low = 0, high = 0;
        memcpy(&low, wideWindow() + WIDE_COUNTER, 8);
        memcpy(&high, wideWindow() + WIDE_COUNTER + 8, 8);
        const uint64 expected = (uint64)WIDE_THREADS * WIDE_INCREMENTS;
        cout << "x86-64 cmpxchg16b stress " << label << ": " << WIDE_THREADS << " threads, "
             << WIDE_INCREMENTS << " increments each: counter " << low << " high " << high
             << ", expected " << expected << ", retries " << retries << endl;
        if ((low != expected) || (high != 0))
        {
            fprintf(stderr, "TestA64LoweringX86: the 128 bit counter is %llu:%llu, not %llu:0\n",
                    (unsigned long long)high, (unsigned long long)low, (unsigned long long)expected);
            failures++;
        }
    }

    // The corpus files with the features of the lowering: LL/SC, and LSE where the host has it
    void runFeatureFiles(uint& failures)
    {
        for (uint i = 0; i < sizeof(kFeaturePins) / sizeof(kFeaturePins[0]); i++)
        {
            const CorpusPin& pin = kFeaturePins[i];
            const char* file = strrchr(pin.m_file, '/') + 1;
            cList<X86Row> rows;
            CorpusCounts counts;
            bool is64 = true;
            TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
            cout << "x86-64 " << file << " corpus: " << counts.m_lines << " lines, "
                 << counts.m_rows << " rows, " << counts.m_notAssembled
                 << " not assembled (not rows)" << endl;
            for (uint mode = 0; mode < 2; mode++)
            {
                const bool lse = (mode == 1);
                ArmFeatureSet features;
                if (lse)
                    features.add(ArmFeatures::FEAT_LSE);
                const char* native = lse ? "a64 native (LSE)" : "a64 native (LL/SC)";
                const char* liftBack = lse ? "a64 lift-back (LSE)" : "a64 lift-back (LL/SC)";
                Totals nativeTotals;
                Totals liftBackTotals;
                if (lse && !cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
                {
                    cout << "x86-64 " << file << " " << native
                         << ": 0 run, 0 failed, 0 skipped (SKIP: the host has no FEAT_LSE)" << endl;
                } else
                {
                    loweringdiff::A64NativeBackend nativeBackend;
                    nativeBackend.setFeatures(features);
                    runFile(file, is64, true, rows, pin.m_requireNative, nativeBackend,
                            native, nativeTotals, false);
                    failures += nativeTotals.m_run - nativeTotals.m_passed;
                }
                loweringdiff::A64LiftBackBackend liftBackBackend;
                liftBackBackend.setFeatures(features);
                runFile(file, is64, false, rows, pin.m_requireLiftBack, liftBackBackend,
                        liftBack, liftBackTotals, false);
                failures += liftBackTotals.m_run - liftBackTotals.m_passed;
            }
        }
    }

    // The x86 NaN policy of the corpora on the native host, with the software policy
    // (no FEAT_AFP) and with FEAT_AFP (the hardware default NaN). FEAT_AFP runs only where
    // the processor implements FPCR.AH; elsewhere it says SKIP (the bit is ignored there)
    void runNanPolicyNative(uint& failures)
    {
        const bool hasAfp = cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_AFP);
        for (uint mode = 0; mode < 2; mode++)
        {
            const bool withAfp = (mode == 1);
            const char* label = withAfp ? "a64 native (FEAT_AFP)" : "a64 native (software NaN)";
            if (withAfp && !hasAfp)
            {
                cout << "x86-64 NaN policy " << label << ": 0 run, 0 failed, 0 skipped "
                     << "(SKIP: the host has no FEAT_AFP)" << endl;
                continue;
            }
            ArmFeatureSet features;
            if (withAfp)
                features.add(ArmFeatures::FEAT_AFP);
            Totals totals;
            for (uint i = 0; i < sizeof(kPins) / sizeof(kPins[0]); i++)
            {
                const CorpusPin& pin = kPins[i];
                const char* file = strrchr(pin.m_file, '/') + 1;
                cList<X86Row> rows;
                CorpusCounts counts;
                bool is64 = true;
                TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
                loweringdiff::A64NativeBackend backend;
                backend.setFeatures(features);
                runFile(file, is64, true, rows, pin.m_requireNative, backend, label, totals,
                        withAfp);
            }
            failures += totals.m_run - totals.m_passed;
        }
    }

    virtual void test()
    {
        checkFences();
        checkFusedWords();
        uint featureFailures = 0;
        runFeatureFiles(featureFailures);
        runNanPolicyNative(featureFailures);
        runWideStress(false, featureFailures);
        runWideStress(true, featureFailures);
        TESTS_ASSERT(featureFailures == 0);

        Totals nativeTotals;
        Totals liftBackTotals;
        uint refusedX87 = 0;
        uint notAssembled = 0;
        for (uint i = 0; i < sizeof(kPins) / sizeof(kPins[0]); i++)
        {
            const CorpusPin& pin = kPins[i];
            const char* file = strrchr(pin.m_file, '/') + 1;
            cList<X86Row> rows;
            CorpusCounts counts;
            bool is64 = true;
            TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
            cout << "x86-64 " << file << " corpus: " << counts.m_lines << " lines, "
                 << counts.m_rows << " rows, " << counts.m_notAssembled
                 << " not assembled (not rows), " << counts.m_x87 << " x87 rows" << endl;
            refusedX87 += counts.m_x87;
            notAssembled += counts.m_notAssembled;

            loweringdiff::A64NativeBackend native;
            runFile(file, is64, true, rows, pin.m_requireNative, native,
                    "a64 native", nativeTotals, false);
            loweringdiff::A64LiftBackBackend liftBack;
            runFile(file, is64, false, rows, pin.m_requireLiftBack, liftBack,
                    "a64 lift-back", liftBackTotals, false);
            // The same rows with the temporaries of the whole pool in host registers
            native.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
            runFile(file, is64, true, rows, pin.m_requireNative, native,
                    "a64 native (temporary pool)", nativeTotals, false);
            native.setTemporaryRegisters(0);
            liftBack.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
            runFile(file, is64, false, rows, pin.m_requireLiftBack, liftBack,
                    "a64 lift-back (temporary pool)", liftBackTotals, false);
            liftBack.setTemporaryRegisters(0);
        }
        // The x87 corpora (IA-32, 16 and 32 bit): the lift-back run of every row. The 80-bit
        // arithmetic is an instruction exit (not dispatched here), so the pins are the rows run
        Totals x87Totals;
        for (uint i = 0; i < sizeof(kX87Pins) / sizeof(kX87Pins[0]); i++)
        {
            const CorpusPin& pin = kX87Pins[i];
            const char* file = strrchr(pin.m_file, '/') + 1;
            cList<X86Row> rows;
            CorpusCounts counts;
            bool is64 = true;
            TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
            cout << "x86 " << file << " corpus: " << counts.m_lines << " lines, "
                 << counts.m_rows << " rows, " << counts.m_x87 << " x87 rows" << endl;
            loweringdiff::A64LiftBackBackend liftBack;
            runFile(file, is64, false, rows, pin.m_requireLiftBack, liftBack,
                    "a64 lift-back (x87)", x87Totals, false);
        }
        // The AMD64 lowering of the VEX fused multiply-add rows
        Totals amd64Totals;
        for (uint i = 0; i < sizeof(kAmd64Pins) / sizeof(kAmd64Pins[0]); i++)
        {
            const CorpusPin& pin = kAmd64Pins[i];
            const char* file = strrchr(pin.m_file, '/') + 1;
            cList<X86Row> rows;
            CorpusCounts counts;
            bool is64 = true;
            TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
            loweringdiff::Amd64NativeBackend amd64;
            runFile(file, is64, true, rows, pin.m_requireNative, amd64,
                    "amd64 native", amd64Totals, true);
        }
        // The single thread pass (lift-back only: the native backend is not the subject)
        Totals singleThreadTotals;
        for (uint i = 0; i < sizeof(kSingleThreadPins) / sizeof(kSingleThreadPins[0]); i++)
        {
            const CorpusPin& pin = kSingleThreadPins[i];
            const char* file = strrchr(pin.m_file, '/') + 1;
            cList<X86Row> rows;
            CorpusCounts counts;
            bool is64 = true;
            TESTS_ASSERT(readCorpus(pin.m_file, is64, rows, counts));
            loweringdiff::A64LiftBackBackend liftBack;
            liftBack.setSingleThreadedGuest(true);
            runFile(file, is64, false, rows, pin.m_requireLiftBack, liftBack,
                    "a64 lift-back (single thread)", singleThreadTotals, false);
        }
        cout << "x86-64 corpus summary: lift-back " << liftBackTotals.m_run << " run, "
             << (liftBackTotals.m_run - liftBackTotals.m_passed) << " failed, "
             << liftBackTotals.m_skipped << " skipped (x87 rows " << refusedX87 << ", "
             << notAssembled << " lines not assembled); native " << nativeTotals.m_run
             << " run" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringX86 g_globalTestA64LoweringX86;
