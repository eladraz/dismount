/*
 * TestA64LoweringCarry.cpp
 *
 * The add-with-carry rows through the A64 lowering: the A64 words of adc, adcs,
 * sbc and sbcs, and of ngc and ngcs, in 32 and 64 bits (LoweringCasesCarry.h).
 * Each word is decoded and lifted to the semantic IR, legalized and lowered for
 * the A64 target, and run on two backends, each printing its own line:
 *   - "integer arm64 carry a64 native": the lowered code runs on the host (arm64
 *     Linux and Apple). Elsewhere the backend is unavailable and says why;
 *   - "integer arm64 carry a64 lift-back": the words are decoded and lifted by the
 *     A64 lifter and interpreted (every host). It is never counted as a native run.
 * The oracle is the interpreter on the lifted block. Each case compares the exit,
 * x0-x30 and the flags N, Z, C and V. A case has the edge pairs of the two sources
 * with the carry, then random sources: CASES_PER_ROW cases per word, so the
 * counts are 2592 (the AMD64 test runs the same words and edge pairs).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "LoweringCasesCarry.h"
#include "LoweringDifferential.h"

namespace {

// The cases the native run must pass on an arm64 host, and the lift-back on every
// host: the twelve words, each with CASES_PER_ROW cases (216)
const uint kRequireCarryCases = 2592;

// The guest address of the blocks (the fall through is 4 bytes after it)
const uint64 ROW_ADDRESS = 0x80001000ULL;

// The memory of the interpreter: the blocks of the carry rows don't access it
class CarryNoMemory : public SemanticMemory {
public:
    virtual bool read(uint64, uint8*, uint) { return false; }
    virtual bool write(uint64, const uint8*, uint) { return false; }
};

// The state buffer of the runs, 16 byte aligned
uint8* carryState()
{
    static uint8 raw[loweringdiff::STATE_BUFFER_SIZE + 16];
    return reinterpret_cast<uint8*>((((uintptr_t)raw) + 15) & ~(uintptr_t)15);
}

uint64 load64(const uint8* state, uint offset)
{
    uint64 value = 0;
    memcpy(&value, state + offset, 8);
    return value;
}

void store64(uint8* state, uint offset, uint64 value)
{
    memcpy(state + offset, &value, 8);
}

// The outcome of the runs of one backend
class CarryRun {
public:
    CarryRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_run(0), m_failed(0), m_skipped(0) {}

    void runRows();
    void report();

    uint getRun() const { return m_run; }
    uint getFailed() const { return m_failed; }
    uint getSkipped() const { return m_skipped; }

private:
    void runRow(const carrycases::CarryRow& row);
    loweringdiff::PreparedStatus runCase(const carrycases::CarryRow& row,
                                         const ArchitectureDescriptionPtr& arm,
                                         const SemanticBlock& block,
                                         const SemanticLoweredBlock& lowered,
                                         const loweringdiff::ArmA64StateLayout& layout,
                                         uint64 x1, uint64 x2, uint carry,
                                         loweringdiff::EdgeRandom& random,
                                         cString& failure);
    void reportFailure(const carrycases::CarryRow& row, const char* message);

    const char* m_label;
    loweringdiff::LoweringBackend& m_backend;
    // The cases run (passed or failed), the failures and the skipped cases
    uint m_run;
    uint m_failed;
    uint m_skipped;
};

void CarryRun::reportFailure(const carrycases::CarryRow& row, const char* message)
{
    fprintf(stderr, "TestA64LoweringCarry: %s %s: %s\n", m_label, row.m_name, message);
    m_failed++;
}

void CarryRun::runRows()
{
    uint count = 0;
    const carrycases::CarryRow* rows = carrycases::getRows(count);
    m_backend.setModuleRelative(false);
    m_backend.setGuest(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    for (uint r = 0; r < count; r++)
        runRow(rows[r]);
}

void CarryRun::runRow(const carrycases::CarryRow& row)
{
    ArchitectureDescriptionPtr arm(new Arm64Architecture(128, 128));
    ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, arm);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    ArmOpcodePtr opcode = ArmStreamDisassembler::decode(
            ArmInstructionSet::ARM_A64, row.m_word, 4, ROW_ADDRESS, ArmFeatureSet::all());
    if (opcode.getPointer() == NULL)
    {
        reportFailure(row, "the word doesn't decode");
        return;
    }
    lifter.lift(OpcodePtr((Opcode*)opcode.getPointer(), SMARTPTR_DESTRUCT_NONE), block);
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, ROW_ADDRESS + 4));
    bool isAddCarry = false;
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        isAddCarry = isAddCarry || ((*i).getOperation() == SemanticOperation::OP_ADD_CARRY);
    }
    if (!isAddCarry)
    {
        reportFailure(row, "the lifted block has no OP_ADD_CARRY");
        return;
    }

    // The legalized copy is lowered for the target (the oracle is the block itself)
    SemanticLoweredBlock lowered;
    cString refusal;
    loweringdiff::ArmA64StateLayout layout;
    if (!loweringdiff::lowerPrepared(m_backend, arm, block, layout, lowered, refusal))
    {
        cSArray<char> text = refusal.getASCIIstring();
        reportFailure(row, text.getBuffer());
        return;
    }

    loweringdiff::EdgeRandom random(carrycases::EDGES, carrycases::EDGE_COUNT);
    for (uint c = 0; c < carrycases::CASES_PER_ROW; c++)
    {
        uint64 x1 = 0;
        uint64 x2 = 0;
        uint carry = 0;
        if (c < carrycases::EDGE_CASES)
        {
            carrycases::edgeCase(c, x1, x2, carry);
        }
        else
        {
            x1 = random.next();
            x2 = random.next();
            carry = (uint)(random.next() & 1);
        }
        cString failure;
        const loweringdiff::PreparedStatus status = runCase(row, arm, block, lowered,
                                                            layout, x1, x2, carry, random,
                                                            failure);
        if (status == loweringdiff::PREPARED_NOT_RUN)
        {
            m_skipped += carrycases::CASES_PER_ROW - c;
            break;
        }
        m_run++;
        if (status == loweringdiff::PREPARED_FAILED)
        {
            cSArray<char> text = failure.getASCIIstring();
            reportFailure(row, text.getBuffer());
        }
    }
}

// One case: the sources x1 and x2 (the carry is set), the other registers random
// and the flags N, Z and V random. The lowered code runs on the state; the lifted
// block is interpreted from the same inputs, and the two results are compared
loweringdiff::PreparedStatus CarryRun::runCase(const carrycases::CarryRow& row,
                                               const ArchitectureDescriptionPtr& arm,
                                               const SemanticBlock& block,
                                               const SemanticLoweredBlock& lowered,
                                               const loweringdiff::ArmA64StateLayout& layout,
                                               uint64 x1, uint64 x2, uint carry,
                                               loweringdiff::EdgeRandom& random,
                                               cString& failure)
{
    uint64 xs[31];
    for (uint i = 0; i < 31; i++)
        xs[i] = random.next();
    xs[1] = x1;
    xs[2] = x2;
    const uint64 bits = random.next();
    const uint64 flags[4] = {
        bits & 1,           // N
        (bits >> 1) & 1,    // Z
        carry & 1,          // C
        (bits >> 2) & 1     // V
    };
    const uint kinds[4] = {
        armdis::ARM64_REG_N, armdis::ARM64_REG_Z, armdis::ARM64_REG_C, armdis::ARM64_REG_V
    };

    // The oracle: the lifted block interpreted from the same inputs
    CarryNoMemory memory;
    SemanticInterpreter interpreter(arm, memory);
    for (uint i = 0; i < 31; i++)
        interpreter.setRegister(armdis::ARM64_REG_X0 + i, SemanticValue(xs[i]));
    for (uint f = 0; f < 4; f++)
        interpreter.setRegister(kinds[f], SemanticValue(flags[f]));
    const SemanticInterpreter::ExitReason reason = interpreter.run(block);

    // The native run: the state holds the same inputs
    uint8* state = carryState();
    memset(state, 0, loweringdiff::STATE_CLEAR_SIZE);
    for (uint i = 0; i < 31; i++)
        store64(state, layout.getStateOffset(armdis::ARM64_REG_X0 + i), xs[i]);
    for (uint f = 0; f < 4; f++)
        store64(state, layout.getStateOffset(kinds[f]), flags[f]);
    uint8 window[16];
    memset(window, 0, sizeof(window));
    loweringdiff::RowMemory memoryWindow(window, sizeof(window), 0, 0);
    const loweringdiff::RunResult native = m_backend.run(lowered, state, memoryWindow);
    if (!native.m_ran)
    {
        failure = cString("no executable memory (the host won't map it)");
        return loweringdiff::PREPARED_NOT_RUN;
    }
    if (native.m_error != NULL)
    {
        failure = cString(native.m_error);
        return loweringdiff::PREPARED_FAILED;
    }

    char text[256];
    const bool sameExit = (reason == SemanticInterpreter::EXIT_FALL_THROUGH) &&
        (native.m_kind == loweringdiff::RUN_LABEL) &&
        (native.m_address == interpreter.getNextAddress());
    if (!sameExit)
    {
        snprintf(text, sizeof(text), "the exit differs from the interpreter (x1 0x%llx "
                 "x2 0x%llx carry %u)", (unsigned long long)x1, (unsigned long long)x2,
                 carry);
        failure = cString(text);
        return loweringdiff::PREPARED_FAILED;
    }
    for (uint i = 0; i < 31; i++)
    {
        const uint64 expected = interpreter.getRegister(armdis::ARM64_REG_X0 + i).getWord(0);
        const uint64 actual = load64(state, layout.getStateOffset(armdis::ARM64_REG_X0 + i));
        if (expected != actual)
        {
            snprintf(text, sizeof(text), "x%u differs from the interpreter (native 0x%llx, "
                     "interpreter 0x%llx; x1 0x%llx x2 0x%llx carry %u)", (unsigned)i,
                     (unsigned long long)actual, (unsigned long long)expected,
                     (unsigned long long)x1, (unsigned long long)x2, carry);
            failure = cString(text);
            return loweringdiff::PREPARED_FAILED;
        }
    }
    for (uint f = 0; f < 4; f++)
    {
        const uint64 expected = interpreter.getRegister(kinds[f]).getWord(0) & 1;
        const uint64 actual = load64(state, layout.getStateOffset(kinds[f])) & 1;
        if (expected != actual)
        {
            snprintf(text, sizeof(text), "flag %u differs from the interpreter (x1 0x%llx "
                     "x2 0x%llx carry %u)", (unsigned)f, (unsigned long long)x1,
                     (unsigned long long)x2, carry);
            failure = cString(text);
            return loweringdiff::PREPARED_FAILED;
        }
    }
    return loweringdiff::PREPARED_PASSED;
}

void CarryRun::report()
{
    cout << m_label << ": " << m_run << " run, " << m_failed << " failed, "
         << m_skipped << " skipped" << endl;
}

// Run the words on one backend. An unavailable backend prints its reason and runs
// nothing. Otherwise every case runs (none skipped, none failed) and the count is
// the pinned one
void runOn(loweringdiff::LoweringBackend& backend, const char* label)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 run, 0 failed, 0 skipped (" << text.getBuffer() << ")" << endl;
        return;
    }
    CarryRun run(label, backend);
    run.runRows();
    run.report();
    uint count = 0;
    carrycases::getRows(count);
    TESTS_ASSERT(run.getRun() + run.getSkipped() == count * carrycases::CASES_PER_ROW);
    TESTS_ASSERT(run.getFailed() == 0);
    TESTS_ASSERT(run.getRun() == kRequireCarryCases);
}

} // namespace

// Instance test object
class TestObjectTestA64LoweringCarry : public cTestObject {
public:
    virtual void test()
    {
        loweringdiff::A64NativeBackend native;
        runOn(native, "integer arm64 carry a64 native");
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(liftBack, "integer arm64 carry a64 lift-back");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringCarry g_globalTestA64LoweringCarry;
