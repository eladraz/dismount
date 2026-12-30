/*
 * TestRV64LoweringRiscv.cpp
 *
 * The RISC-V -> RV64 rows through the RV64 lowering: the base rows and, for the
 * position independent suite, the module rows (LoweringRowsRiscv.h, shared with the
 * A64 suites). Each row is lowered for the RV64 target and run on three backends,
 * each printing its own line:
 *   - "riscv rv64 native" (the Zba and Zbb set, the set of the hardware) and
 *     "riscv rv64-base native" (the base RV64GC): the lowered code runs on a riscv64
 *     Linux host. Elsewhere the backend is unavailable and says why. On such a host
 *     a native suite must pass at least its required count of rows;
 *   - "riscv rv64 lift-back": the words are decoded and lifted and interpreted
 *     (every host, the full feature set). It is never counted as a native run.
 * A row the lowering refuses is skipped with the refusal text, and the report counts
 * the skips by reason. Every row that runs must pass, and the passed count is the
 * count of rows run. The required counts (kRequire...) start at 0 and are raised by
 * each lowering group that covers rows.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/../../tests/tests.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"
#include "LoweringRowsRiscv.h"

namespace {

// The rows the suites must pass: the base rows, the module rows (native runs and the
// lift-back runs), raised as the groups of the lowering land
const uint kRequireBaseRows = 1143;
const uint kRequireModuleRows = 1156;

// The RISC-V rows for the RV64 target: the state is s11 and the memory base s10 (the
// lowering contract). A row the lowering refuses is a skip with its reason
class Rv64RiscvRowSource : public loweringdiff::riscvrows::RiscvRowSource {
public:
    Rv64RiscvRowSource(bool isModule) : loweringdiff::riscvrows::RiscvRowSource(isModule) {}

    virtual const SemanticRegisterMap& registerMap() const { return m_rv64Layout; }

    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        reason = refusal;
        return true;
    }

private:
    loweringdiff::RiscvRv64StateLayout m_rv64Layout;
};

loweringdiff::SuiteConfig rv64RiscvSuiteConfig(const char* label)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestRV64LoweringRiscv";
    config.m_rowsLabel = label;
    config.m_unavailableLabel = label;
    config.m_label = label;
    config.m_passedLine = "RV64 lowering riscv tests passed";
    config.m_mnemonics = loweringdiff::riscvrows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::riscvrows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;
    return config;
}

// Run the rows of one suite on one backend. A native backend must pass a row
void runOn(loweringdiff::LoweringBackend& backend, const char* label, bool isModule,
           bool isNative, uint requiredPassed)
{
    Rv64RiscvRowSource source(isModule);
    const loweringdiff::SuiteConfig config = rv64RiscvSuiteConfig(label);
    loweringdiff::LoweringSuite suite(config, source, backend);
    if (!suite.available())
        return;
    loweringdiff::riscvrows::considerAllRiscv(suite, isModule);
    suite.report();
    // Every row that ran passed (report() fails on a failed row too)
    TESTS_ASSERT(suite.passedRows() == suite.runRows());
    TESTS_ASSERT(suite.passedRows() >= requiredPassed);
    // The floor above is raised as the lowering gains operations: a native
    // suite must then pass that many rows on a riscv64 host
    (void)isNative;
}

// The feature sets of the native runs: the hardware set (Zba and Zbb), and the base
RiscvFeatureSet hardwareFeatures()
{
    RiscvFeatureSet features;
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

} // namespace

// The base suite (isModule false) or the module suite
class TestObjectTestRV64LoweringRiscv : public cTestObject {
public:
    TestObjectTestRV64LoweringRiscv(bool isModule = false) : m_isModule(isModule) {}

    virtual void test()
    {
        const char* prefix = m_isModule ? "riscv module" : "riscv";
        const uint required = m_isModule ? kRequireModuleRows : kRequireBaseRows;
        char label[64];

        loweringdiff::RV64NativeBackend native;
        native.setFeatures(hardwareFeatures());
        snprintf(label, sizeof(label), "%s rv64 native", prefix);
        runOn(native, label, m_isModule, true, required);

        native.setFeatures(RiscvFeatureSet());
        snprintf(label, sizeof(label), "%s rv64-base native", prefix);
        runOn(native, label, m_isModule, true, required);

        // The lift-back loop lowers with the feature set of the backend (the words
        // are decoded with all features): the hardware set and the base
        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(hardwareFeatures());
        snprintf(label, sizeof(label), "%s rv64 lift-back", prefix);
        runOn(liftBack, label, m_isModule, false, required);

        liftBack.setFeatures(RiscvFeatureSet());
        snprintf(label, sizeof(label), "%s rv64-base lift-back", prefix);
        runOn(liftBack, label, m_isModule, false, required);
    }

    // Return the name of the module
    virtual cString getName()
    {
        if (m_isModule)
            return cString("TestRV64LoweringRiscv rv64-module");
        return cString(__FILE__);
    }

private:
    bool m_isModule;
};

TestObjectTestRV64LoweringRiscv g_globalTestRV64LoweringRiscv;
TestObjectTestRV64LoweringRiscv g_globalTestRV64LoweringRiscvModule(true);
