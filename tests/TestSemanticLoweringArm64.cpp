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
 * The rows, their lift and the guest side of the suite are here; the driver,
 * the backend and the report are in LoweringDifferential.h/.cpp (shared with the
 * other lowering suites).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "LoweringDifferential.h"

// The rows of the A64 corpus. Each is { {words}, count, text, setup, expected }
// (the expected state is not used: the oracle is the interpreter)
struct CorpusRow {
    uint32 m_words[4];
    uint m_count;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};
#include "arm/Arm64SemanticRows.inc"
#include "arm/Arm64SimdSemanticRowsFloat.inc"
#include "arm/Arm64SimdSemanticRowsInteger.inc"

// The disassembler rows, { address, word, text } and { address, word, text,
// features }: they have no setup, and supply the mnemonics the corpus of the
// semantics doesn't have in scalar form
struct TextRow3 {
    uint64 m_address;
    uint32 m_word;
    const char* m_text;
};
struct TextRow4 {
    uint64 m_address;
    uint32 m_word;
    const char* m_text;
    const char* m_features;
};
#include "arm/Arm64TestRows.inc"
#include "arm/Arm64SimdTestRows.inc"
namespace {

// The mnemonics of the Lua 5.4.7 guest, 109 in all
const char* const MNEMONICS[] = {
    // Data movement
    "mov", "ldr", "str", "ldrb", "strb", "ldp", "stp", "adrp", "movk", "ldrh",
    "ldrsw", "ldur", "ldurb", "strh", "stur", "ldrsb", "sturb", "ldrsh",
    "ldursb", "sturh", "ldpsw",
    // Integer ALU
    "add", "cmp", "sub", "and", "orr", "lsr", "tst", "csel", "lsl", "subs",
    "cmn", "cset", "mvn", "eor", "smaddl", "sxtw", "neg", "ubfx", "udiv",
    "ccmp", "bfi", "umaddl", "msub", "madd", "csinc", "bic", "mul", "asr",
    "cinc", "ubfiz", "ands", "umulh", "sbfiz", "sdiv", "ccmn", "adds", "ror",
    "csinv", "sxtb", "smull", "sbfx", "bfxil", "smsubl", "negs", "mneg",
    "csneg", "cneg", "umull", "sxth",
    // The static musl guests: carry chains, exclusives, acquire/release,
    // address formation, vector permute and the remaining scalar forms
    "adcs", "adr", "bics", "dup", "ext", "ldaxr", "stlxr", "ldxr", "stxr",
    "ldar", "stlr", "ldurh", "ldursw", "umsubl",
    // Branches
    "bl", "b", "b.ne", "b.eq", "cbz", "b.lo", "b.lt", "ret", "cbnz", "b.hs",
    "b.hi", "b.gt", "b.ge", "tbz", "blr", "tbnz", "b.ls", "b.le", "br", "b.pl",
    "b.mi", "b.vs",
    // Traps and system registers
    "brk", "mrs", "msr", "dc",
    // Scalar floating point
    "fmov", "fcmp", "scvtf", "fcvtzs", "fcsel", "fadd", "fccmp", "fmul",
    "fdiv", "fsub", "fneg", "fcvt", "ucvtf",
    // Round to an integral value, and the float to integer conversions in the
    // rounding modes other than toward zero
    "frintm", "frintp", "frintz", "frinta", "frintx", "frinti", "frintn",
    "fcvtas", "fcvtau", "fcvtns", "fcvtnu", "fcvtms", "fcvtmu", "fcvtps", "fcvtpu",
    // The IEEE minimumNumber / maximumNumber of the ARM FMINNM and FMAXNM
    // (a signaling NaN gives the quieted NaN, FPCR.DN = 0)
    "fmaxnm", "fminnm",
    // The fused multiply-add and its negated forms (FMA3 on the host)
    "fmadd", "fmsub", "fnmadd", "fnmsub",
    // SIMD
    "cnt", "addv", "movi",
    // The bitwise select of the vectors (BSL, BIT, BIF), see the
    // rows of selectRows below
    "bsl", "bit", "bif",
    // The minimum and the maximum of the vectors (SMAX, SMIN, UMAX,
    // UMIN) and the reductions across the lanes (SMAXV, SMINV, UMAXV, UMINV),
    // see the rows of minmaxRows below
    "smax", "smin", "umax", "umin", "smaxv", "sminv", "umaxv", "uminv",
    // The saturating add and subtract of the vectors of 64 bit lanes
    // (SQADD, UQADD, SQSUB, UQSUB), see the rows of saturateRows below
    "sqadd", "uqadd", "sqsub", "uqsub",
    // The float compares of the vectors to a lane mask (FCMEQ,
    // FCMGE, FCMGT and the zero forms FCMLE, FCMLT), and the conversions of
    // the integer vectors to floats (SCVTF, UCVTF), see the rows of
    // ARM_VECTOR_COMPARE_ROWS and ARM_VECTOR_CONVERT_ROWS below
    "fcmeq", "fcmge", "fcmgt", "fcmle", "fcmlt",
    // The conversions of two lanes between 2 x f32 and 2 x f64
    // (FCVTL, FCVTL2, FCVTN, FCVTN2), see ARM_VECTOR_FCVT_ROWS
    "fcvtl", "fcvtl2", "fcvtn", "fcvtn2",
    // The LSE atomic memory operations of 8, 16, 32 and 64 bits (the
    // compare-and-swap, the swap and the load-and-operate forms with every
    // a/l/al ordering), lowered by AMD64LoweringAtomic.cpp. The pair forms
    // (casp, ldclrp, ldsetp, swpp) are not in the set: their 128 bit form is
    // refused by the lowering (no rbx in the register contract)
    "cas", "casalh", "casb", "ldadd", "ldaddal", "ldaddalb", "ldaddalh",
    "ldaddb", "ldaddh", "ldclr", "ldclral", "ldclralb", "ldclralh", "ldclrb",
    "ldclrh", "ldeor", "ldeoral", "ldeoralb", "ldeoralh", "ldeorb", "ldeorh",
    "ldset", "ldsetal", "ldsetalb", "ldsetalh", "ldsetb", "ldseth", "ldsmax",
    "ldsmaxal", "ldsmaxalb", "ldsmaxalh", "ldsmaxb", "ldsmaxh", "ldsmin",
    "ldsminal", "ldsminalb", "ldsminalh", "ldsminb", "ldsminh", "ldumax",
    "ldumaxal", "ldumaxalb", "ldumaxalh", "ldumaxb", "ldumaxh", "ldumin",
    "lduminal", "lduminalb", "lduminalh", "lduminb", "lduminh", "swp",
    "swpalb"
};
const uint MNEMONIC_COUNT = sizeof(MNEMONICS) / sizeof(MNEMONICS[0]);

// The fused multiply-adds of double and single precision, with
// the ARM NaN rule (the first signaling NaN of (a, n, m), else the first NaN;
// the default NaN for an invalid product whose addend is not signaling)
#define ARM_FUSED_ROWS \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff0000000000001 v2=3ff0000000000000 v3=7ff8000000000002", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=7ff0000000000002 v3=3ff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff8000000000005", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff0000000000000 v2=3ff0000000000000 v3=fff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=fff8000000000001 v2=0000000000000000 v3=3ff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=0000000000000000 v3=7ff8000000000003", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=3ff0000000000001 v2=3fefffffffffffff v3=bff0000000000000", "" }, \
{ {0x1F428C20}, 1, "fmsub d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F428C20}, 1, "fmsub d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff8000000000005", "" }, \
{ {0x1F620C20}, 1, "fnmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F628C20}, 1, "fnmsub d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7f800001 v2=3f800000 v3=7fc00002", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7fc00001 v2=3f800000 v3=7f800001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7fc00001 v2=7f800002 v3=3f800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7fc00005", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7f800001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7f800000 v2=3f800000 v3=ff800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=ffc00001 v2=00000000 v3=3f800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=3f800001 v2=3f7fffff v3=bf800000", "" }, \
{ {0x1F028C20}, 1, "fmsub s0, s1, s2, s3", "v1=7fc00001 v2=7f800002 v3=3f800000", "" }, \
{ {0x1F220C20}, 1, "fnmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7f800001", "" }, \
{ {0x1F228C20}, 1, "fnmsub s0, s1, s2, s3", "v1=ffc00001 v2=00000000 v3=3f800000", "" }

// The vector floats of 128 bits: the lane-wise add, subtract,
// multiply, divide and negate of 2 x f64 (.2d) and 4 x f32 (.4s); further rows add
// the 64 bit vectors of 2 x f32 (.2s), the by-element multiply included. The inputs
// are the random cases of the row (the setup is empty); the last two rows
// write a source register (v1 = v1 + v2), which the lowering must load first
#define ARM_VECTOR_FLOAT_ROWS \
{ {0x4E62D420}, 1, "fadd v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x4E22D420}, 1, "fadd v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x4EE2D420}, 1, "fsub v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x4EA2D420}, 1, "fsub v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62DC20}, 1, "fmul v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22DC20}, 1, "fmul v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62FC20}, 1, "fdiv v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22FC20}, 1, "fdiv v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6EE0F820}, 1, "fneg v0.2d, v1.2d", "", "" }, \
{ {0x6EA0F820}, 1, "fneg v0.4s, v1.4s", "", "" }, \
{ {0x4E62D421}, 1, "fadd v1.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22FC21}, 1, "fdiv v1.4s, v1.4s, v2.4s", "", "" }, \
{ {0x0E22D420}, 1, "fadd v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x0EA2D420}, 1, "fsub v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2E22DC20}, 1, "fmul v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2E22FC20}, 1, "fdiv v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2EA0F820}, 1, "fneg v0.2s, v1.2s", "", "" }, \
{ {0x0E22D421}, 1, "fadd v1.2s, v1.2s, v2.2s", "", "" }, \
{ {0x0F829020}, 1, "fmul v0.2s, v1.2s, v2.s[0]", "", "" }

// The float compares of 2 x f64 (.2d) and 4 x f32 (.4s) to a lane
// mask: the register forms and the #0.0 forms (the zero operand is a splat).
// The lanes are random values with the edge values (NaN lanes included), so
// the NaN lanes are false for FCMEQ, FCMGE and FCMGT as on ARM. The mask
// select of the lifter (OP_SELECT by the mask) is part of each row. The last
// row aliases the destination with the second source
#define ARM_VECTOR_COMPARE_ROWS \
{ {0x4E62E420}, 1, "fcmeq v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22E420}, 1, "fcmge v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62E420}, 1, "fcmge v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6EE2E420}, 1, "fcmgt v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6EE1E441}, 1, "fcmgt v1.2d, v2.2d, v1.2d", "", "" }, \
{ {0x4EE0D820}, 1, "fcmeq v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x4EA0C820}, 1, "fcmgt v0.4s, v1.4s, #0.0", "", "" }, \
{ {0x6EE0C820}, 1, "fcmge v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x6EE0D820}, 1, "fcmle v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x6EA0D820}, 1, "fcmle v0.4s, v1.4s, #0.0", "", "" }, \
{ {0x4EA0E820}, 1, "fcmlt v0.4s, v1.4s, #0.0", "", "" }

// The integer vectors of 2 x 64 (.2d) and 4 x 32 (.4s) bit lanes to
// floats of the same lanes: signed (SCVTF) and unsigned (UCVTF), with the
// fixed point counts (#fbits) and the aliased rows. The random lanes cover the
// values at and above 2^63 (unsigned) and the negative values (signed)
#define ARM_VECTOR_CONVERT_ROWS \
{ {0x4E61D820}, 1, "scvtf v0.2d, v1.2d", "", "" }, \
{ {0x6E61D820}, 1, "ucvtf v0.2d, v1.2d", "", "" }, \
{ {0x4E21D820}, 1, "scvtf v0.4s, v1.4s", "", "" }, \
{ {0x6E21D820}, 1, "ucvtf v0.4s, v1.4s", "", "" }, \
{ {0x4F5FE420}, 1, "scvtf v0.2d, v1.2d, #33", "", "" }, \
{ {0x6F39E420}, 1, "ucvtf v0.4s, v1.4s, #7", "", "" }, \
{ {0x4F3DE420}, 1, "scvtf v0.4s, v1.4s, #3", "", "" }, \
{ {0x6F7FE420}, 1, "ucvtf v0.2d, v1.2d, #1", "", "" }, \
{ {0x4E61D821}, 1, "scvtf v1.2d, v1.2d", "", "" }

// The conversions of two lanes, fcvtl and fcvtl2 (2 x f32 to 2 x f64),
// fcvtn and fcvtn2 (2 x f64 to 2 x f32, the 64 bit half of the destination
// written, the other half kept by fcvtn2)
#define ARM_VECTOR_FCVT_ROWS \
{ {0x0E617820}, 1, "fcvtl v0.2d, v1.2s", "", "" }, \
{ {0x4E617862}, 1, "fcvtl2 v2.2d, v3.4s", "", "" }, \
{ {0x0E616820}, 1, "fcvtn v0.2s, v1.2d", "", "" }, \
{ {0x4E616820}, 1, "fcvtn2 v0.4s, v1.2d", "", "" }

// The rows of the static musl guests, { {words}, count, "text", "setup", "expected" }
// (expected is not used: the oracle is the interpreter)
#define PHASE4_ROWS \
    { {0xd53bd040}, 1, "mrs x0, tpidr_el0", "", "" }, \
    { {0xd53b00e5}, 1, "mrs x5, dczid_el0", "", "" }, \
    { {0xd51bd040}, 1, "msr tpidr_el0, x0", "x0=feedface", "" }, \
    { {0xd51bd040, 0xd53bd041}, 2, "msr tpidr_el0, x0 ; mrs x1, tpidr_el0", "x0=feedfacecafe", "" }, \
    { {0x8802fc23}, 1, "stlxr w2, w3, [x1]", "x1=4000 x3=1234567890 mem=4000:1011121314151617", "" }

#define ARM_NAN_ROWS \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=3ff0000000000000 v2=7ff0000000000001", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff0000000000001", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=fff0000000000001 v2=0000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=0000000000000000 v2=8000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=8000000000000000 v2=0000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff0000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=3f800000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=3f800000 v2=7f800001", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7fc00001 v2=7f800001", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=7fc00002", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7fc00001 v2=7fc00002", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=ff800001 v2=00000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=00000000 v2=80000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=80000000 v2=00000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=7f800002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=3ff0000000000000 v2=7ff0000000000001", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff0000000000001", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=fff0000000000001 v2=0000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=0000000000000000 v2=8000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=8000000000000000 v2=0000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff0000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=3f800000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=3f800000 v2=7f800001", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7fc00001 v2=7f800001", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=7fc00002", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7fc00001 v2=7fc00002", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=ff800001 v2=00000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=00000000 v2=80000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=80000000 v2=00000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=7f800002", "" }


// The mnemonics which only the disassembler rows supply (no scalar row in the
// semantics corpus), and the simd rows (fcsel and fccmp)
const char* const TEXT_MNEMONICS[] = {
    "and", "mvn", "eor", "bic", "ldurb", "stur", "sturb", "ldursb", "sturh",
    "smull", "adcs", "adr", "bics", "ldaxr", "stlxr", "ldxr", "stxr", "ldar",
    "stlr", "ldurh", "ldursw", "umsubl", "mrs", "msr"
};
const char* const TEXT4_MNEMONICS[] = { "fcsel", "fccmp" };
// The integer SIMD rows the test takes (their other mnemonics are vector forms
// of the set above, and their scalar forms are not in the set)
const char* const SIMD_INTEGER_MNEMONICS[] = { "addv", "movi", "cnt", "dup", "ext" };
const uint SIMD_INTEGER_COUNT = sizeof(SIMD_INTEGER_MNEMONICS) /
                                sizeof(SIMD_INTEGER_MNEMONICS[0]);

// The guest address of the rows, and the window of the guest memory (the
// addresses the memory rows use). The memory of the host is the window's copy
const uint64 ROW_ADDRESS = 0x10000ULL;
const uint64 WINDOW_BASE = 0x4000ULL;
const uint WINDOW_SIZE = 0x1000;
// The base register the memory rows get when the corpus gives no value
const uint64 WINDOW_DEFAULT_BASE = 0x4800ULL;

// The position of a mnemonic in MNEMONICS, or -1
int mnemonicIndex(const char* name, uint length)
{
    for (uint i = 0; i < MNEMONIC_COUNT; i++)
    {
        if ((strlen(MNEMONICS[i]) == length) &&
            (strncmp(MNEMONICS[i], name, length) == 0))
            return (int)i;
    }
    return -1;
}

// The mnemonic of a text (the characters up to the first space)
uint mnemonicLength(const char* text)
{
    uint length = 0;
    while ((text[length] != 0) && (text[length] != ' '))
        length++;
    return length;
}

// A vector text has an arrangement (.8b, .4s ...): a dot followed by a digit
bool isVectorText(const char* text)
{
    for (const char* p = text; *p != 0; p++)
    {
        if ((*p == '.') && (p[1] >= '0') && (p[1] <= '9'))
            return true;
    }
    return false;
}

// The text of the rows of an optional mnemonic set
bool inSet(const char* name, uint length, const char* const* set, uint count)
{
    for (uint i = 0; i < count; i++)
    {
        if ((strlen(set[i]) == length) && (strncmp(set[i], name, length) == 0))
            return true;
    }
    return false;
}
// The values the random inputs take one time in four
const uint64 EDGE_VALUES[] = {
    0, 1, 2, 3, ~(uint64)0, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL,
    0x80000000ULL, 0x7FFFFFFFULL, 0xFFFFFFFFULL, 0x100000000ULL,
    0xFFFFFFFF80000000ULL, 0x7FF8000000000000ULL, 0xFFF0000000000000ULL,
    0x7FF0000000000001ULL, 0x3FF0000000000000ULL, 0x7FC00000ULL,
    0x7F800000ULL, 0xFF800000ULL, 0x3F800000ULL, 0xFFFFFFFFFFFF8000ULL,
    0x7FFFFFFFFFFFFFFEULL
};
const uint EDGE_COUNT = sizeof(EDGE_VALUES) / sizeof(EDGE_VALUES[0]);
// The setup of a row, parsed from its text ("x1=4000 v2=... mem=4000:0a0b")
struct RowSetup
{
    bool m_hasX[31];
    uint64 m_x[31];
    bool m_hasSp;
    uint64 m_sp;
    bool m_hasZ[32];
    uint64 m_zLo[32];
    uint64 m_zHi[32];
    bool m_hasNzcv;
    uint m_nzcv;
    uint64 m_fpcr;
    uint64 m_fpsr;
    bool m_hasMem[WINDOW_SIZE];
    uint8 m_mem[WINDOW_SIZE];
    // The name of a key the parser doesn't know ("" when all are known)
    const char* m_unknown;
    // The name of a memory byte outside the window ("" when all are inside)
    bool m_memOutside;
};
// The value of a hex digit, or -1
int hexDigit(char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

// Parse the hex digits of [text, end) into a 128 bit value (the last digit is
// the lowest nibble)
void parseHex128(const char* text, const char* end, uint64& lo, uint64& hi)
{
    lo = 0;
    hi = 0;
    const uint digits = (uint)(end - text);
    for (uint i = 0; i < digits && i < 32; i++)
    {
        const uint64 nibble = (uint64)hexDigit(text[digits - 1 - i]);
        if (i < 16)
            lo |= nibble << (4 * i);
        else
            hi |= nibble << (4 * (i - 16));
    }
}

// Parse the setup text of a row. Return false on a key the parser doesn't know
bool parseSetup(const char* text, RowSetup& setup)
{
    memset(&setup, 0, sizeof(setup));
    setup.m_unknown = "";
    const char* p = text;
    while (*p != 0)
    {
        while (*p == ' ')
            p++;
        if (*p == 0)
            break;
        const char* end = p;
        while ((*end != 0) && (*end != ' '))
            end++;
        const char* equals = p;
        while ((equals < end) && (*equals != '='))
            equals++;
        if (equals == end)
        {
            setup.m_unknown = "a token without '='";
            return false;
        }
        const uint nameLength = (uint)(equals - p);
        const char* value = equals + 1;
        uint64 lo = 0, hi = 0;
        unsigned int index = 0;
        if ((nameLength == 3) && (strncmp(p, "mem", 3) == 0))
        {
            // addr:bytes[,addr:bytes...]
            const char* q = value;
            while (q < end)
            {
                uint64 address = 0;
                while ((q < end) && (*q != ':'))
                {
                    address = (address << 4) | (uint64)hexDigit(*q);
                    q++;
                }
                if (q == end)
                    break;
                q++;
                while ((q < end) && (*q != ','))
                {
                    const uint64 byte = ((uint64)hexDigit(q[0]) << 4) |
                                        (uint64)hexDigit(q[1]);
                    if ((address < WINDOW_BASE) ||
                        (address - WINDOW_BASE >= WINDOW_SIZE))
                        setup.m_memOutside = true;
                    else
                    {
                        setup.m_mem[address - WINDOW_BASE] = (uint8)byte;
                        setup.m_hasMem[address - WINDOW_BASE] = true;
                    }
                    address++;
                    q += 2;
                }
                if (q < end)
                    q++;
            }
        }
        else if ((nameLength >= 2) && (p[0] == 'x') &&
                 (sscanf(p + 1, "%u", &index) == 1) && (index < 31))
        {
            parseHex128(value, end, lo, hi);
            setup.m_hasX[index] = true;
            setup.m_x[index] = lo;
        }
        else if ((nameLength >= 2) && (p[0] == 'v') &&
                 (sscanf(p + 1, "%u", &index) == 1) && (index < 32))
        {
            parseHex128(value, end, lo, hi);
            setup.m_hasZ[index] = true;
            setup.m_zLo[index] = lo;
            setup.m_zHi[index] = hi;
        }
        else if ((nameLength == 2) && (strncmp(p, "sp", 2) == 0))
        {
            parseHex128(value, end, lo, hi);
            setup.m_hasSp = true;
            setup.m_sp = lo;
        }
        else if ((nameLength == 4) && (strncmp(p, "nzcv", 4) == 0))
        {
            parseHex128(value, end, lo, hi);
            setup.m_hasNzcv = true;
            setup.m_nzcv = (uint)lo;
        }
        else if ((nameLength == 4) && (strncmp(p, "fpcr", 4) == 0))
        {
            parseHex128(value, end, lo, hi);
            setup.m_fpcr = lo;
        }
        else if ((nameLength == 4) && (strncmp(p, "fpsr", 4) == 0))
        {
            parseHex128(value, end, lo, hi);
            setup.m_fpsr = lo;
        }
        else if ((nameLength == 2) && (strncmp(p, "pc", 2) == 0))
        {
            // The rows run at ROW_ADDRESS: the setup pc is not used
        }
        else
        {
            setup.m_unknown = "an unknown setup key";
            return false;
        }
        p = end;
    }
    return true;
}
// The width of the scalar floating point result of a row (0 when the row has
// no NaN rule: integer and vector results, and the comparisons)
uint nanWidth(const char* text, uint mnemonicLen)
{
    if (text[0] != 'f')
        return 0;
    if ((strncmp(text, "fcmp", 4) == 0) || (strncmp(text, "fccmp", 5) == 0))
        return 0;
    if (mnemonicLen >= 4 && (strncmp(text, "fmov", 4) == 0))
        return 0;
    // FMINNM and FMAXNM return an operand: a NaN result is that operand (quieted,
    // its sign and payload kept), so its bits are compared exactly, which is what
    // tells the winner of two NaNs apart
    if ((strncmp(text, "fmaxnm", 6) == 0) || (strncmp(text, "fminnm", 6) == 0))
        return 0;
    // The fused multiply-add follows the ARM NaN rule exactly: the
    // first signaling NaN of (a, n, m), else the first NaN, quieted with its
    // sign and payload; the default NaN (positive) for an invalid product
    if ((strncmp(text, "fmadd", 5) == 0) || (strncmp(text, "fmsub", 5) == 0) ||
        (strncmp(text, "fnmadd", 6) == 0) || (strncmp(text, "fnmsub", 6) == 0))
        return 0;
    const char* operand = text + mnemonicLen;
    while (*operand == ' ')
        operand++;
    switch (*operand)
    {
        case 'h': return 16;
        case 's': return 32;
        case 'd': return 64;
        default: return 0;
    }
}

// The lane width (64 for .2d, 32 for .4s) of a vector float add, subtract,
// multiply, divide or negate, 0 for the other rows. Each lane of
// such a result has the NaN rule of its scalar form: the default NaN of an
// invalid operation is negative on the x86 host and positive on ARM, so a
// NaN lane is compared by class (see compareCase())
uint vectorNaNWidth(const char* text)
{
    // The conversions compare their destination lanes (fcvtl: 64 bit,
    // fcvtn: 32 bit lanes)
    if (strncmp(text, "fcvtl", 5) == 0)
        return 64;
    if (strncmp(text, "fcvtn", 5) == 0)
        return 32;
    const uint length = mnemonicLength(text);
    const bool isArithmetic = (length == 4) &&
        ((strncmp(text, "fadd", 4) == 0) || (strncmp(text, "fsub", 4) == 0) ||
         (strncmp(text, "fmul", 4) == 0) || (strncmp(text, "fdiv", 4) == 0) ||
         (strncmp(text, "fneg", 4) == 0));
    if (!isArithmetic || !isVectorText(text))
        return 0;
    if (strstr(text, ".2d") != NULL)
        return 64;
    if ((strstr(text, ".4s") != NULL) || (strstr(text, ".2s") != NULL))
        return 32;
    return 0;
}
// Does the text have a half precision register operand (h0-h31)
bool hasHalfOperand(const char* text)
{
    for (const char* p = text; *p != 0; p++)
    {
        if ((p[0] == 'h') && (p[1] >= '0') && (p[1] <= '9') &&
            ((p == text) || (p[-1] == ' ')))
            return true;
    }
    return false;
}
// ----------------------------------------------------------------------
// The row data of the A64 rows, and the guest side of the suite (the rows
// lifted for the A64 guest, their setup, their inputs and their exits)
// ----------------------------------------------------------------------
// The words of a row (count of them), its text, its setup and its expected
// state (only the "exit=fault" marker is read)
struct ArmRowData
{
    uint32 m_words[4];
    uint m_count;
    const char* m_setup;
    const char* m_expected;
};

// The exit a row takes: a trap for brk, a call for blr, a return for ret, a
// branch for br; every other row (the branches to a constant, bl) exits to a label
loweringdiff::RunKind expectedExitKind(const char* text)
{
    const uint length = mnemonicLength(text);
    if ((length == 3) && (strncmp(text, "brk", 3) == 0))
        return loweringdiff::RUN_TRAP;
    if ((length == 3) && (strncmp(text, "blr", 3) == 0))
        return loweringdiff::RUN_CALL;
    if ((length == 3) && (strncmp(text, "ret", 3) == 0))
        return loweringdiff::RUN_RETURN;
    if ((length == 2) && (strncmp(text, "br", 2) == 0))
        return loweringdiff::RUN_BRANCH;
    return loweringdiff::RUN_LABEL;
}

// Does the text of an mrs or msr name one of the system registers the
// lowering has code for (case of the text does not matter)?
bool isLoweredSystemRegister(const char* text)
{
    static const char* const NAMES[] = {
        "nzcv", "fpcr", "fpsr", "tpidr_el0", "tpidrro_el0", "dczid_el0"
    };
    char lower[128];
    uint length = 0;
    for (const char* p = text; (*p != 0) && (length < sizeof(lower) - 1); p++)
        lower[length++] = (char)((*p >= 'A') && (*p <= 'Z') ? *p + 32 : *p);
    lower[length] = 0;
    for (uint i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++)
    {
        if (strstr(lower, NAMES[i]) != NULL)
            return true;
    }
    return false;
}

// Is register 'index' (31 for sp) the base of a memory operand of the text
// (the address of dc zva, the last operand, counts as one)
bool isBaseRegister(const char* text, uint index)
{
    if ((strncmp(text, "dc ", 3) == 0) && (index != 31))
    {
        const char* last = strrchr(text, ',');
        unsigned int value = 0;
        if ((last != NULL) && (sscanf(last + 1, " x%u", &value) == 1) &&
            (value == index))
            return true;
        return false;
    }
    for (const char* p = text; *p != 0; p++)
    {
        if (*p != '[')
            continue;
        const char* q = p + 1;
        if (index == 31)
        {
            if (strncmp(q, "sp", 2) == 0)
                return true;
            continue;
        }
        if ((q[0] == 'x') || (q[0] == 'w'))
        {
            unsigned int value = 0;
            if ((sscanf(q + 1, "%u", &value) == 1) && (value == index))
                return true;
        }
    }
    return false;
}

class ArmRowSource : public loweringdiff::RowSource {
public:
    ArmRowSource() :
        m_guest(new Arm64Architecture(128, 128)),
        m_random(EDGE_VALUES, EDGE_COUNT),
        m_memoryRow(false)
    {
    }

    virtual ArchitectureDescriptionPtr guest(bool forLowering) const
    {
        (void)forLowering;
        return m_guest;
    }
    virtual OpcodeSubsystems::DisassemblerType blockArchitecture() const
    {
        return OpcodeSubsystems::DISASSEMBLER_ARM_64_LE;
    }
    virtual bool moduleRelative() const { return false; }
    virtual uint64 rowAddress() const { return ROW_ADDRESS; }
    virtual uint windowSize() const { return WINDOW_SIZE; }
    virtual uint64 windowBase(const loweringdiff::RowDesc& row, uint64 moduleBase) const
    {
        (void)row;
        (void)moduleBase;
        return WINDOW_BASE;
    }
    virtual const SemanticRegisterMap& registerMap() const { return m_layout; }
    virtual bool interpreterTrapIsExit() const { return false; }
    virtual bool foldedLabelAllowed() const { return false; }
    virtual loweringdiff::RunKind expectedExit(const loweringdiff::RowDesc& row) const
    {
        return expectedExitKind(row.m_text);
    }
    virtual loweringdiff::NanRule nanRule(const loweringdiff::RowDesc& row) const
    {
        const uint length = mnemonicLength(row.m_text);
        loweringdiff::NanRule nan;
        nan.m_scalarWidth = nanWidth(row.m_text, length);
        nan.m_laneWidth = vectorNaNWidth(row.m_text);
        return nan;
    }
    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        (void)refusal;
        (void)reason;
        return false;
    }

    // The compared registers: x0-x30, sp, the flags, v0-v31 (the low 128 bits)
    virtual void registerChecks(cList<loweringdiff::RegisterCheck>& checks) const
    {
        using namespace armdis;
        for (uint i = 0; i < 31; i++)
            addCheck(checks, ARM64_REG_X0 + i, loweringdiff::CHECK_INTEGER, "x%u", i);
        addCheck(checks, ARM64_REG_SP, loweringdiff::CHECK_INTEGER, "sp", 0);
        addCheck(checks, ARM64_REG_N, loweringdiff::CHECK_FLAG, "n", 0);
        addCheck(checks, ARM64_REG_Z, loweringdiff::CHECK_FLAG, "z", 0);
        addCheck(checks, ARM64_REG_C, loweringdiff::CHECK_FLAG, "c", 0);
        addCheck(checks, ARM64_REG_V, loweringdiff::CHECK_FLAG, "v", 0);
        for (uint i = 0; i < 32; i++)
            addCheck(checks, ARM64_REG_Z0 + i, loweringdiff::CHECK_VECTOR, "v%u", i);
    }

    // The skips, the failures and the setup of a row (the order of the checks
    // of the corpus rows: the literal loads, the half precision rows, the
    // expected faults, the system registers, the cache maintenance, the setup)
    virtual loweringdiff::RowStatus begin(const loweringdiff::RowDesc& row, cString& reason)
    {
        const ArmRowData& data = *static_cast<const ArmRowData*>(row.m_data);
        const uint length = mnemonicLength(row.m_text);
        const bool isMemory = (length >= 2) &&
            (((row.m_text[0] == 'l') && (row.m_text[1] == 'd')) ||
             ((row.m_text[0] == 's') && (row.m_text[1] == 't')));
        // A literal load reads the code (outside the window): not a memory row
        // of this test
        if (isMemory && (strstr(row.m_text, "[") == NULL) &&
            (strncmp(row.m_text, "ld", 2) == 0))
        {
            reason = "a literal load reads the code, outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }

        // The half precision rows: the legalizer refuses the 16-bit operations
        // (the Lua guest uses none; the float lowering covers single and double)
        const bool isFloatMnemonic = (row.m_text[0] == 'f') ||
            (strncmp(row.m_text, "scvtf", 5) == 0) || (strncmp(row.m_text, "ucvtf", 5) == 0);
        if (isFloatMnemonic && hasHalfOperand(row.m_text))
        {
            reason = "half precision: the legalizer and the lowering refuse the 16-bit operations (the Lua guest uses none)";
            return loweringdiff::ROW_SKIPPED;
        }

        // A row which expects a guest memory fault: the lowered code has no
        // bounds check (a fault is the runtime's, not the block's)
        if ((data.m_expected != NULL) && (strstr(data.m_expected, "exit=fault") != NULL))
        {
            reason = "the corpus expects a guest memory fault, which the lowered code doesn't check";
            return loweringdiff::ROW_SKIPPED;
        }

        // The system registers the lowering has code for: NZCV, FPCR, FPSR,
        // TPIDR_EL0, TPIDRRO_EL0 and DCZID_EL0 (the runtime serves these; the
        // guests of the tests read no other). The others are a helper call
        // the lowering refuses, or an encoding the legalizer refuses
        if ((strncmp(row.m_text, "mrs ", 4) == 0) || (strncmp(row.m_text, "msr ", 4) == 0))
        {
            if (!isLoweredSystemRegister(row.m_text))
            {
                reason = "a system register or PSTATE field the lowering has no code for (the runtime serves NZCV, FPCR, FPSR, TPIDR_EL0, TPIDRRO_EL0 and DCZID_EL0)";
                return loweringdiff::ROW_SKIPPED;
            }
        }
        // Cache maintenance: dc zva is lowered (the zero block); the others
        // (civac, cvac, ivac...) have no lowering yet, and the Lua guest uses none
        if ((strncmp(row.m_text, "dc ", 3) == 0) && (strncmp(row.m_text, "dc zva", 6) != 0))
        {
            reason = "cache maintenance other than dc zva: no lowering (the guests of the tests use dc zva only)";
            return loweringdiff::ROW_SKIPPED;
        }

        if (!parseSetup(data.m_setup, m_setup))
        {
            reason = m_setup.m_unknown;
            return loweringdiff::ROW_FAILED;
        }
        if (m_setup.m_memOutside)
        {
            reason = "the setup memory is outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }
        // dc zva stores the block of its address register: a memory row too
        // (the LSE atomics, cas and swp, address their register too)
        m_memoryRow = isMemory || (strncmp(row.m_text, "dc ", 3) == 0) ||
            (strncmp(row.m_text, "cas", 3) == 0) || (strncmp(row.m_text, "swp", 3) == 0);
        return loweringdiff::ROW_OK;
    }

    // The A64 words of the row, decoded and lifted at the address
    virtual bool lift(const loweringdiff::RowDesc& row,
                      const ArchitectureDescriptionPtr& guest, uint64 address,
                      SemanticBlock& block, cString& failure)
    {
        const ArmRowData& data = *static_cast<const ArmRowData*>(row.m_data);
        ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, guest);
        for (uint i = 0; i < data.m_count; i++)
        {
            ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
                    ArmInstructionSet::ARM_A64, data.m_words[i], 4,
                    address + 4 * i, ArmFeatureSet::all());
            if (decoded.getPointer() == NULL)
            {
                failure = "the word doesn't decode";
                return false;
            }
            OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
            if (!lifter.lift(opcode, block))
            {
                failure = "the word doesn't lift";
                return false;
            }
        }
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, address + 4 * data.m_count));
        return true;
    }

    // The inputs of one case. Case 0 is the setup (zeros where it has no
    // value). The others are random, the memory rows keep their base
    // registers in the window
    virtual void makeCase(const loweringdiff::RowDesc& row, uint c,
                          loweringdiff::CaseInputs& inputs)
    {
        using namespace armdis;
        const bool random = (c != 0);
        const uint64 defaultSp = 0x8000;
        uint64 x[31];
        for (uint i = 0; i < 31; i++)
        {
            if (m_setup.m_hasX[i] && !(random && !m_memoryRow))
                x[i] = m_setup.m_x[i];
            else if (m_memoryRow)
                x[i] = isBaseRegister(row.m_text, i) ? WINDOW_DEFAULT_BASE : 0;
            else
                x[i] = random ? m_random.word() : 0;
        }
        uint64 sp = 0;
        if (m_setup.m_hasSp && !(random && !m_memoryRow))
            sp = m_setup.m_sp;
        else if (m_memoryRow)
            sp = isBaseRegister(row.m_text, 31) ? WINDOW_DEFAULT_BASE : 0;
        else
            sp = random ? m_random.word() : defaultSp;
        uint nzcv = 0;
        if (m_setup.m_hasNzcv && !random)
            nzcv = m_setup.m_nzcv;
        else
            nzcv = random ? (uint)(m_random.next() & 15) : 0;
        for (uint i = 0; i < 31; i++)
            inputs.add(ARM64_REG_X0 + i, x[i]);
        inputs.add(ARM64_REG_SP, sp);
        // The interpreter starts at the row address
        inputs.add(ARM64_REG_PC, ROW_ADDRESS);
        inputs.add(ARM64_REG_N, (nzcv >> 3) & 1);
        inputs.add(ARM64_REG_Z, (nzcv >> 2) & 1);
        inputs.add(ARM64_REG_C, (nzcv >> 1) & 1);
        inputs.add(ARM64_REG_V, nzcv & 1);
        // The lowering assumes FPCR = 0 (round to nearest, no flush to zero,
        // default NaN off): the Lua guest and the runtime run with it. The
        // setup's FPCR is ignored, and FPSR (the cumulative flags, not kept by
        // the lowering) is not compared
        inputs.add(ARM64_REG_FPCR, 0);
        inputs.add(ARM64_REG_FPSR, 0);
        for (uint i = 0; i < 32; i++)
        {
            uint64 lo = 0, hi = 0;
            if (m_setup.m_hasZ[i] && !random)
            {
                lo = m_setup.m_zLo[i];
                hi = m_setup.m_zHi[i];
            } else
            {
                lo = random ? m_random.word() : 0;
                hi = random ? m_random.word() : 0;
            }
            inputs.add(ARM64_REG_Z0 + i, lo, hi, 16);
        }
        for (uint i = 0; i < WINDOW_SIZE; i++)
        {
            if (random)
                inputs.m_window[i] = (uint8)m_random.next();
            else
                inputs.m_window[i] = m_setup.m_hasMem[i] ? m_setup.m_mem[i] : 0;
        }
    }

private:
    // Add a register check (the name is printed with the index when it has a '%')
    static void addCheck(cList<loweringdiff::RegisterCheck>& checks, uint guest,
                         loweringdiff::CheckKind kind, const char* format, uint index)
    {
        loweringdiff::RegisterCheck check;
        check.m_guest = guest;
        check.m_kind = kind;
        snprintf(check.m_name, sizeof(check.m_name), format, index);
        checks.append(check);
    }

    ArchitectureDescriptionPtr m_guest;
    loweringdiff::ArmStateLayout m_layout;
    loweringdiff::EdgeRandom m_random;
    // The setup and the memory kind of the row being run (set by begin())
    RowSetup m_setup;
    bool m_memoryRow;
};

// ----------------------------------------------------------------------
// The rows of the suite: each is offered to the driver with its mnemonic
// ----------------------------------------------------------------------
void considerCorpus(loweringdiff::LoweringSuite& suite, const CorpusRow& corpus,
                    const char* const* names, uint nameCount, bool scalarOnly)
{
    const uint length = mnemonicLength(corpus.m_text);
    const int index = mnemonicIndex(corpus.m_text, length);
    if (index < 0)
        return;
    if ((names != NULL) && !inSet(corpus.m_text, length, names, nameCount))
        return;
    if (scalarOnly && isVectorText(corpus.m_text))
        return;
    ArmRowData data;
    for (uint i = 0; i < 4; i++)
        data.m_words[i] = corpus.m_words[i];
    data.m_count = corpus.m_count;
    data.m_setup = corpus.m_setup;
    data.m_expected = corpus.m_expected;
    loweringdiff::RowDesc row;
    row.m_text = corpus.m_text;
    row.m_index = (uint)index;
    row.m_variant = 0;
    row.m_data = &data;
    suite.runRow(row);
}

// A disassembler row (no setup) of the mnemonics of 'set'. It is scalar
void considerText(loweringdiff::LoweringSuite& suite, uint32 word, const char* text,
                  const char* const* set, uint count)
{
    const uint length = mnemonicLength(text);
    const int index = mnemonicIndex(text, length);
    if ((index < 0) || !inSet(text, length, set, count) || isVectorText(text))
        return;
    ArmRowData data;
    data.m_words[0] = word;
    data.m_words[1] = data.m_words[2] = data.m_words[3] = 0;
    data.m_count = 1;
    data.m_setup = "";
    data.m_expected = NULL;
    loweringdiff::RowDesc row;
    row.m_text = text;
    row.m_index = (uint)index;
    row.m_variant = 0;
    row.m_data = &data;
    suite.runRow(row);
}

// The rows of the A64 corpora and the macro rows, in their order
void considerAll(loweringdiff::LoweringSuite& suite)
{

        // The rows of the semantics corpus (every mnemonic of the set)
        static const CorpusRow semantic[] = { ARM64_SEMANTIC_ROWS };
        for (uint i = 0; i < sizeof(semantic) / sizeof(semantic[0]); i++)
            considerCorpus(suite, semantic[i], NULL, 0, false);
        // The rows of the static musl guests: the thread pointer and the zero block
        // size system registers, the monitor of a lone stlxr (status 1, the
        // memory unchanged). Each mnemonic has its own passing row here
        static const CorpusRow phase4[] = { PHASE4_ROWS };
        for (uint i = 0; i < sizeof(phase4) / sizeof(phase4[0]); i++)
            considerCorpus(suite, phase4[i], NULL, 0, false);
        // The NaN rows of FMINNM and FMAXNM: signaling and quiet NaN
        // operands, the NaN of either side, and the signed zeros
        static const CorpusRow nanRows[] = { ARM_NAN_ROWS };
        for (uint i = 0; i < sizeof(nanRows) / sizeof(nanRows[0]); i++)
            considerCorpus(suite, nanRows[i], NULL, 0, false);
        // The fused multiply-add rows: the ARM NaN rule of the product-add
        // and the cancellation of the fused product, double and single
        static const CorpusRow fusedRows[] = { ARM_FUSED_ROWS };
        for (uint i = 0; i < sizeof(fusedRows) / sizeof(fusedRows[0]); i++)
            considerCorpus(suite, fusedRows[i], NULL, 0, false);
        // The vector float rows of add, subtract, multiply, divide, negate
        static const CorpusRow vectorFloat[] = { ARM_VECTOR_FLOAT_ROWS };
        for (uint i = 0; i < sizeof(vectorFloat) / sizeof(vectorFloat[0]); i++)
            considerCorpus(suite, vectorFloat[i], NULL, 0, false);
        // The vector compares to a lane mask and the vector
        // integer to float conversions (see the macros above)
        static const CorpusRow vectorCompare[] = { ARM_VECTOR_COMPARE_ROWS };
        for (uint i = 0; i < sizeof(vectorCompare) / sizeof(vectorCompare[0]); i++)
            considerCorpus(suite, vectorCompare[i], NULL, 0, false);
        static const CorpusRow vectorConvert[] = { ARM_VECTOR_CONVERT_ROWS };
        for (uint i = 0; i < sizeof(vectorConvert) / sizeof(vectorConvert[0]); i++)
            considerCorpus(suite, vectorConvert[i], NULL, 0, false);
        // The two lane conversions (fcvtl, fcvtn; see the macro above)
        static const CorpusRow fcvtRows[] = { ARM_VECTOR_FCVT_ROWS };
        for (uint i = 0; i < sizeof(fcvtRows) / sizeof(fcvtRows[0]); i++)
            considerCorpus(suite, fcvtRows[i], NULL, 0, false);
        // The scalar floating point rows (no arrangement)
        static const CorpusRow simdFloat[] = { ARM64_SIMD_ROWS_FLOAT };
        for (uint i = 0; i < sizeof(simdFloat) / sizeof(simdFloat[0]); i++)
            considerCorpus(suite, simdFloat[i], NULL, 0, true);
        // The population count, add across and move immediate rows (the
        // other integer SIMD rows are vector forms of the mnemonics above)
        static const CorpusRow simdInteger[] = { ARM64_SIMD_ROWS_INTEGER };
        for (uint i = 0; i < sizeof(simdInteger) / sizeof(simdInteger[0]); i++)
            considerCorpus(suite, simdInteger[i], SIMD_INTEGER_MNEMONICS,
                           SIMD_INTEGER_COUNT, false);
        // The bitwise select of 16 and 8 bytes (BSL, BIT, BIF; the
        // vector forms, which the text rows above leave out). Random inputs
        // with the edge values, the interpreter against the lowered code
        static const CorpusRow selectRows[] = {
            { { 0x6e671cc5 }, 1, "bsl v5.16b, v6.16b, v7.16b", "", NULL },
            { { 0x6eab1d49 }, 1, "bit v9.16b, v10.16b, v11.16b", "", NULL },
            { { 0x6eee1dac }, 1, "bif v12.16b, v13.16b, v14.16b", "", NULL },
            { { 0x2e651c83 }, 1, "bsl v3.8b, v4.8b, v5.8b", "", NULL },
            { { 0x2eb61eb4 }, 1, "bit v20.8b, v21.8b, v22.8b", "", NULL },
            { { 0x2ee01ffe }, 1, "bif v30.8b, v31.8b, v0.8b", "", NULL },
            { { 0x6e621d22 }, 1, "bsl v2.16b, v9.16b, v2.16b", "", NULL },
            { { 0x2e601c00 }, 1, "bsl v0.8b, v0.8b, v0.8b", "", NULL },
        };
        for (uint i = 0; i < sizeof(selectRows) / sizeof(selectRows[0]); i++)
            considerCorpus(suite, selectRows[i], NULL, 0, false);
        // The minimum and maximum of 8, 16 and 32 bit lanes of 64 and
        // 128 bits (signed and unsigned), and the reductions over the lanes
        // (the reduction lifts to a chain of scalar minimum and maximum of the
        // lanes). Random inputs with the edge values, the interpreter against
        // the lowered code
        static const CorpusRow minmaxRows[] = {
            { { 0x2ea764c5 }, 1, "umax v5.2s, v6.2s, v7.2s", "", NULL },
            { { 0x6ea76cc5 }, 1, "umin v5.4s, v6.4s, v7.4s", "", NULL },
            { { 0x0e236441 }, 1, "smax v1.8b, v2.8b, v3.8b", "", NULL },
            { { 0x4e236c41 }, 1, "smin v1.16b, v2.16b, v3.16b", "", NULL },
            { { 0x2e636441 }, 1, "umax v1.4h, v2.4h, v3.4h", "", NULL },
            { { 0x6e636c41 }, 1, "umin v1.8h, v2.8h, v3.8h", "", NULL },
            { { 0x4ea664a4 }, 1, "smax v4.4s, v5.4s, v6.4s", "", NULL },
            { { 0x0ea66ca4 }, 1, "smin v4.2s, v5.2s, v6.2s", "", NULL },
            { { 0x2e30a820 }, 1, "umaxv b0, v1.8b", "", NULL },
            { { 0x6e31a820 }, 1, "uminv b0, v1.16b", "", NULL },
            { { 0x0e70a862 }, 1, "smaxv h2, v3.4h", "", NULL },
            { { 0x4eb1a862 }, 1, "sminv s2, v3.4s", "", NULL },
            { { 0x6e70a862 }, 1, "umaxv h2, v3.8h", "", NULL },
            { { 0x6eb1a862 }, 1, "uminv s2, v3.4s", "", NULL },
            { { 0x4e30a821 }, 1, "smaxv b1, v1.16b", "", NULL },
        };
        for (uint i = 0; i < sizeof(minmaxRows) / sizeof(minmaxRows[0]); i++)
            considerCorpus(suite, minmaxRows[i], NULL, 0, false);
        // The saturating add and subtract of two 64 bit lanes (.2d,
        // signed and unsigned). Random inputs with the edge values, the
        // interpreter against the lowered code
        static const CorpusRow saturateRows[] = {
            { { 0x6ee70cc5 }, 1, "uqadd v5.2d, v6.2d, v7.2d", "", NULL },
            { { 0x6ee32c41 }, 1, "uqsub v1.2d, v2.2d, v3.2d", "", NULL },
            { { 0x4ee62ca4 }, 1, "sqsub v4.2d, v5.2d, v6.2d", "", NULL },
            { { 0x4ee60ca4 }, 1, "sqadd v4.2d, v5.2d, v6.2d", "", NULL },
            { { 0x6eeb2d49 }, 1, "uqsub v9.2d, v10.2d, v11.2d", "", NULL },
            { { 0x6efe0fe0 }, 1, "uqadd v0.2d, v31.2d, v30.2d", "", NULL },
            // The lanes of 8, 16 and 32 bits of the 64 bit vectors
            { { 0x2ea32c41 }, 1, "uqsub v1.2s, v2.2s, v3.2s", "", NULL },
            { { 0x0e260ca4 }, 1, "sqadd v4.8b, v5.8b, v6.8b", "", NULL },
            { { 0x0e662ca4 }, 1, "sqsub v4.4h, v5.4h, v6.4h", "", NULL },
            { { 0x2e2b2d49 }, 1, "uqsub v9.8b, v10.8b, v11.8b", "", NULL },
            { { 0x0ebe0fe0 }, 1, "sqadd v0.2s, v31.2s, v30.2s", "", NULL },
        };
        for (uint i = 0; i < sizeof(saturateRows) / sizeof(saturateRows[0]); i++)
            considerCorpus(suite, saturateRows[i], NULL, 0, false);
        // The scalar rows of the disassembler corpus, for the mnemonics the
        // semantics corpus doesn't have in scalar form
        static const TextRow3 text3[] = { ARM64_TEXT_ROWS };
        for (uint i = 0; i < sizeof(text3) / sizeof(text3[0]); i++)
            considerText(suite, text3[i].m_word, text3[i].m_text, TEXT_MNEMONICS,
                         sizeof(TEXT_MNEMONICS) / sizeof(TEXT_MNEMONICS[0]));
        static const TextRow4 text4[] = { ARM64_SIMD_TEXT_ROWS };
        for (uint i = 0; i < sizeof(text4) / sizeof(text4[0]); i++)
            considerText(suite, text4[i].m_word, text4[i].m_text, TEXT4_MNEMONICS,
                         sizeof(TEXT4_MNEMONICS) / sizeof(TEXT4_MNEMONICS[0]));
}

#ifndef LOWERING_ROWS_ONLY
loweringdiff::SuiteConfig armSuiteConfig()
{
    loweringdiff::SuiteConfig config;
    config.m_tag = "TestSemanticLoweringArm64";
    config.m_rowsLabel = "arm64 rows";
    config.m_unavailableLabel = "arm64 rows";
    config.m_label = "arm64";
    config.m_passedLine = "Semantic lowering arm64 tests passed";
    config.m_mnemonics = MNEMONICS;
    config.m_mnemonicCount = MNEMONIC_COUNT;
    config.m_countsRoundingRefusals = false;
    config.m_partialLowering = false;
    return config;
}
#endif // LOWERING_ROWS_ONLY

} // namespace

// The rows of this file are shared with TestA64LoweringArm64.cpp, which includes
// this file with LOWERING_ROWS_ONLY defined: it takes the rows, not the suite
#ifndef LOWERING_ROWS_ONLY
// Instance test object
class TestObjectTestSemanticLoweringArm64 : public cTestObject {
public:
    virtual void test()
    {
        loweringdiff::Amd64NativeBackend backend;
        ArmRowSource source;
        const loweringdiff::SuiteConfig config = armSuiteConfig();
        loweringdiff::LoweringSuite suite(config, source, backend);
        if (!suite.available())
            return;
        considerAll(suite);
        suite.report();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestSemanticLoweringArm64 g_globalTestSemanticLoweringArm64;
#endif // LOWERING_ROWS_ONLY
