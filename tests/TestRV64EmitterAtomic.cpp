/*
 * TestRV64EmitterAtomic.cpp
 *
 * Tests of the atomic group of the typed RV64 emitter (RV64EmitterAtomic.cpp):
 * the refusals (LR and SC of the byte and halfword widths, the byte and
 * halfword AMOs without Zabha, AMOCAS without Zacas, a reserved register) and
 * the bit positions of the aq and rl orders. The vectors of the operations
 * themselves are in riscv/RV64EmitterVectorsAtomic.inc. The three words checked
 * here are derived by hand from the AMO format of the unprivileged
 * specification (funct5 27..31, aq 26, rl 25, rs2 20..24, rs1 15..19, funct3
 * 12..14, rd 7..11, opcode 0101111), not taken from the emitter. The Zabha and
 * Zacas cases are not natively verified: the test machine lacks both.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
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

// True when the operation throws a cException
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

// The little endian word at index (in words) of the emitted code
uint32 wordAt(const rv64::RV64Emitter& e, uint index)
{
    const uint8* b = e.getCode().getBuffer() + index * 4;
    return (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
}

} // namespace

class TestObjectTestRV64EmitterAtomic : public cTestObject {
public:
    // LR and SC take only WW and WD: WB and WH throw, and nothing is written
    void testLrScWidths()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.lr(rv64::WB, rv64::RELAXED, rv64::A0, rv64::A1); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.lr(rv64::WH, rv64::ACQ_REL, rv64::A0, rv64::A1); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.sc(rv64::WB, rv64::RELEASE, rv64::A0, rv64::A1, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.sc(rv64::WH, rv64::ACQUIRE, rv64::A0, rv64::A1, rv64::A2); }, e);
        printf("RV64Emitter atomic: LR/SC width refusals: %u of 4\n", (unsigned)refused);
        TESTS_ASSERT(refused == 4);
        TESTS_ASSERT(e.getOffset() == 0);

        // The word and doubleword forms are accepted
        e.lr(rv64::WW, rv64::RELAXED, rv64::A0, rv64::A1);
        e.sc(rv64::WD, rv64::ACQ_REL, rv64::A0, rv64::A1, rv64::A2);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    // The byte and halfword AMOs need Zabha: on a base-only emitter they throw and write nothing; with Zabha they emit
    void testZabhaGating()
    {
        rv64::RV64Emitter base{ RiscvFeatureSet() };
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amo(rv64::AmoOp::ADD, rv64::WB, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2); }, base);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amo(rv64::AmoOp::SWAP, rv64::WH, rv64::ACQUIRE, rv64::A0, rv64::A1, rv64::A2); }, base);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amo(rv64::AmoOp::MAXU, rv64::WB, rv64::ACQ_REL, rv64::A0, rv64::A1, rv64::A2); }, base);
        printf("RV64Emitter atomic: byte/halfword AMO refusals without Zabha: %u of 3\n", (unsigned)refused);
        TESTS_ASSERT(refused == 3);
        TESTS_ASSERT(base.getOffset() == 0);

        // The word and doubleword AMOs are in the base
        base.amo(rv64::AmoOp::ADD, rv64::WW, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2);
        base.amo(rv64::AmoOp::MIN, rv64::WD, rv64::RELEASE, rv64::A0, rv64::A1, rv64::A2);
        TESTS_ASSERT(base.getOffset() == 8);

        RiscvFeatureSet zabha;
        zabha.add(RiscvFeatures::FEAT_ZABHA);
        rv64::RV64Emitter withZabha(zabha);
        withZabha.amo(rv64::AmoOp::ADD, rv64::WB, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2);
        withZabha.amo(rv64::AmoOp::XOR, rv64::WH, rv64::ACQ_REL, rv64::A0, rv64::A1, rv64::A2);
        TESTS_ASSERT(withZabha.getOffset() == 8);
    }

    // AMOCAS needs Zacas. AMOCAS.B and AMOCAS.H also need Zabha: with Zacas alone they throw and write nothing
    void testAmocasGating()
    {
        rv64::RV64Emitter base{ RiscvFeatureSet() };
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WW, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2); }, base);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WD, rv64::ACQUIRE, rv64::A0, rv64::A1, rv64::A2); }, base);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WB, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2); }, base);
        printf("RV64Emitter atomic: AMOCAS refusals without Zacas: %u of 3\n", (unsigned)refused);
        TESTS_ASSERT(refused == 3);
        TESTS_ASSERT(base.getOffset() == 0);

        RiscvFeatureSet zacas;
        zacas.add(RiscvFeatures::FEAT_ZACAS);
        rv64::RV64Emitter onlyZacas(zacas);
        refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WB, rv64::RELEASE, rv64::A0, rv64::A1, rv64::A2); }, onlyZacas);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WH, rv64::ACQ_REL, rv64::A0, rv64::A1, rv64::A2); }, onlyZacas);
        printf("RV64Emitter atomic: AMOCAS.B/.H refusals with Zacas and no Zabha: %u of 2\n", (unsigned)refused);
        TESTS_ASSERT(refused == 2);
        TESTS_ASSERT(onlyZacas.getOffset() == 0);

        onlyZacas.amocas(rv64::WW, rv64::ACQ_REL, rv64::A0, rv64::A1, rv64::A2);
        onlyZacas.amocas(rv64::WD, rv64::RELAXED, rv64::A0, rv64::A1, rv64::A2);
        TESTS_ASSERT(onlyZacas.getOffset() == 8);
    }

    // Every register operand of the atomics is checked against the reserved mask (x31 here)
    void testReservedRegisters()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.setReservedRegisters(1u << 31);
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.lr(rv64::WW, rv64::RELAXED, rv64::A0, rv64::T6); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.sc(rv64::WD, rv64::ACQUIRE, rv64::T6, rv64::A1, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.sc(rv64::WW, rv64::RELEASE, rv64::A0, rv64::T6, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.sc(rv64::WW, rv64::RELEASE, rv64::A0, rv64::A1, rv64::T6); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amo(rv64::AmoOp::OR, rv64::WW, rv64::ACQ_REL, rv64::T6, rv64::A1, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amo(rv64::AmoOp::AND, rv64::WD, rv64::RELAXED, rv64::A0, rv64::T6, rv64::A2); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WD, rv64::ACQUIRE, rv64::A0, rv64::A1, rv64::T6); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.amocas(rv64::WW, rv64::RELAXED, rv64::T6, rv64::A1, rv64::A2); }, e);
        printf("RV64Emitter atomic: reserved register refusals: %u of 8\n", (unsigned)refused);
        TESTS_ASSERT(refused == 8);
        TESTS_ASSERT(e.getOffset() == 0);

        // x0 is never checked, and x31 is accepted once it is not reserved
        e.setReservedRegisters(1u);
        e.lr(rv64::WW, rv64::RELAXED, rv64::ZERO, rv64::T6);
        e.amo(rv64::AmoOp::ADD, rv64::WD, rv64::ACQUIRE, rv64::ZERO, rv64::T6, rv64::ZERO);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    // The aq bit is 26 and the rl bit is 25 (AMO format). Three words derived by hand from the format:
    //   lr.w.aq a0, (a1)      : funct5 00010 | aq 1 | rl 0 | rs2 0  | rs1 a1=11 | funct3 010 | rd a0=10 | 0101111
    //                         = 0x14000000 + 0x00058000 + 0x2000 + 0x500 + 0x2F = 0x1405A52F
    //   sc.d.rl a0, a1, (a2)  : funct5 00011 | aq 0 | rl 1 | rs2 a1=11 | rs1 a2=12 | funct3 011 | rd a0=10 | 0101111
    //                         = 0x18000000 + 0x02000000 + 0x00B00000 + 0x60000 + 0x3000 + 0x500 + 0x2F = 0x1AB6352F
    //   amoadd.w.aqrl a0, a1, (a2): funct5 00000 | aq 1 | rl 1 | rs2 a1 | rs1 a2 | funct3 010 | rd a0 | 0101111
    //                         = 0x06000000 + 0x00B00000 + 0x60000 + 0x2000 + 0x500 + 0x2F = 0x06B6252F
    void testOrderBits()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.lr(rv64::WW, rv64::ACQUIRE, rv64::A0, rv64::A1);
        e.sc(rv64::WD, rv64::RELEASE, rv64::A0, rv64::A1, rv64::A2);
        e.amo(rv64::AmoOp::ADD, rv64::WW, rv64::ACQ_REL, rv64::A0, rv64::A2, rv64::A1);
        TESTS_ASSERT(e.getOffset() == 12);
        printf("RV64Emitter atomic: words %08x %08x %08x\n", (unsigned)wordAt(e, 0), (unsigned)wordAt(e, 1), (unsigned)wordAt(e, 2));
        TESTS_ASSERT(wordAt(e, 0) == 0x1405A52Fu);
        TESTS_ASSERT(wordAt(e, 1) == 0x1AB6352Fu);
        TESTS_ASSERT(wordAt(e, 2) == 0x06B6252Fu);
    }

    virtual void test()
    {
        testLrScWidths();
        testZabhaGating();
        testAmocasGating();
        testReservedRegisters();
        testOrderBits();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64EmitterAtomic g_globalTestRV64EmitterAtomic;
