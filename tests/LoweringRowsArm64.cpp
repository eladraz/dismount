/*
 * LoweringRowsArm64.cpp
 *
 * The ARM64 rows of the differential tests of the A64 lowering (see
 * LoweringRowsArm64.h): the mnemonic set, the row tables of the A64 corpora and
 * of the disassembler rows, and the driver of the rows (considerAll).
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "LoweringRowsArm64.h"
#include "arm/Arm64SemanticRows.inc"
#include "arm/Arm64SimdSemanticRowsFloat.inc"
#include "arm/Arm64SimdSemanticRowsInteger.inc"
#include "arm/Arm64TestRows.inc"
#include "arm/Arm64SimdTestRows.inc"

namespace loweringdiff {
namespace arm64rows {

// The rows of the A64 corpus. Each is { {words}, count, text, setup, expected }
// (the expected state is not used: the oracle is the interpreter)
struct CorpusRow {
    uint32 m_words[4];
    uint m_count;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};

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
// The setup of a row, parsed from its text ("x1=4000 v2=... mem=4000:0a0b")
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

} // namespace arm64rows
} // namespace loweringdiff
