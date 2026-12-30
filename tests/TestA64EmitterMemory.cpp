/*
 * TestA64EmitterMemory.cpp
 *
 * Negative and range tests of the loads and stores of the typed AArch64
 * emitter (A64EmitterMemory.cpp): the false returns (nothing written), the
 * throws (no encoding, out of range pairs, status equal to data or base),
 * the reserved registers, and a deterministic cross check of the immediate
 * forms against the text assembler (ArmAssemblerStream). The expected words
 * come from the text assembler, and the form (scaled, unscaled or none) comes
 * from the rule in the header, never from the emitter under test.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/data/datastream.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"

namespace {

// True when the call throws cException
template <typename Call>
bool throwsCException(Call call)
{
    XSTL_TRY
    {
        call();
    }
    XSTL_CATCH(cException&)
    {
        return true;
    }
    return false;
}

// The little endian word at index (in words) of the code
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint8* b = code.getBuffer() + index * 4;
    return (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
}

// The word of one LLVM text line, from the in-tree text assembler (the oracle)
uint32 assembleText(const cString& text)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64, ArmFeatureSet::all(), text, 0, 0, word, size);
    return word;
}

// The access size in bytes of a MemSize (SZ128 is 16)
int64 unitOf(a64::MemSize size)
{
    return (int64)1 << (uint32)size;
}

// The rule of an immediate access: the scaled unsigned form for a non-negative multiple of the size up to 4095 units,
// else the unscaled signed 9 bit form for -256..255, else none
enum class Form { NONE, SCALED, UNSCALED };

Form expectedForm(a64::MemSize size, int64 offset)
{
    const int64 unit = unitOf(size);
    if (offset >= 0 && (offset % unit) == 0 && (offset / unit) <= 4095)
        return Form::SCALED;
    if (offset >= -256 && offset <= 255)
        return Form::UNSCALED;
    return Form::NONE;
}

// The integer combinations that have an encoding: no store sign extends, a 64 bit access is X and not sign extended,
// LDRSW is X, LDRSB and LDRSH go to either width, and an unsigned narrow access is W
bool integerValid(bool isLoad, a64::MemSize size, bool signExtend, a64::Width width)
{
    if (!isLoad && signExtend)
        return false;
    if (size == a64::MemSize::SZ64)
        return !signExtend && width == a64::Width::X;
    if (signExtend && size == a64::MemSize::SZ32)
        return width == a64::Width::X;
    if (signExtend)
        return true;
    return width == a64::Width::W;
}

// The mnemonic of an integer access (index: SZ8 0 .. SZ64 3) in its scaled or unscaled form
const char* integerMnemonic(bool isLoad, bool signExtend, bool scaled, a64::MemSize size)
{
    static const char* const kStore[4] = { "strb", "strh", "str", "str" };
    static const char* const kStoreU[4] = { "sturb", "sturh", "stur", "stur" };
    static const char* const kLoad[4] = { "ldrb", "ldrh", "ldr", "ldr" };
    static const char* const kLoadU[4] = { "ldurb", "ldurh", "ldur", "ldur" };
    static const char* const kSigned[4] = { "ldrsb", "ldrsh", "ldrsw", "ldrsw" };
    static const char* const kSignedU[4] = { "ldursb", "ldursh", "ldursw", "ldursw" };
    const uint index = (uint)size;
    if (!isLoad)
        return scaled ? kStore[index] : kStoreU[index];
    if (signExtend)
        return scaled ? kSigned[index] : kSignedU[index];
    return scaled ? kLoad[index] : kLoadU[index];
}

// The text "mnemonic reg, [x7, #offset]" with the register class letter (w, x, b, h, s, d, q) and number 3
cString immediateText(const char* mnemonic, char reg, int64 offset)
{
    char buffer[96];
    snprintf(buffer, sizeof(buffer), "%s %c3, [x7, #%lld]", mnemonic, reg, (long long)offset);
    return cString(buffer);
}

// Deterministic offsets: the edges of both forms first, then a 64 bit LCG (fixed seed); odd entries are made multiples
// of the access size
class OffsetSequence {
public:
    explicit OffsetSequence(a64::MemSize size)
        : m_size(size),
          m_state(0x9E3779B97F4A7C15ULL + (uint64)size)
    {
    }

    // The offset of entry index (0 .. 199)
    int64 at(uint index) const
    {
        const int64 unit = unitOf(m_size);
        // The edges: zero, the unscaled limits, the scaled limit (4095 units) and one unit past it
        const int64 edges[] = { 0, 255, 256, -1, -256, -257, 4095 * unit, 4096 * unit, 65535, 65536 };
        if (index < sizeof(edges) / sizeof(edges[0]))
            return edges[index];
        uint64 state = m_state + (uint64)index * 6364136223846793005ULL;
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        int64 offset = (int64)((state >> 17) % 70000) - 400;
        if ((index % 2) == 1)
            offset -= offset % unit;
        return offset;
    }

private:
    a64::MemSize m_size;
    uint64 m_state;
};

const uint kOffsetCount = 200;

class TestObjectTestA64EmitterMemory : public cTestObject {
public:
    // The integer forms: every size, sign extension and width against the text assembler (the form from the rule),
    // throws for the combinations with no encoding, and no output for the offsets with no form
    void testIntegerCrossCheck()
    {
        const a64::MemSize sizes[] = { a64::MemSize::SZ8, a64::MemSize::SZ16, a64::MemSize::SZ32, a64::MemSize::SZ64 };
        uint checked = 0, rejected = 0, none = 0;
        for (uint s = 0; s < 4; s++)
            for (uint op = 0; op < 2; op++)
                for (uint sign = 0; sign < 2; sign++)
                    for (uint w = 0; w < 2; w++)
                    {
                        const a64::MemSize size = sizes[s];
                        const bool isLoad = op == 0;
                        const bool signExtend = sign == 1;
                        const a64::Width width = w == 0 ? a64::Width::W : a64::Width::X;
                        const a64::MemOp memOp = isLoad ? a64::MemOp::LOAD : a64::MemOp::STORE;
                        const char regChar = width == a64::Width::W ? 'w' : 'x';
                        if (!integerValid(isLoad, size, signExtend, width))
                        {
                            a64::A64Emitter e;
                            TESTS_ASSERT(throwsCException([&]() {
                                e.ldst(memOp, size, signExtend, width, a64::X3, a64::X7, 0);
                            }));
                            rejected++;
                            continue;
                        }
                        for (uint k = 0; k < kOffsetCount; k++)
                        {
                            const int64 offset = OffsetSequence(size).at(k);
                            const Form form = expectedForm(size, offset);
                            a64::A64Emitter e;
                            bool result = false;
                            result = e.ldst(memOp, size, signExtend, width, a64::X3, a64::X7, offset);
                            if (form == Form::NONE)
                            {
                                TESTS_ASSERT(!result);
                                TESTS_ASSERT(e.getOffset() == 0);
                                none++;
                                continue;
                            }
                            TESTS_ASSERT(result);
                            TESTS_ASSERT(e.getOffset() == 4);
                            const char* mnemonic = integerMnemonic(isLoad, signExtend, form == Form::SCALED, size);
                            const uint32 expected = assembleText(immediateText(mnemonic, regChar, offset));
                            TESTS_ASSERT(wordAt(e.getCode(), 0) == expected);
                            checked++;
                        }
                    }
        printf("A64Emitter memory: integer forms checked: %u, rejected combinations: %u, no form: %u\n",
               (unsigned)checked, (unsigned)rejected, (unsigned)none);
        TESTS_ASSERT(checked > 0 && rejected > 0 && none > 0);
    }

    // The SIMD&FP forms: B, H, S, D and Q, loads and stores, against the text assembler
    void testFpCrossCheck()
    {
        const a64::MemSize sizes[] = { a64::MemSize::SZ8, a64::MemSize::SZ16, a64::MemSize::SZ32, a64::MemSize::SZ64,
                                       a64::MemSize::SZ128 };
        const char regChars[] = { 'b', 'h', 's', 'd', 'q' };
        uint checked = 0, none = 0;
        for (uint s = 0; s < 5; s++)
            for (uint op = 0; op < 2; op++)
                for (uint k = 0; k < kOffsetCount; k++)
                {
                    const a64::MemSize size = sizes[s];
                    const bool isLoad = op == 0;
                    const int64 offset = OffsetSequence(size).at(k);
                    const Form form = expectedForm(size, offset);
                    a64::A64Emitter e;
                    const bool result = e.ldstFp(isLoad ? a64::MemOp::LOAD : a64::MemOp::STORE, size, 3, a64::X7, offset);
                    if (form == Form::NONE)
                    {
                        TESTS_ASSERT(!result);
                        TESTS_ASSERT(e.getOffset() == 0);
                        none++;
                        continue;
                    }
                    TESTS_ASSERT(result);
                    const char* mnemonic = isLoad ? (form == Form::SCALED ? "ldr" : "ldur")
                                                  : (form == Form::SCALED ? "str" : "stur");
                    const uint32 expected = assembleText(immediateText(mnemonic, regChars[s], offset));
                    TESTS_ASSERT(wordAt(e.getCode(), 0) == expected);
                    checked++;
                }
        printf("A64Emitter memory: SIMD&FP forms checked: %u, no form: %u\n", (unsigned)checked, (unsigned)none);
        TESTS_ASSERT(checked > 0 && none > 0);
    }

    // The false returns write nothing: the offset does not move, and the emitter still takes the next word
    void testFalseReturns()
    {
        struct Case { a64::MemSize size; int64 offset; };
        const Case integerCases[] = {
            { a64::MemSize::SZ64, 4096 * 8 }, { a64::MemSize::SZ8, 4096 }, { a64::MemSize::SZ8, -257 },
            { a64::MemSize::SZ64, 4095 * 8 + 8 }, { a64::MemSize::SZ16, 8191 }, { a64::MemSize::SZ32, 4096 * 4 + 1 },
        };
        for (uint i = 0; i < sizeof(integerCases) / sizeof(integerCases[0]); i++)
        {
            a64::A64Emitter e;
            const bool result = e.ldst(a64::MemOp::LOAD, integerCases[i].size, false,
                                       integerCases[i].size == a64::MemSize::SZ64 ? a64::Width::X : a64::Width::W,
                                       a64::X0, a64::X1, integerCases[i].offset);
            TESTS_ASSERT(!result);
            TESTS_ASSERT(e.getOffset() == 0);
            e.nop();
            TESTS_ASSERT(e.getOffset() == 4);
        }
        const Case fpCases[] = {
            { a64::MemSize::SZ128, 65536 }, { a64::MemSize::SZ128, 65521 }, { a64::MemSize::SZ8, 4096 },
            { a64::MemSize::SZ64, -257 }, { a64::MemSize::SZ32, 4096 * 4 },
        };
        for (uint i = 0; i < sizeof(fpCases) / sizeof(fpCases[0]); i++)
        {
            a64::A64Emitter e;
            const bool result = e.ldstFp(a64::MemOp::STORE, fpCases[i].size, 0, a64::X1, fpCases[i].offset);
            TESTS_ASSERT(!result);
            TESTS_ASSERT(e.getOffset() == 0);
        }
    }

    // Operands with no encoding throw, and the message path leaves the emitter usable
    void testThrows()
    {
        a64::A64Emitter e;
        // The integer forms with no encoding
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ128, false, a64::Width::X, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::STORE, a64::MemSize::SZ64, true, a64::Width::X, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::W, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, true, a64::Width::X, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ32, true, a64::Width::W, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ8, false, a64::Width::X, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::STORE, a64::MemSize::SZ32, false, a64::Width::X, a64::X0, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstReg(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Extend::UXTB, false); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstReg(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Extend::SXTB, true); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstFp(a64::MemOp::LOAD, a64::MemSize::SZ8, 32, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstFpReg(a64::MemOp::LOAD, a64::MemSize::SZ8, 32, a64::X1, a64::X2); }));
        // Pairs: the offset is a multiple of the element and in range (W: -256..252, X: -512..504)
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::W, a64::X0, a64::X1, a64::X2, 254, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::W, a64::X0, a64::X1, a64::X2, 256, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::W, a64::X0, a64::X1, a64::X2, -260, a64::Index::PRE); }));
        TESTS_ASSERT(throwsCException([&]() { e.stp(a64::Width::X, a64::X0, a64::X1, a64::X2, 4, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.stp(a64::Width::X, a64::X0, a64::X1, a64::X2, 508, a64::Index::POST); }));
        TESTS_ASSERT(throwsCException([&]() { e.stp(a64::Width::X, a64::X0, a64::X1, a64::X2, 512, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::X, a64::X0, a64::X1, a64::X2, -520, a64::Index::OFFSET); }));
        // SIMD&FP pairs: S, D or Q only, a multiple of the size, imm7 in -64..63 units
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ8, 0, 1, a64::X2, 0, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ16, 0, 1, a64::X2, 0, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ32, 0, 1, a64::X2, 2, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ32, 0, 1, a64::X2, 256, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.stpFp(a64::MemSize::SZ64, 0, 1, a64::X2, 512, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.stpFp(a64::MemSize::SZ64, 0, 1, a64::X2, -520, a64::Index::PRE); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ128, 0, 1, a64::X2, 1024, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.stpFp(a64::MemSize::SZ128, 0, 1, a64::X2, 8, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldpFp(a64::MemSize::SZ64, 32, 1, a64::X2, 0, a64::Index::OFFSET); }));
        // Exclusives, acquire and release: SZ128 has no form
        TESTS_ASSERT(throwsCException([&]() { e.ldxr(a64::MemSize::SZ128, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldaxr(a64::MemSize::SZ128, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxr(a64::MemSize::SZ128, a64::X2, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlxr(a64::MemSize::SZ128, a64::X2, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldar(a64::MemSize::SZ128, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlr(a64::MemSize::SZ128, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldapr(a64::MemSize::SZ128, a64::X0, a64::X1); }));
        // A store status that is the data or the base register is unpredictable (31 is exempt)
        TESTS_ASSERT(throwsCException([&]() { e.stxr(a64::MemSize::SZ32, a64::X1, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxr(a64::MemSize::SZ32, a64::X2, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlxr(a64::MemSize::SZ64, a64::X5, a64::X1, a64::X5); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxp(a64::Width::X, a64::X1, a64::X1, a64::X2, a64::X3); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxp(a64::Width::W, a64::X2, a64::X1, a64::X2, a64::X3); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlxp(a64::Width::X, a64::X3, a64::X1, a64::X2, a64::X3); }));
        // The status 31 (WZR) is equal to a data register 31 (ZR) too, but a base SP is not compared
        TESTS_ASSERT(throwsCException([&]() { e.stxr(a64::MemSize::SZ64, a64::ZR, a64::ZR, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlxp(a64::Width::X, a64::ZR, a64::ZR, a64::ZR, a64::SP); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxp(a64::Width::X, a64::ZR, a64::X0, a64::ZR, a64::SP); }));
        TESTS_ASSERT(!throwsCException([&]() { e.stxr(a64::MemSize::SZ64, a64::ZR, a64::X0, a64::SP); }));
        TESTS_ASSERT(!throwsCException([&]() { e.stlxr(a64::MemSize::SZ64, a64::ZR, a64::X0, a64::X1); }));
        // Nothing is written by the throws: only the two accepted stores above have written
        TESTS_ASSERT(e.getOffset() == 8);
        // Index 31 is ZR, so it is accepted
        TESTS_ASSERT(!throwsCException([&]() { e.ldstReg(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, a64::ZR, a64::Extend::UXTX, false); }));
        TESTS_ASSERT(e.getOffset() == 12);
    }

    // Reserved registers: a reserved X register throws in every operand position; SP is reserved only with bit 31
    void testReservedRegisters()
    {
        a64::A64Emitter e;
        e.setReservedRegisters(1u << 18);
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X18, a64::X1, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::STORE, a64::MemSize::SZ32, false, a64::Width::W, a64::X0, a64::X18, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstReg(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, a64::X18, a64::Extend::UXTX, false); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldstFp(a64::MemOp::LOAD, a64::MemSize::SZ64, 0, a64::X18, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::X, a64::X0, a64::X18, a64::X1, 0, a64::Index::OFFSET); }));
        TESTS_ASSERT(throwsCException([&]() { e.stp(a64::Width::X, a64::X0, a64::X1, a64::X18, 0, a64::Index::PRE); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldxr(a64::MemSize::SZ64, a64::X18, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stxr(a64::MemSize::SZ64, a64::X18, a64::X0, a64::X1); }));
        TESTS_ASSERT(throwsCException([&]() { e.stlxp(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::X18); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldar(a64::MemSize::SZ8, a64::X0, a64::X18); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldapr(a64::MemSize::SZ8, a64::X18, a64::X1); }));
        // The SIMD&FP register 18 is not X18
        TESTS_ASSERT(!throwsCException([&]() { e.ldstFp(a64::MemOp::LOAD, a64::MemSize::SZ64, 18, a64::X1, 0); }));
        // SP is not reserved unless bit 31 is set (bit 31 is SP); ZR is never checked
        TESTS_ASSERT(!throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::SP, 0); }));
        TESTS_ASSERT(!throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::ZR, a64::X1, 0); }));
        e.setReservedRegisters(1u << 31);
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::SP, 0); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldp(a64::Width::X, a64::X0, a64::X1, a64::SP, 0, a64::Index::OFFSET); }));
        TESTS_ASSERT(!throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, 0); }));
    }

    // Once the code is finished the word is refused
    void testFinished()
    {
        a64::A64Emitter e;
        TESTS_ASSERT(e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, 8));
        e.finish();
        TESTS_ASSERT(throwsCException([&]() { e.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false, a64::Width::X, a64::X0, a64::X1, 8); }));
        TESTS_ASSERT(throwsCException([&]() { e.ldxr(a64::MemSize::SZ8, a64::X0, a64::X1); }));
    }

    virtual void test()
    {
        testIntegerCrossCheck();
        testFpCrossCheck();
        testFalseReturns();
        testThrows();
        testReservedRegisters();
        testFinished();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestA64EmitterMemory g_globalTestA64EmitterMemory;

} // anonymous namespace
