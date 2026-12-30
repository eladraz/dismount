/*
 * TestA64LoweringSynthetic.cpp
 *
 * The synthetic integer table (LoweringCasesInteger.h), run through the A64
 * lowering. Each entry is one IR operation, lowered for the A64 target and run on
 * two backends, each printing its own line:
 *   - "integer a64 native": the lowered code runs on the host (arm64 Linux and
 *     Apple). Elsewhere the backend is unavailable and says why;
 *   - "integer a64 lift-back": the words are decoded and lifted by the A64 lifter
 *     and interpreted (every host). It is never counted as a native run.
 * The samples are the ones the AMD64 test runs (the same inputs), and the
 * expected results are the interpreter's. The counts are in cases (samples). An
 * entry the A64 lowering refuses (the legalizer's "not supported by the target",
 * or an "A64 lowering:" refusal) is skipped and counted per refusal reason, the
 * first rows of each reason are printed. Any other refusal is a failure.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "LoweringCasesInteger.h"
#include "LoweringDifferential.h"

using integercases::IntegerCase;
using integercases::IntegerCaseTable;

namespace {

// The cases the native run must pass on an arm64 host, and the cases the lift-back
// must pass on every host. Each lowering group that covers more of the table
// raises its constant to the new passed count, so a drop of the count fails
const uint kRequireNativeIntegerCases = 28207;
const uint kRequireLiftBackIntegerCases = 28207;

// The skipped entries listed per refusal reason
const uint kListedSkipRows = 3;

// The state of the A64 runs: x28 is the state, x27 the memory base (the lowering
// contract). The guest registers at 0x1000 + 8 * id, the temporaries at 0x200 +
// 16 * n, the program counter at 0x100 and the exit reason at 0x110
class A64IntegerRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x1000 + guestRegister * 8; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The refusals that skip an entry: the legalizer's (the target has no lowering of
// the operation) and the A64 lowering's (an operation it has not covered yet)
bool isRefusalSkip(const cString& refusal)
{
    cSArray<char> text = refusal.getASCIIstring();
    const char* message = text.getBuffer();
    return (strstr(message, "not supported by the target") != NULL) ||
           (strncmp(message, "A64 lowering:", 13) == 0);
}

// The skips of one reason: the entries and the cases they skip
struct SkipReason {
    cString m_reason;
    uint m_entries;
    uint m_cases;
};

// One run of the table on one backend: the cases, the failures and the skips
class IntegerRun {
public:
    IntegerRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_run(0), m_failed(0), m_skipped(0) {}

    void runTable(const IntegerCaseTable& table);
    void report();

    uint getRun() const { return m_run; }
    uint getFailed() const { return m_failed; }
    uint getSkipped() const { return m_skipped; }

private:
    void countSkip(const char* name, uint cases, const cString& reason);
    void reportFailure(const char* name, const char* message,
                       const loweringdiff::PreparedInput* inputs, uint count);

    const char* m_label;
    loweringdiff::LoweringBackend& m_backend;
    // The cases run (failed or not), the failures and the skipped cases
    uint m_run;
    uint m_failed;
    uint m_skipped;
    cList<SkipReason> m_reasons;
};

void IntegerRun::countSkip(const char* name, uint cases, const cString& reason)
{
    m_skipped += cases;
    uint entries = 0;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        if ((*r).m_reason == reason)
        {
            (*r).m_entries++;
            (*r).m_cases += cases;
            entries = (*r).m_entries;
        }
    }
    if (entries == 0)
    {
        SkipReason first;
        first.m_reason = reason;
        first.m_entries = 1;
        first.m_cases = cases;
        m_reasons.append(first);
        entries = 1;
    }
    if (entries <= kListedSkipRows)
    {
        cSArray<char> text = reason.getASCIIstring();
        cout << m_label << " skip: " << name << ": " << text.getBuffer() << endl;
    }
}

void IntegerRun::reportFailure(const char* name, const char* message,
                               const loweringdiff::PreparedInput* inputs, uint count)
{
    fprintf(stderr, "TestA64LoweringSynthetic: %s %s: %s (inputs", m_label, name, message);
    for (uint i = 0; i < count; i++)
        fprintf(stderr, " reg%u=0x%llx", (unsigned)inputs[i].m_guest,
                (unsigned long long)inputs[i].m_value);
    fprintf(stderr, ")\n");
}

void IntegerRun::runTable(const IntegerCaseTable& table)
{
    const ArchitectureDescriptionPtr guest = ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
    m_backend.setModuleRelative(false);
    m_backend.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    A64IntegerRegisterMap registerMap;
    for (uint e = 0; e < table.getCount(); e++)
    {
        const IntegerCase& entry = table.getCase(e);
        char name[160];
        IntegerCaseTable::describe(entry, name, sizeof(name));
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        IntegerCaseTable::buildBlock(entry, block);

        SemanticLoweredBlock lowered;
        cString refusal;
        if (!loweringdiff::lowerPrepared(m_backend, guest, block, registerMap, lowered,
                                         refusal))
        {
            if (isRefusalSkip(refusal))
            {
                countSkip(name, entry.m_sampleCount, refusal);
                continue;
            }
            cSArray<char> text = refusal.getASCIIstring();
            loweringdiff::PreparedInput none[1];
            reportFailure(name, text.getBuffer(), none, 0);
            m_run += entry.m_sampleCount;
            m_failed += entry.m_sampleCount;
            continue;
        }

        for (uint s = 0; s < entry.m_sampleCount; s++)
        {
            loweringdiff::PreparedInput inputs[3];
            const uint count = IntegerCaseTable::getInputs(entry, table.getSample(entry, s),
                                                           inputs);
            cString failure;
            const loweringdiff::PreparedStatus status = loweringdiff::runPreparedCase(
                    m_backend, lowered, registerMap, block, guest, inputs, count,
                    integercases::DEST, entry.m_bits, failure);
            if (status == loweringdiff::PREPARED_NOT_RUN)
            {
                countSkip(name, entry.m_sampleCount - s, failure);
                break;
            }
            m_run++;
            if (status == loweringdiff::PREPARED_FAILED)
            {
                cSArray<char> text = failure.getASCIIstring();
                reportFailure(name, text.getBuffer(), inputs, count);
                m_failed++;
            }
        }
    }
}

void IntegerRun::report()
{
    cout << m_label << ": " << m_run << " run, " << m_failed << " failed, "
         << m_skipped << " skipped" << endl;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        cSArray<char> text = (*r).m_reason.getASCIIstring();
        cout << m_label << " skip reason (" << (*r).m_entries << " entries, "
             << (*r).m_cases << " cases): " << text.getBuffer() << endl;
    }
}

// Run the table on one backend. An unavailable backend prints its reason and runs
// nothing. The run asserts that no case failed and that at least requiredPassed
// cases passed (and, when the backend ran, that some did)
void runOn(const IntegerCaseTable& table, loweringdiff::LoweringBackend& backend,
           const char* label, uint requiredPassed)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 run, 0 failed, 0 skipped (" << text.getBuffer() << ")" << endl;
        return;
    }
    IntegerRun run(label, backend);
    run.runTable(table);
    run.report();
    // Every case of the table is either run or skipped with its reason
    uint total = 0;
    for (uint e = 0; e < table.getCount(); e++)
        total += table.getCase(e).m_sampleCount;
    TESTS_ASSERT(run.getRun() + run.getSkipped() == total);
    TESTS_ASSERT(run.getFailed() == 0);
    const uint passed = run.getRun() - run.getFailed();
    TESTS_ASSERT(passed >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestA64LoweringSynthetic : public cTestObject {
public:
    virtual void test()
    {
        IntegerCaseTable table;
        loweringdiff::A64NativeBackend native;
        runOn(table, native, "integer a64 native", kRequireNativeIntegerCases);
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(table, liftBack, "integer a64 lift-back", kRequireLiftBackIntegerCases);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringSynthetic g_globalTestA64LoweringSynthetic;
