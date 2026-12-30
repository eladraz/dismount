/*
 * TestA64LoweringAtomicsRiscv.cpp
 *
 * The RV64A atomic sequences and the lr/sc stress of the A64 lowering (the A64
 * counterpart of the rv64-atomics tests of TestSemanticLoweringRiscv.cpp).
 *
 * The sequences are the ones of the AMD64 suite (lr/sc with and without the
 * acquire and release bits, sc without lr, a store of another thread between
 * lr and sc, the ABA store, a second lr), with the directed case and the random
 * cases of each. Each case runs through the SemanticInterpreter (the oracle) and
 * through the lowered code of the backend, and the registers, the reservation
 * and the guest window must match. The backends:
 *   - "a64 native (LL/SC)" and "a64 native (LSE)": the lowered code runs on the
 *     host (arm64 Linux and Apple). LSE only where the host reports
 *     ARM64_ATOMICS. Elsewhere the native runs print a SKIP line;
 *   - "a64 lift-back (LL/SC)" and "a64 lift-back (LSE)": the words of the lowered
 *     code are lifted by the A64 lifter and interpreted (every host).
 *
 * The amo sequences ("rv64 amo" lines) are one amo read-modify-write each: the
 * nine operations amoadd, amoswap, amoxor, amoand, amoor, amomin, amomax,
 * amominu and amomaxu, of the word and the doubleword, with no ordering bit, aq,
 * rl and aqrl (72 sequences). The lifter maps them to OP_ATOMIC_RMW (and
 * OP_ATOMIC_EXCHANGE for amoswap), so the LSE runs execute the single
 * instructions (ldadd, ldclr, ldset, ldeor, ldsmin, ldsmax, ldumin, ldumax, swp)
 * and the LL/SC runs execute the loops. Each directed case has the result the
 * specification gives (the old value, and the new value in memory).
 *
 * The stress runs STRESS_THREADS host threads, each doing STRESS_INCREMENTS
 * increments of one word through the lowered lr/sc retry block (an attempt run
 * again until its sc succeeds), and then the same number of amoadd.w and
 * amoadd.d increments of a shared word (one attempt each). The final value must
 * be the exact sum. Native only, in both modes.
 *
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/os/atomic.h"
#include "xStl/os/processorFeatures.h"
#include "xStl/os/thread.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringDifferential.h"
#include "LoweringRowsRiscv.h"

using namespace riscvdis;

namespace {

using loweringdiff::CASES_PER_ROW;
using loweringdiff::STATE_BUFFER_SIZE;
using loweringdiff::STATE_CLEAR_SIZE;
using loweringdiff::riscvrows::WINDOW_BASE;
using loweringdiff::riscvrows::WINDOW_SIZE;
using loweringdiff::riscvrows::WINDOW_DEFAULT_BASE;
using loweringdiff::riscvrows::ROW_ADDRESS;
using loweringdiff::riscvrows::EDGE_VALUES;
using loweringdiff::riscvrows::EDGE_COUNT;
using loweringdiff::riscvrows::REG_T0;
using loweringdiff::riscvrows::REG_T1;
using loweringdiff::riscvrows::REG_T2;
using loweringdiff::riscvrows::REG_A0;
using loweringdiff::riscvrows::REG_A1;
using loweringdiff::riscvrows::REG_A2;
using loweringdiff::riscvrows::REG_A3;

loweringdiff::EdgeRandom gRandom(EDGE_VALUES, EDGE_COUNT);

// a0 is the first word (A), a3 the second (B), a1 the value of an sc, a2 the
// value of a store between an lr and an sc (another thread)
const uint64 ATOMIC_A = WINDOW_DEFAULT_BASE;
const uint64 ATOMIC_B = WINDOW_DEFAULT_BASE + 0x100;
const uint64 ATOMIC_MEMORY_A = 0x1111111111111111ULL;
const uint64 ATOMIC_MEMORY_B = 0x4444444444444444ULL;
const uint64 ATOMIC_VALUE = 0x2222222222222222ULL;
const uint64 ATOMIC_OTHER = 0x3333333333333333ULL;
const uint64 RANDOM_SIZES[3] = { 0, 4, 8 };
const uint SEQUENCE_WORDS = 4;
const uint INCREMENT_WORD = 13;
const uint INCREMENT_DOUBLE_WORD = 14;
// The inputs and the outputs of one attempt: the integer registers, the
// reservation (address, size, loaded value) and the window
struct AtomicState
{
    uint64 m_x[32];
    uint64 m_reservation[3];
    uint8 m_window[WINDOW_SIZE];
};

// The encodings of the A extension (funct5, aq, rl, width), addi and the
// stores of a word and a doubleword (offset 0)
uint32 encodeAmo(uint funct5, bool word, bool aq, bool rl, uint rs2, uint rs1,
                 uint rd)
{
    return (funct5 << 27) | ((uint32)(aq ? 1 : 0) << 26) |
           ((uint32)(rl ? 1 : 0) << 25) | (rs2 << 20) | (rs1 << 15) |
           ((word ? 2u : 3u) << 12) | (rd << 7) | 0x2F;
}
uint32 encodeLr(bool word, bool aq, bool rl, uint rd, uint rs1)
{
    return encodeAmo(2, word, aq, rl, 0, rs1, rd);
}
uint32 encodeSc(bool word, bool aq, bool rl, uint rd, uint rs2, uint rs1)
{
    return encodeAmo(3, word, aq, rl, rs2, rs1, rd);
}
uint32 encodeAddi(uint rd, uint rs1, int imm)
{
    return (((uint32)imm & 0xFFF) << 20) | (rs1 << 15) | (rd << 7) | 0x13;
}
uint32 encodeStore(bool word, uint rs2, uint rs1)
{
    return (rs2 << 20) | (rs1 << 15) | ((word ? 2u : 3u) << 12) | 0x23;
}
// The words of sequence s; the sequences are described in SEQUENCE_NAMES
uint buildSequence(uint s, uint32* w)
{
    switch (s)
    {
    case 0:  // lr.w; sc.w
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 2;
    case 1:  // lr.d; sc.d
        w[0] = encodeLr(false, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(false, false, false, REG_T1, REG_A1, REG_A0);
        return 2;
    case 2:  // lr.w; sw (another thread); sc.w
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeStore(true, REG_A2, REG_A0);
        w[2] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 3;
    case 3:  // lr.d; sd (another thread); sc.d
        w[0] = encodeLr(false, false, false, REG_T0, REG_A0);
        w[1] = encodeStore(false, REG_A2, REG_A0);
        w[2] = encodeSc(false, false, false, REG_T1, REG_A1, REG_A0);
        return 3;
    case 4:  // sc.w without an lr
        w[0] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 1;
    case 5:  // lr.w at a0; sc.w at a3
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A3);
        return 2;
    case 6:  // lr.w; sc.d
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(false, false, false, REG_T1, REG_A1, REG_A0);
        return 2;
    case 7:  // lr.d; sc.w
        w[0] = encodeLr(false, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 2;
    case 8:  // lr.w.aq; addi; sc.w.rl
        w[0] = encodeLr(true, true, false, REG_T0, REG_A0);
        w[1] = encodeAddi(REG_T0, REG_T0, 1);
        w[2] = encodeSc(true, false, true, REG_T1, REG_T0, REG_A0);
        return 3;
    case 9:  // lr.d.aqrl; sc.d.aqrl
        w[0] = encodeLr(false, true, true, REG_T0, REG_A0);
        w[1] = encodeSc(false, true, true, REG_T1, REG_A1, REG_A0);
        return 2;
    case 10: // lr.w; sc.w; sc.w (the first sc ended the reservation)
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        w[2] = encodeSc(true, false, false, REG_T2, REG_A1, REG_A0);
        return 3;
    case 11: // lr.w at a0; lr.w at a3 (the last lr wins); sc.w at a0
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeLr(true, false, false, REG_T2, REG_A3);
        w[2] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 3;
    case 12: // lr.w; sw other; sw the loaded value back (ABA); sc.w
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeStore(true, REG_A2, REG_A0);
        w[2] = encodeStore(true, REG_T0, REG_A0);
        w[3] = encodeSc(true, false, false, REG_T1, REG_A1, REG_A0);
        return 4;
    case INCREMENT_WORD:  // lr.w; addi; sc.w
        w[0] = encodeLr(true, false, false, REG_T0, REG_A0);
        w[1] = encodeAddi(REG_T0, REG_T0, 1);
        w[2] = encodeSc(true, false, false, REG_T1, REG_T0, REG_A0);
        return 3;
    default: // lr.d; addi; sc.d
        w[0] = encodeLr(false, false, false, REG_T0, REG_A0);
        w[1] = encodeAddi(REG_T0, REG_T0, 1);
        w[2] = encodeSc(false, false, false, REG_T1, REG_T0, REG_A0);
        return 3;
    }
}
const char* const SEQUENCE_NAMES[] = {
    "lr.w; sc.w", "lr.d; sc.d", "lr.w; sw; sc.w", "lr.d; sd; sc.d",
    "sc.w without lr", "lr.w; sc.w to another address", "lr.w; sc.d",
    "lr.d; sc.w", "lr.w.aq; addi; sc.w.rl", "lr.d.aqrl; sc.d.aqrl",
    "lr.w; sc.w; sc.w", "lr.w; lr.w other; sc.w", "lr.w; sw; sw loaded; sc.w",
    "lr.w; addi; sc.w", "lr.d; addi; sc.d" };

// The amo read-modify-write instructions: the funct5 of the encoding, the name,
// and the new value in memory of the directed inputs (the old value is
// 0x1111111111111111 and the operand 0x2222222222222222, both at the width)
struct AmoOperation {
    uint m_funct5;
    const char* m_name;
    uint64 m_new;
};
const AmoOperation AMO_OPERATIONS[] = {
    { 0, "amoadd", 0x3333333333333333ULL },
    { 1, "amoswap", 0x2222222222222222ULL },
    { 4, "amoxor", 0x3333333333333333ULL },
    { 12, "amoand", 0x0000000000000000ULL },
    { 8, "amoor", 0x3333333333333333ULL },
    { 16, "amomin", 0x1111111111111111ULL },
    { 20, "amomax", 0x2222222222222222ULL },
    { 24, "amominu", 0x1111111111111111ULL },
    { 28, "amomaxu", 0x2222222222222222ULL }
};
const uint AMO_OPERATION_COUNT = sizeof(AMO_OPERATIONS) / sizeof(AMO_OPERATIONS[0]);
// The ordering suffixes: bit 0 is aq, bit 1 is rl
const char* const AMO_SUFFIXES[] = { "", ".aq", ".rl", ".aqrl" };
const uint AMO_SUFFIX_COUNT = sizeof(AMO_SUFFIXES) / sizeof(AMO_SUFFIXES[0]);
// The sequences: the operation, then the width (word, doubleword), then the suffix
const uint AMO_COUNT = AMO_OPERATION_COUNT * 2 * AMO_SUFFIX_COUNT;
// The stress operand of the amoadd: a1 = 1 (the lr/sc increments do not read a1)
const uint64 STRESS_OPERAND = 1;

// The fields of an amo sequence index
uint amoSuffix(uint index) { return index % AMO_SUFFIX_COUNT; }
bool amoIsWord(uint index) { return ((index / AMO_SUFFIX_COUNT) % 2) == 0; }
uint amoOperation(uint index) { return index / (AMO_SUFFIX_COUNT * 2); }

// The one-word sequence of an amo index: rd = t0 (the old value), rs1 = a0 (the
// address), rs2 = a1 (the operand)
uint buildAmoSequence(uint index, uint32* w)
{
    const uint suffix = amoSuffix(index);
    w[0] = encodeAmo(AMO_OPERATIONS[amoOperation(index)].m_funct5, amoIsWord(index),
                     (suffix & 1) != 0, (suffix & 2) != 0, REG_A1, REG_A0, REG_T0);
    return 1;
}

// The name of an amo index, as in the assembler: "amoadd.w.aqrl"
void amoSequenceName(uint index, char* name, uint size)
{
    snprintf(name, size, "%s.%s%s", AMO_OPERATIONS[amoOperation(index)].m_name,
             amoIsWord(index) ? "w" : "d", AMO_SUFFIXES[amoSuffix(index)]);
}

uint64 windowWord(const uint8* window, uint64 address, uint size)
{
    uint64 value = 0;
    memcpy(&value, window + (address - WINDOW_BASE), size);
    return value;
}

// The directed case of an amo: the old value is returned (zero extended from the
// width, which is positive here), and memory holds the new value at the width
bool checkAmoDirected(uint index, const AtomicState& out, const char* name)
{
    const uint bytes = amoIsWord(index) ? 4 : 8;
    const uint64 oldValue = (bytes == 4) ? 0x11111111ULL : ATOMIC_MEMORY_A;
    uint64 expected = AMO_OPERATIONS[amoOperation(index)].m_new;
    if (bytes == 4)
        expected &= 0xFFFFFFFFULL;
    const bool ok = (out.m_x[REG_T0] == oldValue) &&
                    (windowWord(out.m_window, ATOMIC_A, bytes) == expected);
    if (!ok)
        fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the directed case gives "
                "the wrong result (old value %llx)\n", name,
                (unsigned long long)out.m_x[REG_T0]);
    return ok;
}
// The directed inputs: a0 = A, a3 = B, a1 = the sc value, a2 = the other
// value, the words at A and B, and no reservation
void setDirected(AtomicState& in)
{
    memset(&in, 0, sizeof(in));
    in.m_x[REG_A0] = ATOMIC_A;
    in.m_x[REG_A1] = ATOMIC_VALUE;
    in.m_x[REG_A2] = ATOMIC_OTHER;
    in.m_x[REG_A3] = ATOMIC_B;
    memcpy(in.m_window + (ATOMIC_A - WINDOW_BASE), &ATOMIC_MEMORY_A, 8);
    memcpy(in.m_window + (ATOMIC_B - WINDOW_BASE), &ATOMIC_MEMORY_B, 8);
}
// A random case: random registers and memory, the addresses A or B, a random
// reservation (none, another address or size, or a value that memory may hold)
void makeRandom(AtomicState& in, uint c)
{
    for (uint i = 1; i < 32; i++)
        in.m_x[i] = gRandom.word();
    in.m_x[REG_A0] = (gRandom.word() & 1) ? ATOMIC_A : ATOMIC_B;
    in.m_x[REG_A3] = (gRandom.word() & 1) ? ATOMIC_A : ATOMIC_B;
    if (c & 1)
        in.m_x[REG_A2] = ATOMIC_MEMORY_A;
    for (uint i = 0; i < WINDOW_SIZE; i++)
        in.m_window[i] = (uint8)gRandom.word();
    in.m_reservation[0] = (gRandom.word() & 1) ? ATOMIC_A : ATOMIC_B;
    if (gRandom.word() % 4 == 0)
        in.m_reservation[0] = gRandom.word() & 0xFFFF;
    in.m_reservation[1] = RANDOM_SIZES[gRandom.word() % 3];
    in.m_reservation[2] = (gRandom.word() & 1) ? ATOMIC_MEMORY_A : gRandom.word();
}
// The results the specification gives for the directed inputs of sequence s
bool checkDirected(uint s, const AtomicState& out, const char* name)
{
    const uint64* x = out.m_x;
    const uint8* w = out.m_window;
    bool ok = false;
    switch (s)
    {
    case 0:  ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 4) == 0x22222222; break;
    case 1:  ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 8) == ATOMIC_VALUE; break;
    case 2:  ok = x[REG_T1] == 1 && windowWord(w, ATOMIC_A, 4) == 0x33333333; break;
    case 3:  ok = x[REG_T1] == 1 && windowWord(w, ATOMIC_A, 8) == ATOMIC_OTHER; break;
    case 4:
    case 6:
    case 7:
    case 11:
        ok = x[REG_T1] == 1 && windowWord(w, ATOMIC_A, 8) == ATOMIC_MEMORY_A; break;
    case 5:
        ok = x[REG_T1] == 1 && windowWord(w, ATOMIC_A, 8) == ATOMIC_MEMORY_A &&
             windowWord(w, ATOMIC_B, 8) == ATOMIC_MEMORY_B; break;
    case 8:  ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 4) == 0x11111112; break;
    case 9:  ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 8) == ATOMIC_VALUE; break;
    case 10: ok = x[REG_T1] == 0 && x[REG_T2] == 1 &&
                  windowWord(w, ATOMIC_A, 4) == 0x22222222; break;
    case 12: ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 4) == 0x22222222; break;
    case INCREMENT_WORD:
        ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 4) == 0x11111112; break;
    default:
        ok = x[REG_T1] == 0 && windowWord(w, ATOMIC_A, 8) == 0x1111111111111112ULL; break;
    }
    if (!ok)
        fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the directed case gives "
                "the wrong result (sc result %llu)\n", name,
                (unsigned long long)x[REG_T1]);
    return ok;
}

uint8* aligned16(uint8* raw)
{
    return reinterpret_cast<uint8*>((((uintptr_t)raw) + 15) & ~(uintptr_t)15);
}


// The interpreter's guest memory of the atomic runs: a copy of the window
class AtomicMemory : public SemanticMemory {
public:
    AtomicMemory(const uint8* window)
    {
        memcpy(m_bytes, window, WINDOW_SIZE);
    }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(buffer, m_bytes + (address - WINDOW_BASE), size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(m_bytes + (address - WINDOW_BASE), buffer, size);
        return true;
    }
    uint8 m_bytes[WINDOW_SIZE];
private:
    static bool inWindow(uint64 address, uint size)
    {
        return (address >= WINDOW_BASE) && (address - WINDOW_BASE + size <= WINDOW_SIZE);
    }
};

// The sequences: the number, and the cases of the stress (5 threads, 200000
// increments each: the word ends at 1000000)
const uint SEQUENCE_COUNT = 15;
const uint A64_STRESS_THREADS = 5;
const uint A64_STRESS_INCREMENTS = 200000;
const uint A64_STRESS_REPEATS = 2;

// The state buffers of the atomic runs and of the stress threads (over-allocated:
// the aligned part is used, the state is 16 byte aligned)
const uint STRESS_STATE_SIZE = 0x20000;
uint8 gAtomicRaw[STATE_BUFFER_SIZE + 16];
uint8 gPrimeRaw[STRESS_STATE_SIZE + 16];
uint8 gStressRaw[A64_STRESS_THREADS][STRESS_STATE_SIZE + 16];
uint8 gStressWindow[WINDOW_SIZE];

// The stress thread: STRESS_INCREMENTS increments of the word at A, each one
// an attempt of the lowered lr / sc block, repeated until its sc succeeds
struct StressJob
{
    loweringdiff::LoweringBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
    uint64 m_retries;
    bool m_retry;
};

// The state of a stress thread: a0 = the shared word, a1 = the operand
void setStressState(uint8* bytes)
{
    loweringdiff::RiscvA64StateLayout layout;
    memset(bytes, 0, STATE_CLEAR_SIZE);
    memcpy(bytes + layout.getStateOffset(RISCV_REG_X0 + REG_A0), &ATOMIC_A, 8);
    memcpy(bytes + layout.getStateOffset(RISCV_REG_X0 + REG_A1), &STRESS_OPERAND, 8);
}

void* stressRoutine(void* argument)
{
    StressJob& job = *static_cast<StressJob*>(argument);
    loweringdiff::RiscvA64StateLayout layout;
    uint8* bytes = aligned16(gStressRaw[job.m_index]);
    setStressState(bytes);
    const uint resultOffset = layout.getStateOffset(RISCV_REG_X0 + REG_T1);
    loweringdiff::RowMemory memory(gStressWindow, WINDOW_SIZE, WINDOW_BASE);
    for (uint i = 0; i < A64_STRESS_INCREMENTS; i++)
    {
        for (;;)
        {
            job.m_backend->run(*job.m_code, bytes, memory);
            // An amo has no sc result: it is run once
            if (!job.m_retry)
                break;
            uint64 result;
            memcpy(&result, bytes + resultOffset, 8);
            if (result == 0)
                break;
            job.m_retries++;
        }
    }
    return NULL;
}

// The sequences and the stress of one backend. The features of the backend are
// set by the caller before the object is made (the blocks are lowered here)
class AtomicsRun {
public:
    explicit AtomicsRun(loweringdiff::LoweringBackend& backend) :
        m_backend(backend), m_failures(0), m_cases(0)
    {
    }

    uint failures() const { return m_failures; }
    uint cases() const { return m_cases; }

    // The directed case and the random cases of every sequence of a family
    // (the amo sequences, or the lr/sc sequences)
    void runSequences(bool amo)
    {
        setGuest();
        const uint count = amo ? AMO_COUNT : SEQUENCE_COUNT;
        for (uint s = 0; s < count; s++)
            runSequence(s, amo);
    }

    // The lr/sc increment of the word (width 32) or the doubleword (width 64)
    void runLrScStress(const char* label, uint s, uint width)
    {
        uint32 words[SEQUENCE_WORDS];
        const uint count = buildSequence(s, words);
        runStress(label, "rv64 atomics ", (width == 32) ? "lr.w/sc.w" : "lr.d/sc.d",
                  words, count, width, true);
    }

    // The amoadd of the word (width 32) or the doubleword (width 64), no ordering bit
    void runAmoStress(const char* label, uint width)
    {
        uint32 words[SEQUENCE_WORDS];
        const uint index = (width == 32) ? 0 : AMO_SUFFIX_COUNT;
        const uint count = buildAmoSequence(index, words);
        char name[32];
        amoSequenceName(index, name, sizeof(name));
        runStress(label, "rv64 amo ", name, words, count, width, false);
    }

private:
    // The stress of the words on the shared word: the threads run the block
    // STRESS_INCREMENTS times each, and the counter must be the exact sum
    void runStress(const char* label, const char* family, const char* name,
                   const uint32* words, uint count, uint width, bool retry)
    {
        setGuest();
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticLoweredBlock lowered;
        if (!buildBlock(words, count, block, lowered))
        {
            m_failures++;
            return;
        }
        // The code is linked on this thread before the threads run it
        uint8 primeWindow[WINDOW_SIZE];
        memset(primeWindow, 0, WINDOW_SIZE);
        uint8* prime = aligned16(gPrimeRaw);
        setStressState(prime);
        loweringdiff::RowMemory primeMemory(primeWindow, WINDOW_SIZE, WINDOW_BASE);
        m_backend.run(lowered, prime, primeMemory);
        const uint64 expected = (uint64)A64_STRESS_THREADS * A64_STRESS_INCREMENTS;
        for (uint r = 0; r < A64_STRESS_REPEATS; r++)
        {
            memset(gStressWindow, 0, WINDOW_SIZE);
            StressJob jobs[A64_STRESS_THREADS];
            cThread threads[A64_STRESS_THREADS];
            for (uint i = 0; i < A64_STRESS_THREADS; i++)
            {
                jobs[i].m_backend = &m_backend;
                jobs[i].m_code = &lowered;
                jobs[i].m_index = i;
                jobs[i].m_retries = 0;
                jobs[i].m_retry = retry;
                threads[i].execute(stressRoutine, &jobs[i]);
            }
            uint64 retries = 0;
            for (uint i = 0; i < A64_STRESS_THREADS; i++)
            {
                threads[i].wait();
                retries += jobs[i].m_retries;
            }
            const uint64 total = windowWord(gStressWindow, ATOMIC_A, width / 8);
            cout << family << label << " stress: " << name << " run " << r
                 << ": counter " << total << ", expected " << expected
                 << ", retries " << retries << endl;
            if (total != expected)
            {
                fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the counter is %llu, "
                        "not %llu\n", label, (unsigned long long)total,
                        (unsigned long long)expected);
                m_failures++;
            }
        }
    }

private:
    // The guest of the blocks, and the guest setting of the backend
    void setGuest()
    {
        m_guest = ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
        m_backend.setGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    }

    // Lift the words at ROW_ADDRESS, legalize them and lower them for the
    // backend. False when a step refuses
    bool buildBlock(const uint32* words, uint count, SemanticBlock& block,
                    SemanticLoweredBlock& lowered)
    {
        try
        {
            RiscvSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64, m_guest);
            uint64 pc = ROW_ADDRESS;
            for (uint i = 0; i < count; i++)
            {
                RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(
                        RiscvInstructionSet::RISCV_RV64, words[i], 4, pc,
                        RiscvFeatureSet::all());
                if (decoded.getPointer() == NULL)
                    return false;
                OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
                if (!lifter.lift(opcode, block))
                    return false;
                pc += 4;
            }
            block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                         ROW_ADDRESS + 4 * count));
            SemanticBlock legalized(block);
            SemanticLegalizer legalizer(m_guest, m_backend.target());
            legalizer.legalize(legalized);
            cString refusal;
            if (!m_backend.lower(legalized, m_layout, lowered, refusal))
            {
                cSArray<char> message = refusal.getASCIIstring();
                fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s\n", message.getBuffer());
                return false;
            }
            return true;
        } catch (cException& exception)
        {
            cSArray<char> message = cString(exception.getMessage()).getASCIIstring();
            fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s\n", message.getBuffer());
            return false;
        }
    }

    // One attempt from 'in': the interpreter, then the lowered code. The
    // outputs are compared (registers, reservation, window); false on a difference
    bool runAttempt(const SemanticBlock& block, const SemanticLoweredBlock& lowered,
                    const AtomicState& in, AtomicState& interpreted,
                    AtomicState& native, const char* name)
    {
        const uint reservationOffsets[3] = {
            m_layout.getStateOffset(RISCV_REG_RESERVATION_ADDRESS),
            m_layout.getStateOffset(RISCV_REG_RESERVATION_SIZE),
            m_layout.getStateOffset(RISCV_REG_RESERVATION_VALUE) };
        const uint reservationRegisters[3] = { RISCV_REG_RESERVATION_ADDRESS,
            RISCV_REG_RESERVATION_SIZE, RISCV_REG_RESERVATION_VALUE };

        AtomicMemory memory(in.m_window);
        SemanticInterpreter interpreter(m_guest, memory);
        for (uint i = 1; i < 32; i++)
            interpreter.setRegister(RISCV_REG_X0 + i, SemanticValue(in.m_x[i]));
        for (uint k = 0; k < 3; k++)
            interpreter.setRegister(reservationRegisters[k],
                                    SemanticValue(in.m_reservation[k]));
        if (interpreter.run(block) != SemanticInterpreter::EXIT_FALL_THROUGH)
        {
            fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the interpreter "
                    "does not fall through\n", name);
            return false;
        }
        interpreted.m_x[0] = 0;
        for (uint i = 1; i < 32; i++)
            interpreted.m_x[i] = interpreter.getRegister(RISCV_REG_X0 + i).getWord(0);
        for (uint k = 0; k < 3; k++)
            interpreted.m_reservation[k] =
                interpreter.getRegister(reservationRegisters[k]).getWord(0);
        memcpy(interpreted.m_window, memory.m_bytes, WINDOW_SIZE);

        // The lowered code: the state in the state buffer, the window in a copy
        uint8* bytes = aligned16(gAtomicRaw);
        memset(bytes, 0, STATE_CLEAR_SIZE);
        for (uint i = 1; i < 32; i++)
            memcpy(bytes + m_layout.getStateOffset(RISCV_REG_X0 + i), &in.m_x[i], 8);
        for (uint k = 0; k < 3; k++)
            memcpy(bytes + reservationOffsets[k], &in.m_reservation[k], 8);
        uint8 window[WINDOW_SIZE];
        memcpy(window, in.m_window, WINDOW_SIZE);
        loweringdiff::RowMemory memory2(window, WINDOW_SIZE, WINDOW_BASE);
        const loweringdiff::RunResult result = m_backend.run(lowered, bytes, memory2);
        if (!result.m_ran)
        {
            fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the code doesn't run\n", name);
            return false;
        }
        native.m_x[0] = 0;
        for (uint i = 1; i < 32; i++)
            native.m_x[i] = *(uint64*)(bytes + m_layout.getStateOffset(RISCV_REG_X0 + i));
        for (uint k = 0; k < 3; k++)
            native.m_reservation[k] = *(uint64*)(bytes + reservationOffsets[k]);
        memcpy(native.m_window, window, WINDOW_SIZE);

        for (uint i = 1; i < 32; i++)
        {
            if (native.m_x[i] != interpreted.m_x[i])
            {
                fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: x%u differs: native "
                        "0x%llx, interpreter 0x%llx\n", name, (unsigned)i,
                        (unsigned long long)native.m_x[i],
                        (unsigned long long)interpreted.m_x[i]);
                return false;
            }
        }
        for (uint k = 0; k < 3; k++)
        {
            if (native.m_reservation[k] != interpreted.m_reservation[k])
            {
                fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: reservation word %u "
                        "differs: native 0x%llx, interpreter 0x%llx\n", name, (unsigned)k,
                        (unsigned long long)native.m_reservation[k],
                        (unsigned long long)interpreted.m_reservation[k]);
                return false;
            }
        }
        if (memcmp(native.m_window, interpreted.m_window, WINDOW_SIZE) != 0)
        {
            fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the window differs\n", name);
            return false;
        }
        return true;
    }

    // The directed case and the random cases of sequence s (an amo index when amo)
    void runSequence(uint s, bool amo)
    {
        char amoText[32];
        if (amo)
            amoSequenceName(s, amoText, sizeof(amoText));
        const char* name = amo ? amoText : SEQUENCE_NAMES[s];
        uint32 words[SEQUENCE_WORDS];
        const uint count = amo ? buildAmoSequence(s, words) : buildSequence(s, words);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticLoweredBlock lowered;
        if (!buildBlock(words, count, block, lowered))
        {
            fprintf(stderr, "TestA64LoweringAtomicsRiscv: %s: the block is refused\n", name);
            m_failures++;
            return;
        }
        for (uint c = 0; c < CASES_PER_ROW; c++)
        {
            AtomicState in;
            AtomicState interpreted;
            AtomicState native;
            if (c == 0)
                setDirected(in);
            else
                makeRandom(in, c);
            if (!runAttempt(block, lowered, in, interpreted, native, name))
            {
                m_failures++;
                break;
            }
            m_cases++;
            if (c == 0)
            {
                const bool ok = amo ? checkAmoDirected(s, interpreted, name) :
                                      checkDirected(s, interpreted, name);
                if (!ok)
                    m_failures++;
            }
        }
    }

    // The guest of the blocks, the backend of the attempts and the state layout
    ArchitectureDescriptionPtr m_guest;
    loweringdiff::LoweringBackend& m_backend;
    loweringdiff::RiscvA64StateLayout m_layout;
    uint m_failures;
    uint m_cases;
};

// The sequences of one family (the lr/sc or the amo sequences) of one backend,
// with the output line of the run
void runSequenceSuite(loweringdiff::LoweringBackend& backend, const char* label, bool amo)
{
    AtomicsRun run(backend);
    const uint count = amo ? AMO_COUNT : SEQUENCE_COUNT;
    run.runSequences(amo);
    cout << (amo ? "rv64 amo " : "rv64 atomics ") << label << ": " << count
         << " sequences, " << CASES_PER_ROW << " cases each, " << run.failures()
         << " failed" << endl;
    TESTS_ASSERT(run.failures() == 0);
    TESTS_ASSERT(run.cases() == count * CASES_PER_ROW);
}

// The stress of the word and of the doubleword increment (lr/sc, then amoadd), on a
// native backend
void runStressSuite(loweringdiff::LoweringBackend& backend, const char* label)
{
    AtomicsRun run(backend);
    run.runLrScStress(label, INCREMENT_WORD, 32);
    run.runLrScStress(label, INCREMENT_DOUBLE_WORD, 64);
    run.runAmoStress(label, 32);
    run.runAmoStress(label, 64);
    TESTS_ASSERT(run.failures() == 0);
}

class TestObjectTestA64LoweringAtomicsRiscv : public cTestObject {
public:
    virtual void test()
    {
        ArmFeatureSet none;
        ArmFeatureSet lse;
        lse.add(ArmFeatures::FEAT_LSE);

        // The lift-back: the sequences of both families with both feature sets, on every host
        loweringdiff::A64LiftBackBackend liftBack;
        liftBack.setFeatures(none);
        runSequenceSuite(liftBack, "a64 lift-back (LL/SC)", false);
        runSequenceSuite(liftBack, "a64 lift-back (LL/SC)", true);
        liftBack.setFeatures(lse);
        runSequenceSuite(liftBack, "a64 lift-back (LSE)", false);
        runSequenceSuite(liftBack, "a64 lift-back (LSE)", true);

        // The native runs: the sequences and the stress
        loweringdiff::A64NativeBackend native;
        cString whyNot;
        if (!native.available(whyNot))
        {
            cout << whyNot.getBuffer() << endl;
            cout << "A64 lowering riscv atomics tests passed (native skipped)" << endl;
            return;
        }
        native.setFeatures(none);
        runSequenceSuite(native, "a64 native (LL/SC)", false);
        runSequenceSuite(native, "a64 native (LL/SC)", true);
        runStressSuite(native, "a64 native (LL/SC)");
        if (cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
        {
            native.setFeatures(lse);
            runSequenceSuite(native, "a64 native (LSE)", false);
            runSequenceSuite(native, "a64 native (LSE)", true);
            runStressSuite(native, "a64 native (LSE)");
        } else
        {
            cout << "SKIP: a64 native (LSE): the host has no FEAT_LSE" << endl;
        }
        cout << "A64 lowering riscv atomics tests passed" << endl;
    }

    // Return the name of the module (XSTL_TEST_FILTER=rv64-atomics runs it)
    virtual cString getName() { return cString("TestA64LoweringAtomicsRiscv a64-atomics"); }
};

} // namespace

// Instance test objects
TestObjectTestA64LoweringAtomicsRiscv g_globalTestA64LoweringAtomicsRiscv;
