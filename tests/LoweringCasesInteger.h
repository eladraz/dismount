/*
 * LoweringCasesInteger.h
 *
 * The synthetic integer table of the lowering tests, backend free. Every entry
 * is one operation of one width and behaviour (the divisions and remainders with
 * their behaviours of a division by zero, the leading and trailing zero counts,
 * the population count, the byte swap, the bit reversal, the signed by unsigned
 * high product, the minimum and maximum, the saturating lanes, the add with
 * carry and the subtract with borrow with the carry in a register or as the
 * constants 0 and 1), built as a SemanticBlock of one instruction.
 *
 * The samples of an entry are its inputs: the edge values of the width (0, 1, 2,
 * 3, 7, the extremes and their neighbours, in every pair for the binary
 * operations and with every carry), then random values with random bits above
 * the width (the lowering must read only the operand width). The random numbers
 * come from one generator with a fixed seed, drawn in the order of the table when
 * the table is built, so every consumer that builds the table gets the same
 * inputs. A consumer runs each entry on its own backend and compares the result
 * with the interpreter (loweringdiff::interpretPrepared, or runPreparedCase).
 *
 * The guest registers of the blocks are the AMD64 numbering: the two sources
 * SRC0 and SRC1, the destination DEST and the carry CARRY (a boolean). The
 * blocks run at ROW_ADDRESS and fall through to the next address.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGCASESINTEGER_H
#define __TBA_DISMOUNT_TESTS_LOWERINGCASESINTEGER_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "LoweringDifferential.h"

namespace integercases {

// The guest registers of the blocks (AMD64 numbering)
const uint SRC0 = ia32dis::AMD64_REG_RSI;
const uint SRC1 = ia32dis::AMD64_REG_RDI;
const uint DEST = ia32dis::AMD64_REG_R8;
const uint CARRY = ia32dis::AMD64_REG_R9;

// The guest address of the blocks (the fall through is 4 bytes after it)
const uint64 ROW_ADDRESS = 0x80001000ULL;

// The carry of an entry: none, the register CARRY, or the constant of the entry
enum CarryMode { CARRY_NONE, CARRY_REGISTER, CARRY_CONSTANT };

// One entry of the table: an operation of one width and behaviour
struct IntegerCase {
    IntegerCase() : m_name(NULL), m_operation(SemanticOperation::OP_NOP), m_bits(0),
                    m_behavior(SemanticOperation::BEHAVIOR_DEFAULT), m_isBinary(false),
                    m_carry(CARRY_NONE), m_constantCarry(0), m_firstSample(0),
                    m_sampleCount(0) {}
    // The name of the operation (without the width), a literal
    const char* m_name;
    SemanticOperation::Operation m_operation;
    uint m_bits;
    SemanticOperation::Behavior m_behavior;
    // The block has two sources (SRC1 is read)
    bool m_isBinary;
    CarryMode m_carry;
    // The constant carry of CARRY_CONSTANT (0 or 1)
    uint m_constantCarry;
    // The first sample of the entry in the table, and their number
    uint m_firstSample;
    uint m_sampleCount;
};

// The inputs of one run of an entry: the two sources (with the random bits above
// the width) and the carry (0 or 1; only the CARRY_REGISTER entries read it)
struct IntegerSample {
    IntegerSample() : m_carry(0) { m_sources[0] = m_sources[1] = 0; }
    uint64 m_sources[2];
    uint64 m_carry;
};

class IntegerCaseTable {
public:
    // Build every entry and its samples (the generator is drawn in table order)
    IntegerCaseTable();

    // The entries, in the order of the table
    uint getCount() const { return m_cases.getSize(); }
    const IntegerCase& getCase(uint index) const { return m_cases[index]; }

    // The sample 'index' of an entry (0 to m_sampleCount - 1)
    const IntegerSample& getSample(const IntegerCase& entry, uint index) const
    {
        return m_samples[entry.m_firstSample + index];
    }

    // The next value of the generator, after the table (the rows that follow the
    // table draw their inputs from it)
    uint64 nextRandom();

    // Build the one-instruction block of an entry (guest registers as above)
    static void buildBlock(const IntegerCase& entry, SemanticBlock& block);

    // The register inputs of a sample: SRC0, SRC1 when the entry is binary, and
    // CARRY. Return their number (at most 3)
    static uint getInputs(const IntegerCase& entry, const IntegerSample& sample,
                          loweringdiff::PreparedInput* inputs);

    // The name of an entry for the messages, e.g. "divide_unsigned<32 bits> fault"
    static void describe(const IntegerCase& entry, char* text, uint size);

    // The edge values of a width (15 values, masked to the width)
    static void edgeValues(uint bits, uint64* values, uint& count);

    // The mask of a width
    static uint64 widthMask(uint bits);

private:
    void addEntry(IntegerCase entry);
    void addDivisions();
    void addBitOperations();
    void addHighSignedUnsigned();
    void addMinimumMaximum();
    void addSaturate();
    void addCarryChains();

    cArray<IntegerCase> m_cases;
    cArray<IntegerSample> m_samples;
    uint64 m_random;
};

} // namespace integercases

#endif // __TBA_DISMOUNT_TESTS_LOWERINGCASESINTEGER_H
