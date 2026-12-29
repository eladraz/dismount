/*
 * TestRV64EmitterFloatErrors.cpp
 *
 * Error paths of the floating point group of the typed RV64 emitter
 * (RV64EmitterFloat.cpp). A reserved integer or floating point register given as
 * an operand throws, an offset outside the 12 bit signed field throws, and a rounding
 * mode or a format or an integer kind outside its defined values throws. Each
 * refusal is paired with a valid form, so a refusal is not a side effect of the
 * setup: the valid form emits one word.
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

// True when the operation throws a cException. The emitter is not changed by a refused operation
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

class TestObjectTestRV64EmitterFloatErrors : public cTestObject {
public:
    // Every floating point operand that is an integer register is refused when it is reserved. x0 is never refused
    void testReservedRegisters()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.setReservedRegisters(1u << 31);   // x31 (t6) is reserved
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fload(rv64::FMT_D, rv64::F0, rv64::T6, 0); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fstore(rv64::FMT_S, rv64::F0, rv64::T6, 0); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcmp(rv64::FCmpOp::FLT, rv64::FMT_D, rv64::T6, rv64::F0, rv64::F1); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fclass(rv64::FMT_S, rv64::T6, rv64::F0); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcvtToInt(rv64::FMT_D, rv64::IntKind::LU, rv64::T6, rv64::F0, rv64::RTZ); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcvtFromInt(rv64::FMT_S, rv64::IntKind::W, rv64::F0, rv64::T6, rv64::DYN); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fmvToInt(rv64::FMT_D, rv64::T6, rv64::F0); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fmvFromInt(rv64::FMT_D, rv64::F0, rv64::T6); }, e);
        printf("RV64Emitter float: reserved register refusals: %u of 8\n", (unsigned)refused);
        TESTS_ASSERT(refused == 8);
        TESTS_ASSERT(e.getOffset() == 0);

        // The same operations with x31 not reserved and x0 reserved emit
        rv64::RV64Emitter ok(RiscvFeatureSet::all());
        ok.setReservedRegisters(1u);        // x0 is reserved, but it is never checked
        ok.fmvFromInt(rv64::FMT_D, rv64::F0, rv64::ZERO);
        ok.fclass(rv64::FMT_S, rv64::A0, rv64::F0);
        TESTS_ASSERT(ok.getOffset() == 8);
    }

    // An offset outside -2048..2047 is refused by the loads and the stores, and the edges are accepted
    void testOffsets()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fload(rv64::FMT_S, rv64::F0, rv64::A0, 2048); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fload(rv64::FMT_D, rv64::F0, rv64::A0, -2049); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fstore(rv64::FMT_S, rv64::F0, rv64::A0, 2048); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fstore(rv64::FMT_D, rv64::F0, rv64::A0, -2049); }, e);
        printf("RV64Emitter float: offset refusals: %u of 4\n", (unsigned)refused);
        TESTS_ASSERT(refused == 4);
        TESTS_ASSERT(e.getOffset() == 0);

        e.fload(rv64::FMT_D, rv64::F0, rv64::A0, 2047);
        e.fload(rv64::FMT_D, rv64::F0, rv64::A0, -2048);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    // A rounding mode outside the six defined values, a format outside S and D and an integer kind outside W..LU
    void testInvalidFields()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        uint refused = 0;
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fop(rv64::FpOp2::FADD, rv64::FMT_S, rv64::F0, rv64::F1, rv64::F2, (rv64::Rounding)5); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fsqrt(rv64::FMT_D, rv64::F0, rv64::F1, (rv64::Rounding)6); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fma(rv64::FmaOp::FMADD, rv64::FMT_D, rv64::F0, rv64::F1, rv64::F2, rv64::F3, (rv64::Rounding)5); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcvtSD(rv64::F0, rv64::F1, (rv64::Rounding)6); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcvtToInt(rv64::FMT_S, rv64::IntKind::W, rv64::A0, rv64::F1, (rv64::Rounding)5); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fcvtFromInt(rv64::FMT_D, (rv64::IntKind)4, rv64::F0, rv64::A0, rv64::RNE); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fmvToInt((rv64::FpFormat)2, rv64::A0, rv64::F0); }, e);
        refused += throwsOnEmit([](rv64::RV64Emitter& x) { x.fload((rv64::FpFormat)2, rv64::F0, rv64::A0, 0); }, e);
        printf("RV64Emitter float: invalid field refusals: %u of 8\n", (unsigned)refused);
        TESTS_ASSERT(refused == 8);
        TESTS_ASSERT(e.getOffset() == 0);

        // RMM and DYN are defined rounding modes: accepted
        e.fop(rv64::FpOp2::FADD, rv64::FMT_S, rv64::F0, rv64::F1, rv64::F2, rv64::RMM);
        e.fop(rv64::FpOp2::FADD, rv64::FMT_S, rv64::F0, rv64::F1, rv64::F2, rv64::DYN);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    // The mask of the callee-saved floating point registers fs0-fs11 (f8, f9, f18-f27)
    static uint32 calleeSavedFpMask()
    {
        uint32 mask = 0;
        for (uint f = 0; f < 32; f++)
            if ((f == 8) || (f == 9) || (f >= 18 && f <= 27))
                mask |= 1u << f;
        return mask;
    }

    // True when the floating point register f is refused under the mask, as a destination (fmv.d.x) or as a source
    // (fmv.x.d)
    static bool fpRefused(uint32 mask, uint f, bool asSource)
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.setReservedFpRegisters(mask);
        XSTL_TRY
        {
            if (asSource)
                e.fmvToInt(rv64::FMT_D, rv64::A0, (rv64::FReg)f);
            else
                e.fmvFromInt(rv64::FMT_D, (rv64::FReg)f, rv64::A0);
        }
        XSTL_CATCH(cException&)
        {
            return true;
        }
        return false;
    }

    // With fs0-fs11 reserved, each of them is refused in either role and no other floating point register is
    void testReservedFpRegisters()
    {
        const uint32 mask = calleeSavedFpMask();
        uint refused = 0;
        for (uint f = 0; f < 32; f++)
        {
            const bool reserved = (mask & (1u << f)) != 0;
            const bool destination = fpRefused(mask, f, false);
            const bool source = fpRefused(mask, f, true);
            TESTS_ASSERT(destination == reserved);
            TESTS_ASSERT(source == reserved);
            refused += (destination ? 1 : 0) + (source ? 1 : 0);
        }
        printf("RV64Emitter float: reserved FP register refusals: %llu of 24\n", (unsigned long long)refused);
        TESTS_ASSERT(refused == 24);

        // The loads and the stores take ft0 and ft8 (not reserved); the mask is the same
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.setReservedFpRegisters(mask);
        e.fload(rv64::FMT_D, rv64::F0, rv64::A0, 0);
        e.fstore(rv64::FMT_D, rv64::F28, rv64::A0, 0);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    virtual void test()
    {
        testReservedRegisters();
        testReservedFpRegisters();
        testOffsets();
        testInvalidFields();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64EmitterFloatErrors g_globalTestRV64EmitterFloatErrors;
