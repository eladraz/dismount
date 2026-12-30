/*
 * TestRV64LoweringSyntheticFloat.cpp
 *
 * The synthetic floating point table (LoweringCasesFloat.h), run through the RV64
 * lowering. Each part (float, convert, classify, round, fused) is printed and
 * counted on its own, on four backends (two feature sets, each native and
 * lift-back):
 *   - "<part> rv64 native" and "<part> rv64-base native": the lowered code runs on
 *     the host (riscv64 Linux). Elsewhere the backend is unavailable and the
 *     suite prints "SKIP: <reason>";
 *   - "<part> rv64 lift-back" and "<part> rv64-base lift-back": the words are
 *     decoded and lifted by the RISC-V lifter and interpreted (every host). It is
 *     never counted as a native run.
 * The base set is RV64GC; the other set adds Zba and Zbb.
 *
 * The samples are the ones the A64 and AMD64 tests run, and the expected results
 * are the interpreter's. The counts are in cases (samples). An entry the lowering
 * refuses for a documented coverage reason (the legalizer's "not supported by the
 * target", or a refusal "not implemented" or without an rm field) is skipped and
 * counted per reason; the first rows of each reason are printed. Any other
 * refusal is a failure.
 *
 * A ROUND_DYNAMIC entry is entered with the rounding mode of the guest's frm. The
 * RV64 backends (LoweringBackendRv64.h) enter every block with nearest even and do
 * not override setDynamicRounding, so only the nearest even run of a dynamic entry
 * is run; its other three modes are counted as skipped with that reason, so the
 * accounting of the cases stays exact.
 *
 * Float results are compared as the runner of the harness compares them: the
 * destination register bit for bit (loweringdiff::runPreparedCase). Every failure
 * fails the test: there is no list of known failures.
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
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringCasesFloat.h"
#include "LoweringBackendRv64.h"
#include "LoweringDifferential.h"

using floatcases::FloatCase;
using floatcases::FloatCaseTable;
using floatcases::FloatOutput;
using floatcases::FloatSample;
using floatcases::KIND_ARM64_UCVTF;
using floatcases::Part;

namespace {

// The cases each part must pass (the run cases less the failed ones), per backend
// and feature set. The passing cases are the nearest even runs (a ROUND_DYNAMIC
// entry runs its nearest even samples only, see the file comment); the skipped
// cases are the legalizer's and the other modes, printed per reason. The floors are
// the counts measured on the devpod (the lift-back, which runs every host); the
// native counts are the ones of the riscv64 host
const uint kRequireNativeFloatCases = 82256;
const uint kRequireNativeConvertCases = 101304;
const uint kRequireNativeClassifyCases = 448;
const uint kRequireNativeRoundCases = 2850;
const uint kRequireNativeFusedCases = 561000;
const uint kRequireLiftBackFloatCases = 82256;
const uint kRequireLiftBackConvertCases = 101304;
const uint kRequireLiftBackClassifyCases = 448;
const uint kRequireLiftBackRoundCases = 2850;
const uint kRequireLiftBackFusedCases = 561000;

// The skipped entries listed per reason
const uint kListedSkipRows = 3;

// The rounding modes of a ROUND_DYNAMIC entry, and the one the RV64 backends enter
// with (index 0, nearest even)
const uint DYNAMIC_MODE_COUNT = 4;
const char* const kDynamicSkipReason =
    "dynamic rounding mode other than nearest even: the RV64 backends enter with nearest even only";

// The cases of an entry: every sample, once per rounding mode of a dynamic entry
uint entryCases(const FloatCase& entry)
{
    const uint modes = (entry.m_rounding == SemanticOperation::ROUND_DYNAMIC) ?
                       DYNAMIC_MODE_COUNT : 1;
    return entry.m_sampleCount * modes;
}

// The refusals that skip an entry: the legalizer's (the target has no lowering of
// the operation), and the RV64 coverage refusals of the groups and the driver
// ("... is not implemented", a rounding mode without an rm field). Any other
// refusal is a failure
bool isRefusalSkip(const cString& refusal, cString& reason)
{
    cSArray<char> text = refusal.getASCIIstring();
    const char* message = text.getBuffer();
    if (strstr(message, "not supported by the target") != NULL)
    {
        reason = cString(message);
        return true;
    }
    if ((strncmp(message, "RV64 lowering: ", 15) == 0) &&
        ((strstr(message, "not implemented") != NULL) ||
         (strstr(message, "has no rm field") != NULL)))
    {
        reason = cString(message);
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

// One part of the table on one backend: the cases, the failures and the skips
class FloatRun {
public:
    FloatRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_run(0), m_failed(0), m_skipped(0) {}

    void runPart(const FloatCaseTable& table, Part part);
    void report();

    uint getRun() const { return m_run; }
    uint getFailed() const { return m_failed; }
    uint getSkipped() const { return m_skipped; }

private:
    void runEntry(const FloatCaseTable& table, const FloatCase& entry);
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
                             const loweringdiff::PreparedInput* inputs, uint count)
{
    fprintf(stderr, "TestRV64LoweringSyntheticFloat: %s %s: %s (inputs", m_label, name,
            message);
    for (uint i = 0; i < count; i++)
        fprintf(stderr, " reg%u=0x%llx", (unsigned)inputs[i].m_guest,
                (unsigned long long)inputs[i].m_value);
    fprintf(stderr, ")\n");
}

// Run one entry: lowered once for its guest, then run on its samples
void FloatRun::runEntry(const FloatCaseTable& table, const FloatCase& entry)
{
    const bool isArm = (entry.m_kind == KIND_ARM64_UCVTF);
    const bool isDynamic = (entry.m_rounding == SemanticOperation::ROUND_DYNAMIC);
    const ArchitectureDescriptionPtr guest = FloatCaseTable::guestOf(entry);
    m_backend.setGuest(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                               OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticBlock block(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                                OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    FloatCaseTable::buildBlock(entry, block);
    if (!isArm)
        block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, 0x80001000ULL + 4));
    // The state layouts of the RV64 target: s11 is the state, s10 the memory base
    const loweringdiff::RiscvRv64StateLayout riscvLayout;
    const loweringdiff::ArmRv64StateLayout armLayout;
    const SemanticRegisterMap& registerMap = isArm ?
                                    static_cast<const SemanticRegisterMap&>(armLayout) :
                                    static_cast<const SemanticRegisterMap&>(riscvLayout);

    SemanticLoweredBlock lowered;
    cString refusal;
    if (!loweringdiff::lowerPrepared(m_backend, guest, block, registerMap, lowered, refusal))
    {
        cString reason;
        if (isRefusalSkip(refusal, reason))
        {
            countSkip(entry.m_name, entryCases(entry), reason);
            return;
        }
        cSArray<char> text = refusal.getASCIIstring();
        loweringdiff::PreparedInput none[1];
        reportFailure(entry.m_name, text.getBuffer(), none, 0);
        m_run += entryCases(entry);
        m_failed += entryCases(entry);
        return;
    }

    for (uint s = 0; s < entry.m_sampleCount; s++)
    {
        const FloatSample& sample = table.getSample(entry, s);
        loweringdiff::PreparedInput inputs[4];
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
                reportFailure(entry.m_name, text.getBuffer(), inputs, count);
                sampleFailed = true;
            }
        }
        if (status == loweringdiff::PREPARED_NOT_RUN)
        {
            countSkip(entry.m_name, entry.m_sampleCount - s, failure);
            break;
        }
        m_run++;
        if (sampleFailed)
            m_failed++;
    }
    // The three rounding modes the backends do not enter with (see the file comment)
    if (isDynamic)
        countSkip(entry.m_name, entry.m_sampleCount * (DYNAMIC_MODE_COUNT - 1),
                  cString(kDynamicSkipReason));
}

void FloatRun::runPart(const FloatCaseTable& table, Part part)
{
    m_backend.setModuleRelative(false);
    for (uint e = 0; e < table.getCount(); e++)
    {
        const FloatCase& entry = table.getCase(e);
        if (entry.m_part == part)
            runEntry(table, entry);
    }
}

void FloatRun::report()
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

// Run one part on one backend. An unavailable backend prints "SKIP" with its reason
// and runs nothing. The run asserts that every case is run or skipped, that no case
// failed, and that at least requiredPassed cases passed
void runOn(const FloatCaseTable& table, Part part, loweringdiff::LoweringBackend& backend,
           const char* label, uint requiredPassed)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << "SKIP: " << label << ": " << text.getBuffer() << endl;
        return;
    }
    FloatRun run(label, backend);
    run.runPart(table, part);
    run.report();
    // Every case of the part (each dynamic entry in every mode) is either run or
    // skipped with its reason
    uint total = 0;
    for (uint e = 0; e < table.getCount(); e++)
    {
        if (table.getCase(e).m_part == part)
        {
            const FloatCase& entry = table.getCase(e);
            total += entry.m_sampleCount *
                     ((entry.m_rounding == SemanticOperation::ROUND_DYNAMIC) ?
                      DYNAMIC_MODE_COUNT : 1);
        }
    }
    TESTS_ASSERT(run.getRun() + run.getSkipped() == total);
    TESTS_ASSERT(run.getFailed() == 0);
    const uint passed = run.getRun() - run.getFailed();
    TESTS_ASSERT(passed >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestRV64LoweringSyntheticFloat : public cTestObject {
public:
    virtual void test()
    {
        FloatCaseTable table;
        RiscvFeatureSet base;
        TESTS_ASSERT(base.parse("rv64gc"));
        RiscvFeatureSet full = base;
        full.add(RiscvFeatures::FEAT_ZBA);
        full.add(RiscvFeatures::FEAT_ZBB);

        loweringdiff::RV64NativeBackend nativeBase;
        nativeBase.setFeatures(base);
        loweringdiff::RV64NativeBackend nativeFull;
        nativeFull.setFeatures(full);
        loweringdiff::RV64LiftBackBackend liftBackBase;
        liftBackBase.setFeatures(base);
        loweringdiff::RV64LiftBackBackend liftBackFull;
        liftBackFull.setFeatures(full);

        runOn(table, floatcases::PART_FLOAT, nativeBase, "float rv64-base native",
              kRequireNativeFloatCases);
        runOn(table, floatcases::PART_FLOAT, nativeFull, "float rv64 native",
              kRequireNativeFloatCases);
        runOn(table, floatcases::PART_FLOAT, liftBackBase, "float rv64-base lift-back",
              kRequireLiftBackFloatCases);
        runOn(table, floatcases::PART_FLOAT, liftBackFull, "float rv64 lift-back",
              kRequireLiftBackFloatCases);

        runOn(table, floatcases::PART_CONVERT, nativeBase, "convert rv64-base native",
              kRequireNativeConvertCases);
        runOn(table, floatcases::PART_CONVERT, nativeFull, "convert rv64 native",
              kRequireNativeConvertCases);
        runOn(table, floatcases::PART_CONVERT, liftBackBase, "convert rv64-base lift-back",
              kRequireLiftBackConvertCases);
        runOn(table, floatcases::PART_CONVERT, liftBackFull, "convert rv64 lift-back",
              kRequireLiftBackConvertCases);

        runOn(table, floatcases::PART_CLASSIFY, nativeBase, "classify rv64-base native",
              kRequireNativeClassifyCases);
        runOn(table, floatcases::PART_CLASSIFY, nativeFull, "classify rv64 native",
              kRequireNativeClassifyCases);
        runOn(table, floatcases::PART_CLASSIFY, liftBackBase, "classify rv64-base lift-back",
              kRequireLiftBackClassifyCases);
        runOn(table, floatcases::PART_CLASSIFY, liftBackFull, "classify rv64 lift-back",
              kRequireLiftBackClassifyCases);

        runOn(table, floatcases::PART_ROUND, nativeBase, "round rv64-base native",
              kRequireNativeRoundCases);
        runOn(table, floatcases::PART_ROUND, nativeFull, "round rv64 native",
              kRequireNativeRoundCases);
        runOn(table, floatcases::PART_ROUND, liftBackBase, "round rv64-base lift-back",
              kRequireLiftBackRoundCases);
        runOn(table, floatcases::PART_ROUND, liftBackFull, "round rv64 lift-back",
              kRequireLiftBackRoundCases);

        runOn(table, floatcases::PART_FUSED, nativeBase, "fused rv64-base native",
              kRequireNativeFusedCases);
        runOn(table, floatcases::PART_FUSED, nativeFull, "fused rv64 native",
              kRequireNativeFusedCases);
        runOn(table, floatcases::PART_FUSED, liftBackBase, "fused rv64-base lift-back",
              kRequireLiftBackFusedCases);
        runOn(table, floatcases::PART_FUSED, liftBackFull, "fused rv64 lift-back",
              kRequireLiftBackFusedCases);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringSyntheticFloat g_globalTestRV64LoweringSyntheticFloat;
