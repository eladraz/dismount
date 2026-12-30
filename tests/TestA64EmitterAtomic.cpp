/*
 * TestA64EmitterAtomic.cpp
 *
 * Negative, range and exhaustive tests of the atomic memory operations of the typed AArch64 emitter
 * (A64EmitterAtomic.cpp): the throws (SZ128, odd pair registers, an unknown order), the reserved registers, the
 * zero register and SP rules, and the full product of operation, size, width and order. The expected words come from
 * the text assembler (ArmAssemblerStream), with the text built here and not taken from the vector table. The A and R
 * bits of every emitted word, and of every generated vector, are checked against the order of its mnemonic.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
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

#include "arm/A64EmitterVectors.h"
#include "arm/A64EmitterVectors.inc"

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

// The single word that a call emits; 0 when the call emits anything else (the caller checks the size)
template <typename Call>
uint32 emitOne(Call call, uint& words)
{
    a64::A64Emitter emitter;
    call(emitter);
    emitter.finish();
    words = emitter.getCode().getSize() / 4;
    return words == 1 ? wordAt(emitter.getCode(), 0) : 0;
}

// Operations of lseRmw: the enum value and the mnemonic stem written here (not from the table)
struct OpName {
    a64::LseOp op;
    const char* stem;
};
const OpName kOps[] = {
    { a64::LseOp::ADD, "ldadd" },   { a64::LseOp::CLR, "ldclr" },   { a64::LseOp::EOR, "ldeor" },
    { a64::LseOp::SET, "ldset" },   { a64::LseOp::SMAX, "ldsmax" }, { a64::LseOp::SMIN, "ldsmin" },
    { a64::LseOp::UMAX, "ldumax" }, { a64::LseOp::UMIN, "ldumin" }, { a64::LseOp::SWP, "swp" },
};

// The orders, with their mnemonic suffix: a (acquire), l (release), al (both)
const a64::Order kOrders[] = { a64::Order::RELAXED, a64::Order::ACQUIRE, a64::Order::RELEASE, a64::Order::ACQ_REL };
const char* const kOrderSuffix[] = { "", "a", "l", "al" };

// The sizes: the enum, the size suffix of the mnemonic and the register letter
struct SizeName {
    a64::MemSize size;
    const char* suffix;
    char reg;
};
const SizeName kSizes[] = {
    { a64::MemSize::SZ8, "b", 'w' }, { a64::MemSize::SZ16, "h", 'w' },
    { a64::MemSize::SZ32, "", 'w' }, { a64::MemSize::SZ64, "", 'x' },
};

// The A and R bits of a word sit at aBit and rBit. True when they equal the order (A * 2 + R)
bool acquireReleaseMatch(uint32 word, uint aBit, uint rBit, a64::Order order)
{
    const uint value = (uint)order;
    return ((word >> aBit) & 1) == (value >> 1) && ((word >> rBit) & 1) == (value & 1);
}

// The acquire and release of a mnemonic suffix of length characters: 'a' is acquire, 'l' is release (a final size letter
// b or h is not part of the order)
void suffixOrder(const char* suffix, size_t length, uint& value)
{
    bool isAcquire = false, isRelease = false;
    for (size_t i = 0; i < length; i++)
    {
        const char c = suffix[i];
        if (i + 1 == length && (c == 'b' || c == 'h'))
            break;
        if (c == 'a')
            isAcquire = true;
        else if (c == 'l')
            isRelease = true;
    }
    value = (isAcquire ? 2u : 0u) + (isRelease ? 1u : 0u);
}

// The mnemonic of a table row (the text up to its first space): the longest stem it starts with, and the suffix after
// the stem, as a span of the text
bool splitMnemonic(const char* text, const char*& suffix, size_t& suffixLength)
{
    static const char* const kStems[] = { "ldadd", "ldclr", "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax", "ldumin",
                                          "swp", "casp", "cas" };
    const char* space = strchr(text, ' ');
    const size_t length = space != NULL ? (size_t)(space - text) : strlen(text);
    for (size_t s = 0; s < sizeof(kStems) / sizeof(kStems[0]); s++)
    {
        const size_t stem = strlen(kStems[s]);
        if (length >= stem && strncmp(text, kStems[s], stem) == 0)
        {
            suffix = text + stem;
            suffixLength = length - stem;
            return true;
        }
    }
    return false;
}

class TestObjectTestA64EmitterAtomic : public cTestObject {
public:
    // SZ128 has no atomic form: a 128 bit read-modify-write and compare and swap throw
    void testSz128Throws()
    {
        a64::A64Emitter e;
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ128, a64::Order::RELAXED, a64::X0, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::SWP, a64::MemSize::SZ128, a64::Order::ACQ_REL, a64::X0, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.cas(a64::MemSize::SZ128, a64::Order::RELAXED, a64::X0, a64::X1, a64::X2); }));
        // A refused call writes nothing
        TESTS_ASSERT(e.getOffset() == 0);
    }

    // The pair registers of casp are the first registers of even pairs: an odd first register (31 included) throws
    void testCaspOddPairsThrow()
    {
        a64::A64Emitter e;
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::X, a64::Order::RELAXED, a64::X1, a64::X2, a64::X4); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::W, a64::Order::ACQUIRE, a64::X0, a64::X3, a64::X4); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::X, a64::Order::RELEASE, a64::X2, a64::X5, a64::X4); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::W, a64::Order::ACQ_REL, a64::ZR, a64::X2, a64::X4); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::X, a64::Order::RELAXED, a64::X2, a64::ZR, a64::X4); }));
        TESTS_ASSERT(e.getOffset() == 0);
        // Even pairs are accepted, the second register of a pair being the next one (xzr for 31)
        uint words = 0;
        const uint32 word = emitOne([](a64::A64Emitter& x) { x.casp(a64::Width::X, a64::Order::RELAXED, a64::X30, a64::X2, a64::X4); }, words);
        TESTS_ASSERT(words == 1);
        TESTS_ASSERT(word == assembleText("casp x30, xzr, x2, x3, [x4]"));
    }

    // Reserved registers throw wherever they are used: Rs, Rt and the base. The zero register is never reserved
    void testReservedRegisters()
    {
        a64::A64Emitter e;
        e.setReservedRegisters(1u << 5);                 // x5 reserved
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ64, a64::Order::RELAXED, a64::X5, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::SWP, a64::MemSize::SZ8, a64::Order::RELAXED, a64::X0, a64::X5, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::CLR, a64::MemSize::SZ32, a64::Order::ACQUIRE, a64::X0, a64::X1, a64::X5); }));
        TESTS_ASSERT(throwsCException([&]() { e.cas(a64::MemSize::SZ16, a64::Order::RELEASE, a64::X5, a64::X1, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.cas(a64::MemSize::SZ64, a64::Order::RELAXED, a64::X0, a64::X5, a64::X2); }));
        TESTS_ASSERT(throwsCException([&]() { e.cas(a64::MemSize::SZ64, a64::Order::RELAXED, a64::X0, a64::X1, a64::X5); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::X, a64::Order::RELAXED, a64::X4, a64::X2, a64::X5); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::X, a64::Order::RELAXED, a64::X4, a64::X5, a64::X2); }));
        TESTS_ASSERT(e.getOffset() == 0);
        // Reserved SP (bit 31) throws as a base, but the zero register is not checked
        e.setReservedRegisters(1u << 31);
        TESTS_ASSERT(throwsCException([&]() { e.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ64, a64::Order::RELAXED, a64::X0, a64::X1, a64::SP); }));
        TESTS_ASSERT(throwsCException([&]() { e.cas(a64::MemSize::SZ64, a64::Order::RELAXED, a64::X0, a64::X1, a64::SP); }));
        TESTS_ASSERT(throwsCException([&]() { e.casp(a64::Width::W, a64::Order::RELAXED, a64::X0, a64::X2, a64::SP); }));
        uint words = 0;
        const uint32 word = emitOne([](a64::A64Emitter& x) { x.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ64, a64::Order::RELAXED, a64::ZR, a64::X1, a64::X2); }, words);
        TESTS_ASSERT(words == 1);
        TESTS_ASSERT(word == assembleText("ldadd xzr, x1, [x2]"));
    }

    // Register 31 is ZR for Rs and Rt and SP for the base. Each rule is checked against the text assembler
    void testZeroAndStackPointer()
    {
        a64::A64Emitter e;
        e.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ64, a64::Order::RELAXED, a64::ZR, a64::X1, a64::X2);
        e.lseRmw(a64::LseOp::SET, a64::MemSize::SZ32, a64::Order::ACQUIRE, a64::X0, a64::X1, a64::SP);
        e.cas(a64::MemSize::SZ8, a64::Order::RELEASE, a64::ZR, a64::X1, a64::SP);
        e.casp(a64::Width::X, a64::Order::ACQ_REL, a64::X2, a64::X4, a64::SP);
        e.finish();
        const cBuffer& code = e.getCode();
        TESTS_ASSERT(code.getSize() == 16);
        TESTS_ASSERT(wordAt(code, 0) == assembleText("ldadd xzr, x1, [x2]"));
        TESTS_ASSERT(wordAt(code, 1) == assembleText("ldseta w0, w1, [sp]"));
        TESTS_ASSERT(wordAt(code, 2) == assembleText("caslb wzr, w1, [sp]"));
        TESTS_ASSERT(wordAt(code, 3) == assembleText("caspal x2, x3, x4, x5, [sp]"));
    }

    // Every operation, size and order, generated here: the word equals the text assembler's and the A and R bits equal
    // the order. 9 x 4 x 4 = 144 words
    void testLseProduct()
    {
        uint count = 0;
        for (const OpName& op : kOps)
            for (const SizeName& size : kSizes)
                for (uint o = 0; o < 4; o++)
                {
                    char text[64];
                    snprintf(text, sizeof(text), "%s%s%s %c0, %c1, [x2]", op.stem, kOrderSuffix[o], size.suffix, size.reg, size.reg);
                    uint words = 0;
                    const uint32 word = emitOne([&](a64::A64Emitter& x) {
                        x.lseRmw(op.op, size.size, kOrders[o], a64::X0, a64::X1, a64::X2);
                    }, words);
                    TESTS_ASSERT(words == 1);
                    TESTS_ASSERT(word == assembleText(cString(text)));
                    TESTS_ASSERT(acquireReleaseMatch(word, 23, 22, kOrders[o]));
                    count++;
                }
        TESTS_ASSERT(count == 144);
    }

    // Compare and swap: 4 sizes x 4 orders = 16 words. A is bit 22 (L) and R is bit 15 (o0)
    void testCasProduct()
    {
        uint count = 0;
        for (const SizeName& size : kSizes)
            for (uint o = 0; o < 4; o++)
            {
                char text[64];
                snprintf(text, sizeof(text), "cas%s%s %c0, %c1, [x2]", kOrderSuffix[o], size.suffix, size.reg, size.reg);
                uint words = 0;
                const uint32 word = emitOne([&](a64::A64Emitter& x) {
                    x.cas(size.size, kOrders[o], a64::X0, a64::X1, a64::X2);
                }, words);
                TESTS_ASSERT(words == 1);
                TESTS_ASSERT(word == assembleText(cString(text)));
                TESTS_ASSERT(acquireReleaseMatch(word, 22, 15, kOrders[o]));
                count++;
            }
        TESTS_ASSERT(count == 16);
    }

    // Compare and swap pair: 2 widths x 4 orders = 8 words, with the pairs (w0, w1), (w2, w3) and base x4
    void testCaspProduct()
    {
        const a64::Width widths[] = { a64::Width::W, a64::Width::X };
        const char regs[] = { 'w', 'x' };
        uint count = 0;
        for (uint w = 0; w < 2; w++)
            for (uint o = 0; o < 4; o++)
            {
                char text[64];
                snprintf(text, sizeof(text), "casp%s %c0, %c1, %c2, %c3, [x4]", kOrderSuffix[o], regs[w], regs[w], regs[w], regs[w]);
                uint words = 0;
                const uint32 word = emitOne([&](a64::A64Emitter& x) {
                    x.casp(widths[w], kOrders[o], a64::X0, a64::X2, a64::X4);
                }, words);
                TESTS_ASSERT(words == 1);
                TESTS_ASSERT(word == assembleText(cString(text)));
                TESTS_ASSERT(acquireReleaseMatch(word, 22, 15, kOrders[o]));
                count++;
            }
        TESTS_ASSERT(count == 8);
    }

    // The table rows: the counts are fixed (generated rows plus the register edges), and for every row the A and R bits
    // of the emitted word are the acquire and release of the mnemonic suffix
    void testTableRows()
    {
        uint lse = 0, cas = 0, casp = 0, checked = 0;
        for (const A64Vector* v = g_a64Vectors; v->m_method != NULL; v++)
        {
            const bool isLse = strcmp(v->m_method, "lseRmw") == 0;
            const bool isCas = strcmp(v->m_method, "cas") == 0;
            const bool isCasp = strcmp(v->m_method, "casp") == 0;
            if (!isLse && !isCas && !isCasp)
                continue;
            if (isLse) lse++;
            if (isCas) cas++;
            if (isCasp) casp++;

            const char* suffix = NULL;
            size_t suffixLength = 0;
            TESTS_ASSERT(splitMnemonic(v->m_text, suffix, suffixLength));
            uint expected = 0;
            suffixOrder(suffix, suffixLength, expected);

            a64::A64Emitter e;
            v->m_emit(e);
            e.finish();
            TESTS_ASSERT(e.getCode().getSize() == 4);
            const uint32 word = wordAt(e.getCode(), 0);
            // LSE: A is bit 23 and R is bit 22. CAS and CASP: L (A) is bit 22 and o0 (R) is bit 15
            const uint aBit = isLse ? 23 : 22;
            const uint rBit = isLse ? 22 : 15;
            TESTS_ASSERT((((word >> aBit) & 1) * 2 + ((word >> rBit) & 1)) == expected);
            checked++;
        }
        // 9 x 4 x 4 + 5 edges, 4 x 4 + 2 edges, 2 x 4 + 2 edges
        printf("A64Emitter atomic rows: lseRmw %u, cas %u, casp %u, checked %u\n", (unsigned)lse, (unsigned)cas, (unsigned)casp, (unsigned)checked);
        TESTS_ASSERT(lse == 149);
        TESTS_ASSERT(cas == 18);
        TESTS_ASSERT(casp == 10);
        TESTS_ASSERT(checked == lse + cas + casp);
    }

    virtual void test()
    {
        testSz128Throws();
        testCaspOddPairsThrow();
        testReservedRegisters();
        testZeroAndStackPointer();
        testLseProduct();
        testCasProduct();
        testCaspProduct();
        testTableRows();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestA64EmitterAtomic g_globalTestA64EmitterAtomic;

} // anonymous namespace
