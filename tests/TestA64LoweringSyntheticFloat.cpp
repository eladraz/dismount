/*
 * TestA64LoweringSyntheticFloat.cpp
 *
 * The synthetic floating point table (LoweringCasesFloat.h), run through the A64
 * lowering. Each part of the table (float, convert, classify, round, fused) is
 * printed and counted on its own, on each of two backends:
 *   - "<part> a64 native": the lowered code runs on the host (arm64 Linux and
 *     Apple). Elsewhere the backend is unavailable and says why;
 *   - "<part> a64 lift-back": the words are decoded and lifted by the A64 lifter
 *     and interpreted (every host). It is never counted as a native run.
 * The samples are the ones the AMD64 test runs (the same inputs), and the
 * expected results are the interpreter's (the unlegalized block, interpreted from
 * the same inputs). The counts are in cases (samples). An entry the A64 lowering
 * refuses (the legalizer's "not supported by the target", or an "A64 lowering:"
 * refusal) is skipped and counted per refusal reason; the first rows of each
 * reason are printed. Any other refusal is a failure.
 *
 * Float results are compared as the runner of the harness compares them: the
 * destination register bit for bit (loweringdiff::runPreparedCase). A failing
 * entry class is listed in kKnownFailures: it is counted and printed as "known
 * failure" and does not fail the test, and every other failure does.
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
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "LoweringCasesFloat.h"
#include "LoweringDifferential.h"

using namespace riscvdis;

using floatcases::FloatCase;
using floatcases::FloatCaseTable;
using floatcases::FloatOutput;
using floatcases::FloatSample;
using floatcases::KIND_ARM64_UCVTF;
using floatcases::Part;

namespace {

// The cases each part must pass (the passed cases: the run ones, less the failed
// and the known failures), per backend. The lift-back runs on every host and its
// constants are the counts measured on the host. The native constants are the
// lift-back counts (the same samples and lowering) and are not measured yet: the
// native run needs an arm64 host, and its constants are set from the first run
// there
const uint kRequireNativeFloatCases = 82256;
const uint kRequireNativeConvertCases = 97539;
const uint kRequireNativeClassifyCases = 448;
const uint kRequireNativeRoundCases = 2850;
const uint kRequireNativeFusedCases = 561000;
const uint kRequireLiftBackFloatCases = 82256;
const uint kRequireLiftBackConvertCases = 97539;
const uint kRequireLiftBackClassifyCases = 448;
const uint kRequireLiftBackRoundCases = 2850;
const uint kRequireLiftBackFusedCases = 561000;

// The skipped entries listed per refusal reason
const uint kListedSkipRows = 3;

// The known failures: a failing entry class (its name and part, and the guest of
// its entry) that is counted and printed, and does not fail the test. The list is
// empty when every entry passes
struct KnownFailure {
    Part m_part;
    const char* m_name;
    const char* m_reason;
};
// No entry class is a known failure now; the sentinel keeps the list well formed
const KnownFailure kKnownFailures[] = {
    { floatcases::PART_FLOAT, NULL, NULL }
};
const uint KNOWN_FAILURE_COUNT = sizeof(kKnownFailures) / sizeof(kKnownFailures[0]);

// The state of the A64 runs: x28 is the state, x27 the memory base (the lowering
// contract). The guest registers as the AMD64 test lays them out (the integer
// registers at 8 bytes, the floating point registers at 8 bytes from 0x2000, the
// A64 vector registers d0 to d31 at 16 bytes from 0x2000), the temporaries at
// 0x400 + 16 * n, the program counter at 0x100 and the exit reason at 0x110
class A64FloatRegisterMap : public SemanticRegisterMap {
public:
    A64FloatRegisterMap(bool isArm) : m_isArm(isArm) {}
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if (m_isArm)
        {
            if ((guestRegister >= armdis::ARM64_REG_X0) && (guestRegister <= armdis::ARM64_REG_X30))
                return (guestRegister - armdis::ARM64_REG_X0) * 8;
            // The D, V, Q names of a vector register and its scalable parent Z share
            // its slot
            if ((guestRegister >= armdis::ARM64_REG_D0) && (guestRegister <= armdis::ARM64_REG_D31))
                return 0x2000 + (guestRegister - armdis::ARM64_REG_D0) * 16;
            if ((guestRegister >= armdis::ARM64_REG_V0) && (guestRegister <= armdis::ARM64_REG_V31))
                return 0x2000 + (guestRegister - armdis::ARM64_REG_V0) * 16;
            if ((guestRegister >= armdis::ARM64_REG_Q0) && (guestRegister <= armdis::ARM64_REG_Q31))
                return 0x2000 + (guestRegister - armdis::ARM64_REG_Q0) * 16;
            if ((guestRegister >= armdis::ARM64_REG_Z0) && (guestRegister <= armdis::ARM64_REG_Z31))
                return 0x2000 + (guestRegister - armdis::ARM64_REG_Z0) * 16;
        } else
        {
            if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
                return (guestRegister - RISCV_REG_X0) * 8;
            if ((guestRegister >= RISCV_REG_F0) && (guestRegister <= RISCV_REG_F31))
                return 0x2000 + (guestRegister - RISCV_REG_F0) * 8;
        }
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x400 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
private:
    bool m_isArm;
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

// Is the entry class of 'entry' a known failure (its part and name)
bool isKnownFailure(const FloatCase& entry, const char** reason)
{
    for (uint k = 0; k < KNOWN_FAILURE_COUNT; k++)
    {
        if ((kKnownFailures[k].m_part == entry.m_part) &&
            (kKnownFailures[k].m_name != NULL) &&
            (strcmp(kKnownFailures[k].m_name, entry.m_name) == 0))
        {
            *reason = kKnownFailures[k].m_reason;
            return true;
        }
    }
    return false;
}

// The skips of one reason: the entries and the cases they skip
struct SkipReason {
    cString m_reason;
    uint m_entries;
    uint m_cases;
};

// One part of the table on one backend: the cases, the failures, the known
// failures and the skips
class FloatRun {
public:
    FloatRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_run(0), m_failed(0), m_known(0),
        m_skipped(0) {}

    void runPart(const FloatCaseTable& table, Part part);
    void report();

    uint getRun() const { return m_run; }
    uint getFailed() const { return m_failed; }
    uint getKnown() const { return m_known; }
    uint getSkipped() const { return m_skipped; }

private:
    void countSkip(const char* name, uint cases, const cString& reason);
    void reportFailure(const char* name, const char* message,
                       const loweringdiff::PreparedInput* inputs, uint count,
                       const char* known);

    const char* m_label;
    loweringdiff::LoweringBackend& m_backend;
    // The cases run (failed or not), the failures, the known failures and the
    // skipped cases
    uint m_run;
    uint m_failed;
    uint m_known;
    uint m_skipped;
    cList<SkipReason> m_reasons;
};

void FloatRun::countSkip(const char* name, uint cases, const cString& reason)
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

void FloatRun::reportFailure(const char* name, const char* message,
                             const loweringdiff::PreparedInput* inputs, uint count,
                             const char* known)
{
    fprintf(stderr, "TestA64LoweringSyntheticFloat: %s %s%s%s%s: %s (inputs", m_label, name,
            (known != NULL) ? " (known failure: " : "", (known != NULL) ? known : "",
            (known != NULL) ? ")" : "", message);
    for (uint i = 0; i < count; i++)
        fprintf(stderr, " reg%u=0x%llx", (unsigned)inputs[i].m_guest,
                (unsigned long long)inputs[i].m_value);
    fprintf(stderr, ")\n");
}

void FloatRun::runPart(const FloatCaseTable& table, Part part)
{
    m_backend.setModuleRelative(false);
    for (uint e = 0; e < table.getCount(); e++)
    {
        const FloatCase& entry = table.getCase(e);
        if (entry.m_part != part)
            continue;
        const bool isArm = (entry.m_kind == KIND_ARM64_UCVTF);
        const ArchitectureDescriptionPtr guest = FloatCaseTable::guestOf(entry);
        m_backend.setGuest(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                                   OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const A64FloatRegisterMap registerMap(isArm);
        SemanticBlock block(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        FloatCaseTable::buildBlock(entry, block);
        // The fall through of the blocks (the A64 entry keeps its lifted one)
        if (!isArm)
            block.setFallThroughAddress(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_64, 0x80001000ULL + 4));

        SemanticLoweredBlock lowered;
        cString refusal;
        if (!loweringdiff::lowerPrepared(m_backend, guest, block, registerMap, lowered,
                                         refusal))
        {
            if (isRefusalSkip(refusal))
            {
                countSkip(entry.m_name, entry.m_sampleCount, refusal);
                continue;
            }
            cSArray<char> text = refusal.getASCIIstring();
            loweringdiff::PreparedInput none[1];
            reportFailure(entry.m_name, text.getBuffer(), none, 0, NULL);
            m_run += entry.m_sampleCount;
            m_failed += entry.m_sampleCount;
            continue;
        }

        const char* known = NULL;
        const bool isKnown = isKnownFailure(entry, &known);
        for (uint s = 0; s < entry.m_sampleCount; s++)
        {
            const FloatSample& sample = table.getSample(entry, s);
            loweringdiff::PreparedInput inputs[3];
            const uint count = FloatCaseTable::getInputs(entry, sample, inputs);
            bool sampleFailed = false;
            cString failure;
            loweringdiff::PreparedStatus status = loweringdiff::PREPARED_PASSED;
            // Every result of the entry is compared (a compare has two)
            for (uint o = 0; (o < entry.m_outputCount) && !sampleFailed; o++)
            {
                const FloatOutput& output = entry.m_outputs[o];
                status = loweringdiff::runPreparedCase(m_backend, lowered, registerMap,
                        block, guest, inputs, count, output.m_guest, output.m_bits, failure);
                if (status == loweringdiff::PREPARED_NOT_RUN)
                    break;
                if (status == loweringdiff::PREPARED_FAILED)
                {
                    cSArray<char> text = failure.getASCIIstring();
                    reportFailure(entry.m_name, text.getBuffer(), inputs, count,
                                  isKnown ? known : NULL);
                    sampleFailed = true;
                }
            }
            if (status == loweringdiff::PREPARED_NOT_RUN)
            {
                countSkip(entry.m_name, entry.m_sampleCount - s, failure);
                break;
            }
            m_run++;
            if (sampleFailed && isKnown)
                m_known++;
            else if (sampleFailed)
                m_failed++;
        }
    }
}

void FloatRun::report()
{
    cout << m_label << ": " << m_run << " run, " << m_failed << " failed, "
         << m_known << " known failure, " << m_skipped << " skipped" << endl;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        cSArray<char> text = (*r).m_reason.getASCIIstring();
        cout << m_label << " skip reason (" << (*r).m_entries << " entries, "
             << (*r).m_cases << " cases): " << text.getBuffer() << endl;
    }
}

// Run one part on one backend. An unavailable backend prints its reason and runs
// nothing. The run asserts that every case is run or skipped, that no case failed
// outside the known failures, and that at least requiredPassed cases passed
void runOn(const FloatCaseTable& table, Part part, loweringdiff::LoweringBackend& backend,
           const char* label, uint requiredPassed)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 run, 0 failed, 0 known failure, 0 skipped ("
             << text.getBuffer() << ")" << endl;
        return;
    }
    FloatRun run(label, backend);
    run.runPart(table, part);
    run.report();
    // Every case of the part is either run or skipped with its reason
    uint total = 0;
    for (uint e = 0; e < table.getCount(); e++)
    {
        if (table.getCase(e).m_part == part)
            total += table.getCase(e).m_sampleCount;
    }
    TESTS_ASSERT(run.getRun() + run.getSkipped() == total);
    TESTS_ASSERT(run.getFailed() == 0);
    const uint passed = run.getRun() - run.getFailed() - run.getKnown();
    TESTS_ASSERT(passed >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestA64LoweringSyntheticFloat : public cTestObject {
public:
    virtual void test()
    {
        FloatCaseTable table;
        loweringdiff::A64NativeBackend native;
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(table, floatcases::PART_FLOAT, native, "float a64 native",
              kRequireNativeFloatCases);
        runOn(table, floatcases::PART_FLOAT, liftBack, "float a64 lift-back",
              kRequireLiftBackFloatCases);
        runOn(table, floatcases::PART_CONVERT, native, "convert a64 native",
              kRequireNativeConvertCases);
        runOn(table, floatcases::PART_CONVERT, liftBack, "convert a64 lift-back",
              kRequireLiftBackConvertCases);
        runOn(table, floatcases::PART_CLASSIFY, native, "classify a64 native",
              kRequireNativeClassifyCases);
        runOn(table, floatcases::PART_CLASSIFY, liftBack, "classify a64 lift-back",
              kRequireLiftBackClassifyCases);
        runOn(table, floatcases::PART_ROUND, native, "round a64 native",
              kRequireNativeRoundCases);
        runOn(table, floatcases::PART_ROUND, liftBack, "round a64 lift-back",
              kRequireLiftBackRoundCases);
        runOn(table, floatcases::PART_FUSED, native, "fused a64 native",
              kRequireNativeFusedCases);
        runOn(table, floatcases::PART_FUSED, liftBack, "fused a64 lift-back",
              kRequireLiftBackFusedCases);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringSyntheticFloat g_globalTestA64LoweringSyntheticFloat;
