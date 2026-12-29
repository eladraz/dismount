/*
 * TestRV64EmitterBits.cpp
 *
 * Feature gating, field checks and reserved registers of the bit manipulation
 * group of the typed RV64 emitter (RV64EmitterBits.cpp): the Zba, Zbb, Zbs and
 * Zicond methods. A method of an extension outside the feature set throws
 * with a message that names the extension, and writes nothing. In the set it
 * writes one word. The encodings are checked by TestRV64Emitter (the vector
 * table); this file checks what the vectors do not: the refusals.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/proc/riscv/RiscvFeatures.h"

namespace {

// One emitter operation, a captureless lambda
typedef void (*EmitOp)(rv64::RV64Emitter& e);

// A method of the bit manipulation group: the operation and the extension its message must name
struct BitsCase {
    EmitOp m_op;
    const char* m_extension;
};

// One call of every method of the group (23 methods), with x0, x1 and x31 among the operands
const BitsCase g_bitsCases[] = {
    { [](rv64::RV64Emitter& e) { e.shiftAdd(2, false, rv64::A0, rv64::RA, rv64::T6); }, "Zba" },
    { [](rv64::RV64Emitter& e) { e.addUw(rv64::A0, rv64::ZERO, rv64::T6); }, "Zba" },
    { [](rv64::RV64Emitter& e) { e.slliUw(rv64::A0, rv64::RA, 63); }, "Zba" },
    { [](rv64::RV64Emitter& e) { e.logicNeg(rv64::LogicNegOp::XNOR, rv64::A0, rv64::RA, rv64::T6); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.count(rv64::CountOp::CPOP, true, rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.minMax(rv64::MinMaxOp::MAXU, rv64::A0, rv64::RA, rv64::T6); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.rotate(true, true, rv64::A0, rv64::RA, rv64::T6); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.rotateImm(true, rv64::A0, rv64::RA, 31); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.sextB(rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.sextH(rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.zextH(rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.rev8(rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.orcB(rv64::A0, rv64::RA); }, "Zbb" },
    { [](rv64::RV64Emitter& e) { e.bclr(rv64::A0, rv64::RA, rv64::T6); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.bclri(rv64::A0, rv64::RA, 63); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.bext(rv64::A0, rv64::RA, rv64::T6); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.bexti(rv64::A0, rv64::RA, 0); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.binv(rv64::A0, rv64::RA, rv64::T6); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.binvi(rv64::A0, rv64::RA, 32); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.bset(rv64::A0, rv64::RA, rv64::T6); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.bseti(rv64::A0, rv64::RA, 31); }, "Zbs" },
    { [](rv64::RV64Emitter& e) { e.czeroEqz(rv64::A0, rv64::RA, rv64::T6); }, "Zicond" },
    { [](rv64::RV64Emitter& e) { e.czeroNez(rv64::A0, rv64::RA, rv64::T6); }, "Zicond" },
};

const uint g_bitsCount = (uint)(sizeof(g_bitsCases) / sizeof(g_bitsCases[0]));

// True for the Zba and Zbb methods (the first test puts these two extensions in the set, not Zbs and Zicond)
bool isZbaOrZbb(const BitsCase& c)
{
    return strcmp(c.m_extension, "Zba") == 0 || strcmp(c.m_extension, "Zbb") == 0;
}

// One call per method with x31 (t6) as an operand, in a position that is checked
const EmitOp g_reservedOps[] = {
    [](rv64::RV64Emitter& e) { e.shiftAdd(1, true, rv64::A0, rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.addUw(rv64::T6, rv64::A0, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.slliUw(rv64::A0, rv64::T6, 1); },
    [](rv64::RV64Emitter& e) { e.logicNeg(rv64::LogicNegOp::ANDN, rv64::A0, rv64::A1, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.count(rv64::CountOp::CLZ, false, rv64::A0, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.minMax(rv64::MinMaxOp::MIN, rv64::A0, rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.rotate(false, false, rv64::A0, rv64::A1, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.rotateImm(false, rv64::A0, rv64::T6, 1); },
    [](rv64::RV64Emitter& e) { e.sextB(rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.sextH(rv64::A0, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.zextH(rv64::A0, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.rev8(rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.orcB(rv64::A0, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.bclr(rv64::T6, rv64::A1, rv64::A0); },
    [](rv64::RV64Emitter& e) { e.bclri(rv64::A0, rv64::T6, 1); },
    [](rv64::RV64Emitter& e) { e.bext(rv64::A0, rv64::A1, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.bexti(rv64::A0, rv64::T6, 1); },
    [](rv64::RV64Emitter& e) { e.binv(rv64::A0, rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.binvi(rv64::T6, rv64::A1, 1); },
    [](rv64::RV64Emitter& e) { e.bset(rv64::A0, rv64::A1, rv64::T6); },
    [](rv64::RV64Emitter& e) { e.bseti(rv64::A0, rv64::T6, 1); },
    [](rv64::RV64Emitter& e) { e.czeroEqz(rv64::A0, rv64::T6, rv64::A1); },
    [](rv64::RV64Emitter& e) { e.czeroNez(rv64::A0, rv64::A1, rv64::T6); },
};

const uint g_reservedCount = (uint)(sizeof(g_reservedOps) / sizeof(g_reservedOps[0]));

// True when the operation throws a cException whose message contains needle. The emitter is not changed
bool throwsNaming(EmitOp op, rv64::RV64Emitter& e, const char* needle)
{
    XSTL_TRY
    {
        op(e);
    }
    XSTL_CATCH(cException& ex)
    {
        cString message(ex.getMessage());
        return message.find(cString(needle)) < message.length();
    }
    return false;
}

// True when the operation throws a cException (whatever its message)
bool throwsOnEmit(EmitOp op, rv64::RV64Emitter& e)
{
    XSTL_TRY
    {
        op(e);
    }
    XSTL_CATCH(cException&)
    {
        return true;
    }
    return false;
}

} // namespace

class TestObjectTestRV64EmitterBits : public cTestObject {
public:
    // The base only set (RiscvFeatureSet()): every method of the group throws, names its extension, writes nothing
    void testBaseOnly()
    {
        rv64::RV64Emitter e{ RiscvFeatureSet() };
        uint refused = 0;
        for (uint i = 0; i < g_bitsCount; i++)
            refused += throwsNaming(g_bitsCases[i].m_op, e, g_bitsCases[i].m_extension) ? 1 : 0;
        printf("RV64Emitter bits: base-only refusals: %u of %u\n", (unsigned)refused, (unsigned)g_bitsCount);
        TESTS_ASSERT(refused == g_bitsCount);
        TESTS_ASSERT(e.getOffset() == 0);
        TESTS_ASSERT(!e.hasFeature(RiscvFeatures::FEAT_ZBA));
        TESTS_ASSERT(!e.hasFeature(RiscvFeatures::FEAT_ZBB));
    }

    // Zba and Zbb in the set: their methods write one word each; Zbs and Zicond still throw
    void testZbaZbbSet()
    {
        RiscvFeatureSet features;
        features.add(RiscvFeatures::FEAT_ZBA);
        features.add(RiscvFeatures::FEAT_ZBB);
        rv64::RV64Emitter e(features);
        uint emitted = 0, refused = 0;
        for (uint i = 0; i < g_bitsCount; i++)
        {
            const BitsCase& c = g_bitsCases[i];
            if (isZbaOrZbb(c))
            {
                const uint before = e.getOffset();
                c.m_op(e);
                TESTS_ASSERT(e.getOffset() == before + 4);
                emitted++;
            }
            else
                refused += throwsNaming(c.m_op, e, c.m_extension) ? 1 : 0;
        }
        printf("RV64Emitter bits: Zba+Zbb set: words %u, refusals %u\n", (unsigned)emitted, (unsigned)refused);
        TESTS_ASSERT(emitted == 13);
        TESTS_ASSERT(refused == 10);
        TESTS_ASSERT(e.getOffset() == emitted * 4);
    }

    // The full set: every method writes one word, in order
    void testFullSet()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        for (uint i = 0; i < g_bitsCount; i++)
            g_bitsCases[i].m_op(e);
        printf("RV64Emitter bits: full set words: %u\n", (unsigned)(e.getOffset() / 4));
        TESTS_ASSERT(e.getOffset() == g_bitsCount * 4);
    }

    // The fields: shamt and shift counts past the field, n outside 1..3, the bit index past 63 are refused
    void testFieldRanges()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.shiftAdd(0, false, rv64::A0, rv64::A1, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.shiftAdd(4, true, rv64::A0, rv64::A1, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.slliUw(rv64::A0, rv64::A1, 64); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.rotateImm(false, rv64::A0, rv64::A1, 64); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.rotateImm(true, rv64::A0, rv64::A1, 32); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.bclri(rv64::A0, rv64::A1, 64); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.bexti(rv64::A0, rv64::A1, 64); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.binvi(rv64::A0, rv64::A1, 64); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.bseti(rv64::A0, rv64::A1, 64); }, e);
        printf("RV64Emitter bits: field refusals: %u of 9\n", (unsigned)refused);
        TESTS_ASSERT(refused == 9);
        TESTS_ASSERT(e.getOffset() == 0);

        // The edges of the fields are accepted: n = 1 and 3, shamt 63 (6 bits), 31 (the W form), bit 63
        e.shiftAdd(1, false, rv64::A0, rv64::A1, rv64::A2);
        e.shiftAdd(3, true, rv64::A0, rv64::A1, rv64::A2);
        e.slliUw(rv64::A0, rv64::A1, 63);
        e.rotateImm(false, rv64::A0, rv64::A1, 63);
        e.rotateImm(true, rv64::A0, rv64::A1, 31);
        e.bclri(rv64::A0, rv64::A1, 63);
        e.bexti(rv64::A0, rv64::A1, 63);
        e.binvi(rv64::A0, rv64::A1, 63);
        e.bseti(rv64::A0, rv64::A1, 63);
        TESTS_ASSERT(e.getOffset() == 9 * 4);
    }

    // A reserved register (x31) as any operand is refused, for every method; x0 is never refused
    void testReservedRegisters()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.setReservedRegisters(1u << 31);
        uint refused = 0;
        for (uint i = 0; i < g_reservedCount; i++)
            refused += throwsOnEmit(g_reservedOps[i], e) ? 1 : 0;
        printf("RV64Emitter bits: reserved register refusals: %u of %u\n", (unsigned)refused, (unsigned)g_reservedCount);
        TESTS_ASSERT(refused == g_reservedCount);
        TESTS_ASSERT(e.getOffset() == 0);

        rv64::RV64Emitter ok(RiscvFeatureSet::all());
        ok.setReservedRegisters(1u);        // x0 is reserved: it is never checked
        ok.addUw(rv64::ZERO, rv64::ZERO, rv64::ZERO);
        ok.czeroNez(rv64::ZERO, rv64::ZERO, rv64::ZERO);
        TESTS_ASSERT(ok.getOffset() == 8);
    }

    virtual void test()
    {
        testBaseOnly();
        testZbaZbbSet();
        testFullSet();
        testFieldRanges();
        testReservedRegisters();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64EmitterBits g_globalTestRV64EmitterBits;
