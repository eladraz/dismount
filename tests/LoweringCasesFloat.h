/*
 * LoweringCasesFloat.h
 *
 * The synthetic floating point table of the lowering tests, backend free. The
 * table has five parts, each printed and counted on its own by the test that
 * runs it:
 *   - float: the scalar arithmetic (add, subtract, multiply, divide, square root,
 *     negate, absolute value) in their forms, the compares (every float condition,
 *     the constant conditions, the signaling and the quiet compare) with their
 *     boolean and the select of the compare, and the select of a constant and
 *     of a half precision value;
 *   - convert: the integer to float and float to integer conversions (every
 *     behavior, every rounding mode, the fixed point counts), the float to float
 *     conversions (f32 and f64, the rounded narrowing), and the ucvtf of an A64
 *     word (the one entry of the A64 guest);
 *   - classify: the fclass mask of f32 and f64;
 *   - round: the round to an integral value in every rounding mode;
 *   - fused: the fused multiply-add in its four forms, every rounding mode.
 *
 * Each entry is one operation of one width (or form), built as a SemanticBlock of
 * one instruction (buildBlock) and run on the samples of the entry: the edge
 * inputs (the pairs, the triples or the single values of the edge sets), then
 * random inputs. The random numbers come from one generator with a fixed seed,
 * drawn in the order of the table when the table is built, so every consumer
 * that builds the table gets the same inputs. The expected results are the
 * interpreter's (the consumer runs the block on its backend and compares it with
 * the SemanticInterpreter; the consumer chooses the oracle block).
 *
 * The guest of the entries is RISC-V RV64 (f0 to f31 and x0 to x31), except the
 * ucvtf entries, whose guest is A64 (guestOf tells which). The registers are the
 * RISC-V numbering: the sources F_IN_A, F_IN_B and F_IN_C, the results F_OUT and
 * F_SELECT, the integer register X_RESULT (the boolean or the integer result) and
 * X_IN (the integer source of the integer conversions).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGCASESFLOAT_H
#define __TBA_DISMOUNT_TESTS_LOWERINGCASESFLOAT_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticOperand.h"
#include "LoweringDifferential.h"

namespace floatcases {

// The registers of the blocks (RISC-V numbering, as the guest of the entries)
const uint F_IN_A = 1;
const uint F_IN_B = 2;
const uint F_IN_C = 3;
const uint F_OUT = 10;
const uint F_SELECT = 11;
const uint X_RESULT = 10;
const uint X_IN = 1;

// The random samples of each entry, after the edge samples
const uint RANDOM_TRIALS = 200;

// The parts of the table, in the order of the table (and of the printed lines)
enum Part { PART_FLOAT, PART_CONVERT, PART_CLASSIFY, PART_ROUND, PART_FUSED, PART_COUNT };

// The kind of an entry: the block it builds (see buildBlock)
enum Kind {
    KIND_ARITHMETIC,
    KIND_COMPARE,
    KIND_SELECT_CONSTANT,
    KIND_SELECT_HALF,
    KIND_INTEGER_TO_FLOAT,
    KIND_FLOAT_TO_INTEGER,
    KIND_FLOAT_CONVERT,
    KIND_FLOAT_CONVERT_ROUNDED,
    KIND_CLASSIFY,
    KIND_ROUND,
    KIND_FUSED,
    KIND_ARM64_UCVTF
};

// One result register of an entry, compared with the interpreter. An integer
// result is compared whole (64 bits); a float result of 'bits' bits is compared
// with the NaN rule of its entry unless 'exact'
struct FloatOutput {
    FloatOutput() : m_guest(0), m_isInteger(false), m_bits(0), m_exact(false) {}
    uint m_guest;
    bool m_isInteger;
    uint m_bits;
    bool m_exact;
};

// One entry of the table
struct FloatCase {
    FloatCase() : m_part(PART_FLOAT), m_kind(KIND_ARITHMETIC), m_name(NULL),
                  m_bits(0), m_form(0), m_operation(SemanticOperation::OP_NOP),
                  m_condition(SemanticOperation::COND_ALWAYS),
                  m_behavior(SemanticOperation::BEHAVIOR_DEFAULT),
                  m_rounding(SemanticOperation::ROUND_DYNAMIC), m_isSigned(false),
                  m_sourceBits(0), m_fraction(0), m_inputInteger(false), m_inputBits(0),
                  m_inputCount(0), m_outputCount(0), m_firstSample(0), m_sampleCount(0),
                  m_cancelSample(NONE) {}
    // The sentinel of m_cancelSample: the entry has no cancellation sample
    static const uint NONE = 0xFFFFFFFF;

    Part m_part;
    Kind m_kind;
    // The name of the entry for the messages, a literal
    const char* m_name;
    // The width of the entry (of the float operands, of the result for a
    // conversion to the float of 'bits'; 16 for the half precision select)
    uint m_bits;
    // The form of the block (see the builders in LoweringCasesFloat.cpp)
    uint m_form;
    SemanticOperation::Operation m_operation;
    SemanticOperation::Condition m_condition;
    SemanticOperation::Behavior m_behavior;
    SemanticOperation::RoundingMode m_rounding;
    // The float to integer conversion is signed
    bool m_isSigned;
    // The width of the float source of a float to integer conversion, or the
    // float width of the source of a float conversion
    uint m_sourceBits;
    // The fixed point count of a conversion (0: none)
    uint m_fraction;
    // The source of the entry is an integer in X_IN of 'm_inputBits' bits, or a
    // float in F_IN_A of m_inputBits bits
    bool m_inputInteger;
    uint m_inputBits;
    // The register inputs of a sample: 1 (F_IN_A or X_IN), 2 (F_IN_B too) or 3
    // (F_IN_C too, the fused multiply-add)
    uint m_inputCount;
    // The result registers compared (the first is the main result)
    uint m_outputCount;
    FloatOutput m_outputs[2];
    // The first sample of the entry in the table, and their number
    uint m_firstSample;
    uint m_sampleCount;
    // The sample of the cancellation triple of a fused entry (NONE otherwise)
    uint m_cancelSample;
};

// The inputs of one sample: the two or three sources (the bit patterns of the
// width of the source; the random bits above the width of an input are masked
// off). The sources of an integer input are in m_values[0]
struct FloatSample {
    FloatSample() { m_values[0] = m_values[1] = m_values[2] = 0; }
    uint64 m_values[3];
};

class FloatCaseTable {
public:
    // Build every entry and its samples, in the order of the parts
    FloatCaseTable();

    // The entries, in the order of the table (the parts are contiguous)
    uint getCount() const { return m_cases.getSize(); }
    const FloatCase& getCase(uint index) const { return m_cases[index]; }

    // The sample 'index' of an entry (0 to m_sampleCount - 1)
    const FloatSample& getSample(const FloatCase& entry, uint index) const
    {
        return m_samples[entry.m_firstSample + index];
    }

    // Build the one-instruction block of an entry (not legalized, the guest of
    // guestOf). The consumer legalizes a copy for its target
    static void buildBlock(const FloatCase& entry, SemanticBlock& block);

    // The guest architecture of an entry (RISC-V RV64, or A64 for the ucvtf)
    static ArchitectureDescriptionPtr guestOf(const FloatCase& entry);

    // The register inputs of a sample (the guest registers and their 64 bit
    // values, the random bits above the width masked off). Return their number
    static uint getInputs(const FloatCase& entry, const FloatSample& sample,
                          loweringdiff::PreparedInput* inputs);

private:
    void addFloatPart();
    void addConvertPart();
    void addClassifyPart();
    void addRoundPart();
    void addFusedPart();
    // Sample an entry (by its sampling scheme) and append it to the table
    void addPairSamples(FloatCase& entry, const uint64* edges, uint edgeCount, uint64 mask);
    void addTripleSamples(FloatCase& entry, const uint64* edges, uint edgeCount,
                          uint64 mask);
    void addConvertSamples(FloatCase& entry, const uint64* edges, uint edgeCount,
                           uint64 mask);
    void addEntry(FloatCase& entry);
    uint64 nextRandom();

    cArray<FloatCase> m_cases;
    cArray<FloatSample> m_samples;
    uint64 m_random;
};

// The blocks of the entries (one instruction each). They are the builders of the
// tests that use the table directly (the legalizer and the lowering tests)
SemanticType floatType(uint bits);
SemanticOperand floatRegister(uint index, uint bits);
SemanticOperand floatConstant(uint bits);
SemanticOperand integerRegister(uint index, uint bits);
SemanticOperand fractionOperand(uint fraction);
SemanticBlock arithmeticBlock(SemanticOperation::Operation operation, uint bits, uint form);
SemanticBlock compareBlock(SemanticOperation::Condition condition,
                           SemanticOperation::Behavior behavior, uint bits, uint form);
SemanticBlock constantSelectBlock(bool isTrue, uint bits);
SemanticBlock typedSelectBlock(const SemanticType& type);
SemanticBlock integerToFloatBlock(bool isSigned, uint sourceBits, uint bits,
                                  uint fraction = 0,
                                  SemanticOperation::RoundingMode mode =
                                        SemanticOperation::ROUND_DYNAMIC);
SemanticBlock floatToIntegerBlock(bool isSigned, SemanticOperation::Behavior behavior,
                                  uint sourceBits, uint bits, uint fraction = 0,
                                  SemanticOperation::RoundingMode mode =
                                        SemanticOperation::ROUND_TOWARD_ZERO);
SemanticBlock classifyBlock(uint bits);
SemanticBlock floatConvertBlock(uint sourceBits, uint bits);
SemanticBlock floatRoundBlock(SemanticOperation::RoundingMode mode, uint bits);
SemanticBlock fusedBlock(uint form, uint bits, SemanticOperation::RoundingMode rounding);

// The A64 word of the ucvtf entry (d0 from x9, 53 fraction bits) and its address
extern const uint32 ARM64_UCVTF_WORD;
extern const uint64 ARM64_PC;

// Decode and lift an A64 word into 'block' with the guest 'architecture'
bool liftArm64Word(uint32 word, const ArchitectureDescriptionPtr& architecture,
                   SemanticBlock& block);

// The constants of the tables (the behaviors, operations, conditions and modes
// of each part, in the order of the table)
extern const SemanticOperation::Behavior gConvertBehaviors[3];
extern const uint CONVERT_BEHAVIORS_COUNT;
extern const SemanticOperation::Operation gArithmetic[7];
extern const uint ARITHMETIC_COUNT;
extern const SemanticOperation::Condition gFloatConditions[11];
extern const uint CONDITIONS_COUNT;
extern const SemanticOperation::RoundingMode gRoundModes[6];
extern const uint ROUND_MODES_COUNT;

} // namespace floatcases

#endif // __TBA_DISMOUNT_TESTS_LOWERINGCASESFLOAT_H
