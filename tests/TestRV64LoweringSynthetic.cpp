/*
 * TestRV64LoweringSynthetic.cpp
 *
 * The synthetic integer table (LoweringCasesInteger.h), run through the RV64
 * lowering. Each entry is one IR operation, lowered for the RV64 target at two
 * feature sets (the base RV64GC, and RV64GC with Zba and Zbb), and run on two
 * backends, each printing its own line per set:
 *   - "integer rv64 native" and "integer rv64-base native": the lowered code runs
 *     on the host (riscv64 Linux). Elsewhere the backend is unavailable and says
 *     why;
 *   - "integer rv64 lift-back" and "integer rv64-base lift-back": the words are
 *     decoded and lifted by the RISC-V lifter and interpreted (every host). It is
 *     never counted as a native run.
 * The samples are the ones the A64 and AMD64 tests run, and the expected results
 * are the interpreter's. The counts are in cases (samples). An entry the legalizer
 * refuses ("not supported by the target") or the RV64 lowering has not implemented
 * yet ("the operation is not implemented") is skipped and counted per operation;
 * any other refusal is a failure.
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
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringCasesInteger.h"
#include "LoweringBackendRv64.h"
#include "LoweringDifferential.h"

using integercases::IntegerCase;
using integercases::IntegerCaseTable;

namespace {

// The cases the native run must pass on a riscv64 host, and the cases the
// lift-back must pass on every host, per feature set. Each lowering group that
// covers more of the table raises its constant to the new passed count, so a drop
// of the count fails. The full table is 28207 cases
const uint kRequireNativeIntegerCases = 28207;
const uint kRequireLiftBackIntegerCases = 28207;

// The state of the RV64 runs: s11 is the state, s10 the memory base (the lowering
// contract). The guest registers at 0x100 + 8 * id, the temporaries at 0x300 +
// 16 * n, the program counter at 0x400 and the exit reason at 0x408
class RV64IntegerRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + guestRegister * 8; }
    virtual uint getStateRegister() const { return 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The feature sets of the runs: the base RV64GC, and the hardware set with Zba and
// Zbb added to it
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

RiscvFeatureSet zbbFeatures()
{
    RiscvFeatureSet features = baseFeatures();
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

// The operation of a refusal text: the name between "operation " and '<' (the text
// itself when it has none)
cString operationOf(const char* message)
{
    const char* name = strstr(message, "operation ");
    if (name == NULL)
        return cString(message);
    name += strlen("operation ");
    const char* end = strchr(name, '<');
    if (end == NULL)
        return cString(message);
    char text[64];
    uint length = (uint)(end - name);
    if (length >= sizeof(text))
        length = sizeof(text) - 1;
    memcpy(text, name, length);
    text[length] = '\0';
    return cString(text);
}

// The skip reason of a refusal, or false when the refusal is a failure. The
// legalizer refuses an operation the target does not support, and the RV64
// lowering refuses an operation no group implements yet
bool skipReason(const cString& refusal, cString& reason)
{
    cSArray<char> text = refusal.getASCIIstring();
    const char* message = text.getBuffer();
    if (strstr(message, "not supported by the target") != NULL)
    {
        reason = operationOf(message) + cString(": not supported by the target");
        return true;
    }
    if ((strncmp(message, "RV64 lowering: operation ", 25) == 0) &&
        (strstr(message, "the operation is not implemented") != NULL))
    {
        reason = operationOf(message) + cString(": not implemented by the RV64 lowering");
        return true;
    }
    return false;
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
    void countSkip(uint cases, const cString& reason);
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

void IntegerRun::countSkip(uint cases, const cString& reason)
{
    m_skipped += cases;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        if ((*r).m_reason == reason)
        {
            (*r).m_entries++;
            (*r).m_cases += cases;
            return;
        }
    }
    SkipReason first;
    first.m_reason = reason;
    first.m_entries = 1;
    first.m_cases = cases;
    m_reasons.append(first);
}

void IntegerRun::reportFailure(const char* name, const char* message,
                               const loweringdiff::PreparedInput* inputs, uint count)
{
    fprintf(stderr, "TestRV64LoweringSynthetic: %s %s: %s (inputs", m_label, name, message);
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
    RV64IntegerRegisterMap registerMap;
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
            cString reason;
            if (skipReason(refusal, reason))
            {
                countSkip(entry.m_sampleCount, reason);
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
                countSkip(entry.m_sampleCount - s, failure);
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
// cases passed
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
class TestObjectTestRV64LoweringSynthetic : public cTestObject {
public:
    virtual void test()
    {
        IntegerCaseTable table;
        const RiscvFeatureSet base = baseFeatures();
        const RiscvFeatureSet full = zbbFeatures();

        loweringdiff::RV64NativeBackend nativeBase;
        nativeBase.setFeatures(base);
        runOn(table, nativeBase, "integer rv64-base native", kRequireNativeIntegerCases);
        loweringdiff::RV64NativeBackend nativeFull;
        nativeFull.setFeatures(full);
        runOn(table, nativeFull, "integer rv64 native", kRequireNativeIntegerCases);

        loweringdiff::RV64LiftBackBackend liftBackBase;
        liftBackBase.setFeatures(base);
        runOn(table, liftBackBase, "integer rv64-base lift-back", kRequireLiftBackIntegerCases);
        loweringdiff::RV64LiftBackBackend liftBackFull;
        liftBackFull.setFeatures(full);
        runOn(table, liftBackFull, "integer rv64 lift-back", kRequireLiftBackIntegerCases);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringSynthetic g_globalTestRV64LoweringSynthetic;
