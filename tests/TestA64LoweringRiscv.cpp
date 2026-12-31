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
 * The RV64I pass ("riscv rv64i a64 native" / "riscv rv64i a64 lift-back") runs the
 * 4 byte RV64I rows of the base mnemonic set (LoweringRowsRiscv.h, the set of the
 * AMD64 suite's RV64I rows), which the census rows of the base pass don't select.
 * It must pass kRequireNativeRv64iRows and kRequireRv64iRows rows.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/../../tests/tests.h"
#include "LoweringDifferential.h"
#include "LoweringRowsRiscv.h"

namespace {

// The rows the native runs must pass on an arm64 host (the base suite and the module
// suite), and the rows the lift-back runs must pass on every host. Each lowering group
// that covers more rows raises these constants to the new passed counts, so a drop of
// a count fails the test
const uint kRequireNativeRows = 1143;
const uint kRequireNativeModuleRows = 1156;

// The RV64I pass: the 230 RV64I rows (the mnemonic set of the AMD64 suite's RV64I
// rows, which includes srlw, sraw and jal that the census rows don't run). 219 of
// them run; the other 11 are the CFI trap rows (a setup with ssp/elp and an
// expected trap), which the row source skips as the base pass does (the test runs
// the guest without CFI): add, addi, lw, sw (2), beq, jal, and jalr (4). The
// native and the lift-back runs must pass these rows
const uint kRequireNativeRv64iRows = 219;
const uint kRequireRv64iRows = 219;

// The suites of this file: the base rows, the module rows, and the RV64I rows
enum SuiteKind { SUITE_BASE, SUITE_MODULE, SUITE_RV64I };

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

loweringdiff::SuiteConfig a64RiscvSuiteConfig(const char* label, SuiteKind kind)
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestA64LoweringRiscv";
    config.m_rowsLabel = label;
    config.m_unavailableLabel = label;
    config.m_label = label;
    config.m_passedLine = (kind == SUITE_RV64I) ? "A64 lowering riscv rv64i tests passed" :
                                                  "A64 lowering riscv tests passed";
    if (kind == SUITE_RV64I)
    {
        config.m_mnemonics = loweringdiff::riscvrows::RV64I_MNEMONICS;
        config.m_mnemonicCount = loweringdiff::riscvrows::RV64I_MNEMONIC_COUNT;
    }
    else
    {
        config.m_mnemonics = loweringdiff::riscvrows::MNEMONICS;
        config.m_mnemonicCount = loweringdiff::riscvrows::MNEMONIC_COUNT;
    }
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = true;
    return config;
}

// Run the rows of one suite on one backend (see runOn in TestA64LoweringArm64.cpp)
void runOn(loweringdiff::LoweringBackend& backend, const char* label, SuiteKind kind,
           uint requiredPassed)
{
    A64RiscvRowSource source(kind == SUITE_MODULE);
    const loweringdiff::SuiteConfig config = a64RiscvSuiteConfig(label, kind);
    loweringdiff::LoweringSuite suite(config, source, backend);
    if (!suite.available())
        return;
    if (kind == SUITE_RV64I)
        loweringdiff::riscvrows::considerRv64iRows(suite);
    else
        loweringdiff::riscvrows::considerAllRiscv(suite, kind == SUITE_MODULE);
    suite.report();
    TESTS_ASSERT(suite.passedRows() >= requiredPassed);
}

} // namespace

// Instance test object: the base suite, the module suite or the RV64I pass
class TestObjectTestA64LoweringRiscv : public cTestObject {
public:
    TestObjectTestA64LoweringRiscv(SuiteKind kind = SUITE_BASE) : m_kind(kind) {}

    virtual void test()
    {
        uint native = kRequireNativeRows;
        uint liftBack = kRequireNativeRows;
        const char* nativeLabel = "riscv a64 native";
        const char* liftBackLabel = "riscv a64 lift-back";
        if (m_kind == SUITE_MODULE)
        {
            native = kRequireNativeModuleRows;
            liftBack = kRequireNativeModuleRows;
            nativeLabel = "riscv module a64 native";
            liftBackLabel = "riscv module a64 lift-back";
        }
        else if (m_kind == SUITE_RV64I)
        {
            native = kRequireNativeRv64iRows;
            liftBack = kRequireRv64iRows;
            nativeLabel = "riscv rv64i a64 native";
            liftBackLabel = "riscv rv64i a64 lift-back";
        }
        loweringdiff::A64NativeBackend nativeBackend;
        runOn(nativeBackend, nativeLabel, m_kind, native);
        loweringdiff::A64LiftBackBackend liftBackBackend;
        runOn(liftBackBackend, liftBackLabel, m_kind, liftBack);
        // The same rows with the temporaries of the whole pool in host registers
        char pooled[200];
        snprintf(pooled, sizeof(pooled), "%s (temporary pool)", nativeLabel);
        nativeBackend.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
        runOn(nativeBackend, pooled, m_kind, native);
        nativeBackend.setTemporaryRegisters(0);
        snprintf(pooled, sizeof(pooled), "%s (temporary pool)", liftBackLabel);
        liftBackBackend.setTemporaryRegisters(loweringdiff::TEMPORARY_POOL_ALL);
        runOn(liftBackBackend, pooled, m_kind, liftBack);
        liftBackBackend.setTemporaryRegisters(0);
    }

    // Return the name of the module
    virtual cString getName()
    {
        if (m_kind == SUITE_MODULE)
            return cString("TestA64LoweringRiscv rv64-module");
        if (m_kind == SUITE_RV64I)
            return cString("TestA64LoweringRiscv rv64i");
        return cString(__FILE__);
    }

private:
    SuiteKind m_kind;
};

TestObjectTestA64LoweringRiscv g_globalTestA64LoweringRiscv;
TestObjectTestA64LoweringRiscv g_globalTestA64LoweringRiscvModule(SUITE_MODULE);
TestObjectTestA64LoweringRiscv g_globalTestA64LoweringRiscvRv64i(SUITE_RV64I);
