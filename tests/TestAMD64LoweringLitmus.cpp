/*
 * TestAMD64LoweringLitmus.cpp
 *
 * The store buffering litmus of the AMD64 lowering of an ARM64 guest, native
 * only. Two host threads run the lowered code of two ARM64 guest blocks:
 *
 *   thread 0:  stlr 1, [X]   ; r0 = ldar [Y]   ; [R0] = r0
 *   thread 1:  stlr 1, [Y]   ; r1 = ldar [X]   ; [R1] = r1
 *
 * ARMv8 forbids r0 == 0 and r1 == 0 (a store-release is ordered before a later
 * load-acquire), while x86 lets a plain load pass an earlier plain store, so the
 * lowering must put a full fence between them. The blocks are legalized for the
 * AMD64 target and run by the AMD64 native backend.
 *
 * The controls, where the 0 0 outcome is allowed and only reported, are the same
 * blocks with ldapr (RCpc) and with a plain store and a plain load. Their counts
 * show whether the harness can observe a reordering on this host.
 *
 * The threads meet at a generation counter, and each spins a pseudo-random 0 to
 * 63 iterations before its run, so they meet at different phases.
 *
 * The test prints SKIP on the hosts without native AMD64 execution (see
 * Amd64NativeBackend::available()).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdint.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "xStl/os/atomic.h"
#include "xStl/os/thread.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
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

// The window of the guest memory: the shared words X and Y, and the results R0 and R1
const uint64 WINDOW_BASE = 0x1000;
const uint WINDOW_BYTES = 0x200;
const uint64 ADDRESS_X = 0x1000;
const uint64 ADDRESS_Y = 0x1040;
const uint64 ADDRESS_R0 = 0x1100;
const uint64 ADDRESS_R1 = 0x1140;

// The iterations of one pair of threads
const uint32 ITERATIONS = 1000000;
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

// The register map of the blocks: the state and memory base registers of the backend
class LitmusRegisterMap : public SemanticRegisterMap {
public:
    LitmusRegisterMap(uint state, uint base) : m_state(state), m_base(base) {}
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return m_state; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return m_base; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    uint m_state;
    uint m_base;
};

// The 32 bit word of the window at a guest address
uint32 windowWord(uint64 address)
{
    uint32 value = 0;
    memcpy(&value, gWindow + (address - WINDOW_BASE), 4);
    return value;
}

// The guest block of one thread: the store of 1 to 'mine', then the load of
// 'other' stored to 'result', with the memory orders of the two accesses
SemanticBlock buildThread(uint64 mine, uint64 other, uint64 result,
                          SemanticOperation::MemoryOrder storeOrder,
                          SemanticOperation::MemoryOrder loadOrder)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);

    SemanticInstruction store(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                              SemanticOperand::immediate((int64)mine, i64),
                              SemanticOperand::immediate(1, i32));
    store.setMemoryOrder(storeOrder);
    block.append(store);

    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401004), 4);
    const SemanticOperand seen = block.newTemporary(i32);
    SemanticInstruction load(SemanticOperation::OP_LOAD, i32, seen,
                             SemanticOperand::immediate((int64)other, i64));
    load.setMemoryOrder(loadOrder);
    block.append(load);
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)result, i64), seen));
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401008));
    return block;
}

// One thread of the test: its lowered block, its backend (linked), its state and its spin seed
struct LitmusThread {
    loweringdiff::Amd64NativeBackend* m_backend;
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

class TestObjectTestAMD64LoweringLitmus : public cTestObject {
public:
    // Legalize a thread block for the AMD64 target and lower it with the backend
    void lowerThread(loweringdiff::Amd64NativeBackend& backend, SemanticBlock block,
                     SemanticLoweredBlock& code)
    {
        ArchitectureDescriptionPtr guest = ArchitectureDescriptionFactory::getArchitecture(
                                        OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        SemanticLegalizer legalizer(guest, backend.target());
        legalizer.legalize(block);
        LitmusRegisterMap map(backend.stateRegister(), backend.memoryBaseRegister());
        cString refusal;
        TESTS_ASSERT(backend.lower(block, map, code, refusal));
    }

    // Run the pair ITERATIONS times. Return the count of the 00 outcome
    uint runLitmus(const char* label, SemanticOperation::MemoryOrder storeOrder,
                   SemanticOperation::MemoryOrder loadOrder)
    {
        loweringdiff::Amd64NativeBackend backend0;
        loweringdiff::Amd64NativeBackend backend1;
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        lowerThread(backend0, buildThread(ADDRESS_X, ADDRESS_Y, ADDRESS_R0,
                                          storeOrder, loadOrder), code0);
        lowerThread(backend1, buildThread(ADDRESS_Y, ADDRESS_X, ADDRESS_R1,
                                          storeOrder, loadOrder), code1);

        // Link both blocks on this thread before the threads run them
        loweringdiff::RowMemory memory(gWindow, WINDOW_BYTES, WINDOW_BASE);
        memset(gWindow, 0, WINDOW_BYTES);
        TESTS_ASSERT(backend0.run(code0, alignedState(gStateRaw[0]), memory).m_ran);
        TESTS_ASSERT(backend1.run(code1, alignedState(gStateRaw[1]), memory).m_ran);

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

        cout << "AMD64 litmus store buffering (" << label << "): " << (uint32)ITERATIONS
             << " iterations, r0 r1 = 00: " << counts[0][0] << ", 01: " << counts[0][1]
             << ", 10: " << counts[1][0] << ", 11 (overlap): " << counts[1][1] << endl;
        TESTS_ASSERT(values == 0);
        return counts[0][0];
    }

    virtual void test()
    {
        loweringdiff::Amd64NativeBackend probe;
        cString whyNot;
        if (!probe.available(whyNot))
        {
            cout << "AMD64 litmus store buffering: SKIP: " << whyNot.getBuffer() << endl;
            return;
        }
        // The controls first: 00 is allowed, so their counts are only reported
        runLitmus("control, plain;plain", SemanticOperation::ORDER_RELAXED,
                  SemanticOperation::ORDER_RELAXED);
        runLitmus("control, stlr;ldapr", SemanticOperation::ORDER_RELEASE,
                  SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT);
        const uint zeros = runLitmus("stlr;ldar", SemanticOperation::ORDER_RELEASE,
                                     SemanticOperation::ORDER_ACQUIRE);
        TESTS_ASSERT(zeros == 0);
        cout << "AMD64 lowering litmus tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestAMD64LoweringLitmus g_globalTestAMD64LoweringLitmus;

} // namespace
