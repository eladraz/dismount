/*
 * TestSemanticLoweringRiscv.cpp
 *
 * The differential test of the RV64GC lowering (the RV64GC counterpart
 * of TestSemanticLoweringArm64). Each row is one instruction (or the two instructions of
 * call and tail) of the mnemonic set of the RV64GC guests: the 95 assembler
 * mnemonics of Lua 5.4.7 for RV64GC (the census of the -O2 assembly) and the
 * 4 mnemonics of a private test program that the Lua census doesn't have (fcvt.lu.d fcvt.w.d mulh
 * mulw), 99 in all, plus the base instructions of their pseudo-instructions
 * (fsgnj.d for fmv.d, fsgnjn.d for fneg.d). The rows are the rows of
 * tests/riscv/RiscvSemanticRows64.inc whose mnemonic (a compressed row counts
 * under its expansion) is in the set, plus two rows for call and tail, which
 * the row table has no single instruction for. For each row:
 *
 *   1. the words are decoded and lifted for the RV64GC guest
 *      (RiscvArchitecture(RV64, 128, no CFI));
 *   2. the lifted block is run by the SemanticInterpreter, unlegalized;
 *   3. a copy is legalized for AMD64 (SemanticLegalizer), lowered with
 *      AMD64Lowering::lowerBlock() onto a state layout that mirrors the one
 *      of reforge (x1-x31 and f0-f31 at 8 bytes, the temporaries at 16 bytes),
 *      linked into executable memory with a stub for each guest label, and run
 *      natively;
 *   4. the state the two runs leave is compared: x1-x31, f0-f31, the guest
 *      memory window, and the exit (a jump to a guest label, a branch, call or
 *      return to a register). A floating point NaN compares by class: the sign
 *      and payload of a NaN are the documented deviation of the lowering.
 *
 * The inputs of a row are the setup of the corpus (when it has one) and
 * random inputs with edge values (zeros, the extremes, the NaNs and the
 * infinities). The memory rows keep their base register in the guest memory
 * window (0x80100000, 16 KiB).
 *
 * Floating point: fcsr is 0 for every case (round to nearest for the dynamic
 * rounding mode, the rounding the lowering uses), and the setup's fcsr is
 * ignored. fflags is not maintained by the lowering, so fcsr is not compared.
 *
 * A floating point row with the dynamic rounding mode (rm = 7) runs as the
 * original (the lift reads frm through fcsr) and as a copy with rm = 0 (RNE):
 * fcsr is 0, so the interpreter rounds to nearest too.
 *
 * The skipped rows, each with its reason in the output:
 *   - a CSR instruction (csrr of fcsr): fflags is not maintained by the
 *     lowering, which is documented (as FPSR on A64);
 *   - a static rounding mode the lowering refuses ("only the rounding to
 *     nearest even is implemented"; the float to integer conversions,
 *     OP_FLOAT_ROUND and the integer to float conversions take the directed
 *     modes, so those fcvt rows run), for the rows and for the RNE
 *     copies;
 *   - a setup memory byte outside the guest memory window
 *     (the lowered code has no bounds check; the window is the only memory);
 *   - a CFI row (ssp/elp in the setup): the test runs the guest without CFI.
 *
 * Output: "riscv rows: <N> run, <F> failed, <K> skipped", then one coverage
 * line per mnemonic (rows passed and skipped). Every mnemonic must have at
 * least one passing row.
 *
 * The native runs need an executable mapping and an x86-64 Linux host; the
 * other hosts only print that the rows did not run.
 *
 * The rows and their guest side (the row source) are in LoweringRowsRiscv.h/.cpp,
 * shared with the A64 suite (TestA64LoweringRiscv.cpp); the driver, the backend
 * and the report are in LoweringDifferential.h/.cpp (shared with the other
 * lowering suites). This file is the AMD64 backend, its suite and the lr/sc
 * tests (the atomic sequences and the stress), which only the AMD64 suite runs.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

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
#include "xStl/os/thread.h"
#include "xStl/stream/ioStream.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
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

// The pseudo random numbers of the suites of this file (one stream for all
// of them, in their order)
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
const uint SEQUENCE_COUNT = 15;
const uint SEQUENCE_WORDS = 4;
const uint INCREMENT_WORD = 13;
const uint INCREMENT_DOUBLE_WORD = 14;
const uint RETRY_SUCCESSES = 1000;
const uint STRESS_INCREMENTS = 100000;
const uint STRESS_THREADS = 2;
const uint STRESS_REPEATS = 5;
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
uint64 windowWord(const uint8* window, uint64 address, uint size)
{
    uint64 value = 0;
    memcpy(&value, window + (address - WINDOW_BASE), size);
    return value;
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
        fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: the directed case gives "
                "the wrong result (sc result %llu)\n", name,
                (unsigned long long)x[REG_T1]);
    return ok;
}

loweringdiff::SuiteConfig riscvSuiteConfig(bool isModule)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestSemanticLoweringRiscv";
    config.m_rowsLabel = isModule ? "riscv module rows" : "riscv rows";
    config.m_unavailableLabel = "riscv rows";
    config.m_label = "riscv";
    config.m_passedLine = "Semantic lowering riscv tests passed";
    config.m_mnemonics = loweringdiff::riscvrows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::riscvrows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = true;
    config.m_partialLowering = false;
    return config;
}

// lr / sc as a compare and swap. Sequences of the atomic instructions
// run through the interpreter (the oracle) and the lowered code, and their
// outputs are compared. The retry loop does the same for every attempt. The
// stress runs two host threads on the lowered code only
// ----------------------------------------------------------------------
// The state buffers of the atomic runs and of the stress threads (over-allocated:
// the aligned part is used, the state is 16 byte aligned)
const uint STRESS_STATE_SIZE = 0x20000;
uint8 gAtomicRaw[STATE_BUFFER_SIZE + 16];
uint8 gPrimeRaw[STRESS_STATE_SIZE + 16];
uint8 gStressRaw[STRESS_THREADS][STRESS_STATE_SIZE + 16];
uint8 gStressWindow[WINDOW_SIZE];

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

// The stress thread: STRESS_INCREMENTS increments of the word at A, each one
// an attempt of the lowered lr / sc block, repeated until its sc succeeds
struct StressJob
{
    loweringdiff::LoweringBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
    uint64 m_retries;
};

void* stressRoutine(void* argument)
{
    StressJob& job = *static_cast<StressJob*>(argument);
    loweringdiff::RiscvStateLayout layout;
    uint8* bytes = aligned16(gStressRaw[job.m_index]);
    memset(bytes, 0, STATE_CLEAR_SIZE);
    memcpy(bytes + layout.getStateOffset(RISCV_REG_X0 + REG_A0), &ATOMIC_A, 8);
    const uint resultOffset = layout.getStateOffset(RISCV_REG_X0 + REG_T1);
    loweringdiff::RowMemory memory(gStressWindow, WINDOW_SIZE, WINDOW_BASE);
    for (uint i = 0; i < STRESS_INCREMENTS; i++)
    {
        for (;;)
        {
            job.m_backend->run(*job.m_code, bytes, memory);
            uint64 result;
            memcpy(&result, bytes + resultOffset, 8);
            if (result == 0)
                break;
            job.m_retries++;
        }
    }
    return NULL;
}

class TestObjectTestSemanticLoweringRiscvAtomics : public cTestObject {
public:
    TestObjectTestSemanticLoweringRiscvAtomics() : m_backend(NULL), m_failures(0) {}

    virtual void test()
    {
        loweringdiff::Amd64NativeBackend backend;
        cString whyNot;
        if (!backend.available(whyNot))
        {
            cSArray<char> why = whyNot.getASCIIstring();
            cout << "rv64 atomics: 0 run (" << why.getBuffer() << ")" << endl;
            return;
        }
        m_backend = &backend;
        m_guest = ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
        for (uint s = 0; s < SEQUENCE_COUNT; s++)
            runSequence(s);
        runRetryLoop();
        runStress(INCREMENT_WORD, 32);
        runStress(INCREMENT_DOUBLE_WORD, 64);
        cout << "rv64 atomics: " << SEQUENCE_COUNT << " sequences, "
             << CASES_PER_ROW << " cases each, " << m_failures << " failed" << endl;
        TESTS_ASSERT(m_failures == 0);
        cout << "Semantic lowering riscv atomics tests passed" << endl;
    }

    // Return the name of the module (XSTL_TEST_FILTER=rv64-atomics runs it)
    virtual cString getName() { return cString("TestSemanticLoweringRiscv rv64-atomics"); }

private:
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
            SemanticLegalizer legalizer(m_guest, m_backend->target());
            legalizer.legalize(legalized);
            cString refusal;
            if (!m_backend->lower(legalized, m_layout, lowered, refusal))
            {
                cSArray<char> message = refusal.getASCIIstring();
                fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s\n", message.getBuffer());
                return false;
            }
            return true;
        } catch (cException& exception)
        {
            cSArray<char> message = cString(exception.getMessage()).getASCIIstring();
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s\n", message.getBuffer());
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
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: the interpreter "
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
        const loweringdiff::RunResult result = m_backend->run(lowered, bytes, memory2);
        if (!result.m_ran)
        {
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: the code doesn't run\n", name);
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
                fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: x%u differs: native "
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
                fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: reservation word %u "
                        "differs: native 0x%llx, interpreter 0x%llx\n", name, (unsigned)k,
                        (unsigned long long)native.m_reservation[k],
                        (unsigned long long)interpreted.m_reservation[k]);
                return false;
            }
        }
        if (memcmp(native.m_window, interpreted.m_window, WINDOW_SIZE) != 0)
        {
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: the window differs\n", name);
            return false;
        }
        return true;
    }

    // The directed case and the random cases of sequence s
    void runSequence(uint s)
    {
        const char* name = SEQUENCE_NAMES[s];
        uint32 words[SEQUENCE_WORDS];
        const uint count = buildSequence(s, words);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticLoweredBlock lowered;
        if (!buildBlock(words, count, block, lowered))
        {
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: %s: the block is refused\n", name);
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
            if ((c == 0) && !checkDirected(s, interpreted, name))
                m_failures++;
        }
    }

    // The increment of a word by lr.w; addi; sc.w, retried until the sc
    // succeeds: every attempt is compared, and the counter is exact
    void runRetryLoop()
    {
        uint32 words[SEQUENCE_WORDS];
        const uint count = buildSequence(INCREMENT_WORD, words);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticLoweredBlock lowered;
        if (!buildBlock(words, count, block, lowered))
        {
            m_failures++;
            return;
        }
        AtomicState in;
        AtomicState interpreted;
        AtomicState native;
        memset(&in, 0, sizeof(in));
        in.m_x[REG_A0] = ATOMIC_A;
        uint successes = 0;
        uint attempts = 0;
        while (successes < RETRY_SUCCESSES)
        {
            if (!runAttempt(block, lowered, in, interpreted, native, "retry loop"))
            {
                m_failures++;
                break;
            }
            attempts++;
            if (interpreted.m_x[REG_T1] == 0)
                successes++;
            in = interpreted;
        }
        if (windowWord(interpreted.m_window, ATOMIC_A, 4) != successes)
        {
            fprintf(stderr, "TestSemanticLoweringRiscvAtomics: the retry loop counter is %llu, "
                    "not %u\n", (unsigned long long)windowWord(interpreted.m_window,
                                                              ATOMIC_A, 4), (unsigned)successes);
            m_failures++;
        }
        cout << "rv64 atomics retry loop: " << successes << " increments in "
             << attempts << " attempts" << endl;
    }

    // Two host threads each increment the shared counter STRESS_INCREMENTS
    // times through the lowered code; the final value must be exact
    void runStress(uint s, uint width)
    {
        uint32 words[SEQUENCE_WORDS];
        const uint count = buildSequence(s, words);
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
        memset(prime, 0, STATE_CLEAR_SIZE);
        memcpy(prime + m_layout.getStateOffset(RISCV_REG_X0 + REG_A0), &ATOMIC_A, 8);
        loweringdiff::RowMemory primeMemory(primeWindow, WINDOW_SIZE, WINDOW_BASE);
        m_backend->run(lowered, prime, primeMemory);
        const uint64 expected = (uint64)STRESS_THREADS * STRESS_INCREMENTS;
        for (uint r = 0; r < STRESS_REPEATS; r++)
        {
            memset(gStressWindow, 0, WINDOW_SIZE);
            StressJob jobs[STRESS_THREADS];
            cThread threads[STRESS_THREADS];
            for (uint i = 0; i < STRESS_THREADS; i++)
            {
                jobs[i].m_backend = m_backend;
                jobs[i].m_code = &lowered;
                jobs[i].m_index = i;
                jobs[i].m_retries = 0;
                threads[i].execute(stressRoutine, &jobs[i]);
            }
            uint64 retries = 0;
            for (uint i = 0; i < STRESS_THREADS; i++)
            {
                threads[i].wait();
                retries += jobs[i].m_retries;
            }
            const uint64 total = windowWord(gStressWindow, ATOMIC_A, width / 8);
            cout << "rv64 atomics stress: " << (width == 32 ? "lr.w/sc.w" : "lr.d/sc.d")
                 << " run " << r << ": counter " << total << ", expected " << expected
                 << ", failed sc " << retries << endl;
            if (total != expected)
                m_failures++;
        }
    }

    // The guest and the backend of the attempts, and the registers of the state
    ArchitectureDescriptionPtr m_guest;
    loweringdiff::LoweringBackend* m_backend;
    loweringdiff::RiscvStateLayout m_layout;
    uint m_failures;
};

// Instance test objects
class TestObjectTestSemanticLoweringRiscv : public cTestObject {
public:
    // isModule: the position independent mode (the lifter marks the module
    // addresses, the lowering uses the base slot), see MODULE_BASES
    TestObjectTestSemanticLoweringRiscv(bool isModule = false) : m_isModule(isModule) {}

    virtual void test()
    {
        loweringdiff::Amd64NativeBackend backend;
        loweringdiff::riscvrows::RiscvRowSource source(m_isModule);
        const loweringdiff::SuiteConfig config = riscvSuiteConfig(m_isModule);
        loweringdiff::LoweringSuite suite(config, source, backend);
        if (!suite.available())
            return;
        loweringdiff::riscvrows::considerAllRiscv(suite, m_isModule);
        suite.report();
    }

    // Return the name of the module
    virtual cString getName()
    {
        return m_isModule ? cString("TestSemanticLoweringRiscv rv64-module") :
                            cString(__FILE__);
    }

private:
    bool m_isModule;
};

} // namespace

// The global test objects
TestObjectTestSemanticLoweringRiscv g_globalTestSemanticLoweringRiscv;
TestObjectTestSemanticLoweringRiscv g_globalTestSemanticLoweringRiscvModule(true);
TestObjectTestSemanticLoweringRiscvAtomics g_globalTestSemanticLoweringRiscvAtomics;
