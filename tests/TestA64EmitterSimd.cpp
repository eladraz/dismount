/*
 * TestA64EmitterSimd.cpp
 *
 * Range, reserved register and sweep tests of the Advanced SIMD subset of the
 * typed AArch64 emitter (A64EmitterSimd.cpp). The vector rows of the group are
 * in arm/A64EmitterVectorsSimd.inc (checked by TestA64Emitter.cpp). Here: the
 * operands that must throw, the reserved general registers, and the sweeps:
 * every method with an arrangement, over the register numbers 0, 1, 30 and 31
 * (and every lane index, every MOVI byte), each compared with the text
 * assembler (ArmAssemblerStream) on the same text in LLVM syntax.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"

namespace {

// The arrangements of the text, with the enum value and the suffix of the text (8b 16b ... 2d)
struct Arrangement {
    a64::VecArr arr;
    const char* suffix;
};
// Integer forms: every arrangement but D1
const Arrangement kIntArr[] = {
    { a64::VecArr::B8, "8b" }, { a64::VecArr::B16, "16b" }, { a64::VecArr::H4, "4h" }, { a64::VecArr::H8, "8h" },
    { a64::VecArr::S2, "2s" }, { a64::VecArr::S4, "4s" }, { a64::VecArr::D2, "2d" }
};
// Min and max: the byte, half and single arrangements
const Arrangement kMinMaxArr[] = {
    { a64::VecArr::B8, "8b" }, { a64::VecArr::B16, "16b" }, { a64::VecArr::H4, "4h" }, { a64::VecArr::H8, "8h" },
    { a64::VecArr::S2, "2s" }, { a64::VecArr::S4, "4s" }
};
// Floating point: the single and double arrangements
const Arrangement kFpArr[] = {
    { a64::VecArr::S2, "2s" }, { a64::VecArr::S4, "4s" }, { a64::VecArr::D2, "2d" }
};
// The register numbers of the sweeps: the edges and one from each side of 30
const unsigned kRegs[] = { 0, 1, 30, 31 };
const unsigned kRegCount = sizeof(kRegs) / sizeof(kRegs[0]);

// The text assembler's word for one line. Returns false when it rejects the line
bool assembleWord(const char* text, uint32& word)
{
    cString line(text);
    uint size = 0;
    word = 0;
    XSTL_TRY
    {
        ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64, ArmFeatureSet::all(), line, 0, 0, word, size);
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    return true;
}

// True when the call throws and emits nothing. f is called with a fresh emitter whose reserved mask is mask
template <typename F>
bool throwsWithoutEmitting(uint32 mask, F f)
{
    a64::A64Emitter emitter;
    emitter.setReservedRegisters(mask);
    XSTL_TRY
    {
        f(emitter);
    }
    XSTL_CATCH(cException&)
    {
        return emitter.getOffset() == 0;
    }
    return false;
}

// Emits with f and compares the one word with the text assembler. Counts the case and the mismatches
template <typename F>
void checkCase(const char* text, F f, unsigned& compared, unsigned& mismatches)
{
    uint32 expected = 0;
    if (!assembleWord(text, expected))
    {
        printf("A64Emitter SIMD: the text assembler rejects '%s'\n", text);
        mismatches++;
        compared++;
        return;
    }
    a64::A64Emitter emitter;
    bool threw = false;
    XSTL_TRY
    {
        f(emitter);
        emitter.finish();
    }
    XSTL_CATCH(cException&)
    {
        threw = true;
        printf("A64Emitter SIMD '%s': threw\n", text);
    }
    compared++;
    if (threw || emitter.getOffset() != 4)
    {
        mismatches++;
        return;
    }
    const uint8* b = emitter.getCode().getBuffer();
    const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
    if (word != expected)
    {
        if (mismatches < 10)
            printf("A64Emitter SIMD '%s': emitted %08x, assembler %08x\n", text, (unsigned)word, (unsigned)expected);
        mismatches++;
    }
}

// The name of a general register of the width: w or x, and the zero register as wzr or xzr
void regName(bool wide, unsigned number, char* buffer)
{
    if (number == 31)
        sprintf(buffer, "%czr", wide ? 'x' : 'w');
    else
        sprintf(buffer, "%c%u", wide ? 'x' : 'w', (unsigned)number);
}

// The 64 bit byte mask of a MOVI D form: bit i of imm8 selects the byte i (0xff) or clears it
uint64 byteMask(unsigned imm8)
{
    uint64 mask = 0;
    for (unsigned i = 0; i < 8; i++)
        if ((imm8 >> i) & 1)
            mask |= (uint64)0xFF << (8 * i);
    return mask;
}

// The MOVI text: the shift is written only when there is one (LSL, or MSL when msl is set)
void moviText(char* text, const char* arr, unsigned v, unsigned imm, unsigned shift, bool msl)
{
    if (shift == 0 && !msl)
        sprintf(text, "movi v%u.%s, #0x%x", v, arr, imm);
    else
        sprintf(text, "movi v%u.%s, #0x%x, %s #%u", v, arr, imm, msl ? "msl" : "lsl", (unsigned)shift);
}

class TestObjectTestA64EmitterSimd : public cTestObject {
public:
    // The operands that must throw, each with no word emitted
    void testThrows()
    {
        // Arrangement rules
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAdd(a64::VecArr::D1, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vSub(a64::VecArr::D1, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vNeg(a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::SMAX, a64::VecArr::D2, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::UMIN, a64::VecArr::D1, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMEQ, a64::VecArr::D1, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMLT, a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupGeneral(a64::VecArr::D1, 0, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::D1, 0, 1, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vCnt(a64::VecArr::H4, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vCnt(a64::VecArr::S2, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAddv(a64::VecArr::S2, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAddv(a64::VecArr::D2, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::S2, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::S4, 0, 1); }));

        // FP: the arrangement must be S2, S4 or D2; FNMUL and FMOV have no vector form
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFp(a64::FpOp2::FADD, a64::VecArr::B16, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFp(a64::FpOp2::FMUL, a64::VecArr::H8, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFp(a64::FpOp2::FDIV, a64::VecArr::D1, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFp(a64::FpOp2::FNMUL, a64::VecArr::S4, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFpUnary(a64::FpOp1::FMOV, a64::VecArr::S4, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFpUnary(a64::FpOp1::FSQRT, a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFpCompare(a64::VFpCmpOp::FACGT, a64::VecArr::B8, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vIntToFp(true, a64::VecArr::H8, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFpToInt(a64::RoundKind::Z, false, a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFcvtl(false, a64::VecArr::D1, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFcvtl(true, a64::VecArr::S2, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFcvtn(false, a64::VecArr::S2, 0, 1); }));

        // Logic: only the five vector operations
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::ANDS, true, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::EON, false, 0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::BICS, true, 0, 1, 2); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::EOR, true, 0, 1, 2); }));

        // Vector register numbers above 31
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAdd(a64::VecArr::S4, 32, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAdd(a64::VecArr::S4, 0, 32, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vAdd(a64::VecArr::S4, 0, 1, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vNot(true, 32, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vBitSelect(a64::VSelectOp::BIT, false, 0, 40, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupGeneral(a64::VecArr::S2, 32, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vCnt(a64::VecArr::B8, 0, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vFpUnary(a64::FpOp1::FABS, a64::VecArr::D2, 33, 0); }));

        // Lane indexes: B 0..15, H 0..7, S 0..3, D 0..1 (the 128 bit register)
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::B8, a64::X0, 1, 16); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::H4, a64::X0, 1, 8); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::S2, a64::X0, 1, 4); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::D1, a64::X0, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vInsGeneral(a64::VecArr::D2, 0, 2, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vInsElement(a64::VecArr::S4, 0, 4, 1, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vInsElement(a64::VecArr::S4, 0, 0, 1, 4); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::B8, 0, 1, 16); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::H8, 0, 1, 8); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::B8, 0, 1, 15); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::B8, a64::X0, 1, 15); }));

        // SMOV: no D lane, and an S lane only into Xd
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vSmov(a64::VecArr::D2, a64::Width::X, a64::X0, 1, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vSmov(a64::VecArr::S2, a64::Width::W, a64::X0, 1, 0); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vSmov(a64::VecArr::S2, a64::Width::X, a64::X0, 1, 3); }));

        // EXT: the byte index is below 16 (q) or 8
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vExt(false, 0, 1, 2, 8); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vExt(true, 0, 1, 2, 16); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vExt(false, 0, 1, 2, 7); }));
    }

    // MOVI: the illegal shifts and forms throw
    void testIllegalMovi()
    {
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::B8, 0, 1, 8); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::B16, 0, 1, 0, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::H4, 0, 1, 16); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::H8, 0, 1, 0, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, 0, 1, 4); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S4, 0, 1, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S4, 0, 1, 0, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, 0, 1, 24, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::D1, 0, 1, 8); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::D2, 0, 1, 0, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, 32, 1); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, 0, 1, 24); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S4, 0, 1, 16, true); }));
    }

    // The general registers of the lane and duplicate forms: x18 is reserved and throws; zr is allowed
    void testReservedRegisters()
    {
        const uint32 x18 = 1u << 18;
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vInsGeneral(a64::VecArr::B16, 0, 0, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vInsGeneral(a64::VecArr::D2, 0, 1, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::B16, a64::X18, 1, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::D2, a64::X18, 1, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vSmov(a64::VecArr::H8, a64::Width::X, a64::X18, 1, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vDupGeneral(a64::VecArr::S4, 0, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vDupGeneral(a64::VecArr::D2, 31, a64::X18); }));
        TESTS_ASSERT(!throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vDupGeneral(a64::VecArr::D2, 0, a64::X1); }));
        TESTS_ASSERT(!throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vInsGeneral(a64::VecArr::S2, 0, 0, a64::ZR); }));
        TESTS_ASSERT(!throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vUmov(a64::VecArr::D2, a64::ZR, 1, 0); }));
        // The vector registers are not general registers: the reserved mask does not apply to them
        TESTS_ASSERT(!throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.vAdd(a64::VecArr::S4, 18, 18, 18); }));
    }

    // Every legal arrangement of the three register forms, over the register numbers, against the text assembler
    void testRegisterSweep()
    {
        unsigned compared = 0, mismatches = 0;
        char text[96];
        for (unsigned a = 0; a < sizeof(kIntArr) / sizeof(kIntArr[0]); a++)
            for (unsigned d = 0; d < kRegCount; d++)
                for (unsigned n = 0; n < kRegCount; n++)
                    for (unsigned m = 0; m < kRegCount; m++)
                    {
                        const Arrangement& ar = kIntArr[a];
                        const unsigned rd = kRegs[d], rn = kRegs[n], rm = kRegs[m];
                        sprintf(text, "add v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vAdd(ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "sub v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vSub(ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmeq v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMEQ, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmge v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMGE, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmgt v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMGT, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmhi v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMHI, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmhs v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMHS, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "cmtst v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vCompare(a64::VCmpOp::CMTST, ar.arr, rd, rn, rm); }, compared, mismatches);
                    }
        // The two register integer forms
        for (unsigned a = 0; a < sizeof(kIntArr) / sizeof(kIntArr[0]); a++)
            for (unsigned d = 0; d < kRegCount; d++)
                for (unsigned n = 0; n < kRegCount; n++)
                {
                    const Arrangement& ar = kIntArr[a];
                    const unsigned rd = kRegs[d], rn = kRegs[n];
                    sprintf(text, "neg v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vNeg(ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "cmeq v%u.%s, v%u.%s, #0", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMEQ, ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "cmge v%u.%s, v%u.%s, #0", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMGE, ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "cmgt v%u.%s, v%u.%s, #0", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMGT, ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "cmle v%u.%s, v%u.%s, #0", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMLE, ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "cmlt v%u.%s, v%u.%s, #0", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vCompareZero(a64::VCmpZeroOp::CMLT, ar.arr, rd, rn); }, compared, mismatches);
                }
        // Min and max
        for (unsigned a = 0; a < sizeof(kMinMaxArr) / sizeof(kMinMaxArr[0]); a++)
            for (unsigned d = 0; d < kRegCount; d++)
                for (unsigned n = 0; n < kRegCount; n++)
                    for (unsigned m = 0; m < kRegCount; m++)
                    {
                        const Arrangement& ar = kMinMaxArr[a];
                        const unsigned rd = kRegs[d], rn = kRegs[n], rm = kRegs[m];
                        sprintf(text, "smin v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::SMIN, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "smax v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::SMAX, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "umin v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::UMIN, ar.arr, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "umax v%u.%s, v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vMinMax(a64::VMinMaxOp::UMAX, ar.arr, rd, rn, rm); }, compared, mismatches);
                    }
        // Floating point: the operations, the compares, and the unary and conversion forms
        const char* const fpOps[] = { "fadd", "fsub", "fmul", "fdiv", "fmax", "fmin", "fmaxnm", "fminnm" };
        const a64::FpOp2 fpEnums[] = { a64::FpOp2::FADD, a64::FpOp2::FSUB, a64::FpOp2::FMUL, a64::FpOp2::FDIV, a64::FpOp2::FMAX, a64::FpOp2::FMIN, a64::FpOp2::FMAXNM, a64::FpOp2::FMINNM };
        for (unsigned o = 0; o < sizeof(fpOps) / sizeof(fpOps[0]); o++)
            for (unsigned a = 0; a < sizeof(kFpArr) / sizeof(kFpArr[0]); a++)
                for (unsigned d = 0; d < kRegCount; d++)
                    for (unsigned n = 0; n < kRegCount; n++)
                        for (unsigned m = 0; m < kRegCount; m++)
                        {
                            const Arrangement& ar = kFpArr[a];
                            const unsigned rd = kRegs[d], rn = kRegs[n], rm = kRegs[m];
                            const a64::FpOp2 op = fpEnums[o];
                            sprintf(text, "%s v%u.%s, v%u.%s, v%u.%s", fpOps[o], rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                            checkCase(text, [&](a64::A64Emitter& e) { e.vFp(op, ar.arr, rd, rn, rm); }, compared, mismatches);
                        }
        const char* const cmpOps[] = { "fcmeq", "fcmge", "fcmgt", "facge", "facgt" };
        const a64::VFpCmpOp cmpEnums[] = { a64::VFpCmpOp::FCMEQ, a64::VFpCmpOp::FCMGE, a64::VFpCmpOp::FCMGT, a64::VFpCmpOp::FACGE, a64::VFpCmpOp::FACGT };
        for (unsigned o = 0; o < sizeof(cmpOps) / sizeof(cmpOps[0]); o++)
            for (unsigned a = 0; a < sizeof(kFpArr) / sizeof(kFpArr[0]); a++)
                for (unsigned d = 0; d < kRegCount; d++)
                    for (unsigned n = 0; n < kRegCount; n++)
                        for (unsigned m = 0; m < kRegCount; m++)
                        {
                            const Arrangement& ar = kFpArr[a];
                            const unsigned rd = kRegs[d], rn = kRegs[n], rm = kRegs[m];
                            const a64::VFpCmpOp op = cmpEnums[o];
                            sprintf(text, "%s v%u.%s, v%u.%s, v%u.%s", cmpOps[o], rd, ar.suffix, rn, ar.suffix, rm, ar.suffix);
                            checkCase(text, [&](a64::A64Emitter& e) { e.vFpCompare(op, ar.arr, rd, rn, rm); }, compared, mismatches);
                        }
        const char* const unOps[] = { "fabs", "fneg", "fsqrt", "frintn", "frintp", "frintm", "frintz", "frinta", "frintx", "frinti" };
        const a64::FpOp1 unEnums[] = { a64::FpOp1::FABS, a64::FpOp1::FNEG, a64::FpOp1::FSQRT, a64::FpOp1::FRINTN, a64::FpOp1::FRINTP, a64::FpOp1::FRINTM, a64::FpOp1::FRINTZ, a64::FpOp1::FRINTA, a64::FpOp1::FRINTX, a64::FpOp1::FRINTI };
        for (unsigned o = 0; o < sizeof(unOps) / sizeof(unOps[0]); o++)
            for (unsigned a = 0; a < sizeof(kFpArr) / sizeof(kFpArr[0]); a++)
                for (unsigned d = 0; d < kRegCount; d++)
                    for (unsigned n = 0; n < kRegCount; n++)
                    {
                        const Arrangement& ar = kFpArr[a];
                        const unsigned rd = kRegs[d], rn = kRegs[n];
                        const a64::FpOp1 op = unEnums[o];
                        sprintf(text, "%s v%u.%s, v%u.%s", unOps[o], rd, ar.suffix, rn, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vFpUnary(op, ar.arr, rd, rn); }, compared, mismatches);
                    }
        for (unsigned a = 0; a < sizeof(kFpArr) / sizeof(kFpArr[0]); a++)
            for (unsigned d = 0; d < kRegCount; d++)
                for (unsigned n = 0; n < kRegCount; n++)
                {
                    const Arrangement& ar = kFpArr[a];
                    const unsigned rd = kRegs[d], rn = kRegs[n];
                    sprintf(text, "scvtf v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vIntToFp(true, ar.arr, rd, rn); }, compared, mismatches);
                    sprintf(text, "ucvtf v%u.%s, v%u.%s", rd, ar.suffix, rn, ar.suffix);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vIntToFp(false, ar.arr, rd, rn); }, compared, mismatches);
                    const char* const roundNames[] = { "n", "a", "p", "m", "z" };
                    const a64::RoundKind rounds[] = { a64::RoundKind::N, a64::RoundKind::A, a64::RoundKind::P, a64::RoundKind::M, a64::RoundKind::Z };
                    for (unsigned r = 0; r < 5; r++)
                    {
                        sprintf(text, "fcvt%ss v%u.%s, v%u.%s", roundNames[r], rd, ar.suffix, rn, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vFpToInt(rounds[r], true, ar.arr, rd, rn); }, compared, mismatches);
                        sprintf(text, "fcvt%su v%u.%s, v%u.%s", roundNames[r], rd, ar.suffix, rn, ar.suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vFpToInt(rounds[r], false, ar.arr, rd, rn); }, compared, mismatches);
                    }
                }
        // Bytes, reductions, the logic and bit select forms (q selects the 128 bit form)
        for (unsigned q = 0; q < 2; q++)
            for (unsigned d = 0; d < kRegCount; d++)
                for (unsigned n = 0; n < kRegCount; n++)
                    for (unsigned m = 0; m < kRegCount; m++)
                    {
                        const char* const suffix = q ? "16b" : "8b";
                        const unsigned rd = kRegs[d], rn = kRegs[n], rm = kRegs[m];
                        const bool isQ = q != 0;
                        sprintf(text, "and v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::AND, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "bic v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::BIC, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "orr v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::ORR, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "orn v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::ORN, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "eor v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vLogic(a64::LogicOp::EOR, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "bsl v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vBitSelect(a64::VSelectOp::BSL, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "bit v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vBitSelect(a64::VSelectOp::BIT, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "bif v%u.%s, v%u.%s, v%u.%s", rd, suffix, rn, suffix, rm, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vBitSelect(a64::VSelectOp::BIF, isQ, rd, rn, rm); }, compared, mismatches);
                        sprintf(text, "mvn v%u.%s, v%u.%s", rd, suffix, rn, suffix);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vNot(isQ, rd, rn); }, compared, mismatches);
                    }
        for (unsigned d = 0; d < kRegCount; d++)
            for (unsigned n = 0; n < kRegCount; n++)
            {
                const unsigned rd = kRegs[d], rn = kRegs[n];
                sprintf(text, "cnt v%u.8b, v%u.8b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vCnt(a64::VecArr::B8, rd, rn); }, compared, mismatches);
                sprintf(text, "cnt v%u.16b, v%u.16b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vCnt(a64::VecArr::B16, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtl v%u.4s, v%u.4h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtl(false, a64::VecArr::S4, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtl2 v%u.4s, v%u.8h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtl(true, a64::VecArr::S4, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtl v%u.2d, v%u.2s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtl(false, a64::VecArr::D2, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtl2 v%u.2d, v%u.4s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtl(true, a64::VecArr::D2, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtn v%u.4h, v%u.4s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtn(false, a64::VecArr::S4, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtn2 v%u.8h, v%u.4s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtn(true, a64::VecArr::S4, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtn v%u.2s, v%u.2d", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtn(false, a64::VecArr::D2, rd, rn); }, compared, mismatches);
                sprintf(text, "fcvtn2 v%u.4s, v%u.2d", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vFcvtn(true, a64::VecArr::D2, rd, rn); }, compared, mismatches);
                sprintf(text, "addv b%u, v%u.8b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vAddv(a64::VecArr::B8, rd, rn); }, compared, mismatches);
                sprintf(text, "addv b%u, v%u.16b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vAddv(a64::VecArr::B16, rd, rn); }, compared, mismatches);
                sprintf(text, "addv h%u, v%u.4h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vAddv(a64::VecArr::H4, rd, rn); }, compared, mismatches);
                sprintf(text, "addv h%u, v%u.8h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vAddv(a64::VecArr::H8, rd, rn); }, compared, mismatches);
                sprintf(text, "addv s%u, v%u.4s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vAddv(a64::VecArr::S4, rd, rn); }, compared, mismatches);
                sprintf(text, "uaddlv h%u, v%u.8b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::B8, rd, rn); }, compared, mismatches);
                sprintf(text, "uaddlv h%u, v%u.16b", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::B16, rd, rn); }, compared, mismatches);
                sprintf(text, "uaddlv s%u, v%u.4h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::H4, rd, rn); }, compared, mismatches);
                sprintf(text, "uaddlv s%u, v%u.8h", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::H8, rd, rn); }, compared, mismatches);
                sprintf(text, "uaddlv d%u, v%u.4s", rd, rn);
                checkCase(text, [&](a64::A64Emitter& e) { e.vUaddlv(a64::VecArr::S4, rd, rn); }, compared, mismatches);
            }
        // EXT over every byte index of both forms
        for (unsigned q = 0; q < 2; q++)
            for (unsigned i = 0; i < (q ? 16u : 8u); i++)
                for (unsigned d = 0; d < kRegCount; d++)
                    for (unsigned m = 0; m < kRegCount; m++)
                    {
                        const char* const suffix = q ? "16b" : "8b";
                        const unsigned rd = kRegs[d], rm = kRegs[m];
                        sprintf(text, "ext v%u.%s, v1.%s, v%u.%s, #%u", rd, suffix, suffix, rm, suffix, i);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vExt(q != 0, rd, 1, rm, i); }, compared, mismatches);
                    }
        printf("A64Emitter SIMD sweep cases: %u, mismatches: %u\n", compared, mismatches);
        TESTS_ASSERT(compared == 11200);
        TESTS_ASSERT(mismatches == 0);
    }

    // Every lane index of the INS, UMOV, SMOV and DUP element forms, both register sets, against the text assembler
    void testLanes()
    {
        unsigned compared = 0, mismatches = 0;
        char text[96];
        struct Lane { a64::VecArr arr; const char* suffix; unsigned lanes; };
        const Lane lanes[] = { { a64::VecArr::B16, "b", 16 }, { a64::VecArr::H8, "h", 8 }, { a64::VecArr::S4, "s", 4 }, { a64::VecArr::D2, "d", 2 } };
        for (unsigned l = 0; l < 4; l++)
        {
            const Lane& lane = lanes[l];
            const bool wide = lane.arr == a64::VecArr::D2;
            const bool isS = lane.arr == a64::VecArr::S4;
            for (unsigned i = 0; i < lane.lanes; i++)
                for (unsigned r = 0; r < 2; r++)
                {
                    const unsigned v = r ? 31 : 0;
                    const unsigned rn = r ? 31 : 1, rw = r ? 31 : 2;
                    const a64::Reg gn = r ? a64::ZR : a64::X1, gw = r ? a64::ZR : a64::X2;
                    char wn[8], wd[8];
                    regName(wide, rn, wn);
                    regName(wide, rw, wd);
                    sprintf(text, "ins v%u.%s[%u], %s", v, lane.suffix, i, wn);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vInsGeneral(lane.arr, v, i, gn); }, compared, mismatches);
                    sprintf(text, "ins v%u.%s[%u], v%u.%s[%u]", v, lane.suffix, i, r ? 0u : 31u, lane.suffix, lane.lanes - 1 - i);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vInsElement(lane.arr, v, i, r ? 0 : 31, lane.lanes - 1 - i); }, compared, mismatches);
                    if (wide)
                    {
                        sprintf(text, "mov %s, v%u.d[%u]", wd, v, i);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vUmov(lane.arr, gw, v, i); }, compared, mismatches);
                    }
                    else
                    {
                        // S lanes are moved into a W register with MOV, the other narrow lanes with UMOV
                        if (isS)
                            sprintf(text, "mov %s, v%u.s[%u]", wd, v, i);
                        else
                            sprintf(text, "umov %s, v%u.%s[%u]", wd, v, lane.suffix, i);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vUmov(lane.arr, gw, v, i); }, compared, mismatches);
                        if (!isS)
                        {
                            sprintf(text, "smov %s, v%u.%s[%u]", wd, v, lane.suffix, i);
                            checkCase(text, [&](a64::A64Emitter& e) { e.vSmov(lane.arr, a64::Width::W, gw, v, i); }, compared, mismatches);
                        }
                        sprintf(text, "smov %s, v%u.%s[%u]", r ? "xzr" : "x2", v, lane.suffix, i);
                        checkCase(text, [&](a64::A64Emitter& e) { e.vSmov(lane.arr, a64::Width::X, gw, v, i); }, compared, mismatches);
                    }
                    sprintf(text, "dup v%u.2d, v%u.d[%u]", v, v, i % 2);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::D2, v, v, i % 2); }, compared, mismatches);
                }
        }
        // DUP element from every lane of the byte, half and single sources
        for (unsigned i = 0; i < 16; i++)
        {
            sprintf(text, "dup v0.16b, v31.b[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::B16, 0, 31, i); }, compared, mismatches);
            sprintf(text, "dup v31.8b, v0.b[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::B8, 31, 0, i); }, compared, mismatches);
        }
        for (unsigned i = 0; i < 8; i++)
        {
            sprintf(text, "dup v0.8h, v31.h[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::H8, 0, 31, i); }, compared, mismatches);
            sprintf(text, "dup v31.4h, v0.h[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::H4, 31, 0, i); }, compared, mismatches);
        }
        for (unsigned i = 0; i < 4; i++)
        {
            sprintf(text, "dup v0.4s, v31.s[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::S4, 0, 31, i); }, compared, mismatches);
            sprintf(text, "dup v31.2s, v0.s[%u]", i);
            checkCase(text, [&](a64::A64Emitter& e) { e.vDupElement(a64::VecArr::S2, 31, 0, i); }, compared, mismatches);
        }
        printf("A64Emitter SIMD lane cases: %u, mismatches: %u\n", compared, mismatches);
        TESTS_ASSERT(compared == 400);
        TESTS_ASSERT(mismatches == 0);
    }

    // Every MOVI byte in every legal form, against the text assembler
    void testMoviSweep()
    {
        unsigned compared = 0, mismatches = 0;
        char text[96];
        for (unsigned imm = 0; imm < 256; imm++)
            for (unsigned r = 0; r < 2; r++)
            {
                const unsigned v = r ? 31 : 0;
                const uint8 byte = (uint8)imm;
                sprintf(text, "movi v%u.8b, #0x%x", v, imm);
                checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::B8, v, byte); }, compared, mismatches);
                sprintf(text, "movi v%u.16b, #0x%x", v, imm);
                checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::B16, v, byte); }, compared, mismatches);
                for (unsigned shift = 0; shift <= 8; shift += 8)
                {
                    moviText(text, "4h", v, imm, shift, false);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::H4, v, byte, shift); }, compared, mismatches);
                    moviText(text, "8h", v, imm, shift, false);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::H8, v, byte, shift); }, compared, mismatches);
                }
                for (unsigned shift = 0; shift <= 24; shift += 8)
                {
                    moviText(text, "2s", v, imm, shift, false);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, v, byte, shift); }, compared, mismatches);
                    moviText(text, "4s", v, imm, shift, false);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S4, v, byte, shift); }, compared, mismatches);
                }
                for (unsigned shift = 8; shift <= 16; shift += 8)
                {
                    moviText(text, "2s", v, imm, shift, true);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S2, v, byte, shift, true); }, compared, mismatches);
                    moviText(text, "4s", v, imm, shift, true);
                    checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::S4, v, byte, shift, true); }, compared, mismatches);
                }
                sprintf(text, "movi d%u, #0x%llx", v, (unsigned long long)byteMask(imm));
                checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::D1, v, byte); }, compared, mismatches);
                sprintf(text, "movi v%u.2d, #0x%llx", v, (unsigned long long)byteMask(imm));
                checkCase(text, [&](a64::A64Emitter& e) { e.vMovi(a64::VecArr::D2, v, byte); }, compared, mismatches);
            }
        printf("A64Emitter SIMD MOVI cases: %u, mismatches: %u\n", compared, mismatches);
        TESTS_ASSERT(compared == 256 * 2 * 20);
        TESTS_ASSERT(mismatches == 0);
    }

    virtual void test()
    {
        testThrows();
        testIllegalMovi();
        testReservedRegisters();
        testRegisterSweep();
        testLanes();
        testMoviSweep();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // anonymous namespace

// Instance test object
TestObjectTestA64EmitterSimd g_globalTestA64EmitterSimd;
