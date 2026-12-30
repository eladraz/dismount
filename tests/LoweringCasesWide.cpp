/*
 * LoweringCasesWide.cpp
 *
 * The synthetic wide table, see LoweringCasesWide.h. The entries are built in a
 * fixed order (the zero extensions, truncations, moves, loads, stores, joins,
 * bit casts, chains, vector registers, extracts, inserts, broadcasts, the 128
 * bit logic, the floats, the constants, the bit selects, the minimum and maximum),
 * and each entry's trials are drawn right after the entry is built.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "LoweringCasesWide.h"

namespace widecases {

namespace {

typedef SemanticOperation Op;

// The seed of the generator (xorshift64)
const uint64 SEED = 0x9E3779B97F4A7C15ULL;

// The width of each temporary of the block being built, by its index (see
// newTemp()); the consumers read it through WideCase::m_temporaryWidths
const uint TEMPORARY_LIMIT = 256;
uint gTemporaryWidth[TEMPORARY_LIMIT];

// The next value of a generator state (xorshift64)
uint64 nextState(uint64& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

// A register value: an edge value most of the time, or a pointer into the
// guest memory (the blocks which access it)
uint64 valueFrom(uint64& state, bool isPointer)
{
    static const uint64 edges[] = {
        0, 1, 2, 7, 8, 15, 16, 31, 32, 63, 64, 0x7F, 0x80, 0xFF, 0x100,
        0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL,
        0x100000000ULL, 0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL,
        ~(uint64)0, 0x12345678ABCDEF01ULL };
    const uint64 r = nextState(state);
    if (isPointer)
        return GUEST_BASE + 0x4000 + ((r % 0x2000) & ~(uint64)15);
    if (r % 3 == 0)
        return nextState(state);
    return edges[(r >> 8) % (sizeof(edges) / sizeof(edges[0]))];
}

// The inputs of a trial, drawn from the generator state in the order: x1-x31,
// the low and high qwords of v0-v31, then the memory image (MEMORY_SIZE bytes,
// the state after them is the memory seed; the image is drawn from it later)
void drawSample(uint64& state, bool isPointers, WideSample& sample)
{
    for (uint i = 1; i < 32; i++)
        sample.m_x[i] = valueFrom(state, isPointers);
    for (uint v = 0; v < 32; v++)
    {
        sample.m_vector[v][0] = valueFrom(state, false);
        sample.m_vector[v][1] = valueFrom(state, false);
    }
    sample.m_memorySeed = state;
    for (uint i = 0; i < MEMORY_SIZE; i++)
        nextState(state);
}

} // namespace

// The synthetic blocks of the table are built from the registers and the
// memory of the RV64 guest (the fixed layout of the test states)
ArchitectureDescriptionPtr guestArchitecture()
{
    return ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
}

SemanticType integerType(uint bits) { return SemanticType::integer(bits); }

SemanticOperand guestX(uint index, uint bits)
{
    return SemanticOperand::registerOperand(riscvdis::RISCV_REG_X0 + index, integerType(bits));
}

SemanticOperand vectorV(uint index)
{
    return SemanticOperand::registerOperand(riscvdis::RISCV_REG_V0 + index, integerType(128));
}

SemanticOperand guestAddress(uint64 address)
{
    return SemanticOperand::guestAddress(address, integerType(64));
}

SemanticType floatOf(uint bits)
{
    return SemanticType::floating((bits == 16) ? SemanticType::FLOAT_HALF :
                                  ((bits == 32) ? SemanticType::FLOAT_SINGLE :
                                                  SemanticType::FLOAT_DOUBLE));
}

SemanticOperand newTemp(SemanticBlock& block, const SemanticType& type)
{
    const SemanticOperand temp = block.newTemporary(type);
    if (temp.getIndex() < TEMPORARY_LIMIT)
        gTemporaryWidth[temp.getIndex()] = type.getTotalBits();
    return temp;
}

void observe(SemanticBlock& block, const SemanticOperand& value, uint bits)
{
    const SemanticType wide = integerType(64);
    if ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
    {
        SemanticOperand zero = newTemp(block, wide);
        block.append(SemanticInstruction(Op::OP_ZERO_EXTEND, wide, zero, value));
        block.append(SemanticInstruction(Op::OP_MOVE, wide, guestX(10, 64), zero));
        SemanticOperand sign = newTemp(block, wide);
        block.append(SemanticInstruction(Op::OP_SIGN_EXTEND, wide, sign, value));
        block.append(SemanticInstruction(Op::OP_MOVE, wide, guestX(11, 64), sign));
        return;
    }
    const SemanticType wide128 = integerType(128);
    SemanticOperand extended = newTemp(block, wide128);
    block.append(SemanticInstruction(Op::OP_ZERO_EXTEND, wide128, extended, value));
    block.append(SemanticInstruction(Op::OP_STORE, wide128, SemanticOperand(),
                 guestAddress(STORE_ADDRESS), extended));
}

void observeWide(SemanticBlock& block, const SemanticOperand& value)
{
    block.append(SemanticInstruction(Op::OP_STORE, integerType(128), SemanticOperand(),
                 guestAddress(STORE_ADDRESS), value));
}

SemanticOperand concatX(SemanticBlock& block, uint a, uint b)
{
    const SemanticOperand wide = newTemp(block, integerType(128));
    block.append(SemanticInstruction(Op::OP_CONCAT, integerType(128), wide,
                 guestX(a, 64), guestX(b, 64)));
    return wide;
}

SemanticOperand loadWide(SemanticBlock& block, uint a)
{
    const SemanticOperand wide = newTemp(block, integerType(128));
    block.append(SemanticInstruction(Op::OP_LOAD, integerType(128), wide, guestX(a, 64)));
    return wide;
}

SemanticOperand extractX(SemanticBlock& block, const SemanticOperand& source,
                         uint bits, uint64 position)
{
    const SemanticOperand part = newTemp(block, integerType(bits));
    block.append(SemanticInstruction(Op::OP_EXTRACT, integerType(bits), part, source,
                 SemanticOperand::immediate((int64)position, integerType(64))));
    return part;
}

SemanticOperand insertX(SemanticBlock& block, const SemanticOperand& base,
                        const SemanticOperand& inserted, const SemanticType& type,
                        uint64 position)
{
    const SemanticOperand out = newTemp(block, type);
    block.append(SemanticInstruction(Op::OP_INSERT, type, out, base, inserted,
                 SemanticOperand::immediate((int64)position, integerType(64))));
    return out;
}

SemanticOperand bitsOf(SemanticBlock& block, const SemanticOperand& value, uint bits)
{
    const SemanticOperand out = newTemp(block, integerType(bits));
    block.append(SemanticInstruction(Op::OP_BITCAST, integerType(bits), out, value));
    return out;
}

WideCaseTable::WideCaseTable() : m_count(0), m_random(SEED)
{
    addPositiveCases();
}

uint64 WideCaseTable::nextValue(bool isPointer)
{
    return valueFrom(m_random, isPointer);
}

// Add an entry: its block (the fall through set), the widths of its temporaries
// and its trials. The constants of the block were drawn while it was built, so
// the trials come next, as the draw order of the table requires
void WideCaseTable::addCase(const char* name, SemanticBlock& block, bool isPointers)
{
    block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, FALL_THROUGH_ADDRESS));
    // The name tells the operations and their widths, e.g. "truncate [TRUNCATE i7]", so
    // that the widths of the entries of a family can be told apart in the messages
    char text[512];
    uint used = (uint)snprintf(text, sizeof(text), "%s [", name);
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    bool first = true;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         (i != instructions.end()) && (used + 64 < sizeof(text)); i++, first = false)
    {
        used += (uint)snprintf(text + used, sizeof(text) - used, "%s%s i%u",
                               first ? "" : ", ",
                               SemanticOperation::getName((*i).getOperation()),
                               (unsigned)(*i).getType().getTotalBits());
    }
    snprintf(text + used, sizeof(text) - used, "]");
    const uint temps = block.getTemporariesCount();
    cArray<uint> widths(temps);
    for (uint t = 0; t < temps; t++)
        widths[t] = (t < TEMPORARY_LIMIT) ? gTemporaryWidth[t] : 0;
    const uint firstTrial = m_trialSeeds.getSize();
    for (uint trial = 0; trial < TRIALS; trial++)
    {
        WideSample sample;
        const uint64 seed = m_random;
        drawSample(m_random, isPointers, sample);
        m_trialSeeds.append(seed);
    }
    m_cases.append(WideCase(text, block, isPointers, widths, firstTrial));
    m_count++;
}

void WideCaseTable::makeSample(const WideCase& entry, uint trial, WideSample& sample) const
{
    uint64 state = m_trialSeeds[entry.m_firstTrial + trial];
    drawSample(state, entry.m_isPointers, sample);
}

void WideCaseTable::fillMemory(const WideSample& sample, uint8* bytes, uint size)
{
    uint64 state = sample.m_memorySeed;
    for (uint i = 0; i < size; i++)
        bytes[i] = (uint8)nextState(state);
}

// The positive entries: the synthetic blocks of the table
void WideCaseTable::addPositiveCases()
{
    // The guest register pairs the blocks read: (low, high) for the
    // concatenations, and the address registers of the memory accesses
    static const uint pairs[][2] = {
        { 1, 2 }, { 2, 3 }, { 3, 4 }, { 4, 5 },
        { 5, 6 }, { 6, 7 }, { 7, 8 }, { 8, 9 } };
    const uint pairsCount = sizeof(pairs) / sizeof(pairs[0]);
    static const uint widths[] = { 8, 16, 32, 64 };
    const uint widthsCount = sizeof(widths) / sizeof(widths[0]);
    const SemanticType wide = integerType(128);

    // F1: zero extension of a narrow value to 128 bits: a guest register
    // (or a constant), and a boolean
    static const uint extendWidths[] = { 1, 8, 16, 32, 64 };
    for (uint w = 0; w < sizeof(extendWidths) / sizeof(extendWidths[0]); w++)
    {
        const uint bits = extendWidths[w];
        for (uint p = 0; p < pairsCount; p++)
        {
            for (uint form = 0; form < 2; form++)
            {
                if ((bits == 1) && (form == 1))
                    continue;
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                SemanticOperand source = guestX(pairs[p][0], bits);
                if (bits == 1)
                {
                    source = newTemp(block, integerType(1));
                    block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(1),
                                 source, guestX(pairs[p][0], 64)));
                } else if (form == 1)
                {
                    source = SemanticOperand::immediate(
                            (int64)nextValue(false), integerType(bits));
                }
                SemanticOperand z = newTemp(block, wide);
                block.append(SemanticInstruction(Op::OP_ZERO_EXTEND, wide, z, source));
                observeWide(block, z);
                SemanticOperand low = newTemp(block, integerType(64));
                block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(64), low, z));
                observe(block, low, 64);
                addCase("zero extend", block, false);
            }
        }
    }

    // F2: truncation of a 128 bit value (of a concatenation, a load) to
    // narrow widths, including the non-standard 2 and 7 bits
    static const uint truncations[] = { 1, 2, 7, 8, 16, 32, 64 };
    for (uint t = 0; t < sizeof(truncations) / sizeof(truncations[0]); t++)
    {
        const uint bits = truncations[t];
        for (uint p = 0; p < pairsCount; p++)
        {
            for (uint form = 0; form < 2; form++)
            {
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand value = (form == 0) ?
                    concatX(block, pairs[p][0], pairs[p][1]) :
                    loadWide(block, pairs[p][0]);
                SemanticOperand narrow = newTemp(block, integerType(bits));
                block.append(SemanticInstruction(Op::OP_TRUNCATE,
                             integerType(bits), narrow, value));
                observe(block, narrow, bits);
                observeWide(block, value);
                addCase("truncate", block, form == 1);
            }
        }
    }

    // F3: moves of 128 bit values, between temporaries
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint form = 0; form < 2; form++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = (form == 0) ?
                concatX(block, pairs[p][0], pairs[p][1]) :
                loadWide(block, pairs[p][0]);
            SemanticOperand copy = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, copy, value));
            SemanticOperand again = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, again, copy));
            observeWide(block, again);
            addCase("move", block, form == 1);
        }
    }

    // F4: loads of 128 bits from a register, from a register plus an
    // offset and from a constant address
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint form = 0; form < 3; form++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = guestX(pairs[p][0], 64);
            if (form == 1)
            {
                address = newTemp(block, integerType(64));
                block.append(SemanticInstruction(Op::OP_ADD, integerType(64), address,
                             guestX(pairs[p][0], 64),
                             SemanticOperand::immediate(16, integerType(64))));
            }
            if (form == 2)
                address = guestAddress(GUEST_BASE + 0x100 + 16 * p);
            const SemanticOperand loaded = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_LOAD, wide, loaded, address));
            observeWide(block, loaded);
            SemanticOperand low = newTemp(block, integerType(64));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(64), low, loaded));
            observe(block, low, 64);
            addCase("load", block, true);
        }
    }

    // F5: stores of 128 bits, of a concatenation and of a load, to a
    // register address and to a constant address
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint form = 0; form < 4; form++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = (form & 1) ?
                loadWide(block, pairs[p][1]) :
                concatX(block, pairs[p][0], pairs[p][1]);
            const SemanticOperand address = (form & 2) ?
                guestAddress(GUEST_BASE + 0x200 + 16 * p) :
                guestX(pairs[p][0], 64);
            block.append(SemanticInstruction(Op::OP_STORE, wide, SemanticOperand(),
                         address, value));
            addCase("store", block, true);
        }
    }

    // F6: concatenations: the parts of the same width, of widths which
    // differ, of 1 bit (the boolean parts) and with a constant low part
    static const uint joins[][2] = {
        { 1, 1 }, { 1, 7 }, { 7, 1 }, { 8, 8 }, { 8, 16 }, { 16, 8 },
        { 16, 16 }, { 32, 8 }, { 32, 32 }, { 64, 64 } };
    for (uint j = 0; j < sizeof(joins) / sizeof(joins[0]); j++)
    {
        const uint lowBits = joins[j][0];
        const uint highBits = joins[j][1];
        for (uint p = 0; p < pairsCount; p++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand low = guestX(pairs[p][0], lowBits);
            SemanticOperand high = guestX(pairs[p][1], highBits);
            if (lowBits == 1)
            {
                low = newTemp(block, integerType(1));
                block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(1),
                             low, guestX(pairs[p][0], 64)));
            }
            if (highBits == 1)
            {
                high = newTemp(block, integerType(1));
                block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(1),
                             high, guestX(pairs[p][1], 64)));
            }
            const uint total = lowBits + highBits;
            const SemanticType totalType = integerType(total);
            SemanticOperand joined = newTemp(block, totalType);
            block.append(SemanticInstruction(Op::OP_CONCAT, totalType, joined, low, high));
            observe(block, joined, total);
            addCase("concat", block, false);
        }
    }
    // (a constant low part: 32 and 64 bits)
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint w = 0; w < 2; w++)
        {
            const uint lowBits = (w == 0) ? 32 : 64;
            const uint total = lowBits + ((w == 0) ? 32 : 64);
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand joined = newTemp(block, integerType(total));
            block.append(SemanticInstruction(Op::OP_CONCAT, integerType(total), joined,
                         SemanticOperand::immediate((int64)nextValue(false),
                                                    integerType(lowBits)),
                         guestX(pairs[p][1], lowBits)));
            observe(block, joined, total);
            addCase("concat constant", block, false);
        }
    }

    // F7: bit casts of 128 bits to vectors and to floating point, and back;
    // of 64, 32, 16, 8 and 1 bits; of constants
    for (uint p = 0; p < pairsCount; p++)
    {
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = concatX(block, pairs[p][0], pairs[p][1]);
            const SemanticOperand lanes = newTemp(block,
                    SemanticType::vector(integerType(32), 4));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(32), 4), lanes, value));
            const SemanticOperand back = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_BITCAST, wide, back, lanes));
            observeWide(block, back);
            addCase("bitcast 128", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = concatX(block, pairs[p][0], pairs[p][1]);
            const SemanticOperand quad = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_QUAD));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_QUAD), quad, value));
            const SemanticOperand back = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_BITCAST, wide, back, quad));
            observeWide(block, back);
            addCase("bitcast quad", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand loaded = loadWide(block, pairs[p][0]);
            const SemanticOperand bytes = newTemp(block,
                    SemanticType::vector(integerType(8), 16));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(8), 16), bytes, loaded));
            const SemanticOperand halves = newTemp(block,
                    SemanticType::vector(integerType(64), 2));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(64), 2), halves, bytes));
            observeWide(block, halves);
            addCase("bitcast 128 vectors", block, true);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand bits64 = newTemp(block, integerType(64));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(64),
                         bits64, concatX(block, pairs[p][0], pairs[p][1])));
            const SemanticOperand asDouble = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_DOUBLE));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_DOUBLE),
                         asDouble, bits64));
            const SemanticOperand again = newTemp(block, integerType(64));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(64),
                         again, asDouble));
            observe(block, again, 64);
            addCase("bitcast 64", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand bits32 = newTemp(block, integerType(32));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(32),
                         bits32, guestX(pairs[p][0], 32)));
            const SemanticOperand asSingle = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_SINGLE));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_SINGLE),
                         asSingle, bits32));
            const SemanticOperand again = newTemp(block, integerType(32));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(32),
                         again, asSingle));
            observe(block, again, 32);
            addCase("bitcast 32", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand bits16 = newTemp(block, integerType(16));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(16),
                         bits16, guestX(pairs[p][0], 16)));
            const SemanticOperand asHalf = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_HALF));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_HALF),
                         asHalf, bits16));
            const SemanticOperand again = newTemp(block, integerType(16));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(16),
                         again, asHalf));
            observe(block, again, 16);
            addCase("bitcast 16", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand bits8 = newTemp(block, integerType(8));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(8),
                         bits8, guestX(pairs[p][0], 8)));
            const SemanticOperand asFloat8 = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_E5M2));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_E5M2),
                         asFloat8, bits8));
            const SemanticOperand again = newTemp(block, integerType(8));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(8),
                         again, asFloat8));
            observe(block, again, 8);
            addCase("bitcast 8", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand flag = newTemp(block, integerType(1));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(1),
                         flag, guestX(pairs[p][0], 64)));
            const SemanticOperand again = newTemp(block, integerType(1));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(1),
                         again, flag));
            observe(block, again, 1);
            addCase("bitcast 1", block, false);
        }
        {
            // A constant: 64, 16 and 8 bits, to floating point and back
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand asDouble = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_DOUBLE));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_DOUBLE), asDouble,
                         SemanticOperand::immediate((int64)nextValue(false),
                                                    integerType(64))));
            const SemanticOperand again = newTemp(block, integerType(64));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(64),
                         again, asDouble));
            observe(block, again, 64);
            const SemanticOperand asHalf = newTemp(block,
                    SemanticType::floating(SemanticType::FLOAT_HALF));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::floating(SemanticType::FLOAT_HALF), asHalf,
                         SemanticOperand::immediate((int64)nextValue(false),
                                                    integerType(16))));
            const SemanticOperand asByte = newTemp(block, integerType(8));
            block.append(SemanticInstruction(Op::OP_BITCAST, integerType(8), asByte,
                         SemanticOperand::immediate((int64)nextValue(false),
                                                    integerType(8))));
            observe(block, asByte, 8);
            addCase("bitcast constant", block, false);
        }
    }

    // F8: a chain: concatenate, truncate to the width, extend to 128 bits
    for (uint w = 0; w < widthsCount; w++)
    {
        const uint bits = widths[w];
        for (uint p = 0; p < pairsCount; p++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType total = integerType(2 * bits);
            SemanticOperand joined = newTemp(block, total);
            block.append(SemanticInstruction(Op::OP_CONCAT, total, joined,
                         guestX(pairs[p][0], bits), guestX(pairs[p][1], bits)));
            SemanticOperand narrow = newTemp(block, integerType(bits));
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(bits),
                         narrow, joined));
            SemanticOperand extended = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_ZERO_EXTEND, wide, extended, narrow));
            observeWide(block, extended);
            observe(block, narrow, bits);
            addCase("chain", block, false);
        }
    }

    // F9: the 128 bit vector registers: moves, extensions, truncations,
    // loads and stores, the registers are 16 bytes apart in the state
    for (uint p = 0; p < 8; p++)
    {
        const uint dst = (p * 5 + 3) % 32;
        const uint src = (p * 7 + 1) % 32;
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, vectorV(dst), vectorV(src)));
            observeWide(block, vectorV(dst));
            addCase("vector move", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand temp = concatX(block, pairs[p % pairsCount][0],
                                                 pairs[p % pairsCount][1]);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, vectorV(dst), temp));
            const SemanticOperand copy = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, copy, vectorV(dst)));
            observeWide(block, copy);
            addCase("temporary to vector", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_ZERO_EXTEND, wide, vectorV(dst),
                         guestX(pairs[p % pairsCount][0], 64)));
            observeWide(block, vectorV(dst));
            addCase("vector zero extend", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(64),
                         guestX(10, 64), vectorV(src)));
            observe(block, guestX(10, 64), 64);
            addCase("vector truncate", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_LOAD, wide, vectorV(dst),
                         guestX(pairs[p % pairsCount][0], 64)));
            observeWide(block, vectorV(dst));
            addCase("vector load", block, true);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_STORE, wide, SemanticOperand(),
                         guestAddress(GUEST_BASE + 0x280 + 16 * p),
                         vectorV(src)));
            addCase("vector store", block, false);
        }
    }

    // F10: EXTRACT of a scalar from a 128 bit value (a concatenation, a
    // load) at constant positions: the bytes, the qword edges, the last
    // bits, and past the value (the bits above it are zero)
    static const uint extractWidths[] = { 1, 8, 16, 32, 64 };
    static const uint extractPositions[] = {
        0, 1, 3, 7, 8, 12, 15, 16, 31, 32, 33, 47, 56, 63, 64, 65, 70,
        96, 100, 120, 127, 128, 130 };
    for (uint w = 0; w < sizeof(extractWidths) / sizeof(extractWidths[0]); w++)
    {
        for (uint q = 0; q < sizeof(extractPositions) / sizeof(extractPositions[0]); q++)
        {
            for (uint form = 0; form < 2; form++)
            {
                const uint pair = (form == 0) ? 0 : 3;
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand value = (form == 0) ?
                    concatX(block, pairs[pair][0], pairs[pair][1]) :
                    loadWide(block, pairs[pair][0]);
                observe(block, extractX(block, value, extractWidths[w],
                                        extractPositions[q]), extractWidths[w]);
                addCase("extract 128", block, form == 1);
            }
        }
    }

    // F11: EXTRACT of a scalar from a narrow value (of 8 to 64 bits),
    // positions past its width give zero
    static const uint narrowSources[] = { 8, 16, 32, 64 };
    static const uint narrowResults[] = { 1, 8, 16, 32 };
    static const uint narrowPositions[] = { 0, 1, 3, 7, 8, 15, 16, 31, 32, 33, 63 };
    for (uint s = 0; s < sizeof(narrowSources) / sizeof(narrowSources[0]); s++)
    {
        for (uint r = 0; r < sizeof(narrowResults) / sizeof(narrowResults[0]); r++)
        {
            for (uint q = 0; q < sizeof(narrowPositions) / sizeof(narrowPositions[0]); q++)
            {
                for (uint p = 0; p < 2; p++)
                {
                    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                    const SemanticOperand source = guestX(pairs[(p == 0) ? 0 : 4][0],
                                                          narrowSources[s]);
                    observe(block, extractX(block, source, narrowResults[r],
                                            narrowPositions[q]), narrowResults[r]);
                    addCase("extract narrow", block, false);
                }
            }
        }
    }

    // F12: EXTRACT of a lane: a vector source, a scalar result. The first,
    // the middle and the last lanes, of the 128 and the 64 bit vectors
    static const uint laneShapes[][2] = {
        { 8, 16 }, { 16, 8 }, { 32, 4 }, { 64, 2 } };
    static const uint halfShapes[][2] = { { 8, 8 }, { 16, 4 }, { 32, 2 } };
    for (uint s = 0; s < sizeof(laneShapes) / sizeof(laneShapes[0]); s++)
    {
        const uint elementBits = laneShapes[s][0];
        const uint lanes = laneShapes[s][1];
        for (uint lane = 0; lane < 3; lane++)
        {
            const uint index = (lane == 0) ? 0 : ((lane == 1) ? lanes / 2 : lanes - 1);
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand vector = newTemp(block,
                    SemanticType::vector(integerType(elementBits), lanes));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(elementBits), lanes), vector,
                         concatX(block, pairs[1][0], pairs[1][1])));
            observe(block, extractX(block, vector, elementBits, index), elementBits);
            addCase("extract lane", block, false);
        }
    }
    for (uint s = 0; s < sizeof(halfShapes) / sizeof(halfShapes[0]); s++)
    {
        const uint elementBits = halfShapes[s][0];
        const uint lanes = halfShapes[s][1];
        for (uint lane = 0; lane < lanes; lane++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand vector = newTemp(block,
                    SemanticType::vector(integerType(elementBits), lanes));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(elementBits), lanes), vector,
                         guestX(pairs[2][0], 64)));
            observe(block, extractX(block, vector, elementBits, lane), elementBits);
            addCase("extract half lane", block, false);
        }
    }

    // F13: INSERT into a narrow value (of 8 to 64 bits) at constant bit
    // positions: the field inside the value, the top bit, and a position
    // past the value (the value is kept)
    static const uint insertDestinations[] = { 8, 16, 32, 64 };
    static const uint insertWidths[] = { 1, 8, 16, 32 };
    static const uint insertPositions[] = { 0, 1, 4, 7, 8, 15, 16, 31, 32, 33, 63 };
    for (uint d = 0; d < sizeof(insertDestinations) / sizeof(insertDestinations[0]); d++)
    {
        const uint destBits = insertDestinations[d];
        for (uint i = 0; i < sizeof(insertWidths) / sizeof(insertWidths[0]); i++)
        {
            const uint insertedBits = insertWidths[i];
            if (insertedBits > destBits)
                continue;
            for (uint q = 0; q < sizeof(insertPositions) / sizeof(insertPositions[0]); q++)
            {
                for (uint p = 0; p < 2; p++)
                {
                    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                    const uint pair = (p == 0) ? 0 : 5;
                    const SemanticOperand base = guestX(pairs[pair][0], destBits);
                    SemanticOperand inserted = guestX(pairs[pair][1], insertedBits);
                    if (insertedBits == 1)
                    {
                        inserted = newTemp(block, integerType(1));
                        block.append(SemanticInstruction(Op::OP_TRUNCATE, integerType(1),
                                     inserted, guestX(pairs[pair][1], 64)));
                    }
                    const SemanticOperand out = insertX(block, base, inserted,
                                                        integerType(destBits),
                                                        insertPositions[q]);
                    observe(block, out, destBits);
                    addCase("insert narrow", block, false);
                }
            }
        }
    }

    // F14: INSERT into 128 bits at byte positions (a scalar of 8 to 64
    // bits, or a 128 bit value), and into the lanes of a vector
    static const uint wholeWidths[] = { 8, 16, 32, 64 };
    static const uint widePositions[][9] = {
        { 0, 8, 16, 32, 56, 64, 96, 112, 120 },
        { 0, 8, 16, 32, 56, 64, 96, 112, 0 },
        { 0, 8, 32, 56, 64, 96, 0, 0, 0 },
        { 0, 8, 56, 64, 0, 0, 0, 0, 0 } };
    static const uint widePositionsCount[] = { 9, 8, 6, 4 };
    for (uint w = 0; w < 4; w++)
    {
        for (uint q = 0; q < widePositionsCount[w]; q++)
        {
            for (uint p = 0; p < 2; p++)
            {
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const uint pair = (p == 0) ? 0 : 2;
                const SemanticOperand base = concatX(block, pairs[pair][0], pairs[pair][1]);
                const SemanticOperand out = insertX(block, base,
                        guestX(pairs[pair + 4][0], wholeWidths[w]), wide,
                        widePositions[w][q]);
                observeWide(block, out);
                addCase("insert 128", block, false);
            }
        }
    }
    for (uint p = 0; p < 2; p++)
    {
        const uint pair = (p == 0) ? 0 : 2;
        {
            // A byte past the value: the value is kept
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand base = concatX(block, pairs[pair][0], pairs[pair][1]);
            observeWide(block, insertX(block, base, guestX(pairs[pair + 4][0], 8),
                                       wide, 128));
            addCase("insert 128 past the end", block, false);
        }
        {
            // A 128 bit value at bit 0: it replaces the value
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand base = concatX(block, pairs[pair][0], pairs[pair][1]);
            const SemanticOperand whole = concatX(block, pairs[pair + 4][0],
                                                  pairs[pair + 4][1]);
            observeWide(block, insertX(block, base, whole, wide, 0));
            addCase("insert 128 whole", block, false);
        }
    }
    // The lanes of the 128 bit vectors: the first, the middle and the last
    for (uint s = 0; s < sizeof(laneShapes) / sizeof(laneShapes[0]); s++)
    {
        const uint elementBits = laneShapes[s][0];
        const uint lanes = laneShapes[s][1];
        for (uint lane = 0; lane < 3; lane++)
        {
            const uint index = (lane == 0) ? 0 : ((lane == 1) ? lanes / 2 : lanes - 1);
            for (uint p = 0; p < 2; p++)
            {
                const uint pair = (p == 0) ? 0 : 2;
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticType vectorType = SemanticType::vector(
                                integerType(elementBits), lanes);
                const SemanticOperand base = newTemp(block, vectorType);
                block.append(SemanticInstruction(Op::OP_BITCAST, vectorType, base,
                             concatX(block, pairs[pair][0], pairs[pair][1])));
                const SemanticOperand out = insertX(block, base,
                        guestX(pairs[pair + 4][0], elementBits), vectorType, index);
                observeWide(block, bitsOf(block, out, 128));
                addCase("insert lane", block, false);
            }
        }
    }

    // F15: BROADCAST of a scalar (a register, a constant, a float) into
    // the lanes of vectors of 128 and 64 bits
    static const uint broadcastShapes[][2] = {
        { 8, 16 }, { 16, 8 }, { 32, 4 }, { 64, 2 } };
    for (uint s = 0; s < sizeof(broadcastShapes) / sizeof(broadcastShapes[0]); s++)
    {
        const uint elementBits = broadcastShapes[s][0];
        const uint lanes = broadcastShapes[s][1];
        const SemanticType vectorType = SemanticType::vector(integerType(elementBits), lanes);
        for (uint w = 0; w < 4; w++)
        {
            for (uint p = 0; p < 2; p++)
            {
                // (a scalar narrower than the lanes is zero extended)
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand scalar = guestX(pairs[(p == 0) ? 0 : 6][0],
                                                      wholeWidths[w]);
                const SemanticOperand vector = newTemp(block, vectorType);
                block.append(SemanticInstruction(Op::OP_BROADCAST, vectorType, vector,
                             scalar));
                observeWide(block, bitsOf(block, vector, 128));
                addCase("broadcast", block, false);
            }
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand vector = newTemp(block, vectorType);
            block.append(SemanticInstruction(Op::OP_BROADCAST, vectorType, vector,
                         SemanticOperand::immediate((int64)nextValue(false),
                                                    integerType(elementBits))));
            observeWide(block, bitsOf(block, vector, 128));
            addCase("broadcast constant", block, false);
        }
    }
    static const uint halfBroadcastShapes[][2] = {
        { 8, 8 }, { 16, 4 }, { 32, 2 } };
    for (uint s = 0; s < sizeof(halfBroadcastShapes) / sizeof(halfBroadcastShapes[0]); s++)
    {
        const uint elementBits = halfBroadcastShapes[s][0];
        const uint lanes = halfBroadcastShapes[s][1];
        const SemanticType vectorType = SemanticType::vector(integerType(elementBits), lanes);
        for (uint w = 0; w < 4; w++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand vector = newTemp(block, vectorType);
            block.append(SemanticInstruction(Op::OP_BROADCAST, vectorType, vector,
                         guestX(pairs[w][0], wholeWidths[w])));
            observe(block, bitsOf(block, vector, 64), 64);
            addCase("broadcast 64", block, false);
        }
    }
    {
        // The lanes of a float: single, double and half
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const SemanticType singles = SemanticType::vector(floatOf(32), 4);
        const SemanticOperand scalar = newTemp(block, floatOf(32));
        block.append(SemanticInstruction(Op::OP_BITCAST, floatOf(32), scalar,
                     guestX(3, 32)));
        const SemanticOperand vector = newTemp(block, singles);
        block.append(SemanticInstruction(Op::OP_BROADCAST, singles, vector, scalar));
        observeWide(block, bitsOf(block, vector, 128));
        addCase("broadcast single", block, false);
    }
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const SemanticType doubles = SemanticType::vector(floatOf(64), 2);
        const SemanticOperand scalar = newTemp(block, floatOf(64));
        block.append(SemanticInstruction(Op::OP_BITCAST, floatOf(64), scalar,
                     guestX(4, 64)));
        const SemanticOperand vector = newTemp(block, doubles);
        block.append(SemanticInstruction(Op::OP_BROADCAST, doubles, vector, scalar));
        observeWide(block, bitsOf(block, vector, 128));
        addCase("broadcast double", block, false);
    }
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const SemanticType halves = SemanticType::vector(floatOf(16), 8);
        const SemanticOperand scalar = newTemp(block, floatOf(16));
        block.append(SemanticInstruction(Op::OP_BITCAST, floatOf(16), scalar,
                     guestX(5, 16)));
        const SemanticOperand vector = newTemp(block, halves);
        block.append(SemanticInstruction(Op::OP_BROADCAST, halves, vector, scalar));
        observeWide(block, bitsOf(block, vector, 128));
        addCase("broadcast half", block, false);
    }

    // F16: AND, OR, XOR, AND_NOT and NOT of 128 bits: temporaries, and
    // the vector registers (the destination is one of the sources)
    static const SemanticOperation::Operation logicOperations[] = {
        Op::OP_AND, Op::OP_OR, Op::OP_XOR, Op::OP_AND_NOT };
    for (uint o = 0; o < 4; o++)
    {
        for (uint p = 0; p < pairsCount; p++)
        {
            for (uint form = 0; form < 2; form++)
            {
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand a = (form == 0) ?
                    concatX(block, pairs[p][0], pairs[p][1]) : loadWide(block, pairs[p][0]);
                const SemanticOperand b = concatX(block, pairs[(p + 3) % pairsCount][0],
                                                  pairs[(p + 3) % pairsCount][1]);
                const SemanticOperand out = newTemp(block, wide);
                block.append(SemanticInstruction(logicOperations[o], wide, out, a, b));
                observeWide(block, out);
                addCase("logic", block, form == 1);
            }
        }
        for (uint p = 0; p < 8; p++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const uint dst = (p * 5 + 3) % 32;
            const uint src = (p * 7 + 1) % 32;
            block.append(SemanticInstruction(logicOperations[o], wide, vectorV(dst),
                         vectorV(dst), vectorV(src)));
            observeWide(block, vectorV(dst));
            addCase("logic vector", block, false);
        }
    }
    for (uint p = 0; p < pairsCount; p++)
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const SemanticOperand a = concatX(block, pairs[p][0], pairs[p][1]);
        const SemanticOperand out = newTemp(block, wide);
        block.append(SemanticInstruction(Op::OP_NOT, wide, out, a));
        observeWide(block, out);
        addCase("not", block, false);
    }
    for (uint p = 0; p < 8; p++)
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const uint dst = (p * 5 + 3) % 32;
        const uint src = (p * 7 + 1) % 32;
        block.append(SemanticInstruction(Op::OP_NOT, wide, vectorV(dst), vectorV(src)));
        observeWide(block, vectorV(dst));
        addCase("not vector", block, false);
    }

    // F17: floats of 16, 32 and 64 bits: moved, loaded and stored as
    // their bits (the integer of the same size)
    static const uint floatWidths[] = { 16, 32, 64 };
    for (uint f = 0; f < 3; f++)
    {
        const uint bits = floatWidths[f];
        for (uint p = 0; p < 2; p++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = newTemp(block, floatOf(bits));
            block.append(SemanticInstruction(Op::OP_BITCAST, floatOf(bits), value,
                         guestX(pairs[(p == 0) ? 0 : 3][0], bits)));
            const SemanticOperand copy = newTemp(block, floatOf(bits));
            block.append(SemanticInstruction(Op::OP_MOVE, floatOf(bits), copy, value));
            observe(block, bitsOf(block, copy, bits), bits);
            addCase("float move", block, false);
        }
        for (uint p = 0; p < pairsCount; p++)
        {
            for (uint form = 0; form < 2; form++)
            {
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand address = (form == 0) ?
                    guestX(pairs[p][0], 64) :
                    guestAddress(GUEST_BASE + 0x100 + 16 * p);
                const SemanticOperand loaded = newTemp(block, floatOf(bits));
                block.append(SemanticInstruction(Op::OP_LOAD, floatOf(bits), loaded,
                             address));
                observe(block, bitsOf(block, loaded, bits), bits);
                addCase("float load", block, true);
            }
        }
        for (uint p = 0; p < pairsCount; p++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = newTemp(block, floatOf(bits));
            block.append(SemanticInstruction(Op::OP_BITCAST, floatOf(bits), value,
                         guestX(pairs[p][1], bits)));
            block.append(SemanticInstruction(Op::OP_STORE, floatOf(bits),
                         SemanticOperand(), guestX(pairs[p][0], 64), value));
            addCase("float store", block, true);
        }
    }

    // F18: 128 bit constants (an immediate is sign extended to 128 bits:
    // its high qword is all ones when it is negative): moved, stored, the
    // operands of the logic, the base of an INSERT (the lanes 0 and 1) and
    // a vector constant; the logic of 64 bit vectors and of a constant
    static const int64 constants[] = { 5, -5, 0x7FFFFFFFFFFFFFFFLL, -1 };
    for (uint c = 0; c < sizeof(constants) / sizeof(constants[0]); c++)
    {
        const int64 value = constants[c];
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand out = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_MOVE, wide, out,
                         SemanticOperand::immediate(value, wide)));
            observeWide(block, out);
            addCase("constant move", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_STORE, wide, SemanticOperand(),
                         guestX(pairs[c][0], 64), SemanticOperand::immediate(value, wide)));
            addCase("constant store", block, true);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_STORE, wide, SemanticOperand(),
                         guestAddress(GUEST_BASE + 0x2C0 + 16 * c),
                         SemanticOperand::immediate(value, wide)));
            addCase("constant store to a constant address", block, false);
        }
        for (uint o = 0; o < 5; o++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand a = concatX(block, pairs[c][0], pairs[c][1]);
            const SemanticOperand out = newTemp(block, wide);
            const SemanticOperand constant = SemanticOperand::immediate(value, wide);
            if (o == 4)
            {
                block.append(SemanticInstruction(Op::OP_NOT, wide, out, constant));
            } else
            {
                const SemanticOperation::Operation operations[] = {
                    Op::OP_AND, Op::OP_OR, Op::OP_XOR, Op::OP_AND_NOT };
                // (the constant is the first operand of the AND_NOT)
                block.append(SemanticInstruction(operations[o], wide, out,
                             (o == 3) ? constant : a, (o == 3) ? a : constant));
            }
            observeWide(block, out);
            addCase("constant logic", block, false);
        }
        {
            // An INSERT into the constant: the lanes 0 and 1 of 64 bits
            for (uint lane = 0; lane < 2; lane++)
            {
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                const SemanticOperand out = insertX(block,
                        SemanticOperand::immediate(value, wide),
                        guestX(pairs[c][1], 64), wide, lane * 64);
                observeWide(block, out);
                addCase("insert into a constant", block, false);
            }
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType lanes = SemanticType::vector(integerType(64), 2);
            const SemanticOperand out = insertX(block,
                    SemanticOperand::immediate(value, lanes),
                    guestX(pairs[c][1], 64), lanes, 1);
            observeWide(block, bitsOf(block, out, 128));
            addCase("insert lane 1 into a constant", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            observe(block, extractX(block, SemanticOperand::immediate(value, wide),
                                    64, 64), 64);
            observe(block, extractX(block, SemanticOperand::immediate(value, wide),
                                    8, 120), 8);
            addCase("extract from a constant", block, false);
        }
    }
    // Lane 0 and the lane 1 of 64 bits from a register, the 128 bit vector
    // of the register, the 64 bit vectors of the logic
    for (uint p = 0; p < pairsCount; p++)
    {
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType lanes = SemanticType::vector(integerType(64), 2);
            const SemanticOperand out = insertX(block,
                    SemanticOperand::immediate(0, lanes), guestX(pairs[p][0], 64),
                    lanes, 0);
            observeWide(block, bitsOf(block, out, 128));
            addCase("insert lane 0 into a zero vector", block, false);
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType halves = SemanticType::vector(integerType(8), 8);
            const SemanticOperation::Operation operations[] = {
                Op::OP_AND, Op::OP_OR, Op::OP_XOR, Op::OP_AND_NOT };
            const SemanticOperand a = newTemp(block, halves);
            block.append(SemanticInstruction(Op::OP_BITCAST, halves, a,
                         guestX(pairs[p][0], 64)));
            const SemanticOperand b = newTemp(block, halves);
            block.append(SemanticInstruction(Op::OP_BITCAST, halves, b,
                         guestX(pairs[(p + 2) % pairsCount][0], 64)));
            const SemanticOperand out = newTemp(block, halves);
            block.append(SemanticInstruction(operations[p % 4], halves, out, a, b));
            observe(block, bitsOf(block, out, 64), 64);
            addCase("logic of 64 bit vectors", block, false);
        }
    }

    // F18: BITWISE_SELECT (BSL, BIT, BIF): (s0 & s1) | (~s0 & s2)
    // of 128 bits (the sources from temporaries, from loads, the vector
    // registers, one of them the destination) and of the vectors of 64 bits
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint form = 0; form < 2; form++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand mask = (form == 0) ?
                concatX(block, pairs[p][0], pairs[p][1]) : loadWide(block, pairs[p][0]);
            const SemanticOperand a = concatX(block, pairs[(p + 1) % pairsCount][0],
                                              pairs[(p + 1) % pairsCount][1]);
            const SemanticOperand b = concatX(block, pairs[(p + 4) % pairsCount][0],
                                              pairs[(p + 4) % pairsCount][1]);
            const SemanticOperand out = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_BITWISE_SELECT, wide, out,
                         mask, a, b));
            observeWide(block, out);
            addCase("bitwise select", block, form == 1);
        }
        {
            // BSL d, n, m: d = (d & n) | (~d & m), the mask is the old d
            const uint dst = (p * 5 + 3) % 32;
            const uint n = (p * 7 + 1) % 32;
            const uint m = (p * 11 + 2) % 32;
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_BITWISE_SELECT, wide,
                         vectorV(dst), vectorV(dst), vectorV(n), vectorV(m)));
            observeWide(block, vectorV(dst));
            addCase("bitwise select vector", block, false);
        }
        {
            // BIT d, n, m: d = (n & m) | (d & ~m), the mask is m (the
            // lifter's OP_BITWISE_SELECT(m, n, d))
            const uint dst = (p * 3 + 5) % 32;
            const uint n = (p * 7 + 9) % 32;
            const uint m = (p * 13 + 4) % 32;
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            block.append(SemanticInstruction(Op::OP_BITWISE_SELECT, wide,
                         vectorV(dst), vectorV(m), vectorV(n), vectorV(dst)));
            observeWide(block, vectorV(dst));
            addCase("bitwise select bit", block, false);
        }
        {
            // A 64 bit vector select (the mask, the two values and the result
            // are the same lanes: 8 bytes)
            const SemanticType bytes = SemanticType::vector(integerType(8), 8);
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand mask = newTemp(block, bytes);
            block.append(SemanticInstruction(Op::OP_BITCAST, bytes, mask,
                         guestX(pairs[p][0], 64)));
            const SemanticOperand a = newTemp(block, bytes);
            block.append(SemanticInstruction(Op::OP_BITCAST, bytes, a,
                         guestX(pairs[(p + 2) % pairsCount][0], 64)));
            const SemanticOperand b = newTemp(block, bytes);
            block.append(SemanticInstruction(Op::OP_BITCAST, bytes, b,
                         guestX(pairs[(p + 5) % pairsCount][0], 64)));
            const SemanticOperand out = newTemp(block, bytes);
            block.append(SemanticInstruction(Op::OP_BITWISE_SELECT, bytes, out,
                         mask, a, b));
            observe(block, bitsOf(block, out, 64), 64);
            addCase("bitwise select of 64 bit vectors", block, false);
        }
    }

    // F19: the minimum and maximum, signed and unsigned, of the
    // vectors of 8, 16 and 32 bit lanes of 64 and 128 bits (pmin/pmax).
    // The operands come from the register pairs (128 bits) or from a
    // register (64 bits, the low qword), through a bit cast to the vector
    // type; the result is cast back and observed
    const uint laneBits[] = { 8, 16, 32 };
    const uint totals[] = { 64, 128 };
    const Op::Operation extremes[] = {
        Op::OP_MINIMUM_SIGNED, Op::OP_MAXIMUM_SIGNED,
        Op::OP_MINIMUM_UNSIGNED, Op::OP_MAXIMUM_UNSIGNED };
    for (uint p = 0; p < pairsCount; p++)
    {
        for (uint l = 0; l < sizeof(laneBits) / sizeof(laneBits[0]); l++)
        {
            for (uint t = 0; t < sizeof(totals) / sizeof(totals[0]); t++)
            {
                for (uint o = 0; o < sizeof(extremes) / sizeof(extremes[0]); o++)
                {
                    const uint bits = totals[t];
                    const uint lanes = bits / laneBits[l];
                    const SemanticType vectorType =
                        SemanticType::vector(integerType(laneBits[l]), lanes);
                    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                    const uint second = (p + 3) % pairsCount;
                    const SemanticOperand firstSource = (bits == 128) ?
                        concatX(block, pairs[p][0], pairs[p][1]) :
                        guestX(pairs[p][0], 64);
                    const SemanticOperand secondSource = (bits == 128) ?
                        concatX(block, pairs[second][0], pairs[second][1]) :
                        guestX(pairs[second][0], 64);
                    const SemanticOperand first = newTemp(block, vectorType);
                    block.append(SemanticInstruction(Op::OP_BITCAST, vectorType,
                                 first, firstSource));
                    const SemanticOperand other = newTemp(block, vectorType);
                    block.append(SemanticInstruction(Op::OP_BITCAST, vectorType,
                                 other, secondSource));
                    const SemanticOperand out = newTemp(block, vectorType);
                    block.append(SemanticInstruction(extremes[o], vectorType,
                                 out, first, other));
                    const SemanticOperand bitsOut = newTemp(block, integerType(bits));
                    block.append(SemanticInstruction(Op::OP_BITCAST, integerType(bits),
                                 bitsOut, out));
                    if (bits == 128)
                        observeWide(block, bitsOut);
                    else
                        observe(block, bitsOut, 64);
                    char name[80];
                    snprintf(name, sizeof(name), "minmax %s %u x %u",
                             (o < 2) ? "signed" : "unsigned", (unsigned)laneBits[l], (unsigned)bits);
                    addCase(name, block, false);
                }
            }
        }
    }
}

} // namespace widecases
