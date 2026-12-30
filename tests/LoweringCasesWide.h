/*
 * LoweringCasesWide.h
 *
 * The synthetic wide table of the lowering tests, backend free: the 128 bit
 * values (in the vector and the integer types), the bit moves and casts of 1 to
 * 64 bits, the concatenations, the loads and stores, the extracts and inserts of
 * the lanes and the bits, the broadcasts, the 128 bit logic, the minimum and
 * maximum of the lanes and the floats moved as their bits. Each entry is one
 * block of the RV64 guest (the registers x0-x31 and the vector registers
 * v0-v31 of 128 bits), built with the builders below, and it is the block that
 * a consumer lowers and runs on its backend.
 *
 * The inputs of an entry are its trials (TRIALS of them): the registers x1-x31
 * and the low and high qwords of v0-v31, and the guest memory of MEMORY_SIZE
 * bytes at GUEST_BASE. The values are drawn from one generator with a fixed
 * seed, in the order of the table: the constants of a block are drawn when the
 * block is built, and the trials of the block are drawn right after it. So a
 * consumer that builds the table gets the same blocks and inputs every time.
 * A trial is regenerated from its seed (makeSample()), so a consumer can run
 * the trials in any order, and the table holds no memory images.
 *
 * The blocks have no guest instruction: the fall through is FALL_THROUGH_ADDRESS.
 * The stores of the observed values go to STORE_ADDRESS (inside the memory).
 * The state layout (where the registers live) is the consumer's: the table does
 * not know the backend.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGCASESWIDE_H
#define __TBA_DISMOUNT_TESTS_LOWERINGCASESWIDE_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"

namespace widecases {

// The trials of each entry (the inputs drawn for it)
const uint TRIALS = 8;

// The guest memory of a trial: MEMORY_SIZE bytes at GUEST_BASE
const uint MEMORY_SIZE = 0x10000;
const uint64 GUEST_BASE = 0x10000000ULL;

// The guest address the observed values are stored to (inside the memory)
const uint64 STORE_ADDRESS = GUEST_BASE + 0x300;

// The address after each block (the fall through)
const uint64 FALL_THROUGH_ADDRESS = 0x80001004ULL;

// The guest architecture of the blocks and of the interpreter: RV64 with 128 bit
// vector registers (VLEN = 128)
ArchitectureDescriptionPtr guestArchitecture();

// The integer type of 'bits' bits
SemanticType integerType(uint bits);
// The guest integer register x<index>, of 'bits' bits
SemanticOperand guestX(uint index, uint bits);
// The guest vector register v<index>, 128 bits
SemanticOperand vectorV(uint index);
// A guest address operand (the address of a load or a store)
SemanticOperand guestAddress(uint64 address);
// The floating point type of 'bits' bits (16, 32 or 64)
SemanticType floatOf(uint bits);

// A temporary of the block of 'type'. The width of each temporary is recorded
// for the consumer (WideCase::m_temporaryWidths)
SemanticOperand newTemp(SemanticBlock& block, const SemanticType& type);

// Append "x10 = zero extend 'value'; x11 = sign extend 'value'" for a value of
// 1, 8, 16, 32 or 64 bits, or the store of a wider value to STORE_ADDRESS
void observe(SemanticBlock& block, const SemanticOperand& value, uint bits);
// Append the store of a 128 bit value to STORE_ADDRESS
void observeWide(SemanticBlock& block, const SemanticOperand& value);
// Append a 128 bit value built from two guest registers (x_a low, x_b high)
SemanticOperand concatX(SemanticBlock& block, uint a, uint b);
// Append a 128 bit value loaded from the address of guest register 'a'
SemanticOperand loadWide(SemanticBlock& block, uint a);
// Append the EXTRACT of a scalar of 'bits' bits at the constant 'position'
SemanticOperand extractX(SemanticBlock& block, const SemanticOperand& source,
                         uint bits, uint64 position);
// Append the INSERT of 'inserted' into 'base' at the constant 'position'
SemanticOperand insertX(SemanticBlock& block, const SemanticOperand& base,
                        const SemanticOperand& inserted, const SemanticType& type,
                        uint64 position);
// Append the bit cast of 'value' to an integer of 'bits' bits
SemanticOperand bitsOf(SemanticBlock& block, const SemanticOperand& value, uint bits);

// The inputs of one trial: x1-x31 (x0 is zero), the low and high qwords of
// v0-v31, and the seed of the memory image (see WideCaseTable::fillMemory())
struct WideSample {
    WideSample() : m_memorySeed(0)
    {
        for (uint i = 0; i < 32; i++)
            m_x[i] = m_vector[i][0] = m_vector[i][1] = 0;
    }
    uint64 m_x[32];
    uint64 m_vector[32][2];
    uint64 m_memorySeed;
};

// One entry of the table: a block, its name for the messages, and its inputs
struct WideCase {
    WideCase(const char* name, const SemanticBlock& block, bool isPointers,
             const cArray<uint>& temporaryWidths, uint firstTrial) :
        m_name(name), m_block(block), m_isPointers(isPointers),
        m_temporaryWidths(temporaryWidths), m_firstTrial(firstTrial) {}
    // The name of the entry (a literal, with the width where it varies)
    cString m_name;
    // The block: one entry, its fall through is FALL_THROUGH_ADDRESS
    SemanticBlock m_block;
    // The trials point into the guest memory (the base registers of the loads and
    // stores are addresses of the memory)
    bool m_isPointers;
    // The width in bits of each temporary of the block, by its index (the
    // consumer checks that a store leaves the bits above a temporary alone)
    cArray<uint> m_temporaryWidths;
    // The index of the first trial of the entry in the table
    uint m_firstTrial;
};

class WideCaseTable {
public:
    // Build every entry and draw its trials (in table order)
    WideCaseTable();

    // The entries, in the order of the table, and their number
    const cList<WideCase>& getCases() const { return m_cases; }
    uint getCount() const { return m_count; }

    // The inputs of trial 'trial' (0 to TRIALS - 1) of an entry. Regenerated
    // from the seed of the trial, so the same inputs come back every time
    void makeSample(const WideCase& entry, uint trial, WideSample& sample) const;

    // The memory image of a sample: 'size' bytes (MEMORY_SIZE) at the guest base
    static void fillMemory(const WideSample& sample, uint8* bytes, uint size);

private:
    void addCase(const char* name, SemanticBlock& block, bool isPointers);
    void addPositiveCases();
    uint64 nextValue(bool isPointer);

    cList<WideCase> m_cases;
    // The number of entries
    uint m_count;
    // The seed of each trial (the generator state before its inputs)
    cArray<uint64> m_trialSeeds;
    // The generator (xorshift64) of the table
    uint64 m_random;
};

} // namespace widecases

#endif // __TBA_DISMOUNT_TESTS_LOWERINGCASESWIDE_H
