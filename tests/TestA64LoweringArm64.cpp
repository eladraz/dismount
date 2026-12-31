/*
 * TestA64LoweringArm64.cpp
 *
 * The ARM64 -> ARM64 identity rows through the A64 lowering. The rows and their
 * row source are in LoweringRowsArm64.h/.cpp, shared with the AMD64 suite
 * (TestSemanticLoweringArm64.cpp). Each row is lowered
 * for the A64 target, and run on two backends, each printing its own line:
 *   - "arm64 a64 native": the lowered code runs on the host (arm64 Linux and
 *     Apple). Elsewhere the backend is unavailable and says why;
 *   - "arm64 a64 lift-back": the words are decoded and lifted by the A64 lifter
 *     and interpreted (every host). It is never counted as a native run.
 * A row the A64 lowering refuses is skipped with the refusal text, and the report
 * counts the skips by reason. The native run must pass kRequireNativeRows rows on
 * an arm64 host, and the lift-back run must pass as many on every host.
 * The default runs take the features of the host. The LL/SC and LSE runs
 * (lift-back on every host, native on an arm64 host with FEAT_LSE) lower the
 * atomic rows (cas, ldadd, swp, ...) in each form, and must pass as many rows.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/os/processorFeatures.h"
#include "xStl/../../tests/tests.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "LoweringDifferential.h"
#include "LoweringRowsArm64.h"

namespace {

// The rows the native run must pass on an arm64 host, and the rows the lift-back run
// must pass on every host. Each lowering group that covers more rows raises the
// constant to the new passed count, so a drop of the count fails the test
const uint kRequireNativeRows = 2780;

// The ARM64 rows for the A64 target: the state is x28 and the memory base x27
// (the lowering contract). A row the lowering refuses is a skip with its reason
class A64ArmRowSource : public loweringdiff::arm64rows::ArmRowSource {
public:
    virtual const SemanticRegisterMap& registerMap() const { return m_a64Layout; }

    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        reason = refusal;
        return true;
    }

private:
    loweringdiff::ArmA64StateLayout m_a64Layout;
};

loweringdiff::SuiteConfig a64ArmSuiteConfig(const char* label)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestA64LoweringArm64";
    config.m_rowsLabel = label;
    config.m_unavailableLabel = label;
    config.m_label = label;
    config.m_passedLine = "A64 lowering arm64 tests passed";
    config.m_mnemonics = loweringdiff::arm64rows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::arm64rows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;
    return config;
}

// Run the rows on one backend. An unavailable backend prints its line and runs
// nothing. The run asserts that the rows ran and that at least requiredPassed of
// them passed
void runOn(loweringdiff::LoweringBackend& backend, const char* label, uint requiredPassed)
{
    A64ArmRowSource source;
    const loweringdiff::SuiteConfig config = a64ArmSuiteConfig(label);
    loweringdiff::LoweringSuite suite(config, source, backend);
    if (!suite.available())
        return;
    loweringdiff::arm64rows::considerAll(suite);
    suite.report();
    TESTS_ASSERT(suite.passedRows() >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestA64LoweringArm64 : public cTestObject {
public:
    virtual void test()
    {
        loweringdiff::A64NativeBackend native;
        runOn(native, "arm64 a64 native", kRequireNativeRows);
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(liftBack, "arm64 a64 lift-back", kRequireNativeRows);
        // The same rows with the temporaries of the whole pool in host registers
        native.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
        runOn(native, "arm64 a64 native (temporary pool)", kRequireNativeRows);
        native.setTemporaryRegisters(0);
        liftBack.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
        runOn(liftBack, "arm64 a64 lift-back (temporary pool)", kRequireNativeRows);
        liftBack.setTemporaryRegisters(0);

        ArmFeatureSet none;
        ArmFeatureSet lse;
        lse.add(ArmFeatures::FEAT_LSE);
        liftBack.setFeatures(none);
        runOn(liftBack, "arm64 a64 lift-back (LL/SC)", kRequireNativeRows);
        liftBack.setFeatures(lse);
        runOn(liftBack, "arm64 a64 lift-back (LSE)", kRequireNativeRows);

        native.setFeatures(none);
        runOn(native, "arm64 a64 native (LL/SC)", kRequireNativeRows);
        if (cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS))
        {
            native.setFeatures(lse);
            runOn(native, "arm64 a64 native (LSE)", kRequireNativeRows);
        }
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringArm64 g_globalTestA64LoweringArm64;
