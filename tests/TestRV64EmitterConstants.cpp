/*
 * TestRV64EmitterConstants.cpp
 *
 * Tests of the integer group of the typed RV64 emitter (RV64EmitterInteger.cpp) and of moveImmediate
 * (RV64EmitterConstants.cpp): the throws of the immediate, shift and register checks, the feature gating of the words,
 * and the constants. For every constant of the edge list and the value classes (see edgeValues) and of 100000 pseudo
 * random values (a fixed seed xorshift64), for a base-only and a Zba+Zbb feature set, with and without a scratch
 * register:
 *   1. the words run to the value. The evaluator here decodes the words from their fields (the RISC-V unprivileged
 *      specification, the formats and the operations of the subset: addi, addiw, lui, xori, slli, srli, rori, slli.uw,
 *      add, add.uw, sh1add, sh2add, sh3add)
 *      and fails on any other word, on a word of an extension outside the feature set, and on a write outside the
 *      destination and the scratch register. On riscv64 Linux the same words also run natively.
 *   2. the length moveImmediateLength reports is the length moveImmediate writes;
 *   3. the length is never longer than the in-tree expansion of "li" for the same value and features (measured with
 *      RiscvAssemblerStream, the test-time reference only), and at most six words with a scratch register and eight
 *      without one.
 * The counts are asserted, and the mean and the maximum length are printed.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/os/virtualMemory.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/except/assert.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"

namespace {

// The number of random values (the edge values are added to them)
const uint kRandomValues = 100000;

// The integer registers the tests use
const uint kDest = 10;      // a0
const uint kScratch = 31;   // t6
const uint kSource = 11;    // a1

// xorshift64 with a fixed seed: the random values are the same on every host
uint64 nextRandom(uint64& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

// The classes the constant planner is checked on. Five classes, with a fixed seed: c * 3, c * 5 and c * 9 for a random
// int32 c; a uint32 with bit 31 set; the band -2^31-2048 .. -2^31-1. Each class gives 2000 values as they are and 2000
// shifted left by 1..31 with a random 12 bit low part
void addClassValues(cList<uint64>& values)
{
    uint64 state = 0x9E3779B97F4A7C15ULL;
    for (uint c = 0; c < 5; c++)
        for (uint i = 0; i < 2000; i++)
        {
            const uint64 r = nextRandom(state);
            const int64 signedWord = (int64)(int32)(uint32)r;
            uint64 value = 0;
            switch (c)
            {
            case 0: value = (uint64)(signedWord * 3); break;
            case 1: value = (uint64)(signedWord * 5); break;
            case 2: value = (uint64)(signedWord * 9); break;
            case 3: value = (uint64)(uint32)(r | 0x80000000u); break;
            default: value = (uint64)(-((int64)1 << 31) - 1 - (int64)(r % 2048)); break;
            }
            values.append(value);
            const uint shift = 1 + (uint)(nextRandom(state) % 31);
            values.append((value << shift) | (nextRandom(state) & 0xfff));
        }
}

// The values checked first: 0, +-1, the 12 bit and 32 bit edges, 2^k and 2^k - 1, and the patterns of the shifts and
// rotations. Duplicates are removed
cList<uint64> edgeValues()
{
    cList<uint64> values;
    const uint64 named[] = {
        0, 1, (uint64)-1, 2047, 2048, (uint64)-2047, (uint64)-2048, (uint64)-2049, 0x7fffffffULL, 0x80000000ULL,
        0xffffffffULL, 0x100000000ULL, (uint64)-2147483647LL - 1, 0x7fffffff00000000ULL, 0x7ffffffffffffffeULL,
        0x8000000000000000ULL, 0x8000000000000001ULL, 0xffff0000ffff0000ULL, 0x0000ffff0000ffffULL,
        0x7fffffff7fffffffULL, 0x0000000100000001ULL, 0x123456789abcdef0ULL, 0xfffff800fffff800ULL
    };
    for (uint i = 0; i < sizeof(named) / sizeof(named[0]); i++)
        values.append(named[i]);
    for (uint k = 0; k < 64; k++)
    {
        values.append(((uint64)1) << k);
        if (k > 0)
            values.append((((uint64)1) << k) - 1);
    }
    addClassValues(values);
    return values;
}

// Hex text of a value with the 0x prefix, for the text assembler
cString hexText(uint64 value)
{
    static const char digits[] = "0123456789abcdef";
    cString text("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        text += cString(digits[(value >> shift) & 0xf]);
    return text;
}

// The reference evaluator: runs the words on a register file, from the field layout of the specification (never the
// encoder under test). Returns false (with the reason) on a word outside the subset, or on a word of an extension
// which the feature set does not have. written collects the registers the words write
class ReferenceMachine {
public:
    explicit ReferenceMachine(const RiscvFeatureSet& features) : m_features(features) {}

    bool run(const cBuffer& code, uint64 (&regs)[32], uint32& written, cString& error)
    {
        written = 0;
        for (uint offset = 0; offset + 4 <= code.getSize(); offset += 4)
        {
            const uint8* b = code.getBuffer() + offset;
            const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
            uint64 result = 0;
            uint rd = 0;
            if (!step(word, regs, rd, result, error))
                return false;
            if (rd != 0)
            {
                regs[rd] = result;
                written |= 1u << rd;
            }
        }
        return true;
    }

private:
    static uint64 rotateRight(uint64 value, uint amount)
    {
        amount &= 63;
        return amount == 0 ? value : ((value >> amount) | (value << (64 - amount)));
    }

    bool step(uint32 word, const uint64 (&regs)[32], uint& rd, uint64& result, cString& error)
    {
        const uint opcode = word & 0x7f;
        rd = (word >> 7) & 31;
        const uint funct3 = (word >> 12) & 7;
        const uint rs1 = (word >> 15) & 31;
        const uint rs2 = (word >> 20) & 31;
        const uint funct7 = word >> 25;
        const int64 immI = (int64)(int32)word >> 20;
        const uint64 a = regs[rs1];
        const uint shamt = (word >> 20) & 63;
        const uint hi6 = word >> 26;
        switch (opcode)
        {
        case 0x13:   // OP-IMM: ADDI, XORI, SLLI, SRLI, SRAI, RORI (Zbb)
            if (funct3 == 0)
                result = a + (uint64)immI;
            else if (funct3 == 4)
                result = a ^ (uint64)immI;
            else if (funct3 == 1 && hi6 == 0)
                result = a << shamt;
            else if (funct3 == 5 && hi6 == 0)
                result = a >> shamt;
            else if (funct3 == 5 && hi6 == 0x18 && m_features.has(RiscvFeatures::FEAT_ZBB))
                result = rotateRight(a, shamt);
            else
                return reject("unsupported OP-IMM word", word, error);
            return true;
        case 0x1b:   // OP-IMM-32: ADDIW, and SLLI.UW (Zba)
            if (funct3 == 0)
                result = (uint64)(int64)(int32)(uint32)(a + (uint64)immI);
            else if (funct3 == 1 && hi6 == 0x02 && m_features.has(RiscvFeatures::FEAT_ZBA))
                result = (uint64)(uint32)a << shamt;
            else
                return reject("unsupported OP-IMM-32 word", word, error);
            return true;
        case 0x37:   // LUI
            result = (uint64)(int64)(int32)(word & 0xfffff000u);
            return true;
        case 0x33:   // OP: ADD, and SH1ADD, SH2ADD, SH3ADD (Zba)
            if (funct7 == 0x10 && (funct3 == 2 || funct3 == 4 || funct3 == 6) && m_features.has(RiscvFeatures::FEAT_ZBA))
            {
                result = (a << (funct3 >> 1)) + regs[rs2];
                return true;
            }
            if (funct3 != 0 || funct7 != 0)
                return reject("unsupported OP word", word, error);
            result = a + regs[rs2];
            return true;
        case 0x3b:   // OP-32: ADD.UW (Zba)
            if (funct3 != 0 || funct7 != 4 || !m_features.has(RiscvFeatures::FEAT_ZBA))
                return reject("unsupported OP-32 word", word, error);
            result = regs[rs2] + (uint64)(uint32)a;
            return true;
        }
        return reject("unsupported word", word, error);
    }

    static bool reject(const char* reason, uint32 word, cString& error)
    {
        error = cString(reason);
        error += cString(" ");
        error += hexText(word);
        return false;
    }

    RiscvFeatureSet m_features;
};

// The bytes of "li a0, value" in the text assembler with the features (compression off), the in-tree reference
class TempClassInterface : public StackInterface {
public:
    TempClassInterface(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 8)
    {
    };
    RegisterAllocationTable gNull;
    virtual uint getStackType() { return 8; };
    virtual uint getRegisterSize() { return 8; };
    virtual RegisterAllocationTable& getRegistersTable() { return gNull; };
    virtual const RegisterAllocationTable& getRegistersTable() const { return gNull; };
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; };
};

uint liBytes(uint64 value, const RiscvFeatureSet& features)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(OpcodeSubsystems::DISASSEMBLER_RISCV_64, false));
    binary->createNewBlockWithoutChange(0, StackInterfacePtr(new TempClassInterface(binary)));
    binary->changeBasicBlock(0);
    RiscvAssemblerStream compiler(*binary, RiscvInstructionSet::RISCV_RV64, features);
    compiler.setCompression(false);
    cString text("li a0, ");
    text += hexText(value);
    compiler << text << endl;
    compiler.assemble();
    return binary->getCurrentBlockData().getSize();
}

// True when the operation throws cException
template <typename Call>
bool throws(Call call)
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

#if defined(__riscv) && (__riscv_xlen == 64) && defined(__linux__)
#define RV64_NATIVE_RUN 1
#endif

// Runs the words (ending with ret) in a code region of this process; returns a0
#ifdef RV64_NATIVE_RUN
// A word of the stub: ret (jalr x0, ra, 0)
const uint32 kRetWord = 0x00008067;

class NativeRunner {
public:
    NativeRunner() :
        m_region(cVirtualMemory::reserveCode(cVirtualMemory::getPageSize()))
    {
    }

    ~NativeRunner()
    {
        delete m_region;
    }

    uint64 run(const cBuffer& code)
    {
        const uint64 size = cVirtualMemory::getPageSize();
        m_region->beginCodeWrite(0, size);
        for (uint i = 0; i < code.getSize(); i++)
            m_region->getBase()[i] = code.getBuffer()[i];
        m_region->endCodeWrite(0, size);
        __asm__ volatile("fence.i" ::: "memory");
        typedef uint64 (*Stub)(void);
        Stub stub = (Stub)(void*)m_region->getBase();
        return stub();
    }

private:
    cVirtualMemory* m_region;
};
#endif

class TestObjectTestRV64EmitterConstants : public cTestObject {
public:
    // The operations that must throw: fields out of range, reserved registers, the destination and scratch rules
    void testThrows()
    {
        rv64::RV64Emitter e{ RiscvFeatureSet() };
        TESTS_ASSERT(throws([&]() { e.opImm(rv64::ImmOp::ADDI, rv64::A0, rv64::A1, 2048); }));
        TESTS_ASSERT(throws([&]() { e.opImm(rv64::ImmOp::ADDI, rv64::A0, rv64::A1, 0x100000005LL); }));
        TESTS_ASSERT(throws([&]() { e.opImm(rv64::ImmOp::ANDI, rv64::A0, rv64::A1, -2049); }));
        TESTS_ASSERT(throws([&]() { e.shiftImm(rv64::ShiftOp::SLLI, rv64::A0, rv64::A1, 64); }));
        TESTS_ASSERT(throws([&]() { e.shiftImm(rv64::ShiftOp::SRAI, rv64::A0, rv64::A1, 64); }));
        TESTS_ASSERT(throws([&]() { e.opImmW(rv64::ImmOpW::ADDIW, rv64::A0, rv64::A1, 2048); }));
        TESTS_ASSERT(throws([&]() { e.opImmW(rv64::ImmOpW::SLLIW, rv64::A0, rv64::A1, 32); }));
        TESTS_ASSERT(throws([&]() { e.opImmW(rv64::ImmOpW::SRAIW, rv64::A0, rv64::A1, -1); }));
        TESTS_ASSERT(throws([&]() { e.load(rv64::WD, true, rv64::A0, rv64::A1, 0); }));
        TESTS_ASSERT(throws([&]() { e.load(rv64::WB, false, rv64::A0, rv64::A1, 2048); }));
        TESTS_ASSERT(throws([&]() { e.store(rv64::WD, rv64::A0, rv64::A1, -2049); }));
        TESTS_ASSERT(throws([&]() { e.moveImmediate(rv64::ZERO, 5); }));
        TESTS_ASSERT(throws([&]() { e.moveImmediate(rv64::A0, 5, rv64::A0); }));
        TESTS_ASSERT(!throws([&]() { e.moveImmediate(rv64::A0, 5); }));
        TESTS_ASSERT(!throws([&]() { e.mv(rv64::ZERO, rv64::A1); }));
        TESTS_ASSERT(rv64::RV64Emitter::fitsImm12(2047) && !rv64::RV64Emitter::fitsImm12(2048));
        TESTS_ASSERT(rv64::RV64Emitter::fitsImm12(-2048) && !rv64::RV64Emitter::fitsImm12(-2049));

        // A reserved register throws as an operand, x0 never does
        e.setReservedRegisters(1u << rv64::A5);
        TESTS_ASSERT(throws([&]() { e.op(rv64::RegOp::ADD, rv64::A0, rv64::A5, rv64::A1); }));
        TESTS_ASSERT(throws([&]() { e.mv(rv64::A0, rv64::A5); }));
        TESTS_ASSERT(throws([&]() { e.moveImmediate(rv64::A5, 5); }));
        TESTS_ASSERT(throws([&]() { e.moveImmediate(rv64::A0, 1 << 20, rv64::A5); }));
        TESTS_ASSERT(!throws([&]() { e.op(rv64::RegOp::ADD, rv64::ZERO, rv64::ZERO, rv64::A1); }));
        e.setReservedRegisters(0);
    }

    // zext.w: add.uw with Zba, the shift pair without it; both zero extend the low word
    void testZextW()
    {
        for (uint set = 0; set < 2; set++)
        {
            RiscvFeatureSet features;
            if (set == 1)
            {
                features.add(RiscvFeatures::FEAT_ZBA);
                features.add(RiscvFeatures::FEAT_ZBB);
            }
            uint64 state = 0x2545F4914F6CDD1DULL;
            for (uint i = 0; i < 1000; i++)
            {
                const uint64 value = nextRandom(state);
                rv64::RV64Emitter e(features);
                e.zextW(rv64::A0, rv64::A1);
                uint64 regs[32] = { 0 };
                regs[kSource] = value;
                uint32 written = 0;
                cString error;
                ReferenceMachine machine(features);
                TESTS_ASSERT(machine.run(e.getCode(), regs, written, error));
                TESTS_ASSERT(regs[kDest] == (uint64)(uint32)value);
                TESTS_ASSERT(e.getOffset() == (set == 1 ? 4u : 8u));
            }
        }
    }

    // moveImmediate over the edges and the random values, for each feature set and scratch choice
    void testConstants()
    {
        const cList<uint64> edges = edgeValues();
        RiscvFeatureSet base;
        RiscvFeatureSet zbazbb;
        zbazbb.add(RiscvFeatures::FEAT_ZBA);
        zbazbb.add(RiscvFeatures::FEAT_ZBB);
        const RiscvFeatureSet sets[2] = { base, zbazbb };
        const char* const names[2] = { "base", "zba+zbb" };
        uint totalValues = 0;
        uint totalNative = 0;
        for (uint set = 0; set < 2; set++)
            for (uint scratch = 0; scratch < 2; scratch++)
            {
                Stats stats = { 0, 0, 0, 0, 0, 0 };
                uint64 state = 0x2545F4914F6CDD1DULL;
                for (cList<uint64>::iterator it = edges.begin(); it != edges.end(); ++it)
                    addValue(sets[set], *it, scratch == 1, set == 1, stats);
                for (uint i = 0; i < kRandomValues; i++)
                    addValue(sets[set], nextRandom(state), scratch == 1, set == 1, stats);
                printf("RV64Emitter moveImmediate %s %s: %llu values, mean %.3f words, max %llu words",
                       names[set], scratch ? "with scratch" : "no scratch", (unsigned long long)stats.m_values,
                       (double)stats.m_words / (double)stats.m_values, (unsigned long long)stats.m_maxWords);
                if (scratch == 0)
                    printf(", li bound checked %llu, ours longer than li %llu", (unsigned long long)stats.m_liChecked,
                           (unsigned long long)stats.m_longer);
#ifdef RV64_NATIVE_RUN
                printf(", native runs %llu\n", (unsigned long long)stats.m_native);
#else
                printf("\n");
#endif
                totalValues += stats.m_values;
                totalNative += stats.m_native;
                TESTS_ASSERT(stats.m_values == edges.length() + kRandomValues);
                if (scratch == 1)
                {
                    TESTS_ASSERT(stats.m_maxWords <= 6);
                }
                else
                {
                    // The in-tree li is the bound for every value, and the base-only and the Zba+Zbb maxima stay at eight
                    TESTS_ASSERT(stats.m_liChecked == stats.m_values);
                    TESTS_ASSERT(stats.m_longer == 0);
                    TESTS_ASSERT(stats.m_maxWords <= 8);
                }
#ifdef RV64_NATIVE_RUN
                TESTS_ASSERT(stats.m_native == stats.m_values);
#endif
            }
        // A failed check asserts above, so these counts are the passed values
        printf("RV64Emitter constants: %llu run, 0 failed\n",
               (unsigned long long)totalValues);
#ifdef RV64_NATIVE_RUN
        printf("RV64Emitter constants native: %u run, 0 failed\n", totalNative);
#else
        (void)totalNative;
        printf("SKIP: native run needs riscv64 Linux\n");
#endif
    }

    // Counts of one feature set and scratch choice
    struct Stats {
        uint m_values;
        uint64 m_words;
        uint m_maxWords;
        uint m_liChecked;
        uint m_longer;       // the values where moveImmediate is longer than the in-tree li
        uint m_native;
    };

    void addValue(const RiscvFeatureSet& features, uint64 value, bool withScratch, bool isZbaZbb, Stats& stats)
    {
        checkValue(features, value, withScratch, isZbaZbb, stats);
        const uint words = rv64::RV64Emitter::moveImmediateLength(value, features, withScratch) / 4;
        stats.m_values++;
        stats.m_words += words;
        if (words > stats.m_maxWords)
            stats.m_maxWords = words;
    }

    // One constant: the length, the evaluated value, the write set, the in-tree bound and the native value
    void checkValue(const RiscvFeatureSet& features, uint64 value, bool withScratch, bool isZbaZbb, Stats& stats)
    {
        rv64::RV64Emitter e(features);
        e.moveImmediate(rv64::A0, value, withScratch ? rv64::T6 : rv64::ZERO);
        const uint length = rv64::RV64Emitter::moveImmediateLength(value, features, withScratch);
        if (e.getOffset() != length)
        {
            cout << "moveImmediate " << hexText(value) << ": length " << length << ", the words are " << (uint)e.getOffset() << " bytes" << endl;
            TESTS_ASSERT(false);
        }
        if (withScratch)
        {
            TESTS_ASSERT(length <= 24);
        }
        else
        {
            const uint liLength = liBytes(value, features);
            if (length > liLength)
            {
                cout << "moveImmediate " << hexText(value) << " (zba+zbb " << (isZbaZbb ? 1 : 0) << "): " << length
                     << " bytes, the in-tree li is " << liLength << " bytes" << endl;
                stats.m_longer++;
            }
            stats.m_liChecked++;
        }
        // The evaluator: the value in a0, and no write outside a0 (and t6 with the scratch)
        uint64 regs[32] = { 0 };
        regs[kScratch] = 0x5a5a5a5a5a5a5a5aULL;
        uint32 written = 0;
        cString error;
        ReferenceMachine machine(features);
        if (!machine.run(e.getCode(), regs, written, error))
        {
            cout << "moveImmediate " << hexText(value) << ": " << error << endl;
            TESTS_ASSERT(false);
        }
        if (regs[kDest] != value)
        {
            cout << "moveImmediate " << hexText(value) << ": the words give " << hexText(regs[kDest]) << endl;
            TESTS_ASSERT(false);
        }
        const uint32 allowed = (1u << kDest) | (withScratch ? (1u << kScratch) : 0u);
        TESTS_ASSERT((written & ~allowed) == 0);
#ifdef RV64_NATIVE_RUN
        static NativeRunner runner;
        e.emit(kRetWord);
        if (runner.run(e.getCode()) != value)
        {
            cout << "moveImmediate " << hexText(value) << ": the native run differs" << endl;
            TESTS_ASSERT(false);
        }
        stats.m_native++;
#endif
    }

    virtual void test()
    {
        testThrows();
        testZextW();
        testConstants();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64EmitterConstants g_globalTestRV64EmitterConstants;

} // namespace
