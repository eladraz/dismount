/*
 * TestA64LoweringLitmus.cpp
 *
 * The litmus tests of the A64 lowering, native only.
 *
 * The store buffering litmus. Two host threads run the lowered code of two AMD64
 * guest blocks, each of which does the sequential atomic exchange of one word
 * and then a plain load of the other word:
 *
 *   thread 0:  xchg [X], 1 (sequential)   ; r0 = [Y]   ; [R0] = r0
 *   thread 1:  xchg [Y], 1 (sequential)   ; r1 = [X]   ; [R1] = r1
 *
 * On x86 (TSO) the outcome r0 == 0 and r1 == 0 is forbidden: a locked
 * instruction orders the store before the later load. The blocks are legalized
 * for the A64 target (the TSO rule of SemanticLegalizer) and lowered by the
 * A64 native backend, once with the baseline features (load-exclusive and
 * store-exclusive loops, then a full barrier) and once with FEAT_LSE where the
 * host implements it (swpal). The forbidden outcome must never occur. Each
 * iteration, a thread spins a pseudo-random 0 to 63 iterations before its run,
 * so the threads meet at different phases. The count of the 11 outcome is the
 * overlap figure: how often both threads ran their stores in the same window.
 *
 * The control is the same harness with plain stores instead of the exchanges.
 * On x86 the 0 0 outcome is allowed for plain stores (a store may pass a later
 * load), so the control shows whether the host reorders at all. On an arm64 host
 * its 0 0 count must be above zero, which proves the harness can observe a
 * reordering. Elsewhere a zero count is only noted.
 *
 * Apple cores do not reorder a successful store-exclusive with a later load, so
 * this test can't see a missing trailing barrier after the LL/SC loop. The
 * structural checks of TestA64LoweringAtomic.cpp (the barrier and the opcodes
 * of each order) are the real guard of that barrier. This test is a smoke test.
 *
 * The threads meet at a generation counter: the main thread resets the window
 * and publishes the generation, both threads run one iteration, and the main
 * thread reads the results once both are done. Each backend is linked by one
 * run on the main thread before the threads start, so the threads only run
 * linked code.
 *
 * The message passing litmus (the x86 guest pattern) is in this file too. Thread
 * 0 stores the data, then the flag (plain stores); thread 1 loads the flag, then
 * the data (plain loads). The blocks are AMD64 guest blocks legalized for the
 * A64 target, so the TSO fences of the legalizer apply. The outcome flag == 1
 * and data == 0 is forbidden and must never occur.
 *
 * The tests are SKIPped on the hosts without native A64 execution (see
 * A64NativeBackend::available()).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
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
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringDifferential.h"

namespace {

// True when the test runs on an arm64 host (the control must show the reordering there)
#if defined(__aarch64__) || defined(_M_ARM64)
const bool IS_ARM64_HOST = true;
#else
const bool IS_ARM64_HOST = false;
#endif

// The window of the guest memory: the shared words X and Y, and the results R0 and R1
const uint64 WINDOW_BASE = 0x1000;
const uint WINDOW_BYTES = 0x200;
const uint64 ADDRESS_X = 0x1000;
const uint64 ADDRESS_Y = 0x1040;
const uint64 ADDRESS_R0 = 0x1100;
const uint64 ADDRESS_R1 = 0x1140;

// The iterations of one pair of threads
const uint ITERATIONS = 1000000;
// The spin before a run is the low bits of a pseudo-random number: 0 to 63 iterations
const uint32 SPIN_MASK = 63;

// The state of a thread: the state buffer (over-allocated: the aligned part is used)
const uint STATE_BYTES = 0x1000;
uint8 gStateRaw[2][STATE_BYTES + 16];
uint8 gWindow[WINDOW_BYTES];

// The generation the threads run, and the last one each thread finished
volatile uint32 gGeneration = 0;
volatile uint32 gDone[2] = { 0, 0 };
// The sink of the spin loops: a volatile store, so that the loops are not removed
volatile uint32 gSpinSink = 0;

uint8* alignedState(uint8* raw)
{
    return reinterpret_cast<uint8*>((((uintptr_t)raw) + 15) & ~(uintptr_t)15);
}

// The register map of the blocks: state x28, memory base x27, the temporaries at 0x300
class LitmusRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The 32 bit word of the window at a guest address
uint32 windowWord(uint64 address)
{
    uint32 value = 0;
    memcpy(&value, gWindow + (address - WINDOW_BASE), 4);
    return value;
}

// The guest block of one thread: the exchange of 'mine' with 1 (or the plain store of 1
// when 'plainStore' is set), then the load of 'other' stored to 'result'. The fences
// are added by the legalizer
SemanticBlock buildThread(uint64 mine, uint64 other, uint64 result, bool plainStore)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);

    if (plainStore)
    {
        block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                         SemanticOperand::immediate((int64)mine, i64),
                                         SemanticOperand::immediate(1, i32)));
    } else
    {
        const SemanticOperand old = block.newTemporary(i32);
        SemanticInstruction exchange(SemanticOperation::OP_ATOMIC_EXCHANGE, i32, old,
                                     SemanticOperand::immediate((int64)mine, i64),
                                     SemanticOperand::immediate(1, i32));
        exchange.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        block.append(exchange);
    }

    const SemanticOperand seen = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, seen,
                                     SemanticOperand::immediate((int64)other, i64)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)result, i64), seen));
    return block;
}

// One thread of the test: its lowered block, its backend (linked), its state and its spin seed
struct LitmusThread {
    loweringdiff::A64NativeBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
    uint32 m_seed;
};

// Spin a pseudo-random number of iterations (0 to SPIN_MASK), xorshift32 on the seed
void spin(uint32& seed)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    for (uint32 s = 0; s < (seed & SPIN_MASK); s++)
        gSpinSink = s;
}

void* litmusRoutine(void* argument)
{
    LitmusThread& thread = *static_cast<LitmusThread*>(argument);
    uint8* state = alignedState(gStateRaw[thread.m_index]);
    loweringdiff::RowMemory memory(gWindow, WINDOW_BYTES, WINDOW_BASE);
    for (uint32 generation = 1; generation <= ITERATIONS; generation++)
    {
        while (cAtomic::load(&gGeneration) < generation)
        {
        }
        spin(thread.m_seed);
        thread.m_backend->run(*thread.m_code, state, memory);
        cAtomic::store(&gDone[thread.m_index], generation);
    }
    return NULL;
}

class TestObjectTestA64LoweringLitmus : public cTestObject {
public:
    // Legalize the thread block for the A64 target and lower it with the backend
    bool lowerThread(loweringdiff::A64NativeBackend& backend, uint64 mine, uint64 other,
                     uint64 result, bool plainStore, SemanticLoweredBlock& code,
                     cString& refusal)
    {
        ArchitectureDescriptionPtr guest(new AMD64Architecture());
        SemanticBlock block = buildThread(mine, other, result, plainStore);
        SemanticLegalizer legalizer(guest, backend.target());
        try
        {
            legalizer.legalize(block);
        } catch (cException& exception)
        {
            refusal = cString(exception.getMessage());
            return false;
        }
        // The legalized block: the fence of the exchange (or of the store), the exchange,
        // the fence after the load, the load, the fence before the store, the store
        uint fences = 0;
        const cList<SemanticInstruction>& list = block.getInstructions();
        for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++)
        {
            if ((*i).getOperation() == SemanticOperation::OP_FENCE)
                fences++;
        }
        TESTS_ASSERT(fences == 3);
        LitmusRegisterMap map;
        return backend.lower(block, map, code, refusal);
    }

    // The test of one feature set: the lowered blocks of both threads, run ITERATIONS
    // times. Return the count of the 00 outcome
    uint runLitmus(const char* label, const ArmFeatureSet& features, bool plainStores)
    {
        loweringdiff::A64NativeBackend backend0;
        loweringdiff::A64NativeBackend backend1;
        backend0.setFeatures(features);
        backend1.setFeatures(features);
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        cString refusal;
        TESTS_ASSERT(lowerThread(backend0, ADDRESS_X, ADDRESS_Y, ADDRESS_R0, plainStores,
                                 code0, refusal));
        TESTS_ASSERT(lowerThread(backend1, ADDRESS_Y, ADDRESS_X, ADDRESS_R1, plainStores,
                                 code1, refusal));

        // Link both blocks on this thread before the threads run them
        loweringdiff::RowMemory memory(gWindow, WINDOW_BYTES, WINDOW_BASE);
        memset(gWindow, 0, WINDOW_BYTES);
        uint8* state0 = alignedState(gStateRaw[0]);
        uint8* state1 = alignedState(gStateRaw[1]);
        TESTS_ASSERT(backend0.run(code0, state0, memory).m_ran);
        TESTS_ASSERT(backend1.run(code1, state1, memory).m_ran);

        // The counters of the threads start again (the runs follow each other)
        cAtomic::store(&gGeneration, (uint32)0);
        cAtomic::store(&gDone[0], (uint32)0);
        cAtomic::store(&gDone[1], (uint32)0);

        LitmusThread threads[2];
        threads[0].m_backend = &backend0;
        threads[0].m_code = &code0;
        threads[0].m_index = 0;
        threads[0].m_seed = 0x9E3779B9u;
        threads[1].m_backend = &backend1;
        threads[1].m_code = &code1;
        threads[1].m_index = 1;
        threads[1].m_seed = 0x7F4A7C15u;
        cThread workers[2];
        workers[0].execute(litmusRoutine, &threads[0]);
        workers[1].execute(litmusRoutine, &threads[1]);

        uint counts[2][2] = { { 0, 0 }, { 0, 0 } };
        uint values = 0;
        for (uint32 generation = 1; generation <= ITERATIONS; generation++)
        {
            memset(gWindow, 0, WINDOW_BYTES);
            cAtomic::store(&gGeneration, generation);
            while ((cAtomic::load(&gDone[0]) < generation) ||
                   (cAtomic::load(&gDone[1]) < generation))
            {
            }
            const uint32 r0 = windowWord(ADDRESS_R0);
            const uint32 r1 = windowWord(ADDRESS_R1);
            if ((r0 > 1) || (r1 > 1))
                values++;
            counts[r0 & 1][r1 & 1]++;
        }
        workers[0].wait();
        workers[1].wait();

        cout << "A64 litmus store buffering (" << label << "): " << ITERATIONS
             << " iterations, r0 r1 = 00: " << counts[0][0] << ", 01: " << counts[0][1]
             << ", 10: " << counts[1][0] << ", 11 (overlap): " << counts[1][1];
        if (!plainStores)
        {
            cout << ", forbidden 00 " << (counts[0][0] == 0 ? "never seen" : "SEEN");
        }
        cout << endl;
        // The forbidden outcome (not for the control, where 00 is allowed), and a
        // result which is not a boolean (a broken run)
        if (!plainStores)
            TESTS_ASSERT(counts[0][0] == 0);
        TESTS_ASSERT(values == 0);
        return counts[0][0];
    }

    virtual void test()
    {
        loweringdiff::A64NativeBackend probe;
        cString whyNot;
        if (!probe.available(whyNot))
        {
            cout << "A64 litmus store buffering: 0 run (" << whyNot.getBuffer() << ")" << endl;
            return;
        }
        // The baseline features (no FEAT_LSE): the load-exclusive and store-exclusive loops
        runLitmus("LL/SC", ArmFeatureSet(), false);
        if (cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
        {
            ArmFeatureSet lse;
            lse.add(ArmFeatures::FEAT_LSE);
            runLitmus("LSE", lse, false);
        } else
        {
            cout << "A64 litmus store buffering (LSE): 0 run (the host has no FEAT_LSE)" << endl;
        }
        // The control: plain stores. The 00 outcome must be seen on an arm64 host
        const uint controlZeros = runLitmus("control, plain stores, LL/SC", ArmFeatureSet(), true);
        if (IS_ARM64_HOST)
        {
            TESTS_ASSERT(controlZeros > 0);
        } else if (controlZeros == 0)
        {
            cout << "NOTE: the plain store control shows no 00 outcome on this host" << endl;
        }
        cout << "A64 lowering litmus tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// The message passing litmus: the words of the window, the iterations and the
// state of the threads (the same generation protocol as the store buffering litmus)
const uint64 MP_DATA = 0x1000;
const uint64 MP_FLAG = 0x1040;
const uint64 MP_SEEN_FLAG = 0x1100;
const uint64 MP_SEEN_DATA = 0x1140;
const uint MP_WINDOW_BYTES = 0x200;
const uint MP_ITERATIONS = 1000000;
const uint MP_STATE_BYTES = 0x1000;
uint8 gMpStateRaw[2][MP_STATE_BYTES + 16];
uint8 gMpWindow[MP_WINDOW_BYTES];
volatile uint32 gMpGeneration = 0;
volatile uint32 gMpDone[2] = { 0, 0 };

// The 32 bit word of the litmus window at a guest address
uint32 mpWord(uint64 address)
{
    uint32 value = 0;
    memcpy(&value, gMpWindow + (address - 0x1000), 4);
    return value;
}

// Thread 0 (the writer): the data, then the flag, both plain stores of 1
SemanticBlock buildWriter()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)MP_DATA, i64),
                                     SemanticOperand::immediate(1, i32)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)MP_FLAG, i64),
                                     SemanticOperand::immediate(1, i32)));
    return block;
}

// Thread 1 (the reader): the flag, then the data, both plain loads; each value is
// stored to its result word after both loads. The fences are added by the legalizer
SemanticBlock buildReader()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    const SemanticOperand flag = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, flag,
                                     SemanticOperand::immediate((int64)MP_FLAG, i64)));
    const SemanticOperand data = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, data,
                                     SemanticOperand::immediate((int64)MP_DATA, i64)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)MP_SEEN_FLAG, i64),
                                     flag));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)MP_SEEN_DATA, i64),
                                     data));
    return block;
}

// One thread of the litmus: its lowered block, its backend (linked) and its state
struct MpThread {
    loweringdiff::A64NativeBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
};

void* mpRoutine(void* argument)
{
    MpThread& thread = *static_cast<MpThread*>(argument);
    uint8* state = alignedState(gMpStateRaw[thread.m_index]);
    loweringdiff::RowMemory memory(gMpWindow, MP_WINDOW_BYTES, 0x1000);
    for (uint32 generation = 1; generation <= MP_ITERATIONS; generation++)
    {
        while (cAtomic::load(&gMpGeneration) < generation)
        {
        }
        thread.m_backend->run(*thread.m_code, state, memory);
        cAtomic::store(&gMpDone[thread.m_index], generation);
    }
    return NULL;
}

class TestObjectTestA64LoweringMessagePassing : public cTestObject {
public:
    // Legalize a thread block as an AMD64 guest on the A64 target and lower it
    bool lowerThread(loweringdiff::A64NativeBackend& backend, SemanticBlock& block,
                     SemanticLoweredBlock& code, cString& refusal)
    {
        ArchitectureDescriptionPtr guest(new AMD64Architecture());
        SemanticLegalizer legalizer(guest, backend.target());
        try
        {
            legalizer.legalize(block);
        } catch (cException& exception)
        {
            refusal = cString(exception.getMessage());
            return false;
        }
        // The TSO fences of the legalizer must be there (each block has a store or a load)
        uint fences = 0;
        const cList<SemanticInstruction>& list = block.getInstructions();
        for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++)
        {
            if ((*i).getOperation() == SemanticOperation::OP_FENCE)
                fences++;
        }
        TESTS_ASSERT(fences >= 2);
        LitmusRegisterMap map;
        return backend.lower(block, map, code, refusal);
    }

    // The writer and the reader, run MP_ITERATIONS times on two host threads
    void runLitmus()
    {
        loweringdiff::A64NativeBackend backend0;
        loweringdiff::A64NativeBackend backend1;
        SemanticBlock writer = buildWriter();
        SemanticBlock reader = buildReader();
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        cString refusal;
        TESTS_ASSERT(lowerThread(backend0, writer, code0, refusal));
        TESTS_ASSERT(lowerThread(backend1, reader, code1, refusal));

        // Link both blocks on this thread before the threads run them
        loweringdiff::RowMemory memory(gMpWindow, MP_WINDOW_BYTES, 0x1000);
        memset(gMpWindow, 0, MP_WINDOW_BYTES);
        TESTS_ASSERT(backend0.run(code0, alignedState(gMpStateRaw[0]), memory).m_ran);
        TESTS_ASSERT(backend1.run(code1, alignedState(gMpStateRaw[1]), memory).m_ran);

        cAtomic::store(&gMpGeneration, (uint32)0);
        cAtomic::store(&gMpDone[0], (uint32)0);
        cAtomic::store(&gMpDone[1], (uint32)0);

        MpThread threads[2];
        threads[0].m_backend = &backend0;
        threads[0].m_code = &code0;
        threads[0].m_index = 0;
        threads[1].m_backend = &backend1;
        threads[1].m_code = &code1;
        threads[1].m_index = 1;
        cThread workers[2];
        workers[0].execute(mpRoutine, &threads[0]);
        workers[1].execute(mpRoutine, &threads[1]);

        // counts[flag][data] of the reader
        uint counts[2][2] = { { 0, 0 }, { 0, 0 } };
        uint values = 0;
        for (uint32 generation = 1; generation <= MP_ITERATIONS; generation++)
        {
            memset(gMpWindow, 0, MP_WINDOW_BYTES);
            cAtomic::store(&gMpGeneration, generation);
            while ((cAtomic::load(&gMpDone[0]) < generation) ||
                   (cAtomic::load(&gMpDone[1]) < generation))
            {
            }
            const uint32 flag = mpWord(MP_SEEN_FLAG);
            const uint32 data = mpWord(MP_SEEN_DATA);
            if ((flag > 1) || (data > 1))
                values++;
            counts[flag & 1][data & 1]++;
        }
        workers[0].wait();
        workers[1].wait();

        cout << "A64 litmus message passing (x86 TSO mapping): " << MP_ITERATIONS
             << " iterations, flag data = 00: " << counts[0][0] << ", 01: " << counts[0][1]
             << ", 10: " << counts[1][0] << ", 11: " << counts[1][1]
             << ", forbidden 10 " << (counts[1][0] == 0 ? "never seen" : "SEEN") << endl;
        // The forbidden outcome, and a result which is not a boolean (a broken run)
        TESTS_ASSERT(counts[1][0] == 0);
        TESTS_ASSERT(values == 0);
    }

    virtual void test()
    {
        loweringdiff::A64NativeBackend probe;
        cString whyNot;
        if (!probe.available(whyNot))
        {
            cout << whyNot.getBuffer() << endl;
            return;
        }
        runLitmus();
        cout << "A64 lowering message passing litmus passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return cString("TestA64LoweringLitmus message-passing"); }
};

} // namespace

// Instance test objects
TestObjectTestA64LoweringLitmus g_globalTestA64LoweringLitmus;
TestObjectTestA64LoweringMessagePassing g_globalTestA64LoweringMessagePassing;
