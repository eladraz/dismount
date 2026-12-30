/*
 * TestA64LoweringRiscv.cpp
 *
 * The RISC-V -> ARM64 rows through the A64 lowering: the RV64I and RV64GC rows
 * and, for the position independent suite, the module rows. The rows and their
 * row source are in LoweringRowsRiscv.h/.cpp, shared with the AMD64 suites
 * (TestSemanticLoweringRiscv.cpp). Each row is lowered
 * for the A64 target, and run on two backends, each printing its own line:
 *   - "riscv a64 native" / "riscv module a64 native": the lowered code runs on
 *     the host (arm64 Linux and Apple). Elsewhere the backend is unavailable and
 *     says why;
 *   - "riscv a64 lift-back" / "riscv module a64 lift-back": the words are decoded
 *     and lifted by the A64 lifter and interpreted (every host). It is never
 *     counted as a native run.
 * A row the A64 lowering refuses is skipped with the refusal text, and the report
 * counts the skips by reason. The native runs must pass kRequireNativeRows and
 * kRequireNativeModuleRows rows on an arm64 host, and the lift-back runs must pass
 * as many on every host.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/../../tests/tests.h"
#include "LoweringDifferential.h"
#include "LoweringRowsRiscv.h"

namespace {

// The rows the native runs must pass on an arm64 host (the base suite and the module
// suite), and the rows the lift-back runs must pass on every host. Each lowering group
// that covers more rows raises these constants to the new passed counts, so a drop of
// a count fails the test
const uint kRequireNativeRows = 939;
const uint kRequireNativeModuleRows = 952;

// The RISC-V rows for the A64 target: the state is x28 and the memory base x27
// (the lowering contract). A row the lowering refuses is a skip with its reason
class A64RiscvRowSource : public loweringdiff::riscvrows::RiscvRowSource {
public:
    A64RiscvRowSource(bool isModule) : loweringdiff::riscvrows::RiscvRowSource(isModule) {}

    virtual const SemanticRegisterMap& registerMap() const { return m_a64Layout; }

    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        reason = refusal;
        return true;
    }

private:
    loweringdiff::RiscvA64StateLayout m_a64Layout;
};

loweringdiff::SuiteConfig a64RiscvSuiteConfig(const char* label)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestA64LoweringRiscv";
    config.m_rowsLabel = label;
    config.m_unavailableLabel = label;
    config.m_label = label;
    config.m_passedLine = "A64 lowering riscv tests passed";
    config.m_mnemonics = loweringdiff::riscvrows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::riscvrows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;
    return config;
}

// Run the rows of one suite on one backend (see runOn in TestA64LoweringArm64.cpp)
void runOn(loweringdiff::LoweringBackend& backend, const char* label, bool isModule,
           uint requiredPassed)
{
    A64RiscvRowSource source(isModule);
    const loweringdiff::SuiteConfig config = a64RiscvSuiteConfig(label);
    loweringdiff::LoweringSuite suite(config, source, backend);
    if (!suite.available())
        return;
    loweringdiff::riscvrows::considerAllRiscv(suite, isModule);
    suite.report();
    TESTS_ASSERT(suite.passedRows() >= requiredPassed);
}

} // namespace

// Instance test object: the base suite (isModule false) or the module suite
class TestObjectTestA64LoweringRiscv : public cTestObject {
public:
    TestObjectTestA64LoweringRiscv(bool isModule = false) : m_isModule(isModule) {}

    virtual void test()
    {
        const uint required = m_isModule ? kRequireNativeModuleRows : kRequireNativeRows;
        const char* nativeLabel = m_isModule ? "riscv module a64 native" : "riscv a64 native";
        const char* liftBackLabel = m_isModule ? "riscv module a64 lift-back" :
                                                 "riscv a64 lift-back";
        loweringdiff::A64NativeBackend native;
        runOn(native, nativeLabel, m_isModule, required);
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(liftBack, liftBackLabel, m_isModule, required);
    }

    // Return the name of the module
    virtual cString getName()
    {
        return m_isModule ? cString("TestA64LoweringRiscv rv64-module") :
                            cString(__FILE__);
    }

private:
    bool m_isModule;
};

TestObjectTestA64LoweringRiscv g_globalTestA64LoweringRiscv;
TestObjectTestA64LoweringRiscv g_globalTestA64LoweringRiscvModule(true);
