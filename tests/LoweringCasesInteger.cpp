/*
 * LoweringCasesInteger.cpp
 *
 * The synthetic integer table, see LoweringCasesInteger.h. The table is built in
 * a fixed order (divisions, bit operations, high products, minimum and maximum,
 * saturating lanes, add with carry, subtract with borrow), and each entry draws
 * its samples in the order: the edge samples (every pair, every carry), then the
 * random samples (the two sources, the carry, then the random bits above the
 * width of each source).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringCasesInteger.h"

namespace integercases {

namespace {

// The seed of the generator (xorshift64)
const uint64 SEED = 0x9E3779B97F4A7C15ULL;

// The random samples of each entry
const uint RANDOM_SAMPLES = 16;

// The widths of the table
const uint WIDTHS[] = { 8, 16, 32, 64 };
const uint NARROW_WIDTHS[] = { 8, 16, 32 };
const uint HIGH_WIDTHS[] = { 16, 32, 64 };

} // namespace

IntegerCaseTable::IntegerCaseTable() : m_random(SEED)
{
    addDivisions();
    addBitOperations();
    addHighSignedUnsigned();
    addMinimumMaximum();
    addSaturate();
    addCarryChains();
}

uint64 IntegerCaseTable::nextRandom()
{
    m_random ^= m_random << 13;
    m_random ^= m_random >> 7;
    m_random ^= m_random << 17;
    return m_random;
}

uint64 IntegerCaseTable::widthMask(uint bits)
{
    return (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

void IntegerCaseTable::edgeValues(uint bits, uint64* values, uint& count)
{
    const uint64 mask = widthMask(bits);
    const uint64 minimum = (uint64)1 << (bits - 1);
    const uint64 maximum = minimum - 1;
    const uint64 edges[] = {
        0, 1, 2, 3, 7, mask, mask - 1, minimum, minimum + 1, maximum,
        maximum - 1, 0x5555555555555555ULL & mask, 0xAAAAAAAAAAAAAAAAULL & mask,
        (minimum >> 1) | 1, 0x0F0F0F0F0F0F0F0FULL & mask
    };
    count = sizeof(edges) / sizeof(edges[0]);
    for (uint i = 0; i < count; i++)
        values[i] = edges[i] & mask;
}

// Add an entry and its samples. The edge samples come first (every pair of the
// edge values for a binary entry, the first edge for a unary one, and every carry
// of a register carry), then the random samples. Each sample draws its random
// bits in the order: the two sources, the carry (carry entries only), then the
// bits above the width of each source
void IntegerCaseTable::addEntry(IntegerCase entry)
{
    entry.m_firstSample = m_samples.getSize();
    uint64 edges[32];
    uint count = 0;
    edgeValues(entry.m_bits, edges, count);
    const uint64 mask = widthMask(entry.m_bits);
    const uint carries = (entry.m_carry == CARRY_REGISTER) ? 2 : 1;
    for (uint i = 0; i < count; i++)
    {
        for (uint j = 0; j < (entry.m_isBinary ? count : 1); j++)
        {
            for (uint c = 0; c < carries; c++)
            {
                IntegerSample sample;
                sample.m_sources[0] = edges[i];
                sample.m_sources[1] = edges[j];
                sample.m_carry = (entry.m_carry == CARRY_REGISTER) ? c :
                                 (entry.m_carry == CARRY_CONSTANT) ? entry.m_constantCarry : 0;
                // The random bits above the width (none for 64 bits)
                for (uint s = 0; (entry.m_bits != 64) && (s < 2); s++)
                    sample.m_sources[s] |= nextRandom() & ~mask;
                m_samples.append(sample);
            }
        }
    }
    for (uint r = 0; r < RANDOM_SAMPLES; r++)
    {
        IntegerSample sample;
        sample.m_sources[0] = nextRandom();
        sample.m_sources[1] = nextRandom();
        if (entry.m_carry != CARRY_NONE)
            sample.m_carry = nextRandom() & 1;
        for (uint s = 0; (entry.m_bits != 64) && (s < 2); s++)
            sample.m_sources[s] |= nextRandom() & ~mask;
        m_samples.append(sample);
    }
    entry.m_sampleCount = m_samples.getSize() - entry.m_firstSample;
    m_cases.append(entry);
}

void IntegerCaseTable::addDivisions()
{
    static const struct {
        SemanticOperation::Operation m_operation;
        const char* m_name;
    } operations[] = {
        { SemanticOperation::OP_DIVIDE_UNSIGNED, "divide_unsigned" },
        { SemanticOperation::OP_DIVIDE_SIGNED, "divide_signed" },
        { SemanticOperation::OP_REMAINDER_UNSIGNED, "remainder_unsigned" },
        { SemanticOperation::OP_REMAINDER_SIGNED, "remainder_signed" }
    };
    static const SemanticOperation::Behavior behaviors[] = {
        SemanticOperation::BEHAVIOR_DIVIDE_FAULT,
        SemanticOperation::BEHAVIOR_DIVIDE_ZERO,
        SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES
    };
    for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
    {
        for (uint b = 0; b < sizeof(behaviors) / sizeof(behaviors[0]); b++)
        {
            for (uint w = 0; w < sizeof(WIDTHS) / sizeof(WIDTHS[0]); w++)
            {
                IntegerCase entry;
                entry.m_name = operations[o].m_name;
                entry.m_operation = operations[o].m_operation;
                entry.m_bits = WIDTHS[w];
                entry.m_behavior = behaviors[b];
                entry.m_isBinary = true;
                addEntry(entry);
            }
        }
    }
}

void IntegerCaseTable::addBitOperations()
{
    // The unary bit operations, every width (all of them at least 8 bits)
    static const struct {
        SemanticOperation::Operation m_operation;
        const char* m_name;
        uint m_minimum;
    } operations[] = {
        { SemanticOperation::OP_POPULATION_COUNT, "population_count", 8 },
        { SemanticOperation::OP_COUNT_LEADING_ZEROS, "count_leading_zeros", 8 },
        { SemanticOperation::OP_COUNT_TRAILING_ZEROS, "count_trailing_zeros", 8 },
        { SemanticOperation::OP_BYTE_SWAP, "byte_swap", 8 },
        { SemanticOperation::OP_BIT_REVERSE, "bit_reverse", 8 }
    };
    for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
    {
        for (uint w = 0; w < sizeof(WIDTHS) / sizeof(WIDTHS[0]); w++)
        {
            if (WIDTHS[w] < operations[o].m_minimum)
                continue;
            IntegerCase entry;
            entry.m_name = operations[o].m_name;
            entry.m_operation = operations[o].m_operation;
            entry.m_bits = WIDTHS[w];
            entry.m_isBinary = false;
            addEntry(entry);
        }
    }
}

void IntegerCaseTable::addHighSignedUnsigned()
{
    for (uint w = 0; w < sizeof(HIGH_WIDTHS) / sizeof(HIGH_WIDTHS[0]); w++)
    {
        IntegerCase entry;
        entry.m_name = "multiply_high_signed_unsigned";
        entry.m_operation = SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED;
        entry.m_bits = HIGH_WIDTHS[w];
        entry.m_isBinary = true;
        addEntry(entry);
    }
}

void IntegerCaseTable::addMinimumMaximum()
{
    static const struct {
        SemanticOperation::Operation m_operation;
        const char* m_name;
    } operations[] = {
        { SemanticOperation::OP_MINIMUM_SIGNED, "minimum_signed" },
        { SemanticOperation::OP_MAXIMUM_SIGNED, "maximum_signed" },
        { SemanticOperation::OP_MINIMUM_UNSIGNED, "minimum_unsigned" },
        { SemanticOperation::OP_MAXIMUM_UNSIGNED, "maximum_unsigned" }
    };
    for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
    {
        for (uint w = 0; w < sizeof(WIDTHS) / sizeof(WIDTHS[0]); w++)
        {
            IntegerCase entry;
            entry.m_name = operations[o].m_name;
            entry.m_operation = operations[o].m_operation;
            entry.m_bits = WIDTHS[w];
            entry.m_isBinary = true;
            addEntry(entry);
        }
    }
}

void IntegerCaseTable::addSaturate()
{
    static const struct {
        SemanticOperation::Operation m_operation;
        const char* m_name;
    } operations[] = {
        { SemanticOperation::OP_ADD_SATURATE_SIGNED, "add_saturate_signed" },
        { SemanticOperation::OP_ADD_SATURATE_UNSIGNED, "add_saturate_unsigned" },
        { SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED, "subtract_saturate_signed" },
        { SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED, "subtract_saturate_unsigned" }
    };
    // The 64 bit lanes first, then the narrow lanes (8, 16 and 32 bits) of the SIMD lifts
    for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
    {
        IntegerCase entry;
        entry.m_name = operations[o].m_name;
        entry.m_operation = operations[o].m_operation;
        entry.m_bits = 64;
        entry.m_isBinary = true;
        addEntry(entry);
    }
    for (uint w = 0; w < sizeof(NARROW_WIDTHS) / sizeof(NARROW_WIDTHS[0]); w++)
    {
        for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
        {
            IntegerCase entry;
            entry.m_name = operations[o].m_name;
            entry.m_operation = operations[o].m_operation;
            entry.m_bits = NARROW_WIDTHS[w];
            entry.m_isBinary = true;
            addEntry(entry);
        }
    }
}

// OP_ADD_CARRY and OP_SUBTRACT_BORROW in every width: the carry in a register
// (CARRY_REGISTER, swept over 0 and 1), and as the constants 0 and 1
void IntegerCaseTable::addCarryChains()
{
    static const struct {
        SemanticOperation::Operation m_operation;
        const char* m_names[3];
    } chains[] = {
        { SemanticOperation::OP_ADD_CARRY,
          { "add_carry", "add_carry_constant_0", "add_carry_constant_1" } },
        { SemanticOperation::OP_SUBTRACT_BORROW,
          { "subtract_borrow", "subtract_borrow_constant_0", "subtract_borrow_constant_1" } }
    };
    for (uint c = 0; c < sizeof(chains) / sizeof(chains[0]); c++)
    {
        for (uint w = 0; w < sizeof(WIDTHS) / sizeof(WIDTHS[0]); w++)
        {
            for (uint mode = 0; mode < 3; mode++)
            {
                IntegerCase entry;
                entry.m_name = chains[c].m_names[mode];
                entry.m_operation = chains[c].m_operation;
                entry.m_bits = WIDTHS[w];
                entry.m_isBinary = true;
                if (mode == 0)
                    entry.m_carry = CARRY_REGISTER;
                else
                {
                    entry.m_carry = CARRY_CONSTANT;
                    entry.m_constantCarry = mode - 1;
                }
                addEntry(entry);
            }
        }
    }
}

void IntegerCaseTable::buildBlock(const IntegerCase& entry, SemanticBlock& block)
{
    const SemanticType type = SemanticType::integer(entry.m_bits);
    const SemanticOperand x1 = SemanticOperand::registerOperand(SRC0, type);
    const SemanticOperand x2 = SemanticOperand::registerOperand(SRC1, type);
    const SemanticOperand x3 = SemanticOperand::registerOperand(DEST, type);
    block.beginGuestInstruction(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, ROW_ADDRESS), 4);
    if (entry.m_carry == CARRY_NONE)
    {
        SemanticInstruction instruction = entry.m_isBinary ?
            SemanticInstruction(entry.m_operation, type, x3, x1, x2) :
            SemanticInstruction(entry.m_operation, type, x3, x1);
        instruction.setBehavior(entry.m_behavior);
        block.append(instruction);
    } else
    {
        const SemanticType boolean = SemanticType::integer(1);
        const SemanticOperand carry = (entry.m_carry == CARRY_REGISTER) ?
            SemanticOperand::registerOperand(CARRY, boolean) :
            SemanticOperand::immediate(entry.m_constantCarry, boolean);
        block.append(SemanticInstruction(entry.m_operation, type, x3, x1, x2, carry));
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, ROW_ADDRESS + 4));
}

uint IntegerCaseTable::getInputs(const IntegerCase& entry, const IntegerSample& sample,
                                 loweringdiff::PreparedInput* inputs)
{
    uint count = 0;
    inputs[count].m_guest = SRC0;
    inputs[count].m_value = sample.m_sources[0];
    count++;
    if (entry.m_isBinary)
    {
        inputs[count].m_guest = SRC1;
        inputs[count].m_value = sample.m_sources[1];
        count++;
    }
    inputs[count].m_guest = CARRY;
    inputs[count].m_value = sample.m_carry & 1;
    count++;
    return count;
}

void IntegerCaseTable::describe(const IntegerCase& entry, char* text, uint size)
{
    // The behaviours of a division: fault is the default, the others are named
    const bool isDivision =
        (entry.m_operation == SemanticOperation::OP_DIVIDE_UNSIGNED) ||
        (entry.m_operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
        (entry.m_operation == SemanticOperation::OP_REMAINDER_UNSIGNED) ||
        (entry.m_operation == SemanticOperation::OP_REMAINDER_SIGNED);
    const char* behavior = "";
    if (entry.m_behavior == SemanticOperation::BEHAVIOR_DIVIDE_ZERO)
        behavior = " zero";
    else if (entry.m_behavior == SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES)
        behavior = " all ones";
    else if (isDivision)
        behavior = " fault";
    const char* carry = "";
    if (entry.m_carry == CARRY_REGISTER)
        carry = " register carry";
    else if (entry.m_carry == CARRY_CONSTANT)
        carry = (entry.m_constantCarry == 0) ? " constant carry 0" : " constant carry 1";
    snprintf(text, size, "%s<%u bits>%s%s", entry.m_name, entry.m_bits, behavior, carry);
}

} // namespace integercases
