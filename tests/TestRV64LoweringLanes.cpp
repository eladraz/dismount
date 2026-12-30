/*
 * TestRV64LoweringLanes.cpp
 *
 * Tests of the integer vector lanes of the RV64 lowering (RV64LoweringLanes.cpp):
 *
 *   - the exact words of a lane negate of two 32 bit lanes, written as text and
 *     assembled by RiscvAssemblerStream (the oracle);
 *   - generated blocks of the lane operations (add, subtract, negate, the integer
 *     compares of OP_COMPARE and the bit select of OP_SELECT) on 64 and 128 bit
 *     vectors of 8, 16, 32 and 64 bit lanes. Each block is legalized for the RV64
 *     target and lowered, then run on the native backend (riscv64 Linux only) and
 *     on the lift-back backend (every host), for the Zba and Zbb set and for the
 *     base set. The results are compared with the interpreter on the unlegalized
 *     block: the exit, x10 and x11 (the 64 bit results) and the stored 128 bit
 *     result. The minimum and maximum lanes are in the wide suite (the table).
 *
 * The inputs of a trial are drawn from a few edge values and random bits, so the
 * compares see equal, ordered and wrapped lanes. A block the lowering refuses is a
 * failure here (every block of this file is covered).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringCasesWide.h"
#include "LoweringBackendRv64.h"
#include "LoweringDifferential.h"

using namespace riscvdis;
using loweringdiff::RowMemory;
using loweringdiff::RunResult;
using loweringdiff::RUN_LABEL;
using widecases::guestArchitecture;

namespace {

typedef SemanticOperation Op;

// The trials of each block, and the state layout of the run (as the wide suite)
const uint TRIALS = 8;
const uint STATE_WORDS = 0x400;
const uint TEMP_BASE = 0x200;
const uint VECTOR_BASE = 0x1800;
const uint WINDOW = widecases::MEMORY_SIZE;
const uint64 STORE_OFFSET = widecases::STORE_ADDRESS - widecases::GUEST_BASE;

class LanesRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_V0) && (guestRegister <= RISCV_REG_V31))
            return VECTOR_BASE + (guestRegister - RISCV_REG_V0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return 27; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return TEMP_BASE + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return 26; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The guest memory of the interpreter: the window at the guest base
class LanesMemory : public SemanticMemory {
public:
    LanesMemory() { memset(m_bytes, 0, sizeof(m_bytes)); }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address < widecases::GUEST_BASE) || (address + size > widecases::GUEST_BASE + WINDOW))
            return false;
        memcpy(buffer, &m_bytes[address - widecases::GUEST_BASE], size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address < widecases::GUEST_BASE) || (address + size > widecases::GUEST_BASE + WINDOW))
            return false;
        memcpy(&m_bytes[address - widecases::GUEST_BASE], buffer, size);
        return true;
    }
    uint8 m_bytes[WINDOW];
};

RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

RiscvFeatureSet zbbFeatures()
{
    RiscvFeatureSet features = baseFeatures();
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text
uint32 assemble(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines, uint count)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i]))
            return false;
    }
    return true;
}

// A block of one instruction, lowered alone (the fall through is not written)
class LanesBlock : public RV64BlockLowering {
public:
    LanesBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
               SemanticLoweredBlock& result, const RiscvFeatureSet& features) :
        RV64BlockLowering(block, map, result, features, false,
                          cString("dismount_module_base"))
    {
    }

    void lowerFirst(const SemanticBlock& block)
    {
        lowerOperation(*block.getInstructions().begin());
        finishBlock();
    }
};

void append(SemanticBlock& block, const SemanticInstruction& instruction)
{
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
}

// The exact words of a lane negate of two 32 bit lanes of a 64 bit vector: the
// source temporary is at 0x200 and the result at 0x210 (displacements from s11,
// whose bias is 2048: -1536 and -1520)
void testExactWords()
{
    const SemanticType vector32 = SemanticType::vector(SemanticType::integer(32), 2);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticOperand src = block.newTemporary(vector32);
    SemanticOperand dst = block.newTemporary(vector32);
    append(block, SemanticInstruction(SemanticOperation::OP_NEGATE, vector32, dst, src));
    const char* lines[] = { "lwu a0, -1536(s11)", "neg a0, a0", "sw a0, -1520(s11)",
                            "lwu a0, -1532(s11)", "neg a0, a0", "sw a0, -1516(s11)" };
    SemanticLoweredBlock result;
    LanesRegisterMap map;
    LanesBlock lowering(block, map, result, baseFeatures());
    lowering.lowerFirst(block);
    TESTS_ASSERT(sameAsText(result, lines, 6));
}

// One generated block: the operation of the lanes and the operands
struct LaneCase {
    const char* m_name;
    Op::Operation m_operation;
    Op::Condition m_condition;
    uint m_lane;
    uint m_total;
};

// The blocks: the operands are the vector registers (128 bits) or the x registers
// (64 bits), bit cast to the lanes. A compare's mask is observed through a select of
// the two sources (a mask cannot be extended), and the select takes a signed less
// mask. The result is stored (128 bits) or observed in x10 and x11 (64 bits)
SemanticBlock buildBlock(const LaneCase& c)
{
    using widecases::newTemp;
    using widecases::integerType;
    const uint laneCount = c.m_total / c.m_lane;
    const SemanticType lanes = SemanticType::vector(integerType(c.m_lane), laneCount);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                 widecases::FALL_THROUGH_ADDRESS));
    SemanticOperand a = newTemp(block, lanes);
    SemanticOperand b = newTemp(block, lanes);
    if (c.m_total == 128)
    {
        block.append(SemanticInstruction(Op::OP_BITCAST, lanes, a, widecases::vectorV(0)));
        block.append(SemanticInstruction(Op::OP_BITCAST, lanes, b, widecases::vectorV(1)));
    } else
    {
        block.append(SemanticInstruction(Op::OP_BITCAST, lanes, a, widecases::guestX(1, 64)));
        block.append(SemanticInstruction(Op::OP_BITCAST, lanes, b, widecases::guestX(2, 64)));
    }
    SemanticOperand out = newTemp(block, lanes);
    switch (c.m_operation)
    {
    case Op::OP_NEGATE:
        block.append(SemanticInstruction(Op::OP_NEGATE, lanes, out, a));
        break;
    case Op::OP_COMPARE:
    case Op::OP_SELECT:
    {
        const SemanticType mask = SemanticType::mask(laneCount);
        SemanticOperand selector = newTemp(block, mask);
        SemanticInstruction compare(Op::OP_COMPARE, lanes, selector, a, b);
        compare.setCondition((c.m_operation == Op::OP_COMPARE) ? c.m_condition :
                                                                 Op::COND_SIGNED_LESS);
        block.append(compare);
        block.append(SemanticInstruction(Op::OP_SELECT, lanes, out, selector, a, b));
        break;
    }
    default:
        block.append(SemanticInstruction(c.m_operation, lanes, out, a, b));
        break;
    }
    SemanticOperand bits = newTemp(block, integerType(c.m_total));
    block.append(SemanticInstruction(Op::OP_BITCAST, integerType(c.m_total), bits, out));
    if (c.m_total == 128)
        widecases::observeWide(block, bits);
    else
        widecases::observe(block, bits, 64);
    return block;
}

// The trial inputs: edge values and random bits, from one seed per trial
void fillInputs(uint seed, uint64* x, uint64* v)
{
    static const uint64 edges[] = { 0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF,
                                    0x7FFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL,
                                    0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL,
                                    0xFFFFFFFFFFFFFFFFULL };
    uint64 state = 0x9E3779B97F4A7C15ULL * (seed + 1);
    for (uint i = 0; i < 64; i++)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        const uint64 pick = state % 3;
        const uint64 value = (pick == 0) ? edges[state % (sizeof(edges) / sizeof(edges[0]))] : state;
        if (i < 32)
            x[i] = value;
        else
            v[i - 32] = value;
    }
}

// One run of a block on one backend: passed, failed (with the reason) or skipped
class LanesRun {
public:
    LanesRun(loweringdiff::LoweringBackend& backend) : m_backend(backend) {}

    // Returns false with the failure text when the block fails
    bool runBlock(const LaneCase& c, cString& failure, bool& ran)
    {
        const SemanticBlock block = buildBlock(c);
        ran = true;
        SemanticBlock legalized(block);
        SemanticLoweredBlock lowered;
        cString refusal;
        LanesRegisterMap map;
        try
        {
            SemanticLegalizer legalizer(guestArchitecture(), m_backend.target());
            legalizer.legalize(legalized);
            if (!m_backend.lower(legalized, map, lowered, refusal))
            {
                failure = refusal;
                return false;
            }
        } catch (cException& exception)
        {
            failure = cString(exception.getMessage());
            return false;
        }
        for (uint trial = 0; trial < TRIALS; trial++)
        {
            uint64 x[32];
            uint64 v[32];
            fillInputs(trial, x, v);
            // The inputs as the state holds them: x at 8 * n, v as 16 byte values
            static uint64 storage[STATE_WORDS + 4];
            uint8* state = (uint8*)(((size_t)storage + 15) & ~(size_t)15);
            uint64* words = (uint64*)state;
            memset(words, 0, STATE_WORDS * 8);
            LanesRegisterMap map2;
            for (uint i = 1; i < 32; i++)
                words[map2.getStateOffset(RISCV_REG_X0 + i) / 8] = x[i];
            static uint8 window[WINDOW];
            static uint8 memoryImage[WINDOW];
            for (uint i = 0; i < WINDOW; i++)
                window[i] = memoryImage[i] = (uint8)(i * 37 + trial);
            for (uint r = 0; r < 32; r++)
            {
                const uint offset = map2.getStateOffset(RISCV_REG_V0 + r) / 8;
                words[offset] = v[r];
                words[offset + 1] = x[(r + 3) % 32] ^ 0x5A5AULL;
            }

            // The oracle: the block as built, interpreted from the same inputs
            static LanesMemory interpreted;
            memcpy(interpreted.m_bytes, memoryImage, WINDOW);
            SemanticInterpreter interpreter(guestArchitecture(), interpreted);
            for (uint i = 1; i < 32; i++)
                interpreter.setRegister(RISCV_REG_X0 + i, SemanticValue(x[i]));
            for (uint r = 0; r < 32; r++)
            {
                SemanticValue value;
                value.setWord(0, v[r]);
                value.setWord(1, x[(r + 3) % 32] ^ 0x5A5AULL);
                interpreter.setRegister(RISCV_REG_V0 + r, value);
            }
            SemanticBlock oracle(block);
            const SemanticInterpreter::ExitReason reason = interpreter.run(oracle);
            TESTS_ASSERT(reason != SemanticInterpreter::EXIT_MEMORY_FAULT);
            TESTS_ASSERT(reason != SemanticInterpreter::EXIT_UNDEFINED);

            RowMemory memory(window, WINDOW, widecases::GUEST_BASE, 0);
            const RunResult result = m_backend.run(lowered, state, memory);
            if (!result.m_ran)
            {
                ran = false;
                return true;
            }
            char text[256];
            if (result.m_error != NULL)
            {
                failure = cString(result.m_error);
                return false;
            }
            if ((result.m_kind != RUN_LABEL) ||
                (result.m_address != interpreter.getNextAddress()))
            {
                failure = cString("the exit differs from the interpreter");
                return false;
            }
            // x10 and x11 hold the observed 64 bit value (or the mask of a compare)
            for (uint reg = 10; reg <= 11; reg++)
            {
                const uint64 actual = words[map2.getStateOffset(RISCV_REG_X0 + reg) / 8];
                const uint64 expected = interpreter.getRegister(RISCV_REG_X0 + reg).getWord(0);
                if (actual != expected)
                {
                    snprintf(text, sizeof(text), "x%llu differs (lowered 0x%llx, interpreter 0x%llx)",
                             (unsigned long long)reg, (unsigned long long)actual, (unsigned long long)expected);
                    failure = cString(text);
                    return false;
                }
            }
            if (c.m_total == 128 && memcmp(window + STORE_OFFSET, interpreted.m_bytes + STORE_OFFSET, 16) != 0)
            {
                failure = cString("the stored 128 bit result differs");
                return false;
            }
        }
        return true;
    }

private:
    loweringdiff::LoweringBackend& m_backend;
};

// Every case on one backend: all must lower, run and match the interpreter
void runCases(const LaneCase* cases, uint count, loweringdiff::LoweringBackend& backend,
              const char* label)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 cases (" << text.getBuffer() << ")" << endl;
        return;
    }
    backend.setModuleRelative(false);
    backend.setGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    LanesRun run(backend);
    uint passed = 0;
    uint ran = 0;
    for (uint i = 0; i < count; i++)
    {
        cString failure;
        bool executed = true;
        const bool ok = run.runBlock(cases[i], failure, executed);
        if (!executed)
            continue;
        ran++;
        if (!ok)
        {
            cSArray<char> text = failure.getASCIIstring();
            cout << "TestRV64LoweringLanes: " << label << " " << cases[i].m_name << ": "
                 << text.getBuffer() << endl;
            continue;
        }
        passed++;
    }
    cout << label << ": " << count << " cases, " << passed << " passed, " << (ran - passed)
         << " failed" << endl;
    TESTS_ASSERT(ran == count);
    TESTS_ASSERT(passed == count);
}

// The generated cases: the arithmetic, the compares (the integer relations, and
// always and never) and the select, for the lanes of 8 to 64 bits in 64 and 128 bits
uint buildCases(LaneCase* cases, uint capacity)
{
    static const Op::Operation arithmetic[] = { Op::OP_ADD, Op::OP_SUBTRACT, Op::OP_NEGATE,
                                                Op::OP_SELECT };
    static const Op::Condition conditions[] = {
        Op::COND_EQUAL, Op::COND_NOT_EQUAL, Op::COND_SIGNED_LESS, Op::COND_SIGNED_LESS_EQUAL,
        Op::COND_SIGNED_GREATER, Op::COND_SIGNED_GREATER_EQUAL, Op::COND_UNSIGNED_LESS,
        Op::COND_UNSIGNED_LESS_EQUAL, Op::COND_UNSIGNED_GREATER,
        Op::COND_UNSIGNED_GREATER_EQUAL };
    static const uint lanes[] = { 8, 16, 32, 64 };
    static const uint totals[] = { 64, 128 };
    uint count = 0;
    for (uint t = 0; t < 2; t++)
    {
        for (uint l = 0; l < 4; l++)
        {
            if (lanes[l] >= totals[t])
                continue;
            for (uint o = 0; o < 4 && count < capacity; o++)
            {
                LaneCase& c = cases[count++];
                c.m_name = (arithmetic[o] == Op::OP_ADD) ? "add" :
                           (arithmetic[o] == Op::OP_SUBTRACT) ? "subtract" :
                           (arithmetic[o] == Op::OP_NEGATE) ? "negate" : "select";
                c.m_operation = arithmetic[o];
                c.m_condition = Op::COND_ALWAYS;
                c.m_lane = lanes[l];
                c.m_total = totals[t];
            }
            for (uint k = 0; k < sizeof(conditions) / sizeof(conditions[0]) && count < capacity; k++)
            {
                LaneCase& c = cases[count++];
                c.m_name = "compare";
                c.m_operation = Op::OP_COMPARE;
                c.m_condition = conditions[k];
                c.m_lane = lanes[l];
                c.m_total = totals[t];
            }
        }
    }
    return count;
}

} // namespace

// Instance test object
class TestObjectTestRV64LoweringLanes : public cTestObject {
public:
    virtual void test()
    {
        testExactWords();

        LaneCase cases[128];
        const uint count = buildCases(cases, 128);
        TESTS_ASSERT(count == 98);

        loweringdiff::RV64NativeBackend nativeBase;
        nativeBase.setFeatures(baseFeatures());
        runCases(cases, count, nativeBase, "lanes rv64-base native");
        loweringdiff::RV64NativeBackend nativeFull;
        nativeFull.setFeatures(zbbFeatures());
        runCases(cases, count, nativeFull, "lanes rv64 native");

        loweringdiff::RV64LiftBackBackend liftBackBase;
        liftBackBase.setFeatures(baseFeatures());
        runCases(cases, count, liftBackBase, "lanes rv64-base lift-back");
        loweringdiff::RV64LiftBackBackend liftBackFull;
        liftBackFull.setFeatures(zbbFeatures());
        runCases(cases, count, liftBackFull, "lanes rv64 lift-back");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringLanes g_globalTestRV64LoweringLanes;
