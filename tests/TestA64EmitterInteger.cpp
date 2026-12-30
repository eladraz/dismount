/*
 * TestA64EmitterInteger.cpp
 *
 * Range, error and exhaustive tests of the integer group of the typed AArch64 emitter
 * (A64EmitterInteger.cpp): the throws of the immediate and register forms, the reserved registers,
 * and the logical immediate (bitmask) encoder. The bitmask oracle is a decoder written here from the
 * DecodeBitMasks pseudocode of the Arm ARM (DDI 0487, chapter C6), never the encoder under test: the
 * valid values are enumerated from every (N, immr, imms), the encoder must accept exactly that set, and
 * its fields must decode back to the value. moveImmediate is checked against a brute force search over
 * the bases (MOVZ, MOVN and ORR) and a mini model of the emitted MOVZ, MOVN, MOVK and ORR words.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "xStl/except/assert.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace {

// splitmix64: a deterministic generator for the random values
uint64 nextRandom(uint64& state)
{
    state += 0x9E3779B97F4A7C15ULL;
    uint64 z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

// Calls call(emitter); true when it throws cException
template <typename Call>
bool throwsWith(a64::A64Emitter& emitter, Call call)
{
    XSTL_TRY
    {
        call(emitter);
    }
    XSTL_CATCH(cException&)
    {
        return true;
    }
    return false;
}

// As throwsWith, on a fresh emitter
template <typename Call>
bool throwsCException(Call call)
{
    a64::A64Emitter emitter;
    return throwsWith(emitter, call);
}

// The low n bits set (n up to 64)
uint64 lowOnes(uint n)
{
    return n >= 64 ? ~0ULL : ((1ULL << n) - 1);
}

// Index of the highest set bit of x, -1 for zero
int highestSetBit(uint64 x)
{
    int index = -1;
    for (int bit = 0; bit < 64; bit++)
        if ((x >> bit) & 1)
            index = bit;
    return index;
}

// The element of e bits rotated right by r, one bit at a time (ROR of DecodeBitMasks)
uint64 rotateRightOneBit(uint64 x, uint r, uint e)
{
    const uint64 mask = lowOnes(e);
    for (uint i = 0; i < r; i++)
        x = ((x >> 1) | ((x & 1) << (e - 1))) & mask;
    return x;
}

// DecodeBitMasks (Arm ARM, C6, logical immediate): the value of (N, immr, imms) at data size m. False for
// the reserved encodings: an element larger than the data size, and a run that fills its element
bool decodeBitMasks(uint n, uint immr, uint imms, uint m, uint64& value)
{
    const uint combined = (n << 6) | (~imms & 0x3F);       // N:NOT(imms)
    const int len = highestSetBit(combined);
    if (len < 1)
        return false;
    const uint e = 1u << len;
    if (e > m)
        return false;
    const uint levels = e - 1;
    const uint s = imms & levels;
    if (s == levels)
        return false;
    const uint r = immr & levels;
    const uint64 welem = rotateRightOneBit(lowOnes(s + 1), r, e);
    value = 0;
    for (uint k = 0; k < m; k += e)
        value |= welem << k;
    return true;
}

// Sorts the values ascending (insertion sort; the sets are a few thousand values)
void sortValues(cArray<uint64>& values)
{
    for (uint i = 1; i < values.getSize(); i++)
    {
        const uint64 key = values[i];
        uint j = i;
        while (j > 0 && values[j - 1] > key)
        {
            values[j] = values[j - 1];
            j--;
        }
        values[j] = key;
    }
}

// The distinct values of every valid (N, immr, imms) encoding at data size m, sorted ascending
void buildBitmaskSet(uint m, cArray<uint64>& set)
{
    cArray<uint64> all;
    for (uint n = 0; n < 2; n++)
        for (uint immr = 0; immr < 64; immr++)
            for (uint imms = 0; imms < 64; imms++)
            {
                uint64 value = 0;
                if (decodeBitMasks(n, immr, imms, m, value))
                    all.append(value);
            }
    sortValues(all);
    for (uint i = 0; i < all.getSize(); i++)
        if (i == 0 || all[i] != all[i - 1])
            set.append(all[i]);
}

// Binary search of a sorted set
bool isMember(const cArray<uint64>& set, uint64 value)
{
    uint lo = 0;
    uint hi = set.getSize();
    while (lo < hi)
    {
        const uint mid = (lo + hi) / 2;
        if (set[mid] == value)
            return true;
        if (set[mid] < value)
            lo = mid + 1;
        else
            hi = mid;
    }
    return false;
}

// The number of distinct bitmask values at data size m: sum of e * (e - 1) over the element sizes
// e = 2, 4, ..., m (an element of e bits holds a run of 1..e-1 ones at one of e rotations)
uint64 expectedBitmaskCount(uint m)
{
    uint64 total = 0;
    for (uint e = 2; e <= m; e *= 2)
        total += (uint64)e * (e - 1);
    return total;
}

// Fields of one encoding decoded back to a value with DecodeBitMasks at data size m
bool fieldsDecode(uint32 fields, uint m, uint64 value)
{
    uint64 back = 0;
    if ((fields >> 13) != 0)
        return false;
    if (!decodeBitMasks((fields >> 12) & 1, (fields >> 6) & 63, fields & 63, m, back))
        return false;
    return back == value;
}

// The encoder against the oracle: true when the value is accepted and its fields decode back to it
bool encodesTo(uint64 value, a64::Width width, uint m)
{
    uint32 fields = 0;
    if (!a64::A64Emitter::encodeBitmask(value, width, fields))
        return false;
    return fieldsDecode(fields, m, value);
}

// The rotation/replication of an element: a run of 1..e-1 ones rotated, repeated over 64 bits
uint64 runElement(uint64& state, uint e)
{
    const uint run = 1 + (uint)(nextRandom(state) % (e - 1));
    const uint rot = (uint)(nextRandom(state) % e);
    const uint64 element = rotateRightOneBit(lowOnes(run), rot, e);
    uint64 value = 0;
    for (uint k = 0; k < 64; k += e)
        value |= element << k;
    return value;
}

// A candidate for the bitmask test: uniform values, runs (valid, sometimes with a bit flipped), replicated
// random elements and sparse values, so that both sides of the membership are well exercised
uint64 bitmaskCandidate(uint64& state, uint i)
{
    const uint64 r = nextRandom(state);
    switch (i % 4)
    {
    case 0:
        return r;
    case 1:
    {
        const uint e = 2u << (uint)(nextRandom(state) % 6);     // 2 .. 64
        uint64 value = runElement(state, e);
        if ((r & 3) == 0)
            value ^= 1ULL << ((r >> 8) & 63);
        return value;
    }
    case 2:
    {
        const uint e = 2u << (uint)(nextRandom(state) % 6);
        uint64 value = 0;
        const uint64 element = r & lowOnes(e);
        for (uint k = 0; k < 64; k += e)
            value |= element << k;
        return value;
    }
    default:
    {
        const uint64 a = nextRandom(state);
        const uint64 b = nextRandom(state);
        return r & a & b;
    }
    }
}

// The halfword of a value
uint64 halfwordOf(uint64 value, uint index)
{
    return (value >> (16 * index)) & 0xFFFF;
}

// The fewest instructions that give value (data size wide): a brute force over every base (MOVZ and MOVN
// of each halfword, the register image simulated) and then one MOVK per halfword that still differs, and
// ORR of the whole value when it is a bitmask (set: the decoder's set for the width)
uint bruteForceCost(uint64 value, bool wide, const cArray<uint64>& bitmasks)
{
    const uint halves = wide ? 4 : 2;
    const uint64 mask = wide ? ~0ULL : 0xFFFFFFFFULL;
    uint best = 1000;
    for (uint k = 0; k < halves; k++)
    {
        const uint64 h = halfwordOf(value, k);
        // MOVZ #h, lsl 16k: the register is h at k and zero elsewhere
        const uint64 movz = (h << (16 * k)) & mask;
        // MOVN #~h, lsl 16k: the register is NOT of the shifted immediate, ones elsewhere
        const uint64 movn = (~(((~h) & 0xFFFF) << (16 * k))) & mask;
        const uint64 images[2] = { movz, movn };
        for (uint b = 0; b < 2; b++)
        {
            uint count = 1;
            for (uint j = 0; j < halves; j++)
                if (halfwordOf(images[b], j) != halfwordOf(value, j))
                    count++;
            if (count < best)
                best = count;
        }
    }
    if (isMember(bitmasks, value) && 1 < best)
        best = 1;
    return best;
}

// The mini model of the emitted words: applies MOVZ, MOVN, MOVK and ORR (from ZR, the bitmask form) to a
// register that starts at a canary, so that a MOVK before a base cannot pass. Returns false for any other word
bool runMoveWords(const cBuffer& code, bool wide, uint rd, uint64& result, uint& count)
{
    const uint64 canary = 0x0123456789ABCDEFULL;
    uint64 reg = canary;
    count = code.getSize() / 4;
    for (uint i = 0; i < count; i++)
    {
        const uint8* p = code.getBuffer() + 4 * i;
        const uint32 word = (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
        if (((word >> 31) & 1) != (wide ? 1u : 0u) || (word & 31) != rd)
            return false;
        if ((word & 0x1F800000) == 0x12800000)
        {
            // move wide: opc 00 MOVN, 10 MOVZ, 11 MOVK; hw selects the 16 bit position
            const uint opc = (word >> 29) & 3;
            const uint hw = (word >> 21) & 3;
            if (!wide && hw >= 2)
                return false;
            const uint shift = 16 * hw;
            const uint64 imm = (word >> 5) & 0xFFFF;
            if (opc == 2)
                reg = imm << shift;
            else if (opc == 0)
                reg = ~(imm << shift);
            else if (opc == 3)
            {
                if (i == 0)
                    return false;   // a MOVK needs a base before it
                reg = (reg & ~(0xFFFFULL << shift)) | (imm << shift);
            }
            else
                return false;
        }
        else if ((word & 0x1F800000) == 0x12000000 && ((word >> 29) & 3) == 1)
        {
            // ORR (immediate) from ZR: the register is the bitmask value
            if (((word >> 5) & 31) != 31)
                return false;
            uint64 value = 0;
            if (!decodeBitMasks((word >> 22) & 1, (word >> 16) & 63, (word >> 10) & 63, wide ? 64 : 32, value))
                return false;
            reg = value;
        }
        else
            return false;
        if (!wide)
            reg &= 0xFFFFFFFFULL;
    }
    result = reg;
    return true;
}

// One moveImmediate checked against the brute force count and the mini model
bool checkMoveImmediate(uint64 value, bool wide, const cArray<uint64>& bitmasks, uint& cost)
{
    const a64::Width width = wide ? a64::Width::X : a64::Width::W;
    a64::A64Emitter emitter;
    emitter.moveImmediate(width, a64::X7, value);
    const uint expected = bruteForceCost(value, wide, bitmasks);
    uint64 result = 0;
    uint count = 0;
    if (!runMoveWords(emitter.getCode(), wide, 7, result, count))
        return false;
    cost = count;
    return count == expected && result == value;
}

// The boundary values of moveImmediate and of the logical immediate tests
const uint64 kBoundaries[] = {
    0, 1, 2, 0xFF, 0xFFFF, 0x10000, 0x1234, 0x12345678, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF,
    0x100000000ULL, 0x00FF00FF, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0xFFFF0000FFFF0000ULL,
    0xFFFF0000FFFFFFFFULL, 0x1234FFFF0000FFFFULL, 0x0000123400000000ULL, 0x8000000000000000ULL,
    0x7FFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000100000001ULL,
    0x0001000100010001ULL, 0xFFFF0001FFFF0001ULL, 0x00000000FFFF0000ULL, 0x1111111111111111ULL,
};

class TestObjectTestA64EmitterInteger : public cTestObject {
public:
    // The bitmask sets: the enumerated counts equal the formula, and every member encodes and decodes back
    void testBitmaskSets()
    {
        cArray<uint64> set64;
        cArray<uint64> set32;
        buildBitmaskSet(64, set64);
        buildBitmaskSet(32, set32);
        printf("A64Emitter bitmask values: 64 bit %u (formula %u), 32 bit %u (formula %u)\n",
               (unsigned)set64.getSize(), (unsigned)expectedBitmaskCount(64),
               (unsigned)set32.getSize(), (unsigned)expectedBitmaskCount(32));
        TESTS_ASSERT(set64.getSize() == 5334);
        TESTS_ASSERT(set64.getSize() == expectedBitmaskCount(64));
        TESTS_ASSERT(set32.getSize() == 1302);
        TESTS_ASSERT(set32.getSize() == expectedBitmaskCount(32));
        for (uint i = 0; i < set32.getSize(); i++)
            TESTS_ASSERT(set32[i] >> 32 == 0);
        uint bad = 0;
        for (uint i = 0; i < set64.getSize(); i++)
            if (!encodesTo(set64[i], a64::Width::X, 64))
                bad++;
        for (uint i = 0; i < set32.getSize(); i++)
            if (!encodesTo(set32[i], a64::Width::W, 32))
                bad++;
        printf("A64Emitter bitmask members that do not encode and decode back: %u\n", (unsigned)bad);
        TESTS_ASSERT(bad == 0);
    }

    // 10^6 random 64 bit values and 10^5 32 bit values: the encoder accepts exactly the enumerated members
    void testBitmaskRandom()
    {
        cArray<uint64> set64;
        cArray<uint64> set32;
        buildBitmaskSet(64, set64);
        buildBitmaskSet(32, set32);
        uint64 state = 0x2026122901ULL;
        uint accepted = 0;
        uint mismatches = 0;
        for (uint i = 0; i < 1000000; i++)
        {
            const uint64 value = bitmaskCandidate(state, i);
            uint32 fields = 0;
            const bool isAccepted = a64::A64Emitter::encodeBitmask(value, a64::Width::X, fields);
            if (isAccepted != isMember(set64, value))
                mismatches++;
            if (isAccepted)
            {
                accepted++;
                TESTS_ASSERT(fieldsDecode(fields, 64, value));
            }
        }
        printf("A64Emitter bitmask random 64 bit: accepted %u of 1000000, mismatches %u\n",
               (unsigned)accepted, (unsigned)mismatches);
        TESTS_ASSERT(mismatches == 0);
        TESTS_ASSERT(accepted > 100000);
        accepted = 0;
        mismatches = 0;
        for (uint i = 0; i < 100000; i++)
        {
            const uint64 value = bitmaskCandidate(state, i) & 0xFFFFFFFFULL;
            uint32 fields = 0;
            const bool isAccepted = a64::A64Emitter::encodeBitmask(value, a64::Width::W, fields);
            if (isAccepted != isMember(set32, value))
                mismatches++;
            if (isAccepted)
            {
                accepted++;
                TESTS_ASSERT(fieldsDecode(fields, 32, value));
            }
        }
        // W with a value above 32 bits is refused, whatever it is
        uint32 fields = 0;
        TESTS_ASSERT(!a64::A64Emitter::encodeBitmask(0x100000000ULL, a64::Width::W, fields));
        TESTS_ASSERT(!a64::A64Emitter::encodeBitmask(0x0000000100000001ULL, a64::Width::W, fields));
        printf("A64Emitter bitmask random 32 bit: accepted %u of 100000, mismatches %u\n",
               (unsigned)accepted, (unsigned)mismatches);
        TESTS_ASSERT(mismatches == 0);
        TESTS_ASSERT(accepted > 10000);
    }

    // logicImm: the reserved values write nothing and return false; the valid ones write one word
    void testLogicImmReturns()
    {
        const uint64 invalid[] = { 0, 0x1234, 0xFFFFFFFFFFFFFFFFULL };
        for (uint i = 0; i < 3; i++)
        {
            a64::A64Emitter emitter;
            TESTS_ASSERT(!emitter.logicImm(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X1, invalid[i]));
            TESTS_ASSERT(!emitter.logicImm(a64::LogicOp::ORR, a64::Width::X, a64::X0, a64::X1, invalid[i]));
            TESTS_ASSERT(emitter.getOffset() == 0);
        }
        a64::A64Emitter emitter;
        TESTS_ASSERT(!emitter.logicImm(a64::LogicOp::AND, a64::Width::W, a64::X0, a64::X1, 0xFFFFFFFFULL));
        TESTS_ASSERT(!emitter.logicImm(a64::LogicOp::EOR, a64::Width::W, a64::X0, a64::X1, 0x100000000ULL));
        TESTS_ASSERT(!emitter.logicImm(a64::LogicOp::ANDS, a64::Width::W, a64::ZR, a64::X1, 0));
        TESTS_ASSERT(emitter.getOffset() == 0);
        TESTS_ASSERT(emitter.logicImm(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X1, 0xFF));
        TESTS_ASSERT(emitter.getOffset() == 4);
    }

    // moveImmediate: boundary values and 10^5 random values per width, against the brute force count and the
    // mini model. Every cost the width can reach occurs, so the random set is not trivial
    void testMoveImmediate()
    {
        cArray<uint64> set64;
        cArray<uint64> set32;
        buildBitmaskSet(64, set64);
        buildBitmaskSet(32, set32);
        for (uint w = 0; w < 2; w++)
        {
            const bool wide = (w == 1);
            const cArray<uint64>& set = wide ? set64 : set32;
            const uint64 mask = wide ? ~0ULL : 0xFFFFFFFFULL;
            for (uint i = 0; i < sizeof(kBoundaries) / sizeof(kBoundaries[0]); i++)
            {
                const uint64 value = kBoundaries[i] & mask;
                uint cost = 0;
                TESTS_ASSERT(checkMoveImmediate(value, wide, set, cost));
            }
            uint64 state = wide ? 0x64B0F5ULL : 0x32B0F5ULL;
            uint counts[5] = { 0, 0, 0, 0, 0 };
            for (uint i = 0; i < 100000; i++)
            {
                uint64 value = nextRandom(state);
                switch (i % 4)
                {
                case 0:
                    break;
                case 1:
                {
                    // halfwords that are zero, all ones or random
                    value = 0;
                    for (uint k = 0; k < 4; k++)
                    {
                        const uint64 pick = nextRandom(state) % 3;
                        const uint64 half = pick == 0 ? 0 : (pick == 1 ? 0xFFFF : (nextRandom(state) & 0xFFFF));
                        value |= half << (16 * k);
                    }
                    break;
                }
                case 2:
                    // a bitmask of the width, sometimes with one halfword changed
                    value = set[(uint)(nextRandom(state) % set.getSize())];
                    if ((i & 4) != 0)
                    {
                        const uint index = (uint)(nextRandom(state) % (wide ? 4 : 2));
                        const uint64 half = nextRandom(state) & 0xFFFF;
                        value = (value & ~(0xFFFFULL << (16 * index))) | half;
                    }
                    break;
                default:
                    value = nextRandom(state) & nextRandom(state);
                    break;
                }
                value &= mask;
                uint cost = 0;
                TESTS_ASSERT(checkMoveImmediate(value, wide, set, cost));
                TESTS_ASSERT(cost >= 1 && cost <= 4);
                counts[cost]++;
            }
            printf("A64Emitter moveImmediate %s: instruction counts 1:%u 2:%u 3:%u 4:%u\n", wide ? "X" : "W",
                   (unsigned)counts[1], (unsigned)counts[2], (unsigned)counts[3], (unsigned)counts[4]);
            // W has two halfwords (costs 1 and 2), X four (costs 1 to 4)
            TESTS_ASSERT(counts[1] > 0 && counts[2] > 0);
            if (wide)
                TESTS_ASSERT(counts[3] > 0 && counts[4] > 0);
        }
    }

    // The register and width rules of the integer group
    void testNegative()
    {
        // Immediates: 0..4095 (lsl 12 shifts by 12), above throws
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.addImm(a64::Width::X, a64::X0, a64::X1, 4096); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.subImm(a64::Width::W, a64::X0, a64::X1, 4096, true); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.cmpImm(a64::Width::X, a64::X1, 4096); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.cmnImm(a64::Width::X, a64::X1, 65535); }));
        TESTS_ASSERT(!throwsCException([](a64::A64Emitter& e) { e.addImm(a64::Width::X, a64::X0, a64::X1, 4095, true); }));

        // Shifted register: ROR is not a shift of add and subtract; the amount is below the width
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.addReg(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Shift::ROR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.subReg(a64::Width::W, a64::X0, a64::X1, a64::X2, a64::Shift::ROR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.cmpReg(a64::Width::X, a64::X1, a64::X2, a64::Shift::ROR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.cmnReg(a64::Width::X, a64::X1, a64::X2, a64::Shift::ROR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.negReg(a64::Width::X, a64::X0, a64::X2, a64::Shift::ROR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.addReg(a64::Width::W, a64::X0, a64::X1, a64::X2, a64::Shift::LSL, 32); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.subReg(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Shift::LSR, 64); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.logicReg(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Shift::LSL, 64); }));
        TESTS_ASSERT(!throwsCException([](a64::A64Emitter& e) { e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Shift::ROR, 63); }));

        // Extended register: amount 0..4, and UXTX/SXTX need the X width
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.addExt(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Extend::UXTB, 5); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.subExt(a64::Width::W, a64::X0, a64::X1, a64::X2, a64::Extend::UXTX, 0); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.addExt(a64::Width::W, a64::X0, a64::X1, a64::X2, a64::Extend::SXTX, 2); }));
        TESTS_ASSERT(!throwsCException([](a64::A64Emitter& e) { e.addExt(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Extend::UXTX, 4); }));
        TESTS_ASSERT(!throwsCException([](a64::A64Emitter& e) { e.subExt(a64::Width::X, a64::X0, a64::X1, a64::X2, a64::Extend::SXTX, 0, true); }));

        // Logical immediate: the forms without an immediate throw; Rd 31 is SP for AND and ZR for ANDS
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.logicImm(a64::LogicOp::BIC, a64::Width::X, a64::X0, a64::X1, 0xFF); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.logicImm(a64::LogicOp::ORN, a64::Width::X, a64::X0, a64::X1, 0xFF); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.logicImm(a64::LogicOp::EON, a64::Width::W, a64::X0, a64::X1, 0xFF); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.logicImm(a64::LogicOp::BICS, a64::Width::X, a64::ZR, a64::X1, 0xFF); }));

        // Wide moves: shift 0, 16, 32, 48 (0 and 16 for W), Rd 31 is ZR
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.movz(a64::Width::X, a64::X0, 1, 8); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.movn(a64::Width::W, a64::X0, 1, 32); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.movk(a64::Width::W, a64::X0, 1, 48); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.movz(a64::Width::X, a64::X0, 1, 64); }));
        TESTS_ASSERT(!throwsCException([](a64::A64Emitter& e) { e.movk(a64::Width::X, a64::X0, 1, 48); }));

        // moveImmediate: the destination is a register (ZR throws), and the W value is below 2^32
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.moveImmediate(a64::Width::X, a64::ZR, 1); }));
        TESTS_ASSERT(throwsCException([](a64::A64Emitter& e) { e.moveImmediate(a64::Width::W, a64::X0, 0x100000000ULL); }));

        // Reserved registers: a reserved Xn throws wherever it is used; ZR is never reserved; SP is bit 31
        {
            a64::A64Emitter emitter;
            emitter.setReservedRegisters((1u << 5) | (1u << 31));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.addReg(a64::Width::X, a64::X0, a64::X5, a64::X2); }));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.logicReg(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X1, a64::X5); }));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.movz(a64::Width::X, a64::X5, 1, 0); }));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.moveImmediate(a64::Width::X, a64::X5, 0x1234); }));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.addImm(a64::Width::X, a64::X0, a64::SP, 1); }));
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.logicImm(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X5, 0xFF); }));
            TESTS_ASSERT(!throwsWith(emitter, [](a64::A64Emitter& e) { e.addReg(a64::Width::X, a64::ZR, a64::X1, a64::ZR); }));
        }
        {
            // With SP reserved, Rd 31 without flags is SP and throws; with flags it is ZR and does not
            a64::A64Emitter emitter;
            emitter.setReservedRegisters(1u << 31);
            TESTS_ASSERT(throwsWith(emitter, [](a64::A64Emitter& e) { e.addImm(a64::Width::X, a64::SP, a64::X1, 1); }));
            TESTS_ASSERT(!throwsWith(emitter, [](a64::A64Emitter& e) { e.addImm(a64::Width::X, a64::ZR, a64::X1, 1, false, true); }));
        }
    }

    // Timing guard: 200000 random values that do not encode, through logicImm. The values are drawn and checked
    // before the clock starts, so only the rejections are timed. The bound is loose: the bit search this guards
    // against took several microseconds per value, the closed form takes tens of nanoseconds. The bound applies to
    // optimized builds only, and to the best of three passes
    void testRejectedTiming()
    {
        cArray<uint64> set64;
        buildBitmaskSet(64, set64);
        uint64 state = 0x2026122902ULL;
        cArray<uint64> values;
        while (values.getSize() < 200000)
        {
            const uint64 value = nextRandom(state);
            if (!isMember(set64, value))
                values.append(value);
        }
        // The best of a few passes: a loaded or unoptimized runner makes a pass slow, never fast
        a64::A64Emitter emitter;
        uint rejected = 0;
        uint64 elapsed = 0;
        for (uint pass = 0; pass < 3; pass++)
        {
            rejected = 0;
            const uint64 start = cOS::getMonotonicNanoseconds();
            for (uint i = 0; i < values.getSize(); i++)
            {
                if (!emitter.logicImm(a64::LogicOp::AND, a64::Width::X, a64::X0, a64::X1, values[i]))
                    rejected++;
            }
            const uint64 passTime = cOS::getMonotonicNanoseconds() - start;
            if (pass == 0 || passTime < elapsed)
                elapsed = passTime;
        }
        printf("A64Emitter bitmask rejected: %u values in %u us (%u ns each)\n", (unsigned)rejected,
               (unsigned)(elapsed / 1000), (unsigned)(elapsed / values.getSize()));
        TESTS_ASSERT(rejected == values.getSize());
        TESTS_ASSERT(emitter.getOffset() == 0);
#ifdef NDEBUG
        // Only an optimized build is timed: an unoptimized build runs the closed form about ten times slower
        TESTS_ASSERT(elapsed < 200000000ULL);
#else
        printf("A64Emitter bitmask rejected: the timing bound applies to optimized builds only\n");
#endif
    }

    virtual void test()
    {
        testBitmaskSets();
        testBitmaskRandom();
        testRejectedTiming();
        testLogicImmReturns();
        testMoveImmediate();
        testNegative();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestA64EmitterInteger g_globalTestA64EmitterInteger;

} // anonymous namespace
