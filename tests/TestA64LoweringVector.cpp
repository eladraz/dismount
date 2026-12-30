/*
 * TestA64LoweringVector.cpp
 *
 * Tests of the vector group of the A64 lowering (A64LoweringVector.cpp), for
 * 2 x f64 and 4 x f32, the 64 bit 2 x f32 of the arithmetic and the precision
 * conversions, and the integer lanes of the select: the coverage predicate swept
 * over the operations and the types; the exact words of the arithmetic, the
 * negation, the integer to float conversions (with the fixed point count), the
 * precision conversions and the float to integer conversions, with their static
 * rounding brackets (the words are assembled by the text assembler, which is the
 * oracle); the lane results of every condition of the compare over every
 * combination of the lane relations, of the select over every mask, of the
 * conversions over the rounding modes and the NaN and out of range lanes. The lane results are
 * computed by the lowered code itself: the words are lifted by the A64 lifter
 * and interpreted (the lift-back backend), and each result is checked against an
 * independent table written here from the conditions and the modes. The
 * refusals and a register scan of every word close the file.
 *
 * The temporaries of the blocks are at 0x300 + 16 * index; the state is x28, the
 * memory base x27.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"

// The predicate of the group (A64LoweringVector.cpp; the private header is not
// visible from the tests)
namespace a64lowering {
bool isSupportedVector(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class VectorRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The state of a run (the lift-back maps it at its own address): the buffer, and the
// bytes cleared before a run (the temporaries and the exit slots are below them)
const uint STATE_WORDS = loweringdiff::STATE_BUFFER_SIZE / 8;
const uint STATE_CLEAR_BYTES = 0x1000;
uint64 gState[STATE_WORDS];

// The temporary of the block at index (its offset in the state)
uint temporaryOffset(uint index)
{
    return VectorRegisterMap().getTemporaryOffset(index);
}

// The word the text assembler gives for one line at an address
uint32 assembled(const char* text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), cString(text), address, 0, word, size);
    return word;
}

// The word of the fall-through jump before its reference is resolved (a branch to its own address)
uint32 placeholderBranch(uint64 address)
{
    char text[40];
    snprintf(text, sizeof(text), "b 0x%llx", (unsigned long long)address);
    return assembled(text, address);
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// Start the guest instruction of the block (the fall-through is to 0x1004)
SemanticBlock newBlock()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The text the stream disassembler prints for one word
cString disassemble(uint32 word, uint64 address)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, ArmFeatureSet::all());
    OpcodePtr opcode = disassembler.next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
    return formatted->string();
}

// True when the token (length chars at text) equals word
bool isToken(const char* text, uint length, const char* word)
{
    uint i = 0;
    for (; word[i] != 0; i++)
    {
        if ((i >= length) || (text[i] != word[i]))
            return false;
    }
    return i == length;
}

// Check one token of the disassembly: x9..x17, the state and the base, and v0..v7 and
// v16..v31 (the w, s, d, q, h and b names are the same registers)
void checkToken(const char* text, uint length, uint state, uint base,
                uint& registers, uint& disallowed)
{
    if (isToken(text, length, "sp") || isToken(text, length, "wsp") ||
        isToken(text, length, "lr") || isToken(text, length, "fp"))
    {
        registers++;
        disallowed++;
        return;
    }
    if ((length < 2) || (text[0] == 0))
        return;
    const char kind = text[0];
    if (kind != 'x' && kind != 'w' && kind != 'v' && kind != 'q' && kind != 'd' &&
        kind != 's' && kind != 'h' && kind != 'b')
        return;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return;
        number = number * 10 + (uint)(text[i] - '0');
    }
    registers++;
    bool allowed = false;
    if ((kind == 'x') || (kind == 'w'))
        allowed = ((number >= 9) && (number <= 17)) || (number == state) || (number == base);
    else
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    if (!allowed)
        disallowed++;
}

// The register tokens of the disassembly of one word. The zero register is an allowed name
void scanWord(uint32 word, uint64 address, uint state, uint base,
              uint& registers, uint& disallowed)
{
    const cString text = disassemble(word, address);
    const cSArray<char> ascii = text.getASCIIstring();
    const char* p = ascii.getBuffer();
    const char* token = p;
    uint length = 0;
    for (;; p++)
    {
        const char c = *p;
        const bool isWordChar = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
                                ((c >= '0') && (c <= '9')) || (c == '_');
        if (isWordChar)
        {
            length++;
            continue;
        }
        if (length != 0)
            checkToken(token, length, state, base, registers, disallowed);
        length = 0;
        token = p + 1;
        if (c == 0)
            break;
    }
}

// The lane of a value of 'bits' (8, 16, 32 or 64): little endian in the buffer
void putLane(uint8* buffer, uint lane, uint bits, uint64 value)
{
    for (uint i = 0; i < bits / 8; i++)
        buffer[lane * (bits / 8) + i] = (uint8)(value >> (8 * i));
}

uint64 getLane(const uint8* buffer, uint lane, uint bits)
{
    uint64 value = 0;
    for (uint i = 0; i < bits / 8; i++)
        value |= (uint64)buffer[lane * (bits / 8) + i] << (8 * i);
    return value;
}

// The operand pair of a lane for a relation of the float compare (the NaN is the
// unordered operand; the odd lanes put it second)
enum Relation { REL_UNORDERED, REL_LESS, REL_EQUAL, REL_GREATER };

void laneOperands(uint relation, uint lane, uint bits, uint64& a, uint64& b)
{
    const bool single = (bits == 32);
    const uint64 one = single ? 0x3f800000ull : 0x3ff0000000000000ull;
    const uint64 two = single ? 0x40000000ull : 0x4000000000000000ull;
    const uint64 nan = single ? 0x7fc00000ull : 0x7ff8000000000000ull;
    switch (relation)
    {
    case REL_UNORDERED:
        a = (lane % 2 == 0) ? nan : one;
        b = (lane % 2 == 0) ? one : nan;
        break;
    case REL_LESS:    a = one; b = two; break;
    case REL_EQUAL:   a = one; b = one; break;
    default:          a = two; b = one; break;
    }
}

// The lanes of a float vector type
uint laneBitsOf(const SemanticType& type)
{
    return type.getElementBits();
}

SemanticType floatVector(uint bits)
{
    return SemanticType::vector(SemanticType::floating(bits == 32 ? SemanticType::FLOAT_SINGLE
                                                                  : SemanticType::FLOAT_DOUBLE),
                                128 / bits);
}

SemanticType integerVector(uint bits)
{
    return SemanticType::vector(SemanticType::integer(bits), 128 / bits);
}

// The truth of each condition for the relations (unordered, less, equal, greater), the
// NZCV-free table of the IR conditions
struct TruthRow {
    SemanticOperation::Condition m_condition;
    bool m_values[4];
};

const TruthRow TRUTH_TABLE[] = {
    { SemanticOperation::COND_FLOAT_ORDERED,              { false, true, true, true } },
    { SemanticOperation::COND_FLOAT_UNORDERED,            { true, false, false, false } },
    { SemanticOperation::COND_FLOAT_EQUAL,                { false, false, true, false } },
    { SemanticOperation::COND_FLOAT_NOT_EQUAL,            { true, true, false, true } },
    { SemanticOperation::COND_FLOAT_LESS,                 { false, true, false, false } },
    { SemanticOperation::COND_FLOAT_LESS_EQUAL,           { false, true, true, false } },
    { SemanticOperation::COND_FLOAT_GREATER,              { false, false, false, true } },
    { SemanticOperation::COND_FLOAT_GREATER_EQUAL,        { false, false, true, true } },
    { SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL,   { true, false, true, false } },
    { SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS,    { true, true, false, false } },
    { SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL, { true, true, true, false } },
    { SemanticOperation::COND_ALWAYS,                     { true, true, true, true } },
    { SemanticOperation::COND_NEVER,                      { false, false, false, false } }
};
const uint TRUTH_ROWS = sizeof(TRUTH_TABLE) / sizeof(TRUTH_TABLE[0]);

// The results of the rounding modes (nearest even, nearest away, toward +infinity,
// toward -infinity, toward zero) for the values of the conversion tests
const SemanticOperation::RoundingMode CONVERT_MODES[] = {
    SemanticOperation::ROUND_NEAREST_EVEN, SemanticOperation::ROUND_NEAREST_AWAY,
    SemanticOperation::ROUND_TOWARD_POSITIVE, SemanticOperation::ROUND_TOWARD_NEGATIVE,
    SemanticOperation::ROUND_TOWARD_ZERO
};
const uint CONVERT_MODE_COUNT = sizeof(CONVERT_MODES) / sizeof(CONVERT_MODES[0]);

// The integer of each mode for 2.5, -2.5, 0.5, -0.5 and 1.0 (the rounding of the integer
// is the one of the conversion: the ties to even, away, up, down, to zero)
const int64 ROUNDED[5][CONVERT_MODE_COUNT] = {
    { 2, 3, 3, 2, 2 },      // 2.5
    { -2, -3, -2, -3, -2 }, // -2.5
    { 0, 1, 1, 0, 0 },      // 0.5
    { 0, -1, 0, -1, 0 },    // -0.5
    { 1, 1, 1, 1, 1 }       // 1.0
};

// The bit patterns of the values of ROUNDED (single and double)
const uint64 SINGLE_VALUES[5] = { 0x40200000ull, 0xc0200000ull, 0x3f000000ull, 0xbf000000ull,
                                  0x3f800000ull };
const uint64 DOUBLE_VALUES[5] = { 0x4004000000000000ull, 0xc004000000000000ull,
                                  0x3fe0000000000000ull, 0xbfe0000000000000ull,
                                  0x3ff0000000000000ull };

// The bit pattern of an integer of 'bits' bits (the two's complement)
uint64 integerBits(int64 value, uint bits)
{
    return (bits == 64) ? (uint64)value : ((uint64)value & (((uint64)1 << bits) - 1));
}

// Append a text of the expected words: the text is kept in its line of the table
void addLine(char (*lines)[48], const char** texts, uint& count, const char* text)
{
    snprintf(lines[count], 48, "%s", text);
    texts[count] = lines[count];
    count++;
}

class TestObjectTestA64LoweringVector : public cTestObject {
public:
    TestObjectTestA64LoweringVector() : m_guest(new Arm64Architecture(128, 128)),
        m_scannedWords(0), m_seenRegisters(0), m_runs(0), m_truthChecks(0) {}

    // Lower a block for the lift-back target and scan its words. Return false with the
    // refusal text when either the legalizer or the lowering refuses it
    bool lowerBlock(const SemanticBlock& block, SemanticLoweredBlock& lowered, cString& refusal)
    {
        const VectorRegisterMap map;
        if (!m_backend.lower(block, map, lowered, refusal))
            return false;
        TESTS_ASSERT(lowered.m_code.getSize() % 4 == 0);
        TESTS_ASSERT(lowered.m_dependencies.length() == 1);
        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < lowered.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(lowered.m_code, i), i * 4, 28, 27, registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
        return true;
    }

    // Run a lowered block: the 'count' inputs are the temporaries 0 to count - 1, the
    // result is the temporary count (out, 16 bytes)
    bool run(const SemanticLoweredBlock& lowered, const uint8 (*inputs)[16], uint count,
             uint8* out, cString& failure)
    {
        memset(gState, 0, STATE_CLEAR_BYTES);
        uint8* state = reinterpret_cast<uint8*>(gState);
        for (uint i = 0; i < count; i++)
            memcpy(state + temporaryOffset(i), inputs[i], 16);
        uint8 window[16];
        memset(window, 0, sizeof(window));
        loweringdiff::RowMemory memory(window, sizeof(window), 0, 0);
        const loweringdiff::RunResult native = m_backend.run(lowered, state, memory);
        m_runs++;
        if (!native.m_ran)
        {
            failure = cString("the run did not happen");
            return false;
        }
        if (native.m_error != NULL)
        {
            failure = cString(native.m_error);
            return false;
        }
        memcpy(out, state + temporaryOffset(count), 16);
        return true;
    }

    // Lower a block and check its words: the texts of the instructions, then the fall-through
    // jump to 0x1004 (the last word)
    void checkLines(const SemanticBlock& block, const char* const* texts, uint count)
    {
        SemanticLoweredBlock lowered;
        cString refusal;
        TESTS_ASSERT(lowerBlock(block, lowered, refusal));
        TESTS_ASSERT(lowered.m_code.getSize() == 4 * (count + 1));
        for (uint i = 0; i < count; i++)
            TESTS_ASSERT(wordAt(lowered.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(lowered.m_code, count) == placeholderBranch(4 * count));
    }

    template <uint N>
    void checkWords(const SemanticBlock& block, const char* const (&texts)[N])
    {
        checkLines(block, texts, N);
    }

    // The refusal of a block: the text, which must contain the reason
    void checkRefused(const SemanticBlock& block, const char* reason)
    {
        SemanticLoweredBlock lowered;
        cString refusal;
        TESTS_ASSERT(!lowerBlock(block, lowered, refusal));
        TESTS_ASSERT(refusal.find(cString(reason)) < refusal.length());
    }

    // The table of the group over the types of testCoverage (by index: 0 4 x f32, 1 2 x f64,
    // 2 2 x f32 of 64 bits, 3 8 x f16, 4 f32, 5 f64, 6 4 x i32, 7 2 x i64, 8 2 x i32 of 64 bits,
    // 9 8 x i16): the types each operation is lowered for
    static bool expectedVector(SemanticOperation::Operation operation, uint type)
    {
        switch (operation)
        {
        case SemanticOperation::OP_FLOAT_ADD:
        case SemanticOperation::OP_FLOAT_SUBTRACT:
        case SemanticOperation::OP_FLOAT_MULTIPLY:
        case SemanticOperation::OP_FLOAT_DIVIDE:
        case SemanticOperation::OP_FLOAT_NEGATE:
            return type <= 2;
        case SemanticOperation::OP_COMPARE:
        case SemanticOperation::OP_SIGNED_TO_FLOAT:
        case SemanticOperation::OP_UNSIGNED_TO_FLOAT:
            return type <= 1;
        case SemanticOperation::OP_SELECT:
            return type <= 1;
        case SemanticOperation::OP_FLOAT_TO_SIGNED:
            return (type == 6) || (type == 7);
        case SemanticOperation::OP_FLOAT_CONVERT:
            return (type == 1) || (type == 2);
        default:
            return false;
        }
    }

    // The coverage of the group over the operations and the types: the predicate is true for
    // exactly the pairs of the table (the instruction's type: the result; the mask of a compare
    // is its destination), and the target claims the same pairs
    void testCoverage()
    {
        const SemanticType types[] = {
            floatVector(32), floatVector(64),
            SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_SINGLE), 2),
            SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_HALF), 8),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::floating(SemanticType::FLOAT_DOUBLE),
            integerVector(32), integerVector(64), SemanticType::vector(SemanticType::integer(32), 2),
            SemanticType::vector(SemanticType::integer(16), 8)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint claimed = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            for (uint t = 0; t < TYPES; t++)
            {
                const bool expected = expectedVector(operation, t);
                TESTS_ASSERT(a64lowering::isSupportedVector(operation, types[t]) == expected);
                if (expected)
                {
                    TESTS_ASSERT(target->isSupported(operation, types[t]));
                    claimed++;
                }
            }
        }
        // 15 arithmetic (5 operations of 3 types), 2 compares, 2 signed and 2 unsigned to float,
        // 2 selects (the float vectors; the integer selects are the packed group's), 2 float to
        // signed, 2 precision conversions
        TESTS_ASSERT(claimed == 27);
    }

    // The exact words: the arithmetic of the vectors (slots, the default and a bracketed mode),
    // the negation (never bracketed), the conversions with their rounding brackets
    void testWords()
    {
        const SemanticType f32 = floatVector(32);
        const SemanticType f64 = floatVector(64);
        {   // 4 x f32 add, 2 x f64 subtract, 4 x f32 multiply, 2 x f64 divide: the slots, no bracket
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, f32, t2, t0, t1));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "fadd v0.4s, v1.4s, v2.4s", "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(f64);
            const SemanticOperand t2 = block.newTemporary(f64);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_SUBTRACT, f64, t2, t0, t1));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "fsub v0.2d, v1.2d, v2.2d", "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MULTIPLY, f32, t2, t0, t1));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "fmul v0.4s, v1.4s, v2.4s", "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(f64);
            const SemanticOperand t2 = block.newTemporary(f64);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_DIVIDE, f64, t2, t0, t1));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "fdiv v0.2d, v1.2d, v2.2d", "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {   // a static rounding (toward +infinity, RMode 1): the bracket around the add
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_ADD, f32, t2, t0, t1);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_POSITIVE);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0x400000", "msr fpcr, x17",
                                          "fadd v0.4s, v1.4s, v2.4s", "msr fpcr, x16",
                                          "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {   // a static rounding toward zero (RMode 3) on the divide of 2 x f64
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(f64);
            const SemanticOperand t2 = block.newTemporary(f64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_DIVIDE, f64, t2, t0, t1);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ldr q2, [x28, #0x310]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0xc00000", "msr fpcr, x17",
                                          "fdiv v0.2d, v1.2d, v2.2d", "msr fpcr, x16",
                                          "str q0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {   // the negation: exact, the rounding mode is not used (no bracket)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_NEGATE, f32, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_POSITIVE);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "fneg v0.4s, v1.4s",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // the integer to float conversion of 2 x i64 (dynamic: no bracket)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(f64);
            block.append(SemanticInstruction(SemanticOperation::OP_SIGNED_TO_FLOAT, f64, t1, t0));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "scvtf v0.2d, v1.2d",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // the float to integer conversion, the ARM saturation (NaN zero), toward zero
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(integerVector(32));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED,
                                            integerVector(32), t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "fcvtzs v0.4s, v1.4s",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // 2 x f64 to 2 x i64, nearest even: the FCVTNS form
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(integerVector(64));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED,
                                            integerVector(64), t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_NEAREST_EVEN);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "fcvtns v0.2d, v1.2d",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
    }

    // The words of the arithmetic over every operation, both vector types and five rounding
    // modes. The expected text follows the FPCR RMode field of each mode (nearest even 0,
    // toward +infinity 1, toward -infinity 2, toward zero 3): the bracket is written only for
    // a static mode, and the dynamic one is the FPCR of the block
    void testArithmeticWords()
    {
        const SemanticOperation::Operation operations[] = {
            SemanticOperation::OP_FLOAT_ADD, SemanticOperation::OP_FLOAT_SUBTRACT,
            SemanticOperation::OP_FLOAT_MULTIPLY, SemanticOperation::OP_FLOAT_DIVIDE
        };
        const char* const names[] = { "fadd", "fsub", "fmul", "fdiv" };
        const uint elementBits[] = { 32, 64 };
        const char* const arrangements[] = { ".4s", ".2d" };
        const SemanticOperation::RoundingMode modes[] = {
            SemanticOperation::ROUND_DYNAMIC, SemanticOperation::ROUND_NEAREST_EVEN,
            SemanticOperation::ROUND_TOWARD_POSITIVE, SemanticOperation::ROUND_TOWARD_NEGATIVE,
            SemanticOperation::ROUND_TOWARD_ZERO
        };
        // The ORR of the RMode field of each mode (none for nearest even: the AND clears it)
        const char* const fields[] = {
            NULL, NULL, "orr x17, x17, #0x400000", "orr x17, x17, #0x800000",
            "orr x17, x17, #0xc00000"
        };
        for (uint o = 0; o < sizeof(operations) / sizeof(operations[0]); o++)
        {
            for (uint t = 0; t < 2; t++)
            {
                const SemanticType type = floatVector(elementBits[t]);
                for (uint m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
                {
                    SemanticBlock block = newBlock();
                    const SemanticOperand t0 = block.newTemporary(type);
                    const SemanticOperand t1 = block.newTemporary(type);
                    const SemanticOperand t2 = block.newTemporary(type);
                    SemanticInstruction instruction(operations[o], type, t2, t0, t1);
                    instruction.setRoundingMode(modes[m]);
                    block.append(instruction);

                    const bool isStatic = (modes[m] != SemanticOperation::ROUND_DYNAMIC);
                    char lines[12][48];
                    const char* texts[12];
                    uint count = 0;
                    addLine(lines, texts, count, "ldr q1, [x28, #0x300]");
                    addLine(lines, texts, count, "ldr q2, [x28, #0x310]");
                    if (isStatic)
                    {
                        addLine(lines, texts, count, "mrs x16, fpcr");
                        addLine(lines, texts, count, "mov x17, x16");
                        addLine(lines, texts, count, "and x17, x17, #0xffffffffff3fffff");
                        if (fields[m] != NULL)
                        {
                            addLine(lines, texts, count, fields[m]);
                        }
                        addLine(lines, texts, count, "msr fpcr, x17");
                    }
                    char op[48];
                    snprintf(op, sizeof(op), "%s v0%s, v1%s, v2%s", names[o], arrangements[t],
                             arrangements[t], arrangements[t]);
                    addLine(lines, texts, count, op);
                    if (isStatic)
                    {
                        addLine(lines, texts, count, "msr fpcr, x16");
                    }
                    addLine(lines, texts, count, "str q0, [x28, #0x320]");
                    checkLines(block, texts, count);
                }
            }
        }
    }

    // The lane results of the compare: every condition, over every combination of the lane
    // relations (4 ^ lanes), against the table of the conditions
    void testCompareLanes()
    {
        const SemanticType types[] = { floatVector(32), floatVector(64) };
        for (uint t = 0; t < 2; t++)
        {
            const uint bits = laneBitsOf(types[t]);
            const uint lanes = 128 / bits;
            for (uint row = 0; row < TRUTH_ROWS; row++)
            {
                SemanticBlock block = newBlock();
                const SemanticOperand t0 = block.newTemporary(types[t]);
                const SemanticOperand t1 = block.newTemporary(types[t]);
                const SemanticOperand t2 = block.newTemporary(SemanticType::mask(lanes));
                SemanticInstruction instruction(SemanticOperation::OP_COMPARE, types[t], t2, t0, t1);
                instruction.setCondition(TRUTH_TABLE[row].m_condition);
                block.append(instruction);
                SemanticLoweredBlock lowered;
                cString refusal;
                TESTS_ASSERT(lowerBlock(block, lowered, refusal));

                for (uint combo = 0; combo < (1u << (2 * lanes)); combo++)
                {
                    uint8 inputs[2][16];
                    memset(inputs, 0, sizeof(inputs));
                    uint expected = 0;
                    for (uint lane = 0; lane < lanes; lane++)
                    {
                        const uint relation = (combo >> (2 * lane)) & 3;
                        uint64 a = 0, b = 0;
                        laneOperands(relation, lane, bits, a, b);
                        putLane(inputs[0], lane, bits, a);
                        putLane(inputs[1], lane, bits, b);
                        if (TRUTH_TABLE[row].m_values[relation])
                            expected |= 1u << lane;
                    }
                    uint8 out[16];
                    cString failure;
                    TESTS_ASSERT(run(lowered, inputs, 2, out, failure));
                    TESTS_ASSERT(out[0] == expected);
                    m_truthChecks++;
                }
            }
        }
    }

    // The lane results of the select: every mask (with garbage above the lanes, which the
    // select doesn't read), the lanes of the two sources are the bit patterns of the lanes
    void testSelectLanes()
    {
        const SemanticType types[] = { floatVector(32), floatVector(64), integerVector(32),
                                       integerVector(64) };
        for (uint t = 0; t < 4; t++)
        {
            const uint bits = laneBitsOf(types[t]);
            const uint lanes = 128 / bits;
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::mask(lanes));
            const SemanticOperand t1 = block.newTemporary(types[t]);
            const SemanticOperand t2 = block.newTemporary(types[t]);
            const SemanticOperand t3 = block.newTemporary(types[t]);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, types[t], t3, t0, t1, t2));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));

            for (uint mask = 0; mask < (1u << lanes); mask++)
            {
                for (uint garbage = 0; garbage < 2; garbage++)
                {
                    uint8 inputs[3][16];
                    memset(inputs, 0, sizeof(inputs));
                    inputs[0][0] = (uint8)(mask | (garbage ? 0xf0 : 0));
                    for (uint lane = 0; lane < lanes; lane++)
                    {
                        putLane(inputs[1], lane, bits, 0x1111111111111111ull * (lane + 1));
                        putLane(inputs[2], lane, bits, 0xa0a0a0a0a0a0a0a0ull + lane);
                    }
                    uint8 out[16];
                    cString failure;
                    TESTS_ASSERT(run(lowered, inputs, 3, out, failure));
                    for (uint lane = 0; lane < lanes; lane++)
                    {
                        const uint64 chosen = ((mask >> lane) & 1) ?
                            getLane(inputs[1], lane, bits) : getLane(inputs[2], lane, bits);
                        TESTS_ASSERT(getLane(out, lane, bits) == chosen);
                    }
                    m_truthChecks++;
                }
            }
        }
    }

    // The integer to float conversions: the dynamic rounding (nearest even in the default
    // FPCR of the run) and the static modes, on the values that round in the directed modes
    void testSignedToFloat()
    {
        {   // 4 x i32 to 4 x f32: 1, -2, 2^31-1 and -2^31 (the rounding of 2^31-1 is the mode's)
            const SemanticType types[] = { integerVector(32), floatVector(32) };
            const int64 values[4] = { 1, -2, 0x7fffffff, -0x80000000ll };
            const uint64 nearest[4] = { 0x3f800000ull, 0xc0000000ull, 0x4f000000ull, 0xcf000000ull };
            const uint64 down[4] = { 0x3f800000ull, 0xc0000000ull, 0x4effffffull, 0xcf000000ull };
            const uint64 up[4] = { 0x3f800000ull, 0xc0000000ull, 0x4f000000ull, 0xcf000000ull };
            const SemanticOperation::RoundingMode modes[] = {
                SemanticOperation::ROUND_DYNAMIC, SemanticOperation::ROUND_NEAREST_EVEN,
                SemanticOperation::ROUND_TOWARD_POSITIVE, SemanticOperation::ROUND_TOWARD_NEGATIVE,
                SemanticOperation::ROUND_TOWARD_ZERO
            };
            for (uint m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
            {
                SemanticBlock block = newBlock();
                const SemanticOperand t0 = block.newTemporary(types[0]);
                const SemanticOperand t1 = block.newTemporary(types[1]);
                SemanticInstruction instruction(SemanticOperation::OP_SIGNED_TO_FLOAT, types[1], t1, t0);
                instruction.setRoundingMode(modes[m]);
                block.append(instruction);
                SemanticLoweredBlock lowered;
                cString refusal;
                TESTS_ASSERT(lowerBlock(block, lowered, refusal));
                uint8 inputs[1][16];
                memset(inputs, 0, sizeof(inputs));
                for (uint lane = 0; lane < 4; lane++)
                    putLane(inputs[0], lane, 32, integerBits(values[lane], 32));
                uint8 out[16];
                cString failure;
                TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
                const bool isDown = (modes[m] == SemanticOperation::ROUND_TOWARD_NEGATIVE) ||
                                    (modes[m] == SemanticOperation::ROUND_TOWARD_ZERO);
                const bool isUp = (modes[m] == SemanticOperation::ROUND_TOWARD_POSITIVE);
                for (uint lane = 0; lane < 4; lane++)
                {
                    const uint64 expected = isDown ? down[lane] : isUp ? up[lane] : nearest[lane];
                    TESTS_ASSERT(getLane(out, lane, 32) == expected);
                }
                m_truthChecks++;
            }
        }
        {   // 2 x i64 to 2 x f64: 2^63-1 (up to 2^63, down to 2^63 - 1024) and -3
            const SemanticType types[] = { integerVector(64), floatVector(64) };
            const int64 values[2] = { 0x7fffffffffffffffll, -3 };
            const uint64 down[2] = { 0x43dfffffffffffffull, 0xc008000000000000ull };
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(types[0]);
            const SemanticOperand t1 = block.newTemporary(types[1]);
            SemanticInstruction instruction(SemanticOperation::OP_SIGNED_TO_FLOAT, types[1], t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_NEGATIVE);
            block.append(instruction);
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[1][16];
            memset(inputs, 0, sizeof(inputs));
            for (uint lane = 0; lane < 2; lane++)
                putLane(inputs[0], lane, 64, integerBits(values[lane], 64));
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
            for (uint lane = 0; lane < 2; lane++)
                TESTS_ASSERT(getLane(out, lane, 64) == down[lane]);
            m_truthChecks++;
        }
    }

    // The float to integer conversions: the lanes of 2.5, -2.5, 0.5, -0.5 and 1.0 in
    // every mode; NaN and the out of range lanes, which are zero (ARM) or the maximum (RISC-V)
    void testFloatToSigned()
    {
        for (uint nanMode = 0; nanMode < 2; nanMode++)
        {
            const SemanticOperation::Behavior behavior = (nanMode == 0) ?
                SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO :
                SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM;
            for (uint m = 0; m < CONVERT_MODE_COUNT; m++)
            {
                {   // 4 x f32 to 4 x i32: 2.5, -2.5, NaN and +infinity in the first four lanes
                    const SemanticType floatType = floatVector(32);
                    const SemanticType intType = integerVector(32);
                    SemanticBlock block = newBlock();
                    const SemanticOperand t0 = block.newTemporary(floatType);
                    const SemanticOperand t1 = block.newTemporary(intType);
                    SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED, intType, t1, t0);
                    instruction.setRoundingMode(CONVERT_MODES[m]);
                    instruction.setBehavior(behavior);
                    block.append(instruction);
                    SemanticLoweredBlock lowered;
                    cString refusal;
                    TESTS_ASSERT(lowerBlock(block, lowered, refusal));
                    const uint64 nan = 0x7fc00000ull;
                    const uint64 plusInfinity = 0x7f800000ull;
                    const uint64 minusInfinity = 0xff800000ull;
                    uint8 inputs[1][16];
                    memset(inputs, 0, sizeof(inputs));
                    putLane(inputs[0], 0, 32, SINGLE_VALUES[0]);
                    putLane(inputs[0], 1, 32, SINGLE_VALUES[1]);
                    putLane(inputs[0], 2, 32, nan);
                    putLane(inputs[0], 3, 32, plusInfinity);
                    uint8 out[16];
                    cString failure;
                    TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
                    TESTS_ASSERT(getLane(out, 0, 32) == integerBits(ROUNDED[0][m], 32));
                    TESTS_ASSERT(getLane(out, 1, 32) == integerBits(ROUNDED[1][m], 32));
                    TESTS_ASSERT(getLane(out, 2, 32) ==
                                 ((nanMode == 0) ? 0u : 0x7fffffffu));
                    TESTS_ASSERT(getLane(out, 3, 32) == 0x7fffffffu);

                    // the other four lanes: -infinity, 0.5, -0.5 and 1.0
                    memset(inputs, 0, sizeof(inputs));
                    putLane(inputs[0], 0, 32, minusInfinity);
                    putLane(inputs[0], 1, 32, SINGLE_VALUES[2]);
                    putLane(inputs[0], 2, 32, SINGLE_VALUES[3]);
                    putLane(inputs[0], 3, 32, SINGLE_VALUES[4]);
                    TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
                    TESTS_ASSERT(getLane(out, 0, 32) == 0x80000000u);
                    TESTS_ASSERT(getLane(out, 1, 32) == integerBits(ROUNDED[2][m], 32));
                    TESTS_ASSERT(getLane(out, 2, 32) == integerBits(ROUNDED[3][m], 32));
                    TESTS_ASSERT(getLane(out, 3, 32) == integerBits(ROUNDED[4][m], 32));
                    m_truthChecks++;
                }
                {   // 2 x f64 to 2 x i64: 2.5 and -2.5 in the first pair, NaN and -infinity
                    const SemanticType floatType = floatVector(64);
                    const SemanticType intType = integerVector(64);
                    SemanticBlock block = newBlock();
                    const SemanticOperand t0 = block.newTemporary(floatType);
                    const SemanticOperand t1 = block.newTemporary(intType);
                    SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED, intType, t1, t0);
                    instruction.setRoundingMode(CONVERT_MODES[m]);
                    instruction.setBehavior(behavior);
                    block.append(instruction);
                    SemanticLoweredBlock lowered;
                    cString refusal;
                    TESTS_ASSERT(lowerBlock(block, lowered, refusal));
                    uint8 inputs[1][16];
                    memset(inputs, 0, sizeof(inputs));
                    putLane(inputs[0], 0, 64, DOUBLE_VALUES[0]);
                    putLane(inputs[0], 1, 64, DOUBLE_VALUES[1]);
                    uint8 out[16];
                    cString failure;
                    TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
                    TESTS_ASSERT(getLane(out, 0, 64) == integerBits(ROUNDED[0][m], 64));
                    TESTS_ASSERT(getLane(out, 1, 64) == integerBits(ROUNDED[1][m], 64));

                    memset(inputs, 0, sizeof(inputs));
                    putLane(inputs[0], 0, 64, 0x7ff8000000000000ull);
                    putLane(inputs[0], 1, 64, 0xfff0000000000000ull);
                    TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
                    TESTS_ASSERT(getLane(out, 0, 64) ==
                                 ((nanMode == 0) ? 0ull : 0x7fffffffffffffffull));
                    TESTS_ASSERT(getLane(out, 1, 64) == 0x8000000000000000ull);
                    m_truthChecks++;
                }
            }
        }
    }

    // The arithmetic rounding: 1 / 3 in every static mode (the bracket), the lanes of 4 x f32
    // and 2 x f64, and an add of exact values
    void testArithmeticRounding()
    {
        const SemanticOperation::RoundingMode modes[] = {
            SemanticOperation::ROUND_NEAREST_EVEN, SemanticOperation::ROUND_TOWARD_POSITIVE,
            SemanticOperation::ROUND_TOWARD_NEGATIVE, SemanticOperation::ROUND_TOWARD_ZERO
        };
        // The single results of 1 / 3 (the low bit is the rounding): up for nearest and
        // toward +infinity, down for the other two
        const uint64 singleResults[] = { 0x3eaaaaabull, 0x3eaaaaabull, 0x3eaaaaaaull, 0x3eaaaaaaull };
        for (uint m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
        {
            const SemanticType type = floatVector(32);
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_DIVIDE, type, t2, t0, t1);
            instruction.setRoundingMode(modes[m]);
            block.append(instruction);
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[2][16];
            memset(inputs, 0, sizeof(inputs));
            for (uint lane = 0; lane < 4; lane++)
            {
                putLane(inputs[0], lane, 32, 0x3f800000ull);   // 1.0
                putLane(inputs[1], lane, 32, 0x40400000ull);   // 3.0
            }
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 2, out, failure));
            for (uint lane = 0; lane < 4; lane++)
                TESTS_ASSERT(getLane(out, lane, 32) == singleResults[m]);
            m_truthChecks++;
        }
        {   // the add of 2 x f64 (1.5 + 2.25) and the subtract of 4 x f32 are exact
            const SemanticType type = floatVector(64);
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, type, t2, t0, t1));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[2][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 64, 0x3ff8000000000000ull);   // 1.5
            putLane(inputs[1], 0, 64, 0x4002000000000000ull);   // 2.25
            putLane(inputs[0], 1, 64, 0x4000000000000000ull);   // 2.0
            putLane(inputs[1], 1, 64, 0xbff0000000000000ull);   // -1.0
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 2, out, failure));
            TESTS_ASSERT(getLane(out, 0, 64) == 0x400e000000000000ull);   // 3.75
            TESTS_ASSERT(getLane(out, 1, 64) == 0x3ff0000000000000ull);   // 1.0
            m_truthChecks++;
        }
    }

    // The refusals: the rounding, the behavior, the condition, the widths, the masks, the
    // fixed point count, the dynamic rounding of a conversion to integer
    void testRefusals()
    {
        const SemanticType f32 = floatVector(32);
        const SemanticType f64 = floatVector(64);
        {   // the nearest away rounding has no FPCR field
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_ADD, f32, t2, t0, t1);
            instruction.setRoundingMode(SemanticOperation::ROUND_NEAREST_AWAY);
            block.append(instruction);
            checkRefused(block, "the rounding mode has no FPCR RMode field");
        }
        {   // a behavior of the arithmetic which is not the default
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(f64);
            const SemanticOperand t2 = block.newTemporary(f64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MULTIPLY, f64, t2, t0, t1);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
            block.append(instruction);
            checkRefused(block, "this behavior of the float operation is not implemented");
        }
        {   // a source of the width of the other type
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, f32, t2, t0, t1));
            checkRefused(block, "a source is not of the width of the destination");
        }
        {   // a constant source (a 128 bit constant)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, f32, t1, t0,
                                             SemanticOperand::immediate(0, f32)));
            checkRefused(block, "a vector constant is not implemented");
        }
        {   // a compare without a float condition
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(SemanticType::mask(4));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, f32, t2, t0, t1);
            instruction.setCondition(SemanticOperation::COND_NONE);
            block.append(instruction);
            checkRefused(block, "this condition is not a float compare");
        }
        {   // a compare whose result is not a mask of a bit per lane
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(SemanticType::mask(2));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, f32, t2, t0, t1);
            instruction.setCondition(SemanticOperation::COND_FLOAT_EQUAL);
            block.append(instruction);
            checkRefused(block, "the result of a vector float compare is a mask of a bit per lane");
        }
        {   // a select whose mask has the wrong number of bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::mask(2));
            const SemanticOperand t1 = block.newTemporary(f32);
            const SemanticOperand t2 = block.newTemporary(f32);
            const SemanticOperand t3 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, f32, t3, t0, t1, t2));
            checkRefused(block, "the select of vectors needs a mask of a bit per lane");
        }
        {   // the integer to float conversion of 2 x i64 into 4 x f32
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_SIGNED_TO_FLOAT, f32, t1, t0));
            checkRefused(block, "the integer lanes of a conversion to float are not of the width of the float");
        }
        {   // the integer to float conversion with the nearest away rounding
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(32));
            const SemanticOperand t1 = block.newTemporary(f32);
            SemanticInstruction instruction(SemanticOperation::OP_SIGNED_TO_FLOAT, f32, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_NEAREST_AWAY);
            block.append(instruction);
            checkRefused(block, "the rounding mode has no FPCR RMode field");
        }
        {   // the IA-32 integer indefinite (the default behavior) is the packed float group's
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(integerVector(32));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED, integerVector(32), t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            block.append(instruction);
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
        }
        {   // the dynamic rounding of a conversion to integer has no vector form
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(integerVector(32));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED, integerVector(32), t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
            block.append(instruction);
            checkRefused(block, "the dynamic rounding of a vector conversion to integer has no encoding");
        }
        {   // a fixed point count (the fraction bits of the conversion)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64);
            const SemanticOperand t1 = block.newTemporary(integerVector(64));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED, integerVector(64), t1, t0,
                                            SemanticOperand::immediate(8, SemanticType::integer(32)));
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
            block.append(instruction);
            checkRefused(block, "the fixed point conversion of vectors is not implemented");
        }
        {   // a precision conversion between the widths of the same type
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(floatVector(64));
            const SemanticOperand t1 = block.newTemporary(floatVector(64));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT, floatVector(64), t1, t0));
            checkRefused(block, "the vector precision conversion is between 2 x f32 and 2 x f64 only");
        }
        {   // the round to odd narrowing has no FPCR field
            SemanticBlock block = newBlock();
            const SemanticType f32x2 = SemanticType::vector(
                        SemanticType::floating(SemanticType::FLOAT_SINGLE), 2);
            const SemanticOperand t0 = block.newTemporary(floatVector(64));
            const SemanticOperand t1 = block.newTemporary(f32x2);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CONVERT, f32x2, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(instruction);
            checkRefused(block, "the rounding mode has no FPCR RMode field");
        }
        {   // a fixed point count above 64 bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(floatVector(64));
            block.append(SemanticInstruction(SemanticOperation::OP_UNSIGNED_TO_FLOAT, floatVector(64), t1, t0,
                                             SemanticOperand::immediate(65, SemanticType::integer(32))));
            checkRefused(block, "the fixed point count is above 64 bits");
        }
    }

    // The words of the 64 bit vectors (2 x f32: ldr d, str d), of the precision conversions
    // (fcvtl, fcvtn, with a bracket for a static mode), of the unsigned conversion and of the
    // fixed point count (the scale 2^-n is a multiply by the power of two, dup of the scale)
    void testConversionWords()
    {
        const SemanticType f32x2 = SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_SINGLE), 2);
        const SemanticType f64x2 = floatVector(64);
        {   // 2 x f32 add: the low qwords of the slots
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32x2);
            const SemanticOperand t1 = block.newTemporary(f32x2);
            const SemanticOperand t2 = block.newTemporary(f32x2);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, f32x2, t2, t0, t1));
            const char* const texts[] = { "ldr d1, [x28, #0x300]", "ldr d2, [x28, #0x310]",
                                          "fadd v0.2s, v1.2s, v2.2s", "str d0, [x28, #0x320]" };
            checkWords(block, texts);
        }
        {   // 2 x f32 negate (never bracketed)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32x2);
            const SemanticOperand t1 = block.newTemporary(f32x2);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_NEGATE, f32x2, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_POSITIVE);
            block.append(instruction);
            const char* const texts[] = { "ldr d1, [x28, #0x300]", "fneg v0.2s, v1.2s",
                                          "str d0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // widen: 2 x f32 of 64 bits to 2 x f64 (fcvtl), dynamic: no bracket
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32x2);
            const SemanticOperand t1 = block.newTemporary(f64x2);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT, f64x2, t1, t0));
            const char* const texts[] = { "ldr d1, [x28, #0x300]", "fcvtl v0.2d, v1.2s",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // narrow: 2 x f64 to 2 x f32 of 64 bits (fcvtn), toward zero: the bracket
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64x2);
            const SemanticOperand t1 = block.newTemporary(f32x2);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CONVERT, f32x2, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            block.append(instruction);
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0xc00000", "msr fpcr, x17",
                                          "fcvtn v0.2s, v1.2d", "msr fpcr, x16",
                                          "str d0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // unsigned to float, 2 x i64 to 2 x f64 (dynamic: no bracket)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(f64x2);
            block.append(SemanticInstruction(SemanticOperation::OP_UNSIGNED_TO_FLOAT, f64x2, t1, t0));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "ucvtf v0.2d, v1.2d",
                                          "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // signed to float with a count of 8 fraction bits: the scale 2^-8 is 0x3f70... (one movz)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(f64x2);
            block.append(SemanticInstruction(SemanticOperation::OP_SIGNED_TO_FLOAT, f64x2, t1, t0,
                                             SemanticOperand::immediate(8, SemanticType::integer(32))));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "scvtf v0.2d, v1.2d",
                                          "movz x10, #0x3f70, lsl #48", "dup v2.2d, x10",
                                          "fmul v0.2d, v0.2d, v2.2d", "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
        {   // signed to float of 4 x i32 with a count of 2: the scale 2^-2 is 0x3e80... in the lanes
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(32));
            const SemanticOperand t1 = block.newTemporary(floatVector(32));
            block.append(SemanticInstruction(SemanticOperation::OP_SIGNED_TO_FLOAT, floatVector(32), t1, t0,
                                             SemanticOperand::immediate(2, SemanticType::integer(32))));
            const char* const texts[] = { "ldr q1, [x28, #0x300]", "scvtf v0.4s, v1.4s",
                                          "movz x10, #0x3e80, lsl #16", "dup v2.4s, w10",
                                          "fmul v0.4s, v0.4s, v2.4s", "str q0, [x28, #0x310]" };
            checkWords(block, texts);
        }
    }

    // The lane results of the 64 bit vectors and the conversions: the values are exact, so the
    // results are the exact ones (1.5 and -2.25 widened and narrowed, the sums of 2 x f32)
    void testConversionLanes()
    {
        const SemanticType f32x2 = SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_SINGLE), 2);
        const SemanticType f64x2 = floatVector(64);
        {   // 2 x f32 add: 1.5 + 2.25 = 3.75 and -2.25 + -2.25 = -4.5 (the 64 bit result)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32x2);
            const SemanticOperand t1 = block.newTemporary(f32x2);
            const SemanticOperand t2 = block.newTemporary(f32x2);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, f32x2, t2, t0, t1));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[2][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 32, 0x3fc00000ull);
            putLane(inputs[0], 1, 32, 0xc0100000ull);
            putLane(inputs[1], 0, 32, 0x40100000ull);
            putLane(inputs[1], 1, 32, 0xc0100000ull);
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 2, out, failure));
            TESTS_ASSERT(getLane(out, 0, 32) == 0x40700000ull);
            TESTS_ASSERT(getLane(out, 1, 32) == 0xc0900000ull);
            m_truthChecks += 2;
        }
        {   // fcvtl: 1.5 and -2.25 of single to double
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f32x2);
            const SemanticOperand t1 = block.newTemporary(f64x2);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT, f64x2, t1, t0));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[1][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 32, 0x3fc00000ull);
            putLane(inputs[0], 1, 32, 0xc0100000ull);
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
            TESTS_ASSERT(getLane(out, 0, 64) == 0x3ff8000000000000ull);
            TESTS_ASSERT(getLane(out, 1, 64) == 0xc002000000000000ull);
            m_truthChecks += 2;
        }
        {   // fcvtn: 1.5 and -2.25 of double to single (the 64 bit result)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(f64x2);
            const SemanticOperand t1 = block.newTemporary(f32x2);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT, f32x2, t1, t0));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[1][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 64, 0x3ff8000000000000ull);
            putLane(inputs[0], 1, 64, 0xc002000000000000ull);
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
            TESTS_ASSERT(getLane(out, 0, 32) == 0x3fc00000ull);
            TESTS_ASSERT(getLane(out, 1, 32) == 0xc0100000ull);
            m_truthChecks += 2;
        }
        {   // ucvtf with a count of 1: 3 and 2^63 (unsigned) to 1.5 and 2^62
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(64));
            const SemanticOperand t1 = block.newTemporary(f64x2);
            block.append(SemanticInstruction(SemanticOperation::OP_UNSIGNED_TO_FLOAT, f64x2, t1, t0,
                                             SemanticOperand::immediate(1, SemanticType::integer(32))));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[1][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 64, 3);
            putLane(inputs[0], 1, 64, 0x8000000000000000ull);
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
            TESTS_ASSERT(getLane(out, 0, 64) == 0x3ff8000000000000ull);
            TESTS_ASSERT(getLane(out, 1, 64) == 0x43d0000000000000ull);
            m_truthChecks += 2;
        }
        {   // scvtf with a count of 3: 8, -16, 1 and 0 of 4 x i32 to 1.0, -2.0, 0.125 and 0.0
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerVector(32));
            const SemanticOperand t1 = block.newTemporary(floatVector(32));
            block.append(SemanticInstruction(SemanticOperation::OP_SIGNED_TO_FLOAT, floatVector(32), t1, t0,
                                             SemanticOperand::immediate(3, SemanticType::integer(32))));
            SemanticLoweredBlock lowered;
            cString refusal;
            TESTS_ASSERT(lowerBlock(block, lowered, refusal));
            uint8 inputs[1][16];
            memset(inputs, 0, sizeof(inputs));
            putLane(inputs[0], 0, 32, 8);
            putLane(inputs[0], 1, 32, (uint64)(int64)-16 & 0xffffffffull);
            putLane(inputs[0], 2, 32, 1);
            putLane(inputs[0], 3, 32, 0);
            uint8 out[16];
            cString failure;
            TESTS_ASSERT(run(lowered, inputs, 1, out, failure));
            TESTS_ASSERT(getLane(out, 0, 32) == 0x3f800000ull);
            TESTS_ASSERT(getLane(out, 1, 32) == 0xc0000000ull);
            TESTS_ASSERT(getLane(out, 2, 32) == 0x3e000000ull);
            TESTS_ASSERT(getLane(out, 3, 32) == 0);
            m_truthChecks += 4;
        }
    }

    virtual void test()
    {
        testCoverage();
        testWords();
        testArithmeticWords();
        testCompareLanes();
        testSelectLanes();
        testConversionWords();
        testConversionLanes();
        testSignedToFloat();
        testFloatToSigned();
        testArithmeticRounding();
        testRefusals();
        TESTS_ASSERT(m_scannedWords > 100);
        TESTS_ASSERT(m_seenRegisters > 0);
        TESTS_ASSERT(m_runs > 3000);
        printf("A64 lowering vector tests passed (%u words scanned, %u runs, %u lane checks)\n",
               (unsigned)m_scannedWords, (unsigned)m_runs, (unsigned)m_truthChecks);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    ArchitectureDescriptionPtr m_guest;
    loweringdiff::A64LiftBackBackend m_backend;
    uint m_scannedWords;
    uint m_seenRegisters;
    uint m_runs;
    uint m_truthChecks;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringVector g_globalTestA64LoweringVector;
