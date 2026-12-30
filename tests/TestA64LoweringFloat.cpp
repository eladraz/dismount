/*
 * TestA64LoweringFloat.cpp
 *
 * Tests of the scalar float group of the A64 lowering (A64LoweringFloat.cpp):
 * the coverage predicate swept over the operations and the types, the exact
 * words of the arithmetic (registers and constants), the square root and the
 * sign operations, the static rounding brackets, the fused multiply-add, the
 * compares (every float condition, and the words evaluated: the NZCV of FCMP
 * are taken from the architecture table and each condition's boolean is
 * checked against an independent truth table), the selects, the refusals and a
 * register scan of every word. The expected words are written here as text and
 * assembled by the text assembler (ArmAssemblerStream), which is the oracle.
 *
 * The temporaries of the blocks are at 0x300 (the first), 0x310 (the second),
 * 0x320 (the third) and 0x330 (the fourth); the state is x28, the memory base x27.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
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
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

// The predicate of the group (A64LoweringFloat.cpp; the private header is not
// visible from the tests)
namespace a64lowering {
bool isSupportedFloat(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class FloatRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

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

// A scalar float of single, double, half, or extended precision
SemanticType floatOf(SemanticType::FloatFormat format)
{
    return SemanticType::floating(format);
}

// The NZCV flags of FCMP (ARM DDI 0487, FCMP): unordered 0011, equal 0110, less
// 1000, greater 0010
struct Flags {
    bool n, z, c, v;
};

const Flags RELATIONS[] = {
    { false, false, true, true },   // unordered
    { true, false, false, false },  // less
    { false, true, true, false },   // equal
    { false, false, true, false }   // greater
};

// The condition of the encoding (the ARM ARM table, the field 0..15): true when it passes
bool conditionPasses(uint field, const Flags& f)
{
    switch (field)
    {
    case 0:  return f.z;                          // EQ
    case 1:  return !f.z;                         // NE
    case 2:  return f.c;                          // HS
    case 3:  return !f.c;                         // LO
    case 4:  return f.n;                          // MI
    case 5:  return !f.n;                         // PL
    case 6:  return f.v;                          // VS
    case 7:  return !f.v;                         // VC
    case 8:  return f.c && !f.z;                  // HI
    case 9:  return !f.c || f.z;                  // LS
    case 10: return f.n == f.v;                   // GE
    case 11: return f.n != f.v;                   // LT
    case 12: return !f.z && (f.n == f.v);         // GT
    case 13: return f.z || (f.n != f.v);          // LE
    default: return true;                         // AL
    }
}

// The value of CSINC Wd, WZR, WZR, cond (the encoding of cset) for the flags: the
// cset condition is the inverse of the field, so the result is the field's test negated
uint32 csetValue(uint32 word, const Flags& f)
{
    const uint field = (word >> 12) & 0xF;
    return conditionPasses(field, f) ? 0 : 1;
}

// The rows of the truth table, the four relations in the order of RELATIONS
// (unordered, less, equal, greater), one per condition of the IR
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
    { SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL, { true, true, true, false } }
};

class TestObjectTestA64LoweringFloat : public cTestObject {
public:
    // Lower a block; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, FloatRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the fall-through
    // jump to 0x1004 (the last word). Every word is scanned for the registers of the contract
    template <uint N>
    void checkBlock(const SemanticBlock& block, const char* const (&texts)[N])
    {
        A64Lowering lowering;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, FloatRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));
        TESTS_ASSERT(result.m_dependencies.length() == 1);

        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(result.m_code, i), i * 4, 28, 27, registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
    }

    // The lowering of a block of the IA-32 guest with the features, checked word
    // for word against the text of each line
    template <uint N>
    void checkX86Block(const SemanticBlock& block, const ArmFeatureSet& features,
                       const char* const (&texts)[N])
    {
        A64Lowering lowering;
        lowering.setFeatures(features);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, FloatRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));
        m_x86Words += N;
    }

    // A two source x86 operation on a block of the given guest: the sources at 0x300 and
    // 0x310, the destination at 0x320
    template <uint N>
    void checkX86Binary(OpcodeSubsystems::DisassemblerType guest,
                        SemanticOperation::Operation operation, const SemanticType& type,
                        const ArmFeatureSet& features, const char* const (&texts)[N],
                        SemanticOperation::RoundingMode mode = SemanticOperation::ROUND_DYNAMIC)
    {
        SemanticBlock block(guest);
        block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        const SemanticOperand t2 = block.newTemporary(type);
        SemanticInstruction instruction(operation, type, t2, t0, t1);
        instruction.setRoundingMode(mode);
        block.append(instruction);
        checkX86Block(block, features, texts);
    }

    // The x86 NaN policy of the scalar arithmetic (A64LoweringFloat.cpp): the software
    // sequences, and the FEAT_AFP sequences (the hardware default NaN, the first operand
    // selected). The exact words, and the bracket of a static mode keeps AH (bit 1)
    void testX86NanPolicy()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        ArmFeatureSet none;
        ArmFeatureSet afp;
        afp.add(ArmFeatures::FEAT_AFP);
        const OpcodeSubsystems::DisassemblerType intel = OpcodeSubsystems::DISASSEMBLER_INTEL_32;
        const OpcodeSubsystems::DisassemblerType amd = OpcodeSubsystems::DISASSEMBLER_AMD_64;

        {   // double add, software: the NaN flags of both operands, the default NaN
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                "fcmp d0, d0", "cset w10, vs", "fcmp d1, d1", "cset w11, vs",
                "fadd d2, d0, d0", "fadd d0, d0, d1",
                "fcmp d0, d0", "cset w12, vs", "orr w13, w10, w11", "bic w12, w12, w13",
                "movz x14, #0xfff8, lsl #48", "fmov d3, x14", "cmp w12, #0",
                "fcsel d0, d3, d0, ne", "cmp w10, #0", "fcsel d0, d2, d0, ne",
                "str d0, [x28, #0x320]" };
            checkX86Binary(intel, SemanticOperation::OP_FLOAT_ADD, d, none, texts);
            checkX86Binary(amd, SemanticOperation::OP_FLOAT_ADD, d, none, texts);
        }
        {   // double add, FEAT_AFP: the first operand only
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                "fcmp d0, d0", "cset w10, vs", "fadd d2, d0, d0", "fadd d0, d0, d1",
                "cmp w10, #0", "fcsel d0, d2, d0, ne", "str d0, [x28, #0x320]" };
            checkX86Binary(intel, SemanticOperation::OP_FLOAT_ADD, d, afp, texts);
            checkX86Binary(amd, SemanticOperation::OP_FLOAT_ADD, d, afp, texts);
        }
        {   // single divide, software: the default NaN is 0xFFC00000 (movz at bit 16)
            const char* const texts[] = {
                "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                "fcmp s0, s0", "cset w10, vs", "fcmp s1, s1", "cset w11, vs",
                "fadd s2, s0, s0", "fdiv s0, s0, s1",
                "fcmp s0, s0", "cset w12, vs", "orr w13, w10, w11", "bic w12, w12, w13",
                "movz w14, #0xffc0, lsl #16", "fmov s3, w14", "cmp w12, #0",
                "fcsel s0, s3, s0, ne", "cmp w10, #0", "fcsel s0, s2, s0, ne",
                "str s0, [x28, #0x320]" };
            checkX86Binary(intel, SemanticOperation::OP_FLOAT_DIVIDE, s, none, texts);
        }
        {   // double multiply, FEAT_AFP, with a static rounding mode: the bracket saves FPCR
            // in x16 and only clears RMode (bits 23:22) of the copy in x17 and sets the field
            // of the mode, so AH (bit 1) is restored with the rest of FPCR
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                "fcmp d0, d0", "cset w10, vs", "fadd d2, d0, d0",
                "mrs x16, fpcr", "mov x17, x16", "and x17, x17, #0xffffffffff3fffff",
                "orr x17, x17, #0x400000", "msr fpcr, x17",
                "fmul d0, d0, d1", "msr fpcr, x16",
                "cmp w10, #0", "fcsel d0, d2, d0, ne", "str d0, [x28, #0x320]" };
            checkX86Binary(intel, SemanticOperation::OP_FLOAT_MULTIPLY, d, afp, texts,
                           SemanticOperation::ROUND_TOWARD_POSITIVE);
        }
        {   // double square root, software: the operand NaN is quiet already (no copy)
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "fcmp d0, d0", "cset w10, vs", "fsqrt d0, d0",
                "fcmp d0, d0", "cset w12, vs", "bic w12, w12, w10",
                "movz x14, #0xfff8, lsl #48", "fmov d3, x14", "cmp w12, #0",
                "fcsel d0, d3, d0, ne", "str d0, [x28, #0x310]" };
            SemanticBlock block(intel);
            block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
            const SemanticOperand t0 = block.newTemporary(d);
            const SemanticOperand t1 = block.newTemporary(d);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_SQUARE_ROOT, d, t1, t0));
            checkX86Block(block, none, texts);
        }
        {   // double square root, FEAT_AFP: no NaN code at all (the hardware gives the result)
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "fsqrt d0, d0", "str d0, [x28, #0x310]" };
            SemanticBlock block(intel);
            block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
            const SemanticOperand t0 = block.newTemporary(d);
            const SemanticOperand t1 = block.newTemporary(d);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_SQUARE_ROOT, d, t1, t0));
            checkX86Block(block, afp, texts);
        }
        {   // an ARM guest keeps the A64 rule, with or without FEAT_AFP
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]", "fadd d0, d0, d1",
                "str d0, [x28, #0x320]" };
            checkX86Binary(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
                           SemanticOperation::OP_FLOAT_ADD, d, none, texts);
            checkX86Binary(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
                           SemanticOperation::OP_FLOAT_ADD, d, afp, texts);
        }
        // The lines: add 19 x2 + 9 x2, divide 19, multiply 15, square root 12 + 3,
        // the ARM guest 4 x2
        TESTS_ASSERT(m_x86Words == 19 * 2 + 9 * 2 + 19 + 15 + 12 + 3 + 4 * 2);
    }

    // One binary operation: sources at 0x300 and 0x310, the destination at 0x320
    template <uint N>
    void checkBinary(SemanticOperation::Operation operation, const SemanticType& type,
                     const SemanticType& result, const char* const (&texts)[N],
                     SemanticOperation::RoundingMode mode = SemanticOperation::ROUND_DYNAMIC,
                     SemanticOperation::Condition condition = SemanticOperation::COND_NONE)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        const SemanticOperand t2 = block.newTemporary(result);
        SemanticInstruction instruction(operation, type, t2, t0, t1);
        instruction.setCondition(condition);
        instruction.setRoundingMode(mode);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // One unary operation: the source at 0x300, the destination at 0x310
    template <uint N>
    void checkUnary(SemanticOperation::Operation operation, const SemanticType& type,
                    const char* const (&texts)[N],
                    SemanticOperation::RoundingMode mode = SemanticOperation::ROUND_DYNAMIC)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        SemanticInstruction instruction(operation, type, t1, t0);
        instruction.setRoundingMode(mode);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // The coverage of the group over the operations and the types. The predicate is true
    // for exactly the scalar floats of single and double precision and the operations listed
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(32), SemanticType::integer(64),
            floatOf(SemanticType::FLOAT_HALF), floatOf(SemanticType::FLOAT_SINGLE),
            floatOf(SemanticType::FLOAT_DOUBLE), floatOf(SemanticType::FLOAT_EXTENDED),
            SemanticType::vector(floatOf(SemanticType::FLOAT_SINGLE), 4),
            SemanticType::vector(floatOf(SemanticType::FLOAT_DOUBLE), 2)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        // The scalar single and double types are lowered; the half precision type only
        // by the select (the bits); the others are refused
        const bool expectedTypes[TYPES] = { 0, 0, 0, 1, 1, 0, 0, 0 };
        const SemanticOperation::Operation operations[] = {
            SemanticOperation::OP_FLOAT_ADD, SemanticOperation::OP_FLOAT_SUBTRACT,
            SemanticOperation::OP_FLOAT_MULTIPLY, SemanticOperation::OP_FLOAT_DIVIDE,
            SemanticOperation::OP_FLOAT_SQUARE_ROOT, SemanticOperation::OP_FLOAT_ABSOLUTE,
            SemanticOperation::OP_FLOAT_NEGATE, SemanticOperation::OP_FLOAT_MULTIPLY_ADD,
            SemanticOperation::OP_COMPARE, SemanticOperation::OP_SELECT
        };
        const uint OPERATIONS = sizeof(operations) / sizeof(operations[0]);

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            bool listed = false;
            for (uint o = 0; o < OPERATIONS; o++)
                listed = listed || (operations[o] == operation);
            for (uint t = 0; t < TYPES; t++)
            {
                const bool halfSelect = (t == 2) &&
                    (operation == SemanticOperation::OP_SELECT);
                const bool expected = (listed && expectedTypes[t]) || halfSelect;
                TESTS_ASSERT(a64lowering::isSupportedFloat(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
                // The target: the listed operations on the float types (the other groups
                // claim the moves of the float types, and the vector floats). The 80 bit
                // operations are the x87 group's: inline or one instruction exit (A64LoweringX87.cpp)
                const bool isExtended = (t == 5);
                if (listed && (t >= 2) && (t <= 5))
                    TESTS_ASSERT(target->isSupported(operation, types[t]) ==
                                 (expected || isExtended));
            }
        }
        // The 2 float types of the listed operations, and the half precision select
        TESTS_ASSERT(supported == OPERATIONS * 2 + 1);
    }

    // ADD, SUBTRACT, MULTIPLY, DIVIDE on registers, and a constant second source
    void testArithmetic()
    {
        {   // 32 bit add of two slots
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fadd s0, s0, s1", "str s0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_ADD, floatOf(SemanticType::FLOAT_SINGLE),
                        floatOf(SemanticType::FLOAT_SINGLE), texts);
        }
        {   // 64 bit subtract
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fsub d0, d0, d1", "str d0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_SUBTRACT, floatOf(SemanticType::FLOAT_DOUBLE),
                        floatOf(SemanticType::FLOAT_DOUBLE), texts);
        }
        {   // 64 bit multiply
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fmul d0, d0, d1", "str d0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_MULTIPLY, floatOf(SemanticType::FLOAT_DOUBLE),
                        floatOf(SemanticType::FLOAT_DOUBLE), texts);
        }
        {   // 32 bit divide
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fdiv s0, s0, s1", "str s0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_DIVIDE, floatOf(SemanticType::FLOAT_SINGLE),
                        floatOf(SemanticType::FLOAT_SINGLE), texts);
        }
        {   // a 64 bit constant (1.0) as the second source: movz and fmov through x10
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, type, t1, t0,
                                             SemanticOperand::immediate((int64)0x3FF0000000000000ULL,
                                                                        type)));
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "movz x10, #0x3ff0, lsl #48",
                                          "fmov d1, x10", "fadd d0, d0, d1",
                                          "str d0, [x28, #0x310]" };
            checkBlock(block, texts);
        }
        {   // a 32 bit constant (2.0) as the first source: x9, then the fmov
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MULTIPLY, type, t1,
                                             SemanticOperand::immediate((int64)0x40000000, type),
                                             t0));
            const char* const texts[] = { "movz w9, #0x4000, lsl #16", "fmov s0, w9",
                                          "ldr s1, [x28, #0x300]", "fmul s0, s0, s1",
                                          "str s0, [x28, #0x310]" };
            checkBlock(block, texts);
        }
    }

    // SQUARE_ROOT, ABSOLUTE, NEGATE: one source
    void testUnary()
    {
        {   // 64 bit square root
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "fsqrt d0, d0",
                                          "str d0, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_FLOAT_SQUARE_ROOT, floatOf(SemanticType::FLOAT_DOUBLE),
                       texts);
        }
        {   // 32 bit absolute value: exact, no rounding bracket
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "fabs s0, s0",
                                          "str s0, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_FLOAT_ABSOLUTE, floatOf(SemanticType::FLOAT_SINGLE),
                       texts);
        }
        {   // 64 bit negate, with a static mode (exact: the mode is not bracketed)
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "fneg d0, d0",
                                          "str d0, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_FLOAT_NEGATE, floatOf(SemanticType::FLOAT_DOUBLE),
                       texts, SemanticOperation::ROUND_TOWARD_ZERO);
        }
    }

    // The static rounding: the FPCR RMode field is set around the operation (nearest even
    // clears it, the directed modes set 1, 2, 3), and the dynamic mode leaves FPCR alone
    void testRounding()
    {
        {   // 64 bit add, toward +infinity (RMode 1): the bracket with x16 and x17
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0x400000", "msr fpcr, x17",
                                          "fadd d0, d0, d1", "msr fpcr, x16",
                                          "str d0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_ADD, floatOf(SemanticType::FLOAT_DOUBLE),
                        floatOf(SemanticType::FLOAT_DOUBLE), texts,
                        SemanticOperation::ROUND_TOWARD_POSITIVE);
        }
        {   // 32 bit divide, nearest even: the field is 0, so only the clear
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "msr fpcr, x17",
                                          "fdiv s0, s0, s1", "msr fpcr, x16",
                                          "str s0, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_FLOAT_DIVIDE, floatOf(SemanticType::FLOAT_SINGLE),
                        floatOf(SemanticType::FLOAT_SINGLE), texts,
                        SemanticOperation::ROUND_NEAREST_EVEN);
        }
        {   // 64 bit square root, toward zero (RMode 3)
            const char* const texts[] = { "ldr d0, [x28, #0x300]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0xc00000", "msr fpcr, x17",
                                          "fsqrt d0, d0", "msr fpcr, x16",
                                          "str d0, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_FLOAT_SQUARE_ROOT, floatOf(SemanticType::FLOAT_DOUBLE),
                       texts, SemanticOperation::ROUND_TOWARD_ZERO);
        }
    }

    // OP_FLOAT_MULTIPLY_ADD: d = s0 * s1 + s2 as one fmadd (the addend is the third source)
    void testFusedMultiplyAdd()
    {
        {   // 64 bit: three slots, fmadd d0, d0, d1, d2
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, type, t3,
                                             t0, t1, t2));
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "ldr d2, [x28, #0x320]", "fmadd d0, d0, d1, d2",
                                          "str d0, [x28, #0x330]" };
            checkBlock(block, texts);
        }
        {   // 32 bit with a static mode: the bracket around the fused operation
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, type, t3,
                                            t0, t1, t2);
            instruction.setRoundingMode(SemanticOperation::ROUND_TOWARD_NEGATIVE);
            block.append(instruction);
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "ldr s2, [x28, #0x320]",
                                          "mrs x16, fpcr", "mov x17, x16",
                                          "and x17, x17, #0xffffffffff3fffff",
                                          "orr x17, x17, #0x800000", "msr fpcr, x17",
                                          "fmadd s0, s0, s1, s2", "msr fpcr, x16",
                                          "str s0, [x28, #0x330]" };
            checkBlock(block, texts);
        }
    }

    // The compares: the words of the forms (the signaling FCMPE for the orderings,
    // FCMP for the equalities) and the lowered conditions evaluated
    void testCompares()
    {
        {   // less: fcmpe, the mi condition
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fcmpe d0, d1", "cset w9, mi",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, floatOf(SemanticType::FLOAT_DOUBLE),
                        SemanticType::integer(1), texts, SemanticOperation::ROUND_DYNAMIC,
                        SemanticOperation::COND_FLOAT_LESS);
        }
        {   // equal: the quiet compare, the eq condition
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fcmp s0, s1", "cset w9, eq",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, floatOf(SemanticType::FLOAT_SINGLE),
                        SemanticType::integer(1), texts, SemanticOperation::ROUND_DYNAMIC,
                        SemanticOperation::COND_FLOAT_EQUAL);
        }
        {   // unordered or equal: two csets, the or
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fcmp d0, d1", "cset w9, vs", "cset w10, eq",
                                          "orr w9, w9, w10", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, floatOf(SemanticType::FLOAT_DOUBLE),
                        SemanticType::integer(1), texts, SemanticOperation::ROUND_DYNAMIC,
                        SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL);
        }
        {   // a constant operand (1.0 as the second source) of the ordering
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(1));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, type, t1, t0,
                                            SemanticOperand::immediate((int64)0x3F800000, type));
            instruction.setCondition(SemanticOperation::COND_FLOAT_GREATER_EQUAL);
            block.append(instruction);
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "movz w10, #0x3f80, lsl #16",
                                          "fmov s1, w10", "fcmpe s0, s1", "cset w9, ge",
                                          "strb w9, [x28, #0x310]" };
            checkBlock(block, texts);
        }
        {   // always and never: the constant boolean, no source is read
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(SemanticType::integer(1));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, type, t2, t0, t1);
            instruction.setCondition(SemanticOperation::COND_ALWAYS);
            block.append(instruction);
            const char* const texts[] = { "movz w9, #0x1", "strb w9, [x28, #0x320]" };
            checkBlock(block, texts);
        }
        testCompareTruthTable();
    }

    // The condition of every row of the truth table: the lowered compare words are evaluated
    // with the NZCV of each relation (FCMP), and the boolean is the truth table's
    void testCompareTruthTable()
    {
        const uint rows = sizeof(TRUTH_TABLE) / sizeof(TRUTH_TABLE[0]);
        TESTS_ASSERT(rows == 11);
        for (uint r = 0; r < rows; r++)
        {
            const SemanticOperation::Condition condition = TRUTH_TABLE[r].m_condition;
            for (uint type = 0; type < 2; type++)
            {
                SemanticBlock block = newBlock();
                const SemanticType floatType = floatOf((type == 0) ?
                    SemanticType::FLOAT_SINGLE : SemanticType::FLOAT_DOUBLE);
                const SemanticOperand t0 = block.newTemporary(floatType);
                const SemanticOperand t1 = block.newTemporary(floatType);
                const SemanticOperand t2 = block.newTemporary(SemanticType::integer(1));
                SemanticInstruction instruction(SemanticOperation::OP_COMPARE, floatType,
                                                t2, t0, t1);
                instruction.setCondition(condition);
                block.append(instruction);

                A64Lowering lowering;
                SemanticLoweredBlock result;
                lowering.lowerBlock(block, FloatRegisterMap(), result);
                // Words: the two loads, the compare, one or two csets, [orr], the store, the jump
                const uint count = result.m_code.getSize() / 4;
                TESTS_ASSERT((count == 6) || (count == 8));
                const bool isOr = (count == 8);
                const uint csetAt = 3;
                for (uint relation = 0; relation < 4; relation++)
                {
                    const Flags& flags = RELATIONS[relation];
                    uint32 value = csetValue(wordAt(result.m_code, csetAt), flags);
                    if (isOr)
                        value |= csetValue(wordAt(result.m_code, csetAt + 1), flags);
                    TESTS_ASSERT((value != 0) == TRUTH_TABLE[r].m_values[relation]);
                    m_truthChecks++;
                }
            }
        }
    }

    // SELECT of a float: the condition is a boolean, fcsel picks the first source when it is set
    void testSelects()
    {
        {   // a 64 bit select by a slot condition: cmp #0 and fcsel
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(1));
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type, t3, t0, t1, t2));
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldr d0, [x28, #0x310]",
                                          "ldr d1, [x28, #0x320]", "cmp w9, #0",
                                          "fcsel d0, d0, d1, ne", "str d0, [x28, #0x330]" };
            checkBlock(block, texts);
        }
        {   // a 32 bit select by a constant true: the first source, no compare
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type, t1,
                                             SemanticOperand::immediate(1, SemanticType::integer(1)),
                                             t0, SemanticOperand::immediate(0x3F800000, type)));
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "str s0, [x28, #0x310]" };
            checkBlock(block, texts);
        }
        {   // a 16 bit select by a slot condition: the 16 bits, csel and strh
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_HALF);
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(1));
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type, t3, t0, t1, t2));
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]",
                                          "ldrh w11, [x28, #0x320]", "cmp w9, #0",
                                          "csel w9, w10, w11, ne", "strh w9, [x28, #0x330]" };
            checkBlock(block, texts);
        }
        {   // a 16 bit select by a constant false: the second source, no compare
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_HALF);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type, t1,
                                             SemanticOperand::immediate(0, SemanticType::integer(1)),
                                             t0, SemanticOperand::immediate(0x3C00, type)));
            const char* const texts[] = { "movz w9, #0x3c00", "strh w9, [x28, #0x310]" };
            checkBlock(block, texts);
        }
    }

    // The refusals: the types which are not scalar single or double, the rounding modes
    // without an FPCR field, the behaviors of the other guests, and the malformed operands
    void testRefusals()
    {
        {   // half precision (refused: the operation is not implemented)
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_HALF);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, type, t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) <
                         message.length());
        }
        {   // extended precision arithmetic is one instruction exit of its guest instruction
            // (the x87 group), not a refusal
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, type, t1, t0, t0));
            bool thrown = false;
            lowerFailure(block, thrown);
            TESTS_ASSERT(!thrown);
        }
        {   // a select of half precision values takes half precision values only
            SemanticBlock block = newBlock();
            const SemanticType half = floatOf(SemanticType::FLOAT_HALF);
            const SemanticType single = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(1));
            const SemanticOperand t1 = block.newTemporary(half);
            const SemanticOperand t2 = block.newTemporary(single);
            const SemanticOperand t3 = block.newTemporary(half);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, half, t3, t0, t1, t2));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("is not a half precision float")) <
                         message.length());
        }
        {   // nearest away and round to odd have no FPCR field
            const SemanticOperation::RoundingMode modes[] = {
                SemanticOperation::ROUND_NEAREST_AWAY, SemanticOperation::ROUND_TO_ODD
            };
            for (uint m = 0; m < 2; m++)
            {
                SemanticBlock block = newBlock();
                const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
                const SemanticOperand t0 = block.newTemporary(type);
                const SemanticOperand t1 = block.newTemporary(type);
                const SemanticOperand t2 = block.newTemporary(type);
                SemanticInstruction instruction(SemanticOperation::OP_FLOAT_ADD, type, t2, t0, t1);
                instruction.setRoundingMode(modes[m]);
                block.append(instruction);
                bool thrown = false;
                const cString message = lowerFailure(block, thrown);
                TESTS_ASSERT(thrown);
                TESTS_ASSERT(message.find(cString("the rounding mode has no FPCR RMode field")) <
                             message.length());
            }
        }
        {   // a multiply of the other behavior (ARM FMULX): refused
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MULTIPLY, type, t2, t0, t1);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MULTIPLY_EXTENDED);
            block.append(instruction);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("this behavior of the float operation")) <
                         message.length());
        }
        {   // the fused step of the reciprocal estimate: refused
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, type, t3,
                                            t0, t1, t2);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_STEP_RECIPROCAL);
            block.append(instruction);
            bool thrown = false;
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
        }
        {   // a float compare with an integer condition
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(SemanticType::integer(1));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, type, t2, t0, t1);
            instruction.setCondition(SemanticOperation::COND_EQUAL);
            block.append(instruction);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("this condition is not a float compare")) <
                         message.length());
        }
        {   // a compare result which is not a boolean
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(SemanticType::integer(8));
            SemanticInstruction instruction(SemanticOperation::OP_COMPARE, type, t2, t0, t1);
            instruction.setCondition(SemanticOperation::COND_FLOAT_LESS);
            block.append(instruction);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the result of a float compare is a single boolean")) <
                         message.length());
        }
        {   // a source of another width than the destination
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t1 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t2 = block.newTemporary(floatOf(SemanticType::FLOAT_DOUBLE));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD,
                                             floatOf(SemanticType::FLOAT_SINGLE), t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the destination is not of the width")) <
                         message.length());
        }
        {   // a select whose condition is not a boolean
            SemanticBlock block = newBlock();
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(8));
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            const SemanticOperand t3 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type, t3, t0, t1, t2));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the condition of a float select is a boolean")) <
                         message.length());
        }
    }

    // The scan ran on every word of the blocks above, and it is not vacuous
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords > 90);
        TESTS_ASSERT(m_seenRegisters > 0);
        TESTS_ASSERT(m_truthChecks == 11 * 2 * 4);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("fmadd d8, d9, d1, d2", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 4);
        TESTS_ASSERT(disallowed == 2);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("fadd d8, d9, d10", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 3);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("fcmp s16, s17", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 2);
        TESTS_ASSERT(disallowed == 0);
    }

    TestObjectTestA64LoweringFloat() : m_scannedWords(0), m_seenRegisters(0), m_truthChecks(0),
                                       m_x86Words(0) {}

    virtual void test()
    {
        testCoverage();
        testArithmetic();
        testUnary();
        testRounding();
        testFusedMultiplyAdd();
        testCompares();
        testSelects();
        testRefusals();
        testRegisterScan();
        testX86NanPolicy();
        printf("A64 lowering float tests passed (%u words scanned, %u truth checks, "
               "%u x86 NaN words)\n", (unsigned)m_scannedWords, (unsigned)m_truthChecks,
               (unsigned)m_x86Words);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, the register tokens seen, the truth checks
    uint m_scannedWords;
    uint m_seenRegisters;
    uint m_truthChecks;
    uint m_x86Words;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringFloat g_globalTestA64LoweringFloat;
