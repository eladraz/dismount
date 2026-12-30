/*
 * TestA64EmitterBits.cpp
 *
 * Range, reserved register and sweep tests of the bitfield, conditional,
 * multiply and divide group of the typed AArch64 emitter (A64EmitterBits.cpp).
 * The vector rows of the group are in arm/A64EmitterVectorsBits.inc (checked by
 * TestA64Emitter.cpp). Here: the operands that must throw, the exhaustive
 * encodings compared with the text assembler, and the field rules checked
 * against a brute force of the Arm ARM conditions.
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

const char* const kCondNames[] = {
    "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"
};
const a64::Cond kConds[] = {
    a64::Cond::EQ, a64::Cond::NE, a64::Cond::HS, a64::Cond::LO, a64::Cond::MI, a64::Cond::PL,
    a64::Cond::VS, a64::Cond::VC, a64::Cond::HI, a64::Cond::LS, a64::Cond::GE, a64::Cond::LT,
    a64::Cond::GT, a64::Cond::LE, a64::Cond::AL
};
const uint kCondCount = sizeof(kConds) / sizeof(kConds[0]);

// The register width letter of the text: x or w
const char* regName(bool wide, uint number, char* buffer)
{
    if (number == 31)
        sprintf(buffer, "%czr", wide ? 'x' : 'w');
    else
        sprintf(buffer, "%c%u", wide ? 'x' : 'w', (unsigned)number);
    return buffer;
}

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

// Dispatches one of the field rules by number (0 ubfx, 1 sbfx, 2 bfxil, 3 bfi); false when it throws
bool acceptsField(uint which, a64::Width width, uint lsb, uint bits)
{
    a64::A64Emitter e;
    XSTL_TRY
    {
        switch (which)
        {
        case 0: e.ubfx(width, a64::X0, a64::X1, lsb, bits); break;
        case 1: e.sbfx(width, a64::X0, a64::X1, lsb, bits); break;
        case 2: e.bfxil(width, a64::X0, a64::X1, lsb, bits); break;
        default: e.bfi(width, a64::X0, a64::X1, lsb, bits); break;
        }
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    return true;
}

// The text of the field rule (ubfx, sbfx, bfxil, bfi) for the given width
void fieldText(uint which, bool wide, uint lsb, uint bits, char* buffer)
{
    static const char* const names[] = { "ubfx", "sbfx", "bfxil", "bfi" };
    sprintf(buffer, "%s %c0, %c1, #%u, #%u", names[which], wide ? 'x' : 'w', wide ? 'x' : 'w', (unsigned)lsb, (unsigned)bits);
}

class TestObjectTestA64EmitterBits : public cTestObject {
public:
    // Immediates outside the register size throw, and the edges of the size are accepted
    void testImmediateRanges()
    {
        for (uint wide = 0; wide < 2; wide++)
        {
            const a64::Width width = wide ? a64::Width::X : a64::Width::W;
            const uint size = wide ? 64 : 32;
            TESTS_ASSERT(!throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.sbfm(width, a64::X0, a64::X1, size - 1, size - 1); }));
            TESTS_ASSERT(!throwsWithoutEmitting(0, [width](a64::A64Emitter& e) { e.bfm(width, a64::X0, a64::X1, 0, 0); }));
            TESTS_ASSERT(!throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.ubfm(width, a64::X0, a64::X1, size - 1, 0); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.sbfm(width, a64::X0, a64::X1, size, 0); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.bfm(width, a64::X0, a64::X1, 0, size); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.ubfm(width, a64::X0, a64::X1, size + 5, size + 5); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.lslImm(width, a64::X0, a64::X1, size); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.lsrImm(width, a64::X0, a64::X1, size); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.asrImm(width, a64::X0, a64::X1, size); }));
            TESTS_ASSERT(!throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.lslImm(width, a64::X0, a64::X1, size - 1); }));
            TESTS_ASSERT(throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.extr(width, a64::X0, a64::X1, a64::X2, size); }));
            TESTS_ASSERT(!throwsWithoutEmitting(0, [width, size](a64::A64Emitter& e) { e.extr(width, a64::X0, a64::X1, a64::X2, size - 1); }));
        }
        // imm5 and nzcv of the conditional compares
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmpImm(a64::Width::X, a64::X0, 32, 0, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmnImm(a64::Width::W, a64::X0, 32, 0, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmpImm(a64::Width::W, a64::X0, 0, 16, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmnImm(a64::Width::X, a64::X0, 31, 16, a64::Cond::NE); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmpReg(a64::Width::W, a64::X0, a64::X1, 16, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmnReg(a64::Width::X, a64::X0, a64::X1, 16, a64::Cond::EQ); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmpImm(a64::Width::X, a64::X0, 31, 15, a64::Cond::AL); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.ccmnReg(a64::Width::W, a64::X0, a64::X1, 15, a64::Cond::AL); }));
        // CSET and CSETM have no inverse for AL, the other conditions are accepted
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.cset(a64::Width::X, a64::X0, a64::Cond::AL); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.csetm(a64::Width::W, a64::X0, a64::Cond::AL); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.cset(a64::Width::W, a64::X0, a64::Cond::LE); }));
        TESTS_ASSERT(!throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.csetm(a64::Width::X, a64::X0, a64::Cond::EQ); }));
    }

    // The field rules, by brute force over lsb and bits: the field is accepted exactly when bits >= 1 and lsb + bits <= size
    void testFieldRules()
    {
        uint checked = 0;
        for (uint which = 0; which < 4; which++)
            for (uint wide = 0; wide < 2; wide++)
            {
                const uint size = wide ? 64 : 32;
                for (uint lsb = 0; lsb <= size + 1; lsb++)
                    for (uint bits = 0; bits <= size + 1; bits++)
                    {
                        const bool expected = bits >= 1 && lsb + bits <= size;
                        TESTS_ASSERT(acceptsField(which, wide ? a64::Width::X : a64::Width::W, lsb, bits) == expected);
                        checked++;
                    }
            }
        TESTS_ASSERT(checked == 4 * (34 * 34 + 66 * 66));
        printf("A64Emitter field rules checked: %u\n", (unsigned)checked);
    }

    // Every (immr, imms) of SBFM, BFM and UBFM, W and X, compared with the text assembler. Also the shifts
    void testBitfieldExhaustive()
    {
        uint compared = 0, mismatches = 0;
        const char* const moves[] = { "sbfm", "bfm", "ubfm" };
        for (uint m = 0; m < 3; m++)
            for (uint wide = 0; wide < 2; wide++)
            {
                const uint size = wide ? 64 : 32;
                for (uint immr = 0; immr < size; immr++)
                    for (uint imms = 0; imms < size; imms++)
                    {
                        char text[96], d[8], n[8];
                        sprintf(text, "%s %s, %s, #%u, #%u", moves[m], regName(wide, 0, d), regName(wide, 1, n), (unsigned)immr, (unsigned)imms);
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter e;
                        a64::Width width = wide ? a64::Width::X : a64::Width::W;
                        if (m == 0) e.sbfm(width, a64::X0, a64::X1, immr, imms);
                        else if (m == 1) e.bfm(width, a64::X0, a64::X1, immr, imms);
                        else e.ubfm(width, a64::X0, a64::X1, immr, imms);
                        const uint8* b = e.getCode().getBuffer();
                        const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                        if (word != expected)
                            mismatches++;
                        compared++;
                    }
            }
        // shifts: LSL, LSR, ASR for every amount of both widths
        for (uint s = 0; s < 3; s++)
            for (uint wide = 0; wide < 2; wide++)
            {
                const uint size = wide ? 64 : 32;
                static const char* const shifts[] = { "lsl", "lsr", "asr" };
                for (uint shift = 0; shift < size; shift++)
                {
                    char text[64], d[8], n[8];
                    sprintf(text, "%s %s, %s, #%u", shifts[s], regName(wide, 0, d), regName(wide, 1, n), (unsigned)shift);
                    uint32 expected = 0;
                    TESTS_ASSERT(assembleWord(text, expected));
                    a64::A64Emitter e;
                    a64::Width width = wide ? a64::Width::X : a64::Width::W;
                    if (s == 0) e.lslImm(width, a64::X0, a64::X1, shift);
                    else if (s == 1) e.lsrImm(width, a64::X0, a64::X1, shift);
                    else e.asrImm(width, a64::X0, a64::X1, shift);
                    const uint8* b = e.getCode().getBuffer();
                    const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                    if (word != expected)
                        mismatches++;
                    compared++;
                }
            }
        // the field rules: every valid (lsb, bits) of ubfx, sbfx, bfxil and bfi
        for (uint which = 0; which < 4; which++)
            for (uint wide = 0; wide < 2; wide++)
            {
                const uint size = wide ? 64 : 32;
                for (uint lsb = 0; lsb < size; lsb++)
                    for (uint bits = 1; lsb + bits <= size; bits++)
                    {
                        char text[96];
                        fieldText(which, wide != 0, lsb, bits, text);
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter e;
                        a64::Width width = wide ? a64::Width::X : a64::Width::W;
                        if (which == 0) e.ubfx(width, a64::X0, a64::X1, lsb, bits);
                        else if (which == 1) e.sbfx(width, a64::X0, a64::X1, lsb, bits);
                        else if (which == 2) e.bfxil(width, a64::X0, a64::X1, lsb, bits);
                        else e.bfi(width, a64::X0, a64::X1, lsb, bits);
                        const uint8* b = e.getCode().getBuffer();
                        const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                        if (word != expected)
                            mismatches++;
                        compared++;
                    }
            }
        printf("A64Emitter bitfield words compared: %u, mismatches: %u\n", (unsigned)compared, (unsigned)mismatches);
        // 3 moves x (32*32 + 64*64) + 3 shifts x (32 + 64) + 4 fields x (528 + 2080)
        TESTS_ASSERT(compared == 3 * (32 * 32 + 64 * 64) + 3 * (32 + 64) + 4 * (528 + 2080));
        TESTS_ASSERT(mismatches == 0);
    }

    // Every condition, every shift of the conditional compares: imm5 and nzcv exhaustive, compared with the text assembler
    void testConditionalExhaustive()
    {
        uint compared = 0, mismatches = 0;
        const char* const compareNames[] = { "ccmn", "ccmp" };
        for (uint op = 0; op < 2; op++)
            for (uint wide = 0; wide < 2; wide++)
                for (uint c = 0; c < kCondCount; c++)
                    for (uint imm = 0; imm < 32; imm++)
                        for (uint nzcv = 0; nzcv < 16; nzcv++)
                        {
                            char text[96], n[8];
                            sprintf(text, "%s %s, #%u, #%u, %s", compareNames[op], regName(wide, 30, n), (unsigned)imm, (unsigned)nzcv, kCondNames[c]);
                            uint32 expected = 0;
                            TESTS_ASSERT(assembleWord(text, expected));
                            a64::A64Emitter e;
                            a64::Width width = wide ? a64::Width::X : a64::Width::W;
                            if (op == 0) e.ccmnImm(width, a64::X30, imm, nzcv, kConds[c]);
                            else e.ccmpImm(width, a64::X30, imm, nzcv, kConds[c]);
                            const uint8* b = e.getCode().getBuffer();
                            const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                            if (word != expected)
                                mismatches++;
                            compared++;
                        }
        // the register forms over the register numbers (rn, rm) and every condition
        for (uint op = 0; op < 2; op++)
            for (uint wide = 0; wide < 2; wide++)
                for (uint rn = 0; rn < 32; rn++)
                    for (uint rm = 0; rm < 32; rm++)
                    {
                        const uint nzcv = (rn + rm) % 16;
                        const uint c = rn % kCondCount;
                        char text[96], n[8], m[8];
                        sprintf(text, "%s %s, %s, #%u, %s", compareNames[op], regName(wide, rn, n), regName(wide, rm, m), (unsigned)nzcv, kCondNames[c]);
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter e;
                        a64::Width width = wide ? a64::Width::X : a64::Width::W;
                        if (op == 0) e.ccmnReg(width, (a64::Reg)rn, (a64::Reg)rm, nzcv, kConds[c]);
                        else e.ccmpReg(width, (a64::Reg)rn, (a64::Reg)rm, nzcv, kConds[c]);
                        const uint8* b = e.getCode().getBuffer();
                        const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                        if (word != expected)
                            mismatches++;
                        compared++;
                    }
        printf("A64Emitter conditional compare words compared: %u, mismatches: %u\n", (unsigned)compared, (unsigned)mismatches);
        TESTS_ASSERT(compared == 2 * 2 * kCondCount * 32 * 16 + 2 * 2 * 32 * 32);
        TESTS_ASSERT(mismatches == 0);
    }

    // The one source instructions over all the register numbers, both widths, compared with the text assembler
    void testRegisterSweep()
    {
        uint compared = 0, mismatches = 0;
        const char* const names[] = { "rbit", "rev16", "rev", "clz", "cls" };
        for (uint op = 0; op < 5; op++)
            for (uint wide = 0; wide < 2; wide++)
                for (uint rd = 0; rd < 32; rd++)
                    for (uint rn = 0; rn < 32; rn++)
                    {
                        char text[64], d[8], n[8];
                        sprintf(text, "%s %s, %s", names[op], regName(wide, rd, d), regName(wide, rn, n));
                        uint32 expected = 0;
                        TESTS_ASSERT(assembleWord(text, expected));
                        a64::A64Emitter e;
                        a64::Width width = wide ? a64::Width::X : a64::Width::W;
                        const a64::Reg rdReg = (a64::Reg)rd, rnReg = (a64::Reg)rn;
                        if (op == 0) e.rbit(width, rdReg, rnReg);
                        else if (op == 1) e.rev16(width, rdReg, rnReg);
                        else if (op == 2) e.rev(width, rdReg, rnReg);
                        else if (op == 3) e.clz(width, rdReg, rnReg);
                        else e.cls(width, rdReg, rnReg);
                        const uint8* b = e.getCode().getBuffer();
                        const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
                        if (word != expected)
                            mismatches++;
                        compared++;
                    }
        printf("A64Emitter one source words compared: %u, mismatches: %u\n", (unsigned)compared, (unsigned)mismatches);
        TESTS_ASSERT(compared == 5 * 2 * 32 * 32);
        TESTS_ASSERT(mismatches == 0);
    }

    // A reserved register throws in every operand position, nothing is emitted, and ZR is never reserved
    void testReservedRegisters()
    {
        const uint32 x18 = 1u << 18;
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.sbfm(a64::Width::X, a64::X18, a64::X1, 0, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.ubfx(a64::Width::W, a64::X0, a64::X18, 0, 1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.extr(a64::Width::X, a64::X0, a64::X1, a64::X18, 0); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.shiftVar(a64::Shift::LSL, a64::Width::X, a64::X0, a64::X18, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.csel(a64::Width::X, a64::X0, a64::X1, a64::X18, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.cset(a64::Width::W, a64::X18, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.ccmpReg(a64::Width::X, a64::X18, a64::X1, 0, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.ccmnReg(a64::Width::X, a64::X0, a64::X18, 0, a64::Cond::EQ); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.adcs(a64::Width::W, a64::X0, a64::X18, a64::X1); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.msub(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.smaddl(a64::X0, a64::X18, a64::X2, a64::X3); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.umulh(a64::X0, a64::X1, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.udiv(a64::Width::X, a64::X18, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.rev32(a64::X0, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.cls(a64::Width::W, a64::X0, a64::X18); }));
        // SXTW and the other extensions read the register too
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.sxtw(a64::X0, a64::X18); }));
        TESTS_ASSERT(throwsWithoutEmitting(x18, [](a64::A64Emitter& e) { e.uxtb(a64::X18, a64::X1); }));
        // a register number above 31 throws
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.sxtw((a64::Reg)32, a64::X0); }));
        TESTS_ASSERT(throwsWithoutEmitting(0, [](a64::A64Emitter& e) { e.madd(a64::Width::X, a64::X0, a64::X1, (a64::Reg)33, a64::X2); }));
        // ZR (31) is never reserved: every operand 31 is accepted even when the whole register file is reserved
        const uint32 all = 0xFFFFFFFFu;
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.sbfm(a64::Width::X, a64::ZR, a64::ZR, 0, 0); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.csel(a64::Width::W, a64::ZR, a64::ZR, a64::ZR, a64::Cond::EQ); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.smulh(a64::ZR, a64::ZR, a64::ZR); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.madd(a64::Width::X, a64::ZR, a64::ZR, a64::ZR, a64::ZR); }));
        TESTS_ASSERT(!throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.cset(a64::Width::X, a64::ZR, a64::Cond::NE); }));
        // a register that is not reserved is accepted in the same call
        TESTS_ASSERT(throwsWithoutEmitting(all, [](a64::A64Emitter& e) { e.sbfm(a64::Width::X, a64::X0, a64::ZR, 0, 0); }));
    }

    virtual void test()
    {
        testImmediateRanges();
        testFieldRules();
        testReservedRegisters();
        testBitfieldExhaustive();
        testConditionalExhaustive();
        testRegisterSweep();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // anonymous namespace

// Instance test object
TestObjectTestA64EmitterBits g_globalTestA64EmitterBits;
