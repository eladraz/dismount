/*
 * TestRV64LoweringVector.cpp
 * Tests of the vector floating point group of the RV64 lowering (RV64LoweringVector.cpp):
 * the lanes of 2 x f64 and 4 x f32 (128 bits) and of 2 x f32 (64 bits) for the
 * arithmetic, the negation, the compare to a lane mask, the select by a mask, the
 * integer to float conversions (4 x i32 and 2 x i64) and the precision conversions.
 *
 * Each block is lowered for the RV64 target (loweringdiff::lowerPrepared: the
 * legalizer, then the lowering) and run on the lift-back backend (every host, both
 * feature sets) and on the native backend (riscv64 Linux; "SKIP" elsewhere). The
 * oracle is plain IEEE arithmetic in C++ with the NaN rules written from the
 * architectures: a RISC-V guest gets the canonical NaN of every NaN result; an ARM
 * guest gets the first signaling NaN operand quieted, else the first NaN operand
 * quieted, and the default (positive, quiet) NaN for a NaN the operation makes. A
 * narrowing keeps the top fraction bits of a NaN, a widening places them at the
 * top (ARM FCVT). The oracle does not use the lowering or the interpreter.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

using loweringdiff::RowMemory;
using loweringdiff::STATE_BUFFER_SIZE;
using loweringdiff::STATE_CLEAR_SIZE;

namespace {

// The rows of each shape the suite must pass, on each backend that runs
const uint kRequireVectorCases = 4000;

// The samples of each block: the edge values of the lanes, then random ones
const uint SAMPLES = 320;

// The temporaries of the blocks: sources 0 to 2, the destination 3 (16 bytes each)
const uint DESTINATION = 3;

// The state of the tests (the ARM64 guest): the integer registers at 0x100 + 8 * n (a
// mask is their low byte), the vector registers at 0x2000 + 16 * n, the temporaries at
// 0x300 + 16 * n (the lowering's own), and the other registers at 0x3000
class VectorRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        const uint x0 = (uint)armdis::ARM64_REG_X0;
        const uint v0 = (uint)armdis::ARM64_REG_V0;
        if ((guestRegister >= x0) && (guestRegister <= x0 + 31))
            return 0x100 + (guestRegister - x0) * 8;
        // The D, V, Q names of a vector register and its scalable parent Z share its slot
        const uint names[4] = { (uint)armdis::ARM64_REG_D0, v0,
                                (uint)armdis::ARM64_REG_Q0, (uint)armdis::ARM64_REG_Z0 };
        for (uint n = 0; n < 4; n++)
        {
            if ((guestRegister >= names[n]) && (guestRegister <= names[n] + 31))
                return 0x2000 + (guestRegister - names[n]) * 16;
        }
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The bit image of a NaN lane, the signaling and quiet tests
bool isNaNBits(uint64 v, uint bits)
{
    if (bits == 32)
        return (((v >> 23) & 0xFF) == 0xFF) && ((v & 0x7FFFFF) != 0);
    return (((v >> 52) & 0x7FF) == 0x7FF) && ((v & 0xFFFFFFFFFFFFFULL) != 0);
}

bool isSignalingBits(uint64 v, uint bits)
{
    return isNaNBits(v, bits) && (((v >> ((bits == 32) ? 22 : 51)) & 1) == 0);
}

uint64 quietOf(uint64 v, uint bits)
{
    return v | (((uint64)1) << ((bits == 32) ? 22 : 51));
}

uint64 signOf(uint bits)
{
    return ((uint64)1) << (bits - 1);
}

uint64 canonicalNaN(uint bits)
{
    return (bits == 32) ? 0x7FC00000ULL : 0x7FF8000000000000ULL;
}

// The lane bits of a 16 byte value
uint64 laneOf(const uint8* bytes, uint lane, uint bits)
{
    uint64 v = 0;
    memcpy(&v, bytes + lane * (bits / 8), bits / 8);
    return v;
}

void putLane(uint8* bytes, uint lane, uint bits, uint64 v)
{
    memcpy(bytes + lane * (bits / 8), &v, bits / 8);
}

// The IEEE operation of two lanes in the host's float arithmetic (round to nearest)
enum ArithOp { ARITH_ADD, ARITH_SUB, ARITH_MUL, ARITH_DIV };

uint64 hostArith(ArithOp op, uint bits, uint64 a, uint64 b)
{
    if (bits == 32)
    {
        const uint32 ua = (uint32)a, ub = (uint32)b;
        float x, y, r = 0;
        memcpy(&x, &ua, 4);
        memcpy(&y, &ub, 4);
        switch (op)
        {
        case ARITH_ADD: r = x + y; break;
        case ARITH_SUB: r = x - y; break;
        case ARITH_MUL: r = x * y; break;
        default:        r = x / y; break;
        }
        uint32 ur = 0;
        memcpy(&ur, &r, 4);
        return ur;
    }
    double x, y, r = 0;
    memcpy(&x, &a, 8);
    memcpy(&y, &b, 8);
    switch (op)
    {
    case ARITH_ADD: r = x + y; break;
    case ARITH_SUB: r = x - y; break;
    case ARITH_MUL: r = x * y; break;
    default:        r = x / y; break;
    }
    uint64 ur = 0;
    memcpy(&ur, &r, 8);
    return ur;
}

// The expected lane of a two operand operation (ARITH_*) or a negation
uint64 expectArith(ArithOp op, bool negate, uint bits, uint64 a, uint64 b, bool arm)
{
    if (negate)
        return a ^ signOf(bits);
    const bool nanA = isNaNBits(a, bits);
    const bool nanB = isNaNBits(b, bits);
    if (arm && (nanA || nanB))
    {
        if (nanA && isSignalingBits(a, bits))
            return quietOf(a, bits);
        if (nanB && isSignalingBits(b, bits))
            return quietOf(b, bits);
        return nanA ? quietOf(a, bits) : quietOf(b, bits);
    }
    if (!arm && (nanA || nanB))
        return canonicalNaN(bits);
    const uint64 r = hostArith(op, bits, a, b);
    if (isNaNBits(r, bits))
        return canonicalNaN(bits);
    return r;
}

// The boolean of the float condition on two lanes (IEEE: any comparison with a NaN
// is false, except the unordered forms)
bool expectCompare(SemanticOperation::Condition condition, uint bits, uint64 a, uint64 b)
{
    const bool unordered = isNaNBits(a, bits) || isNaNBits(b, bits);
    double x = 0, y = 0;
    if (bits == 32)
    {
        float fx, fy;
        const uint32 ua = (uint32)a, ub = (uint32)b;
        memcpy(&fx, &ua, 4);
        memcpy(&fy, &ub, 4);
        x = fx;
        y = fy;
    } else
    {
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
    }
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:             return !unordered;
    case SemanticOperation::COND_FLOAT_UNORDERED:           return unordered;
    case SemanticOperation::COND_FLOAT_EQUAL:               return x == y;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:           return !(x == y);
    case SemanticOperation::COND_FLOAT_LESS:                return x < y;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:          return x <= y;
    case SemanticOperation::COND_FLOAT_GREATER:             return x > y;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:       return x >= y;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:  return !(x < y || x > y);
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:   return !(x == y || x > y);
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL: return !(x > y);
    default:                                                return false;
    }
}

// The ARM (or canonical RISC-V) NaN of a float conversion of one lane
uint64 expectConvert(uint from, uint64 v, bool arm)
{
    if (from == 64)
    {
        // The double to single narrowing
        double x;
        memcpy(&x, &v, 8);
        if (!isNaNBits(v, 64))
        {
            const float f = (float)x;
            uint32 u = 0;
            memcpy(&u, &f, 4);
            return u;
        }
        if (!arm)
            return canonicalNaN(32);
        const uint64 sign = (v >> 63) & 1;
        const uint64 fraction = (v >> 29) & 0x3FFFFF;
        return (sign << 31) | 0x7FC00000ULL | fraction;
    }
    // The single to double widening
    uint32 u = (uint32)v;
    float f;
    memcpy(&f, &u, 4);
    if (!isNaNBits(v, 32))
    {
        const double d = f;
        uint64 r = 0;
        memcpy(&r, &d, 8);
        return r;
    }
    if (!arm)
        return canonicalNaN(64);
    const uint64 sign = (v >> 31) & 1;
    const uint64 fraction = v & 0x7FFFFF;
    return (sign << 63) | 0x7FF0000000000000ULL | 0x8000000000000ULL | (fraction << 29);
}

// The integer to float conversion of one lane (round to nearest even)
uint64 expectIntToFloat(bool isSigned, uint bits, uint64 v)
{
    if (bits == 32)
    {
        float f = isSigned ? (float)(int32)(uint32)v : (float)(uint32)v;
        uint32 u = 0;
        memcpy(&u, &f, 4);
        return u;
    }
    double d = isSigned ? (double)(int64)v : (double)v;
    uint64 u = 0;
    memcpy(&u, &d, 8);
    return u;
}

// The edge values of a lane of 'bits' bits: zeros, infinities, NaNs (quiet, signaling,
// both signs, payloads), denormals, the extremes and ordinary values
const uint64 EDGE32[] = {
    0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x3FC00000, 0x7F800000, 0xFF800000,
    0x7FC00000, 0xFFC00000, 0x7F800001, 0xFF800001, 0x7FC12345, 0x7F812345, 0x00000001,
    0x7F7FFFFF, 0x40400000, 0x3F000000, 0x41200000, 0xC0000000, 0x4B000000, 0x7FFFFFFF };
const uint64 EDGE64[] = {
    0x0000000000000000ULL, 0x8000000000000000ULL, 0x3FF0000000000000ULL, 0xBFF0000000000000ULL,
    0x3FF8000000000000ULL, 0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 0x7FF8000000000000ULL,
    0xFFF8000000000000ULL, 0x7FF0000000000001ULL, 0xFFF0000000000001ULL, 0x7FF8000012345678ULL,
    0x7FF0000ABCDEF123ULL, 0x0000000000000001ULL, 0x7FEFFFFFFFFFFFFFULL, 0x4008000000000000ULL,
    0x3FE0000000000000ULL, 0x4024000000000000ULL, 0xC000000000000000ULL, 0x4330000000000000ULL,
    0x01A56E1FC2F8F359ULL };
const uint EDGE_COUNT32 = sizeof(EDGE32) / sizeof(EDGE32[0]);
const uint EDGE_COUNT64 = sizeof(EDGE64) / sizeof(EDGE64[0]);

// The value of lane 'lane' of operand 'operand' of sample i: an edge value, or a random
// bit pattern for every fourth sample
uint64 sampleValue(uint bits, uint i, uint lane, uint operand, uint64& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    if ((i % 4) == 3)
        return (bits == 32) ? (uint64)(uint32)state : state;
    const uint index = (i * 2654435761u + lane * 40503u + operand * 9973u);
    return (bits == 32) ? EDGE32[index % EDGE_COUNT32] : EDGE64[index % EDGE_COUNT64];
}

// The integer lane of 'bits' bits of sample i (the edges of the float lanes, as bits)
uint64 sampleInteger(uint bits, uint i, uint lane, uint operand, uint64& state)
{
    uint64 v = sampleValue(bits, i, lane, operand, state);
    if ((i % 8) == 5)
        v = (bits == 32) ? (uint64)(uint32)(0x80000000u | (uint32)state) : state;
    return v;
}

// The guest registers of the operands: the sources v1, v2 (the integer mask is x3),
// the destination v10 (the mask of a compare is x10)
uint vRegister(uint n)
{
    return (uint)armdis::ARM64_REG_V0 + n;
}

// The name of a vector register of 'total' bits: V for 128 bits, D for 64 bits
uint vectorRegister(uint total, uint n)
{
    return ((total == 64) ? (uint)armdis::ARM64_REG_D0 : (uint)armdis::ARM64_REG_V0) + n;
}

uint xRegister(uint n)
{
    return (uint)armdis::ARM64_REG_X0 + n;
}

struct Tally {
    Tally() : m_run(0), m_failed(0) {}
    uint m_run;
    uint m_failed;
};

// The state buffer of a run, 16 byte aligned
uint8 gStateRaw[STATE_BUFFER_SIZE + 16];

uint8* alignedState()
{
    return reinterpret_cast<uint8*>((((uintptr_t)gStateRaw) + 15) & ~(uintptr_t)15);
}

// One sample: the three sources (16 bytes each) and the expected destination (bytes)
struct Sample {
    uint8 m_in[3][16];
    uint8 m_out[16];
};

// The lanes of a value as hexadecimal, lowest byte first (for the messages)
void formatHex(char* text, uint size, const uint8* bytes, uint count)
{
    uint length = 0;
    for (uint i = 0; (i < count) && (length + 3 < size); i++)
        length += (uint)snprintf(text + length, size - length, "%02x", bytes[i]);
}

// The operands of a run: the guest registers of the sources and of the destination
struct Operands {
    uint m_inputs[3];
    uint m_inputCount;
    uint m_output;
};

// Lower the block (once) and run each sample on the backend, comparing the first
// 'outBytes' bytes of the destination with the expected ones
void runSamples(loweringdiff::LoweringBackend& backend, const ArchitectureDescriptionPtr& guest,
                const SemanticBlock& block, const Operands& operands, const Sample* samples,
                uint count, uint outBytes, Tally& tally, const char* name)
{
    const VectorRegisterMap registerMap;
    SemanticLoweredBlock lowered;
    cString refusal;
    if (!loweringdiff::lowerPrepared(backend, guest, block, registerMap, lowered, refusal))
    {
        cSArray<char> text = refusal.getASCIIstring();
        printf("  %s: refused: %s\n", name, text.getBuffer());
        tally.m_failed += count;
        return;
    }
    uint8 window[64];
    memset(window, 0, sizeof(window));
    RowMemory memory(window, sizeof(window), 0, 0);
    uint shown = 0;
    for (uint s = 0; s < count; s++)
    {
        uint8* state = alignedState();
        memset(state, 0, STATE_CLEAR_SIZE);
        for (uint n = 0; n < operands.m_inputCount; n++)
            memcpy(state + registerMap.getStateOffset(operands.m_inputs[n]),
                   samples[s].m_in[n], 16);
        const loweringdiff::RunResult result = backend.run(lowered, state, memory);
        if (!result.m_ran)
            return;
        tally.m_run++;
        const bool exited = (result.m_error == NULL) && (result.m_kind == loweringdiff::RUN_LABEL);
        const uint8* actual = state + registerMap.getStateOffset(operands.m_output);
        if (exited && (memcmp(actual, samples[s].m_out, outBytes) == 0))
            continue;
        tally.m_failed++;
        if (++shown > 3)
            continue;
        char in0[40], in1[40], expected[40], got[40];
        formatHex(in0, sizeof(in0), samples[s].m_in[0], 16);
        formatHex(in1, sizeof(in1), samples[s].m_in[1], 16);
        formatHex(expected, sizeof(expected), samples[s].m_out, outBytes);
        formatHex(got, sizeof(got), actual, outBytes);
        printf("  %s: sample %llu failed (%s)\n    in0 %s\n    in1 %s\n    expected %s\n"
               "    actual   %s\n", name, (unsigned long long)s,
               exited ? "the destination differs" : "the run did not exit",
               in0, in1, expected, got);
    }
}

// The block of one instruction (the operands are guest registers, see the file comment)
SemanticBlock vectorBlock(OpcodeSubsystems::DisassemblerType guestType,
                          const SemanticInstruction& instruction)
{
    SemanticBlock block(guestType);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x80001004ULL));
    return block;
}

SemanticType floatVector(uint bits, uint lanes)
{
    return SemanticType::vector(SemanticType::floating((bits == 64) ?
                                SemanticType::FLOAT_DOUBLE : SemanticType::FLOAT_SINGLE), lanes);
}

SemanticType integerVector(uint bits, uint lanes)
{
    return SemanticType::vector(SemanticType::integer(bits), lanes);
}

// The guest of a run: the ARM64 or RISC-V NaN rule, with its block guest
struct GuestCase {
    bool m_arm;
    OpcodeSubsystems::DisassemblerType m_type;
    ArchitectureDescriptionPtr m_architecture;
};

GuestCase armGuest()
{
    GuestCase g;
    g.m_arm = true;
    g.m_type = OpcodeSubsystems::DISASSEMBLER_ARM_64_LE;
    g.m_architecture = ArchitectureDescriptionPtr(new Arm64Architecture(128, 128));
    return g;
}

// Operands of the shapes: the sources are v1 and v2, a mask is x3, the destination v10
Operands sourcesOf(uint count)
{
    Operands o;
    o.m_inputs[0] = vRegister(1);
    o.m_inputs[1] = vRegister(2);
    o.m_inputs[2] = xRegister(3);
    o.m_inputCount = count;
    o.m_output = vRegister(10);
    return o;
}

// Arithmetic, negation: the sources v1 and v2 (the negation only v1), destination v10
void runArithmetic(loweringdiff::LoweringBackend& backend, const GuestCase& guest,
                   SemanticOperation::Operation operation, ArithOp op, bool negate,
                   uint bits, uint lanes, Tally& tally, const char* name)
{
    const SemanticType type = floatVector(bits, lanes);
    const uint total = type.getTotalBits();
    const SemanticOperand destination = SemanticOperand::registerOperand(vectorRegister(total, 10), type);
    const SemanticOperand a = SemanticOperand::registerOperand(vectorRegister(total, 1), type);
    const SemanticOperand b = SemanticOperand::registerOperand(vectorRegister(total, 2), type);
    SemanticInstruction instruction = negate ?
        SemanticInstruction(operation, type, destination, a) :
        SemanticInstruction(operation, type, destination, a, b);
    instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
    const SemanticBlock block = vectorBlock(guest.m_type, instruction);
    static Sample samples[SAMPLES];
    uint64 rng = 0x9E3779B97F4A7C15ULL ^ bits ^ lanes;
    for (uint i = 0; i < SAMPLES; i++)
    {
        memset(&samples[i], 0, sizeof(Sample));
        for (uint lane = 0; lane < lanes; lane++)
        {
            const uint64 x = sampleValue(bits, i, lane, 0, rng);
            const uint64 y = sampleValue(bits, i, lane, 1, rng);
            putLane(samples[i].m_in[0], lane, bits, x);
            putLane(samples[i].m_in[1], lane, bits, y);
            putLane(samples[i].m_out, lane, bits, expectArith(op, negate, bits, x, y, guest.m_arm));
        }
    }
    Operands operands = sourcesOf(2);
    operands.m_inputs[0] = vectorRegister(total, 1);
    operands.m_inputs[1] = vectorRegister(total, 2);
    operands.m_output = vectorRegister(total, 10);
    runSamples(backend, guest.m_architecture, block, operands, samples, SAMPLES,
               lanes * bits / 8, tally, name);
}

// The compare of two float vectors to a mask of a bit per lane (x10), for one condition
void runCompare(loweringdiff::LoweringBackend& backend, const GuestCase& guest,
                SemanticOperation::Condition condition, uint bits, uint lanes,
                Tally& tally, const char* name)
{
    const SemanticType type = floatVector(bits, lanes);
    SemanticInstruction instruction(SemanticOperation::OP_COMPARE, type,
                                    SemanticOperand::registerOperand(xRegister(10), SemanticType::mask(lanes)),
                                    SemanticOperand::registerOperand(vRegister(1), type),
                                    SemanticOperand::registerOperand(vRegister(2), type));
    instruction.setCondition(condition);
    const SemanticBlock block = vectorBlock(guest.m_type, instruction);
    static Sample samples[SAMPLES];
    uint64 rng = 0x2545F4914F6CDD1DULL ^ bits ^ lanes;
    for (uint i = 0; i < SAMPLES; i++)
    {
        memset(&samples[i], 0, sizeof(Sample));
        uint mask = 0;
        for (uint lane = 0; lane < lanes; lane++)
        {
            const uint64 x = sampleValue(bits, i, lane, 0, rng);
            const uint64 y = sampleValue(bits, i, lane, 1, rng);
            putLane(samples[i].m_in[0], lane, bits, x);
            putLane(samples[i].m_in[1], lane, bits, y);
            if (expectCompare(condition, bits, x, y))
                mask |= 1u << lane;
        }
        samples[i].m_out[0] = (uint8)mask;
    }
    Operands operands = sourcesOf(2);
    operands.m_output = xRegister(10);
    runSamples(backend, guest.m_architecture, block, operands, samples, SAMPLES, 1, tally, name);
}

// The select of two float vectors by the mask in x3 (bit i chooses lane i of f1, else f2)
void runSelect(loweringdiff::LoweringBackend& backend, const GuestCase& guest,
               uint bits, uint lanes, Tally& tally, const char* name)
{
    const SemanticType type = floatVector(bits, lanes);
    SemanticInstruction instruction(SemanticOperation::OP_SELECT, type,
                                    SemanticOperand::registerOperand(vRegister(10), type),
                                    SemanticOperand::registerOperand(xRegister(3), SemanticType::mask(lanes)),
                                    SemanticOperand::registerOperand(vRegister(1), type),
                                    SemanticOperand::registerOperand(vRegister(2), type));
    const SemanticBlock block = vectorBlock(guest.m_type, instruction);
    static Sample samples[SAMPLES];
    uint64 rng = 0x51AFD7ED558CCD91ULL ^ bits ^ lanes;
    for (uint i = 0; i < SAMPLES; i++)
    {
        memset(&samples[i], 0, sizeof(Sample));
        const uint mask = (uint)(sampleInteger(8, i, 0, 2, rng) & ((1u << lanes) - 1));
        samples[i].m_in[2][0] = (uint8)mask;
        for (uint lane = 0; lane < lanes; lane++)
        {
            const uint64 x = sampleValue(bits, i, lane, 0, rng);
            const uint64 y = sampleValue(bits, i, lane, 1, rng);
            putLane(samples[i].m_in[0], lane, bits, x);
            putLane(samples[i].m_in[1], lane, bits, y);
            putLane(samples[i].m_out, lane, bits, ((mask >> lane) & 1) ? x : y);
        }
    }
    runSamples(backend, guest.m_architecture, block, sourcesOf(3), samples, SAMPLES,
               lanes * bits / 8, tally, name);
}

// The integer lanes (f1) converted to floats (f10), round to nearest even (the entry mode)
void runIntToFloat(loweringdiff::LoweringBackend& backend, const GuestCase& guest,
                   bool isSigned, uint bits, uint lanes, Tally& tally, const char* name)
{
    const SemanticType type = floatVector(bits, lanes);
    SemanticInstruction instruction(isSigned ? SemanticOperation::OP_SIGNED_TO_FLOAT :
                                               SemanticOperation::OP_UNSIGNED_TO_FLOAT,
                                    type, SemanticOperand::registerOperand(vRegister(10), type),
                                    SemanticOperand::registerOperand(vRegister(1), integerVector(bits, lanes)));
    instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
    const SemanticBlock block = vectorBlock(guest.m_type, instruction);
    static Sample samples[SAMPLES];
    uint64 rng = 0x6C8E9CF570932BD5ULL ^ bits ^ lanes;
    for (uint i = 0; i < SAMPLES; i++)
    {
        memset(&samples[i], 0, sizeof(Sample));
        for (uint lane = 0; lane < lanes; lane++)
        {
            const uint64 v = sampleInteger(bits, i, lane, 0, rng);
            putLane(samples[i].m_in[0], lane, bits, v);
            putLane(samples[i].m_out, lane, bits, expectIntToFloat(isSigned, bits, v));
        }
    }
    Operands operands = sourcesOf(1);
    runSamples(backend, guest.m_architecture, block, operands, samples, SAMPLES,
               lanes * bits / 8, tally, name);
}

// The precision conversion of two lanes: f1 of 2 x f32 (64 bits) to f10 of 2 x f64, or
// f1 of 2 x f64 to f10 of 2 x f32 (64 bits)
void runConvert(loweringdiff::LoweringBackend& backend, const GuestCase& guest,
                uint from, Tally& tally, const char* name)
{
    const uint to = (from == 32) ? 64 : 32;
    const SemanticType source = floatVector(from, 2);
    const SemanticType destination = floatVector(to, 2);
    SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CONVERT, destination,
                                    SemanticOperand::registerOperand(vectorRegister(to * 2, 10), destination),
                                    SemanticOperand::registerOperand(vectorRegister(from * 2, 1), source));
    instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
    const SemanticBlock block = vectorBlock(guest.m_type, instruction);
    static Sample samples[SAMPLES];
    uint64 rng = 0x3C6EF372FE94F82BULL ^ from;
    for (uint i = 0; i < SAMPLES; i++)
    {
        memset(&samples[i], 0, sizeof(Sample));
        for (uint lane = 0; lane < 2; lane++)
        {
            const uint64 v = sampleValue(from, i, lane, 0, rng);
            putLane(samples[i].m_in[0], lane, from, v);
            putLane(samples[i].m_out, lane, to, expectConvert(from, v, guest.m_arm));
        }
    }
    Operands operands = sourcesOf(1);
    operands.m_inputs[0] = vectorRegister(from * 2, 1);
    operands.m_output = vectorRegister(to * 2, 10);
    runSamples(backend, guest.m_architecture, block, operands, samples, SAMPLES,
               to * 2 / 8, tally, name);
}

// One backend: every shape of the group, with the guest's NaN rule
void runAll(loweringdiff::LoweringBackend& backend, const char* label, Tally& tally)
{
    const GuestCase guest = armGuest();
    const char* who = "arm";
    {
        char text[128];
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const uint lanes = (bits == 32) ? 4 : 2;
            // The shape as the formats print it
            const unsigned long long shapeBits = bits;
            const unsigned long long shapeLanes = lanes;
            snprintf(text, sizeof(text), "%s %s f%llu x%llu add", label, who,
                     shapeBits, shapeLanes);
            runArithmetic(backend, guest, SemanticOperation::OP_FLOAT_ADD, ARITH_ADD, false,
                          bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s f%llu x%llu sub", label, who,
                     shapeBits, shapeLanes);
            runArithmetic(backend, guest, SemanticOperation::OP_FLOAT_SUBTRACT, ARITH_SUB,
                          false, bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s f%llu x%llu mul", label, who,
                     shapeBits, shapeLanes);
            runArithmetic(backend, guest, SemanticOperation::OP_FLOAT_MULTIPLY, ARITH_MUL,
                          false, bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s f%llu x%llu div", label, who,
                     shapeBits, shapeLanes);
            runArithmetic(backend, guest, SemanticOperation::OP_FLOAT_DIVIDE, ARITH_DIV,
                          false, bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s f%llu x%llu neg", label, who,
                     shapeBits, shapeLanes);
            runArithmetic(backend, guest, SemanticOperation::OP_FLOAT_NEGATE, ARITH_ADD,
                          true, bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s f%llu x%llu select", label, who,
                     shapeBits, shapeLanes);
            runSelect(backend, guest, bits, lanes, tally, text);
            for (uint c = SemanticOperation::COND_FLOAT_ORDERED;
                 c <= (uint)SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL; c++)
            {
                snprintf(text, sizeof(text), "%s %s f%llu x%llu compare %llu", label, who,
                         shapeBits, shapeLanes, (unsigned long long)c);
                runCompare(backend, guest, (SemanticOperation::Condition)c, bits, lanes,
                           tally, text);
            }
            snprintf(text, sizeof(text), "%s %s signed i%llu x%llu to float", label, who,
                     shapeBits, shapeLanes);
            runIntToFloat(backend, guest, true, bits, lanes, tally, text);
            snprintf(text, sizeof(text), "%s %s unsigned i%llu x%llu to float", label, who,
                     shapeBits, shapeLanes);
            runIntToFloat(backend, guest, false, bits, lanes, tally, text);
        }
        snprintf(text, sizeof(text), "%s %s f64 x2 to f32 x2", label, who);
        runConvert(backend, guest, 64, tally, text);
    }
}

} // namespace

// Instance test object
class TestObjectTestRV64LoweringVector : public cTestObject {
public:
    virtual void test()
    {
        // The base set (RV64GC) and the set with Zba and Zbb: the constants of the
        // groups go through moveImmediate, which differs by feature set
        RiscvFeatureSet base;
        TESTS_ASSERT(base.parse("rv64gc"));
        RiscvFeatureSet hardware = base;
        hardware.add(RiscvFeatures::FEAT_ZBA);
        hardware.add(RiscvFeatures::FEAT_ZBB);
        runFeatureSet("vector rv64", hardware);
        runFeatureSet("vector rv64-base", base);
    }

    // The native run (riscv64 Linux, else "SKIP") and the lift-back run of every
    // block, with one feature set; the labels are "<label> native" and
    // "<label> lift-back"
    void runFeatureSet(const char* label, const RiscvFeatureSet& features)
    {
        char nativeLabel[64];
        char liftBackLabel[64];
        snprintf(nativeLabel, sizeof(nativeLabel), "%s native", label);
        snprintf(liftBackLabel, sizeof(liftBackLabel), "%s lift-back", label);

        loweringdiff::RV64NativeBackend native;
        cString whyNot;
        if (!native.available(whyNot))
        {
            cSArray<char> text = whyNot.getASCIIstring();
            printf("%s: SKIP: %s\n", nativeLabel, text.getBuffer());
        } else
        {
            native.setFeatures(features);
            Tally tally;
            runAll(native, nativeLabel, tally);
            printf("%s: %llu run, %llu failed\n", nativeLabel,
                   (unsigned long long)tally.m_run, (unsigned long long)tally.m_failed);
            TESTS_ASSERT(tally.m_failed == 0);
            TESTS_ASSERT(tally.m_run >= kRequireVectorCases);
        }

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(features);
        Tally tally;
        runAll(liftBack, liftBackLabel, tally);
        printf("%s: %llu run, %llu failed\n", liftBackLabel,
               (unsigned long long)tally.m_run, (unsigned long long)tally.m_failed);
        TESTS_ASSERT(tally.m_failed == 0);
        TESTS_ASSERT(tally.m_run >= kRequireVectorCases);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringVector g_globalTestRV64LoweringVector;
