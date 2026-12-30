/*
 * TestSemanticLoweringArm64.cpp
 *
 * The differential test of the A64 lowering (lift, interpret,
 * legalize, lower, run). Each row of the A64 corpus is one instruction, or a few of them, of
 * the mnemonic set of the Lua 5.4.7 guest (the 109 mnemonics of
 * its -O2 build). For each row:
 *
 *   1. the words are decoded and lifted for the AArch64 guest
 *      (Arm64Architecture(128, 128));
 *   2. the lifted block is run by the SemanticInterpreter, unlegalized;
 *   3. a copy is legalized for AMD64 (SemanticLegalizer), lowered with
 *      AMD64Lowering::lowerBlock() onto a state layout that mirrors the one
 *      of reforge (x0-x30 and sp at 8 bytes, the flags at 8 bytes, z0-z31 and
 *      their views at 16 bytes, the temporaries at 16 bytes), linked into
 *      executable memory with a stub for each guest label, and run natively;
 *   4. the state the two runs leave is compared: x0-x30, sp, N, Z, C, V, the
 *      low 128 bits of v0-v31, the guest memory window, and the exit (a
 *      branch, call or return to a guest address; a trap with its kind and
 *      number; or a fall through to a label). A scalar floating point result
 *      compares its NaN by class: the sign and payload of a NaN are the
 *      documented deviation of AMD64LoweringFloat.cpp.
 *
 * The inputs of a row are the setup of the corpus (when it has one) and
 * random inputs with edge values (zeros, the extremes, the NaNs and the
 * infinities). The memory rows keep their addresses in the guest memory
 * window (0x4000-0x4FFF).
 *
 * The skipped rows, each with its reason in the output:
 *   - half precision (h registers): the legalizer and the lowering refuse the
 *     16-bit float operations; the Lua guest uses none (the float lowering
 *     covers single and double);
 *   - a literal load (ldr x0, #16): it reads the code, outside the window;
 *   - a corpus row which expects a guest memory fault: the lowered code has
 *     no bounds check (the faults are the runtime's);
 *   - no executable memory on the host.
 *
 * Floating point: the lowering rounds to nearest, flushes nothing and keeps
 * the default NaN off, which is FPCR = 0. That is the state of the Lua guest
 * and of the runtime, so every case runs with FPCR = 0 (the setup's FPCR is
 * ignored), and a non-default FPCR is out of scope. FPSR and FPCR are not
 * compared: the cumulative flags of FPSR are not kept by the lowering. A NaN
 * result compares by class (its sign and payload are the documented deviation).
 *
 * The exit of each mnemonic is checked against the lowering contract: a
 * branch, a conditional branch, a compare-and-branch or a test-and-branch to
 * a constant address, and bl, are plain jumps to a label; br exits with the
 * branch reason, blr with the call reason, ret with the return reason; brk
 * exits with the trap reason (kind and number compared).
 *
 * Output: "arm64 rows: <N> run, <F> failed, <K> skipped", then one coverage
 * line per mnemonic (rows passed and skipped). Every mnemonic must have at
 * least one passing row, and every skipped row prints its reason.
 *
 * The native runs need an executable mapping and an x86-64 Linux host; the
 * other hosts only print that the rows did not run.
 *
 * The rows and their guest side (the row source) are in LoweringRowsArm64.h/.cpp,
 * shared with the A64 suite (TestA64LoweringArm64.cpp); the driver, the backend
 * and the report are in LoweringDifferential.h/.cpp (shared with the other
 * lowering suites). This file is the AMD64 backend and its suite.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "xStl/types.h"
#include "xStl/../../tests/tests.h"
#include "LoweringDifferential.h"
#include "LoweringRowsArm64.h"

namespace {

loweringdiff::SuiteConfig armSuiteConfig()
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestSemanticLoweringArm64";
    config.m_rowsLabel = "arm64 rows";
    config.m_unavailableLabel = "arm64 rows";
    config.m_label = "arm64";
    config.m_passedLine = "Semantic lowering arm64 tests passed";
    config.m_mnemonics = loweringdiff::arm64rows::MNEMONICS;
    config.m_mnemonicCount = loweringdiff::arm64rows::MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = false;
    return config;
}

} // namespace

// Instance test object
class TestObjectTestSemanticLoweringArm64 : public cTestObject {
public:
    virtual void test()
    {
        loweringdiff::Amd64NativeBackend backend;
        loweringdiff::arm64rows::ArmRowSource source;
        const loweringdiff::SuiteConfig config = armSuiteConfig();
        loweringdiff::LoweringSuite suite(config, source, backend);
        if (!suite.available())
            return;
        loweringdiff::arm64rows::considerAll(suite);
        suite.report();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestSemanticLoweringArm64 g_globalTestSemanticLoweringArm64;
