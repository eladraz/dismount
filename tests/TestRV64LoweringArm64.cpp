/*
 * TestRV64LoweringArm64.cpp
 *
 * The ARM64 -> RV64 identity rows through the RV64 lowering. The rows and their row
 * source are in LoweringRowsArm64.h/.cpp, shared with the A64 suite
 * (TestA64LoweringArm64.cpp). Each row is lowered for the RV64 target and run on
 * three backends, each printing its own line:
 *   - "arm64 rv64 native" (the Zba and Zbb set) and "arm64 rv64-base native" (the base
 *     RV64GC): the lowered code runs on a riscv64 Linux host. Elsewhere the backend is
 *     unavailable and says why. On such a host a native suite must pass a row;
 *   - "arm64 rv64 lift-back": the words are decoded, lifted and interpreted (every
 *     host). It is never counted as a native run.
 * A row the lowering refuses is skipped with the refusal text, and the report counts
 * the skips by reason. Every row that runs must pass. The required counts start at 0
 * and are raised by each lowering group that covers rows.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/../../tests/tests.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"
#include "LoweringRowsArm64.h"

namespace {

// The rows the suites must pass, raised as the lowering groups land
const uint kRequireRows = 1794;

// The ARM64 rows for the RV64 target: the state is s11 and the memory base s10
class Rv64ArmRowSource : public loweringdiff::arm64rows::ArmRowSource {
public:
    virtual const SemanticRegisterMap& registerMap() const { return m_rv64Layout; }

    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        reason = refusal;
        return true;
    }

private:
    loweringdiff::ArmRv64StateLayout m_rv64Layout;
};

loweringdiff::SuiteConfig rv64ArmSuiteConfig(const char* label)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestRV64LoweringArm64";
    config.m_rowsLabel = label;
    config.m_unavailableLabel = label;
    config.m_label = label;
    config.m_passedLine = "RV64 lowering arm64 tests passed";
    config.m_mnemonics = loweringdiff::arm64rows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::arm64rows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;
    return config;
}

// Run the rows on one backend. A native backend must pass a row
void runOn(loweringdiff::LoweringBackend& backend, const char* label, bool isNative)
{
    Rv64ArmRowSource source;
    const loweringdiff::SuiteConfig config = rv64ArmSuiteConfig(label);
    loweringdiff::LoweringSuite suite(config, source, backend);
    if (!suite.available())
        return;
    loweringdiff::arm64rows::considerAll(suite);
    suite.report();
    TESTS_ASSERT(suite.passedRows() == suite.runRows());
    TESTS_ASSERT(suite.passedRows() >= kRequireRows);
    // The floor above is raised as the lowering gains operations: a native
    // suite must then pass that many rows on a riscv64 host
    (void)isNative;
}

} // namespace

// Instance test object
class TestObjectTestRV64LoweringArm64 : public cTestObject {
public:
    virtual void test()
    {
        RiscvFeatureSet hardware;
        hardware.add(RiscvFeatures::FEAT_ZBA);
        hardware.add(RiscvFeatures::FEAT_ZBB);

        loweringdiff::RV64NativeBackend native;
        native.setFeatures(hardware);
        runOn(native, "arm64 rv64 native", true);
        native.setFeatures(RiscvFeatureSet());
        runOn(native, "arm64 rv64-base native", true);

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(hardware);
        runOn(liftBack, "arm64 rv64 lift-back", false);
        liftBack.setFeatures(RiscvFeatureSet());
        runOn(liftBack, "arm64 rv64-base lift-back", false);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringArm64 g_globalTestRV64LoweringArm64;
