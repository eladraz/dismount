/*
 * TestA64EmitterFloat.cpp
 *
 * Range, reserved register, FMOV immediate and sweep tests of the scalar floating point group of the typed AArch64
 * emitter (A64EmitterFloat.cpp). The vector rows of the group are in arm/A64EmitterVectorsFloat.inc (checked by
 * TestA64Emitter.cpp). Here: the 256 FMOV immediates against the text assembler, the doubles that have no imm8 encoding,
 * the operands that must throw, and the fbits and nzcv ranges compared word by word with the text assembler.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/os/os.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"

namespace {

// The word the text assembler produces for one line. Returns false when it rejects the line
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

// The double with the given bit pattern
double doubleFromBits(uint64 bits)
{
    double value = 0.0;
    cOS::memcpy(&value, &bits, sizeof(value));
    return value;
}

// The bit pattern of a double
uint64 bitsOf(double value)
{
    uint64 bits = 0;
    cOS::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// The value of an FMOV immediate, computed here from the Arm ARM rule (not from the emitter's table): the sign is imm8<7>,
// the exponent is 2^(cd - 3) when imm8<6> is 1 and 2^(cd + 1) when it is 0 (cd = imm8<5:4>), and the significand is
// 1 + efgh / 16 (efgh = imm8<3:0>). The scaling is exact (multiplications by 2 and 1/2)
double fmovValue(uint8 imm8)
{
    const bool negative = (imm8 & 0x80) != 0;
    const int cd = (imm8 >> 4) & 3;
    const int exponent = (imm8 & 0x40) != 0 ? cd - 3 : cd + 1;
    double value = 1.0 + (imm8 & 0xF) / 16.0;
    for (int i = 0; i < exponent; i++)
        value *= 2.0;
    for (int i = 0; i > exponent; i--)
        value *= 0.5;
    return negative ? -value : value;
}

// The text of an FMOV immediate with the value printed exactly: the values have at most 4 fractional bits and 3 exponent
// bits below one, so 10 decimals are exact
void fmovText(char prefix, uint8 imm8, char* buffer)
{
    sprintf(buffer, "fmov %c0, #%.10f", prefix, fmovValue(imm8));
}

class TestObjectTestA64EmitterFloat : public cTestObject {
public:
    // FMOV immediate: all 256 values. The expansion is computed independently, the encoder must return the imm8 that
    // produced it, and the word of fmovImm must equal the text assembler's word for "fmov <d|s>0, #<value>"
    void testFmovImmediates()
    {
        uint matched = 0;
        for (uint i = 0; i < 256; i++)
        {
            const uint8 imm8 = (uint8)i;
            const double value = fmovValue(imm8);
            uint8 back = 0xEE;
            TESTS_ASSERT(a64::A64Emitter::canEncodeFpImm(value));
            TESTS_ASSERT(a64::A64Emitter::encodeFpImm8(value, back));
            TESTS_ASSERT(back == imm8);

            char text[64];
            for (uint t = 0; t < 2; t++)
            {
                const a64::FpType type = t == 0 ? a64::FpType::D64 : a64::FpType::S32;
                const char prefix = t == 0 ? 'd' : 's';
                a64::A64Emitter emitter;
                emitter.fmovImm(type, 0, imm8);
                TESTS_ASSERT(emitter.getOffset() == 4);
                const cBuffer& code = emitter.getCode();
                const uint32 word = (uint32)code.getBuffer()[0] | ((uint32)code.getBuffer()[1] << 8)
                    | ((uint32)code.getBuffer()[2] << 16) | ((uint32)code.getBuffer()[3] << 24);
                fmovText(prefix, imm8, text);
                uint32 expected = 0;
                TESTS_ASSERT(assembleWord(text, expected));
                if (word != expected)
                    printf("A64Emitter fmovImm %02x: '%s' emitted %08x, assembler %08x\n", (unsigned)imm8, text,
                           (unsigned)word, (unsigned)expected);
                TESTS_ASSERT(word == expected);
            }
            matched++;
        }
        printf("A64Emitter fmovImm values that match the text assembler: %u of 256\n", (unsigned)matched);
        TESTS_ASSERT(matched == 256);
    }

    // The doubles that have no FMOV immediate are refused, and imm8 is left untouched
    void testNonEncodable()
    {
        const double values[] = {
            0.0, -0.0, 1.0 / 3.0, 0.1, 31.5, 32.0, 0.0625, 1.0 / 64.0, 1.0e-300,
            doubleFromBits(0x7FF8000000000000ULL),   // NaN
            doubleFromBits(0x7FF0000000000000ULL),   // +inf
            doubleFromBits(0xFFF0000000000000ULL),   // -inf
        };
        const uint count = (uint)(sizeof(values) / sizeof(values[0]));
        for (uint i = 0; i < count; i++)
        {
            uint8 imm8 = 0xA5;
            TESTS_ASSERT(!a64::A64Emitter::canEncodeFpImm(values[i]));
            TESTS_ASSERT(!a64::A64Emitter::encodeFpImm8(values[i], imm8));
            TESTS_ASSERT(imm8 == 0xA5);
        }
        // Encodable edges next to them: 16.0 (exponent 4), 0.125 (exponent -3), 1.9375 (largest fraction)
        uint8 imm8 = 0;
        TESTS_ASSERT(a64::A64Emitter::encodeFpImm8(16.0, imm8) && imm8 == 0x30);
        TESTS_ASSERT(a64::A64Emitter::encodeFpImm8(0.125, imm8) && imm8 == 0x40);
        TESTS_ASSERT(a64::A64Emitter::encodeFpImm8(1.9375, imm8) && imm8 == 0x7F);
    }

    // An exact grid of values: significands 1 + k/32 at exponents -5..6 and both signs. Encodable exactly when the
    // exponent is -3..4 and the significand has 1/16 steps (k even): 2 * 8 * 16 = 256 values
    void testExactGrid()
    {
        uint encodable = 0;
        uint checked = 0;
        for (int exponent = -5; exponent <= 6; exponent++)
            for (uint k = 0; k < 32; k++)
                for (uint s = 0; s < 2; s++)
                {
                    double value = 1.0 + k / 32.0;
                    for (int i = 0; i < exponent; i++)
                        value *= 2.0;
                    for (int i = 0; i > exponent; i--)
                        value *= 0.5;
                    if (s == 1)
                        value = -value;
                    const bool expected = exponent >= -3 && exponent <= 4 && (k % 2) == 0;
                    uint8 imm8 = 0;
                    const bool accepted = a64::A64Emitter::encodeFpImm8(value, imm8);
                    TESTS_ASSERT(accepted == expected);
                    if (accepted)
                    {
                        TESTS_ASSERT(bitsOf(fmovValue(imm8)) == bitsOf(value));
                        encodable++;
                    }
                    checked++;
                }
        printf("A64Emitter fmovImm grid: %u values checked, %u encodable\n", (unsigned)checked, (unsigned)encodable);
        TESTS_ASSERT(checked == 2 * 12 * 32);
        TESTS_ASSERT(encodable == 256);
    }

    // Invalid combinations throw and emit nothing
    void testInvalidCombinations()
    {
        // FMOV general: W takes S or H, X takes D or H
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::W, a64::FpType::D64, a64::X0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::X, a64::FpType::S32, a64::X0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::W, a64::FpType::D64, 0, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::X, a64::FpType::S32, 0, a64::X1); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::W, a64::FpType::H16, a64::X0, 1); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::X, a64::FpType::H16, 0, a64::X1); }));
        // FCVT: the same type is not a conversion
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtPrecision(a64::FpType::S32, a64::FpType::S32, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtPrecision(a64::FpType::D64, a64::FpType::D64, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtPrecision(a64::FpType::H16, a64::FpType::H16, 0, 1); }));
        // fbits above the register size, and the fixed-point form for rounding modes other than Z
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, true, a64::Width::W, a64::FpType::S32, a64::X0, 1, 33); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, false, a64::Width::X, a64::FpType::D64, a64::X0, 1, 65); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.intToFp(true, a64::Width::W, a64::FpType::D64, 0, a64::X1, 33); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.intToFp(false, a64::Width::X, a64::FpType::S32, 0, a64::X1, 65); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, true, a64::Width::W, a64::FpType::S32, a64::X0, 1, 32); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, false, a64::Width::X, a64::FpType::D64, a64::X0, 1, 64); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::N, true, a64::Width::W, a64::FpType::S32, a64::X0, 1, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::A, false, a64::Width::X, a64::FpType::D64, a64::X0, 1, 8); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::P, true, a64::Width::W, a64::FpType::H16, a64::X0, 1, 16); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::M, false, a64::Width::X, a64::FpType::S32, a64::X0, 1, 64); }));
        // nzcv is four bits
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fccmp(a64::FpType::S32, 0, 1, 16, a64::Cond::EQ, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fccmp(a64::FpType::D64, 0, 1, 16, a64::Cond::AL, true); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fccmp(a64::FpType::D64, 0, 1, 15, a64::Cond::AL, true); }));
        // The SIMD&FP registers stop at 31 in every method
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpArith(a64::FpOp2::FADD, a64::FpType::S32, 32, 1, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpArith(a64::FpOp2::FNMUL, a64::FpType::D64, 0, 32, 2); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpArith(a64::FpOp2::FMIN, a64::FpType::H16, 0, 1, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpUnary(a64::FpOp1::FSQRT, a64::FpType::S32, 32, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpUnary(a64::FpOp1::FRINTI, a64::FpType::D64, 0, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fpFused(a64::FpOp3::FMADD, a64::FpType::S32, 0, 1, 2, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcmp(a64::FpType::D64, 32, 1, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcmp(a64::FpType::D64, 0, 32, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcmpZero(a64::FpType::H16, 32, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fccmp(a64::FpType::S32, 0, 32, 0, a64::Cond::EQ, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcsel(a64::FpType::S32, 32, 1, 2, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcsel(a64::FpType::D64, 0, 32, 2, a64::Cond::NE); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::X, a64::FpType::D64, 32, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::X, a64::FpType::D64, a64::X1, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovTop(a64::X1, 32, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovTop(a64::X1, 32, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovImm(a64::FpType::S32, 32, 0x70); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtPrecision(a64::FpType::D64, a64::FpType::S32, 32, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtPrecision(a64::FpType::S32, a64::FpType::D64, 0, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, true, a64::Width::W, a64::FpType::S32, a64::X0, 32); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.intToFp(true, a64::Width::W, a64::FpType::S32, 32, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtxn(32, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fcvtxn(0, 32); }));
        // A general register above 31 is not a valid Reg: the check is the same as for every other operand
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::W, a64::FpType::S32, (a64::Reg)32, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.intToFp(true, a64::Width::W, a64::FpType::S32, 0, (a64::Reg)33); }));
    }

    // A reserved X register used as a general register throws; ZR is never reserved and the SIMD&FP numbers are not
    // checked against the mask
    void testReservedRegisters()
    {
        const uint32 x0 = 1u << 0;
        const uint32 x1 = 1u << 1;
        TESTS_ASSERT(throwsWithoutEmitting(x0, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::X, a64::FpType::D64, a64::X0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x1, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::X, a64::FpType::D64, 0, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x0, [](a64::A64Emitter& e) { e.fmovTop(a64::X0, 1, false); }));
        TESTS_ASSERT(throwsWithoutEmitting(x1, [](a64::A64Emitter& e) { e.fmovTop(a64::X1, 0, true); }));
        TESTS_ASSERT(throwsWithoutEmitting(x0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, true, a64::Width::W, a64::FpType::S32, a64::X0, 1, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x0, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::N, false, a64::Width::X, a64::FpType::D64, a64::X0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x1, [](a64::A64Emitter& e) { e.intToFp(true, a64::Width::X, a64::FpType::D64, 0, a64::X1, 3); }));
        TESTS_ASSERT(throwsWithoutEmitting(x0, [](a64::A64Emitter& e) { e.intToFp(false, a64::Width::W, a64::FpType::H16, 0, a64::X0); }));
        // The reserved mask is the whole register file: ZR is still accepted as a general register, and so is any SIMD&FP number
        const uint32 all = 0xFFFFFFFFu;
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fmovToGp(a64::Width::X, a64::FpType::D64, a64::ZR, 0); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fmovFromGp(a64::Width::W, a64::FpType::S32, 31, a64::ZR); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fmovTop(a64::ZR, 31, true); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fcvtToInt(a64::RoundKind::Z, true, a64::Width::X, a64::FpType::H16, a64::ZR, 31, 64); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.intToFp(false, a64::Width::X, a64::FpType::S32, 31, a64::ZR); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fpArith(a64::FpOp2::FADD, a64::FpType::D64, 0, 1, 2); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.fcmpZero(a64::FpType::S32, 0, true); }));
    }

    // fcvtToInt against the text assembler for every fbits: the integer form for every rounding mode, the fixed-point form
    // for FCVTZS and FCVTZU at every fbits from 1 to the width, and a throw for every other combination
    void testFcvtToIntSweep()
    {
        static const char* const names[5][2] = {
            { "fcvtns", "fcvtnu" }, { "fcvtas", "fcvtau" }, { "fcvtps", "fcvtpu" }, { "fcvtms", "fcvtmu" }, { "fcvtzs", "fcvtzu" }
        };
        static const a64::RoundKind rounds[5] = {
            a64::RoundKind::N, a64::RoundKind::A, a64::RoundKind::P, a64::RoundKind::M, a64::RoundKind::Z
        };
        static const a64::FpType types[3] = { a64::FpType::S32, a64::FpType::D64, a64::FpType::H16 };
        static const char typeLetter[3] = { 's', 'd', 'h' };
        uint compared = 0;
        uint rejected = 0;
        for (uint signedFlag = 0; signedFlag < 2; signedFlag++)
            for (uint wide = 0; wide < 2; wide++)
                for (uint t = 0; t < 3; t++)
                    for (uint r = 0; r < 5; r++)
                    {
                        const uint size = wide ? 64 : 32;
                        const a64::Width width = wide ? a64::Width::X : a64::Width::W;
                        const char regLetter = wide ? 'x' : 'w';
                        for (uint fbits = 0; fbits <= size + 1; fbits++)
                        {
                            const bool accepted = fbits == 0 || (rounds[r] == a64::RoundKind::Z && fbits <= size);
                            const bool isSigned = signedFlag == 0;
                            if (!accepted)
                            {
                                TESTS_ASSERT(throwsWithoutEmitting(0, [=](a64::A64Emitter& e) {
                                    e.fcvtToInt(rounds[r], isSigned, width, types[t], a64::X0, 1, fbits); }));
                                rejected++;
                                continue;
                            }
                            char text[96];
                            if (fbits == 0)
                                sprintf(text, "%s %c0, %c1", names[r][signedFlag], regLetter, typeLetter[t]);
                            else
                                sprintf(text, "%s %c0, %c1, #%u", names[r][signedFlag], regLetter, typeLetter[t], (unsigned)fbits);
                            uint32 expected = 0;
                            TESTS_ASSERT(assembleWord(text, expected));
                            a64::A64Emitter emitter;
                            emitter.fcvtToInt(rounds[r], isSigned, width, types[t], a64::X0, 1, fbits);
                            const cBuffer& code = emitter.getCode();
                            const uint32 word = (uint32)code.getBuffer()[0] | ((uint32)code.getBuffer()[1] << 8)
                                | ((uint32)code.getBuffer()[2] << 16) | ((uint32)code.getBuffer()[3] << 24);
                            if (word != expected)
                                printf("A64Emitter fcvtToInt '%s': emitted %08x, assembler %08x\n", text,
                                       (unsigned)word, (unsigned)expected);
                            TESTS_ASSERT(word == expected);
                            compared++;
                        }
                    }
        printf("A64Emitter fcvtToInt words compared: %u, rejected: %u\n", (unsigned)compared, (unsigned)rejected);
        // per signedness and type: 5 integer forms, and the FCVTZ fixed forms (32 for W, 64 for X)
        TESTS_ASSERT(compared == 2 * 3 * (5 + 32 + 5 + 64));
        // per signedness and type: the non-Z modes refuse fbits 1..width+1, FCVTZ refuses width+1 only
        TESTS_ASSERT(rejected == 2 * 3 * ((4 * 33 + 1) + (4 * 65 + 1)));
    }

    // intToFp against the text assembler for every fbits (0 is the integer form, 1..width the fixed-point form)
    void testIntToFpSweep()
    {
        uint compared = 0;
        uint rejected = 0;
        static const a64::FpType types[3] = { a64::FpType::S32, a64::FpType::D64, a64::FpType::H16 };
        static const char typeLetter[3] = { 's', 'd', 'h' };
        for (uint signedFlag = 0; signedFlag < 2; signedFlag++)
            for (uint wide = 0; wide < 2; wide++)
                for (uint t = 0; t < 3; t++)
                {
                    const uint size = wide ? 64 : 32;
                    const a64::Width width = wide ? a64::Width::X : a64::Width::W;
                    const char regLetter = wide ? 'x' : 'w';
                    const bool isSigned = signedFlag == 0;
                    const char* name = isSigned ? "scvtf" : "ucvtf";
                    for (uint fbits = 0; fbits <= size + 1; fbits++)
                    {
                        if (fbits > size)
                        {
                            TESTS_ASSERT(throwsWithoutEmitting(0, [=](a64::A64Emitter& e) { e.intToFp(isSigned, width, types[t], 0, a64::X1, fbits); }));
                            rejected++;
                            continue;
                        }
                        char text[96];
                        if (fbits == 0)
                            sprintf(text, "%s %c0, %c1", name, typeLetter[t], regLetter);
                        else
                            sprintf(text, "%s %c0, %c1, #%u", name, typeLetter[t], regLetter, (unsigned)fbits);
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter emitter;
                        emitter.intToFp(isSigned, width, types[t], 0, a64::X1, fbits);
                        const cBuffer& code = emitter.getCode();
                        const uint32 word = (uint32)code.getBuffer()[0] | ((uint32)code.getBuffer()[1] << 8)
                            | ((uint32)code.getBuffer()[2] << 16) | ((uint32)code.getBuffer()[3] << 24);
                        if (word != expected)
                            printf("A64Emitter intToFp '%s': emitted %08x, assembler %08x\n", text,
                                   (unsigned)word, (unsigned)expected);
                        TESTS_ASSERT(word == expected);
                        compared++;
                    }
                }
        printf("A64Emitter intToFp words compared: %u, rejected: %u\n", (unsigned)compared, (unsigned)rejected);
        TESTS_ASSERT(compared == 2 * 3 * ((1 + 32) + (1 + 64)));
        TESTS_ASSERT(rejected == 2 * 3 * 2);
    }

    // fccmp and fccmpe against the text assembler for every nzcv (0..15) and every condition, both widths of the type
    void testFccmpSweep()
    {
        static const char* const condNames[15] = {
            "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"
        };
        static const a64::Cond conds[15] = {
            a64::Cond::EQ, a64::Cond::NE, a64::Cond::HS, a64::Cond::LO, a64::Cond::MI, a64::Cond::PL, a64::Cond::VS,
            a64::Cond::VC, a64::Cond::HI, a64::Cond::LS, a64::Cond::GE, a64::Cond::LT, a64::Cond::GT, a64::Cond::LE,
            a64::Cond::AL
        };
        static const a64::FpType types[3] = { a64::FpType::S32, a64::FpType::D64, a64::FpType::H16 };
        static const char typeLetter[3] = { 's', 'd', 'h' };
        uint compared = 0;
        for (uint signaling = 0; signaling < 2; signaling++)
            for (uint t = 0; t < 3; t++)
                for (uint c = 0; c < 15; c++)
                    for (uint nzcv = 0; nzcv < 16; nzcv++)
                    {
                        char text[96];
                        sprintf(text, "%s %c2, %c3, #%u, %s", signaling ? "fccmpe" : "fccmp", typeLetter[t], typeLetter[t],
                                (unsigned)nzcv, condNames[c]);
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter emitter;
                        emitter.fccmp(types[t], 2, 3, nzcv, conds[c], signaling != 0);
                        const cBuffer& code = emitter.getCode();
                        const uint32 word = (uint32)code.getBuffer()[0] | ((uint32)code.getBuffer()[1] << 8)
                            | ((uint32)code.getBuffer()[2] << 16) | ((uint32)code.getBuffer()[3] << 24);
                        if (word != expected)
                            printf("A64Emitter fccmp '%s': emitted %08x, assembler %08x\n", text,
                                   (unsigned)word, (unsigned)expected);
                        TESTS_ASSERT(word == expected);
                        compared++;
                    }
        printf("A64Emitter fccmp words compared: %u\n", (unsigned)compared);
        TESTS_ASSERT(compared == 2 * 3 * 15 * 16);
    }

    virtual void test()
    {
        testFmovImmediates();
        testNonEncodable();
        testExactGrid();
        testInvalidCombinations();
        testReservedRegisters();
        testFcvtToIntSweep();
        testIntToFpSweep();
        testFccmpSweep();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // anonymous namespace

// Instance test object
TestObjectTestA64EmitterFloat g_globalTestA64EmitterFloat;
