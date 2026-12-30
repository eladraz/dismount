/*
 * TestA64LoweringConvert.cpp
 *
 * Tests of the rounding and conversion group of the A64 lowering
 * (A64LoweringConvert.cpp): the coverage predicate swept over the operations and
 * the types, the exact words of representative conversions (the rounding forms,
 * the float conversion, the integer to float forms with the narrow sign
 * extension, the float to integer forms with the ARM clamp of a narrow result),
 * the refusals with their messages, and a register scan of every word. The
 * expected words are the ARM encodings written as text and assembled by the text
 * assembler (ArmAssemblerStream), which is the oracle. The numeric behaviour of
 * the sequences (the IA-32 and RISC-V fix-ups, the directed roundings) is
 * checked against the interpreter by the lift-back suites of the Arm64 and RISC-V
 * rows, not here.
 *
 * The temporaries of the blocks are at 0x300 (the first), 0x310 (the second),
 * 0x320 (the third); the state is x28, the memory base x27.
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

// The predicate of the group (A64LoweringConvert.cpp; the private header is not
// visible from the tests)
namespace a64lowering {
bool isSupportedConvert(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class ConvertRegisterMap : public SemanticRegisterMap {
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

// A register token: x9..x17, the state and the base, and v0..v7 and v16..v31 (the w, s,
// d, q, h and b names are the same registers). sp, lr and fp are never allowed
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
    if (length < 2)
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

// The register tokens of the disassembly of one word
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

SemanticType floatOf(SemanticType::FloatFormat format)
{
    return SemanticType::floating(format);
}

class TestObjectTestA64LoweringConvert : public cTestObject {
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
            lowering.lowerBlock(block, ConvertRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the
    // fall-through jump to 0x1004. Every word is scanned for the registers of the contract
    template <uint N>
    void checkBlock(const SemanticBlock& block, const char* const (&texts)[N])
    {
        A64Lowering lowering;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, ConvertRegisterMap(), result);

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

    // One conversion: the source at 0x300, the destination at 0x310. The instruction's
    // type is the destination's (the lift's convention for the conversions)
    template <uint N>
    void checkConvert(SemanticOperation::Operation operation, const SemanticType& source,
                      const SemanticType& destination, SemanticOperation::RoundingMode mode,
                      const char* const (&texts)[N],
                      SemanticOperation::Behavior behavior = SemanticOperation::BEHAVIOR_DEFAULT)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(source);
        const SemanticOperand t1 = block.newTemporary(destination);
        SemanticInstruction instruction(operation, destination, t1, t0);
        instruction.setRoundingMode(mode);
        instruction.setBehavior(behavior);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // The predicate over the operations and the types: the four conversions of the scalar
    // floats of single and double precision, and the float to integer conversions of the
    // integers of 8 to 64 bits; the vector and half, extended formats are not claimed.
    // The target answers the same for the types it can be asked about.
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(8), SemanticType::integer(16),
            SemanticType::integer(32), SemanticType::integer(64),
            floatOf(SemanticType::FLOAT_HALF), floatOf(SemanticType::FLOAT_SINGLE),
            floatOf(SemanticType::FLOAT_DOUBLE), floatOf(SemanticType::FLOAT_EXTENDED),
            SemanticType::vector(floatOf(SemanticType::FLOAT_SINGLE), 4)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        const SemanticOperation::Operation floatOperations[] = {
            SemanticOperation::OP_FLOAT_ROUND, SemanticOperation::OP_FLOAT_CONVERT,
            SemanticOperation::OP_SIGNED_TO_FLOAT, SemanticOperation::OP_UNSIGNED_TO_FLOAT
        };
        const SemanticOperation::Operation integerOperations[] = {
            SemanticOperation::OP_FLOAT_TO_SIGNED, SemanticOperation::OP_FLOAT_TO_UNSIGNED
        };
        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            bool isFloatOp = false;
            bool isIntegerOp = false;
            for (uint o = 0; o < 4; o++)
                isFloatOp = isFloatOp || (floatOperations[o] == operation);
            for (uint o = 0; o < 2; o++)
                isIntegerOp = isIntegerOp || (integerOperations[o] == operation);
            for (uint t = 0; t < TYPES; t++)
            {
                // The float conversions claim the scalar single and double results; the
                // float to integer conversions claim the integers of 8 to 64 bits
                const bool expectedFloat = isFloatOp && ((t == 5) || (t == 6));
                const bool expectedInteger = isIntegerOp && (t <= 3);
                const bool expected = expectedFloat || expectedInteger;
                TESTS_ASSERT(a64lowering::isSupportedConvert(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
                if (expected)
                    TESTS_ASSERT(target->isSupported(operation, types[t]));
            }
        }
        // 4 operations on 2 float types and 2 operations on 4 integer types
        TESTS_ASSERT(supported == 4 * 2 + 2 * 4);
    }

    // The rounds: the static forms are the FRINT of the mode, the dynamic is FRINTI and the
    // inexact form FRINTX
    void testRounding()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        {   // toward zero, double
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "frintz d0, d0",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, d, d,
                         SemanticOperation::ROUND_TOWARD_ZERO, texts);
        }
        {   // nearest even, single
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "frintn s0, s0",
                                          "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, s, s,
                         SemanticOperation::ROUND_NEAREST_EVEN, texts);
        }
        {   // nearest away is the FRINTA form (no FPCR field is needed)
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "frinta d0, d0",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, d, d,
                         SemanticOperation::ROUND_NEAREST_AWAY, texts);
        }
        {   // the four directed forms
            const char* const up[] = { "ldr d0, [x28, #0x300]", "frintp d0, d0",
                                       "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, d, d,
                         SemanticOperation::ROUND_TOWARD_POSITIVE, up);
            const char* const down[] = { "ldr d0, [x28, #0x300]", "frintm d0, d0",
                                         "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, d, d,
                         SemanticOperation::ROUND_TOWARD_NEGATIVE, down);
        }
        {   // dynamic with the inexact signal (the default kind): the FPCR mode, FRINTX
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "frintx s0, s0",
                                          "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_ROUND, s, s,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // dynamic without the signal: FRINTI, the FPCR mode
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "frinti s0, s0",
                                          "str s0, [x28, #0x310]" };
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(s);
            const SemanticOperand t1 = block.newTemporary(s);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_ROUND, s, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
            instruction.setKind(SemanticOperation::FLOAT_ROUND_SUPPRESS_INEXACT);
            block.append(instruction);
            checkBlock(block, texts);
        }
    }

    // The float conversions: fcvt in both directions, and the round to odd of the narrowing
    void testFloatConvert()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        {   // double to single, dynamic
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "fcvt s0, d0",
                                          "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_CONVERT, d, s,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // single to double
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "fcvt d0, s0",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_CONVERT, s, d,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // round to odd: FCVTXN
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "fcvtxn s0, d0",
                                          "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_CONVERT, d, s,
                         SemanticOperation::ROUND_TO_ODD, texts);
        }
    }

    // The integer to float conversions: the W form of 32 bits, the narrow sources are
    // loaded at their width (a signed one sign extended into W)
    void testIntegerToFloat()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        {   // signed 32 bit to single
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "scvtf s0, w9",
                                          "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_SIGNED_TO_FLOAT, SemanticType::integer(32), s,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // unsigned 8 bit to double: zero extended, UCVTF of the W form
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ucvtf d0, w9",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_UNSIGNED_TO_FLOAT, SemanticType::integer(8), d,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // signed 8 bit to double: sign extended
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "sxtb w9, w9",
                                          "scvtf d0, w9", "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_SIGNED_TO_FLOAT, SemanticType::integer(8), d,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // unsigned 64 bit to double: the X form
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ucvtf d0, x9",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_UNSIGNED_TO_FLOAT, SemanticType::integer(64), d,
                         SemanticOperation::ROUND_DYNAMIC, texts);
        }
        {   // unsigned 64 bit to double with 53 fraction bits: the exact product with 2^-53
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ucvtf d0, x9",
                                          "mov x10, #0x3ca0000000000000", "fmov d1, x10",
                                          "fmul d0, d0, d1", "str d0, [x28, #0x310]" };
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(d);
            SemanticInstruction instruction(SemanticOperation::OP_UNSIGNED_TO_FLOAT, d, t1, t0,
                SemanticOperand::immediate(53, SemanticType::integer(8)));
            instruction.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
            block.append(instruction);
            checkBlock(block, texts);
        }
    }

    // The float to integer conversions with ARM saturation: the 64 bit result is native
    // (no clamp), and a narrow result is clamped to its bounds in the integer domain
    // Nearest, ties away from zero: the integer rounded on its bits (the clz, the
    // shifts and the round bit) and scaled exactly; the double to single tie
    // sequence with the FPCR brackets toward zero and toward +infinity; a widening
    // is exact
    void testNearestAway()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        {   // signed 32 bit to single: |x| in x9, the rounded integer in x13, 2^sh in v1
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "sxtw x9, w9", "cmp x9, #0", "cset x10, lt",
                "csneg x9, x9, x9, ge", "clz x11, x9", "mov x12, #40", "sub x12, x12, x11",
                "mov x14, #0", "cmp x12, #0", "csel x12, x14, x12, lt", "lsr x13, x9, x12",
                "sub x14, x12, #1", "lsr x15, x9, x14", "ubfx x15, x15, #0, #1",
                "cmp x12, #0", "cset x14, gt", "and x15, x15, x14", "add x13, x13, x15",
                "ucvtf s0, x13", "add x14, x12, #127", "lsl w14, w14, #23", "fmov s1, w14",
                "fmul s0, s0, s1", "cmp x10, #0", "fneg s1, s0", "fcsel s0, s1, s0, ne",
                "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_SIGNED_TO_FLOAT, SemanticType::integer(32), s,
                         SemanticOperation::ROUND_NEAREST_AWAY, texts);
        }
        {   // unsigned 64 bit to double: no sign, sh = bit length - 53
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "clz x11, x9", "mov x12, #11", "sub x12, x12, x11",
                "mov x14, #0", "cmp x12, #0", "csel x12, x14, x12, lt", "lsr x13, x9, x12",
                "sub x14, x12, #1", "lsr x15, x9, x14", "ubfx x15, x15, #0, #1",
                "cmp x12, #0", "cset x14, gt", "and x15, x15, x14", "add x13, x13, x15",
                "ucvtf d0, x13", "add x14, x12, #1023", "lsl x14, x14, #52", "fmov d1, x14",
                "fmul d0, d0, d1", "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_UNSIGNED_TO_FLOAT, SemanticType::integer(64), d,
                         SemanticOperation::ROUND_NEAREST_AWAY, texts);
        }
        {   // double to single: d and u by the brackets (toward zero, then +infinity), the
            // tie test 2|x| >= d + u, the midpoint of the largest single, the sign
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "fmov x9, d0", "fabs d1, d0",
                "mrs x16, fpcr", "mov x17, x16", "and x17, x17, #0xffffffffff3fffff",
                "orr x17, x17, #0xc00000", "msr fpcr, x17", "fcvt s2, d1", "msr fpcr, x16",
                "fcvt d2, s2",
                "mrs x16, fpcr", "mov x17, x16", "and x17, x17, #0xffffffffff3fffff",
                "orr x17, x17, #0x400000", "msr fpcr, x17", "fcvt s3, d1", "msr fpcr, x16",
                "fcvt d3, s3",
                "fadd d4, d2, d3", "fadd d5, d1, d1", "fcmp d5, d4", "fcsel d6, d3, d2, ge",
                "movn x10, #0xffff", "movk x10, #0xf000, lsl #16", "movk x10, #0x47ef, lsl #48",
                "fmov d7, x10", "fcmp d1, d7", "movz x11, #0x7ff0, lsl #48", "fmov d5, x11",
                "fcsel d6, d5, d6, ge", "cmp x9, #0", "fneg d7, d6", "fcsel d6, d7, d6, lt",
                "fcvt s0, d6", "str s0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_CONVERT, d, s,
                         SemanticOperation::ROUND_NEAREST_AWAY, texts);
        }
        {   // single to double: exact, the rounding mode is not used
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "fcvt d0, s0",
                                          "str d0, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_CONVERT, s, d,
                         SemanticOperation::ROUND_NEAREST_AWAY, texts);
        }
    }

    void testFloatToInteger()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        {   // 64 bit signed, toward zero, ARM: the native saturation
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "frintz d0, d0",
                                          "fcvtzs x9, d0", "movn x11, #0x8000, lsl #48",
                                          "str x9, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_TO_SIGNED, d, SemanticType::integer(64),
                         SemanticOperation::ROUND_TOWARD_ZERO, texts,
                         SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
        }
        {   // 8 bit signed, nearest even, ARM: clamp to [-128, 127]
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "frintn d0, d0",
                                          "fcvtzs x9, d0", "mov x11, #0x7f",
                                          "mov x12, #-128", "cmp x9, x11",
                                          "csel x9, x11, x9, gt", "cmp x9, x12",
                                          "csel x9, x12, x9, lt", "strb w9, [x28, #0x310]" };
            checkConvert(SemanticOperation::OP_FLOAT_TO_SIGNED, d, SemanticType::integer(8),
                         SemanticOperation::ROUND_NEAREST_EVEN, texts,
                         SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO);
        }
    }

    // The refusals: the modes with no FPCR field or instruction, the behaviours not
    // implemented, and the formats outside single and double
    void testRefusals()
    {
        const SemanticType d = floatOf(SemanticType::FLOAT_DOUBLE);
        const SemanticType s = floatOf(SemanticType::FLOAT_SINGLE);
        const SemanticType h = floatOf(SemanticType::FLOAT_HALF);
        bool thrown = false;
        {   // int to float has no round to odd
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(32));
            const SemanticOperand t1 = block.newTemporary(s);
            SemanticInstruction instruction(SemanticOperation::OP_SIGNED_TO_FLOAT, s, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(instruction);
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown && (message.find(cString("lowering:")) < message.length()));
            m_refusals++;
        }
        {   // the float convert has no round to odd outside double to single
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(s);
            const SemanticOperand t1 = block.newTemporary(d);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CONVERT, d, t1, t0);
            instruction.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(instruction);
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            m_refusals++;
        }
        {   // the round to a bounded integer is not implemented
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(d);
            const SemanticOperand t1 = block.newTemporary(d);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_ROUND, d, t1, t0);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_ROUND_INTEGER_32);
            block.append(instruction);
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown && (message.find(cString("lowering:")) < message.length()));
            m_refusals++;
        }
        {   // a half precision source of a float to integer conversion
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(h);
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(16));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_SIGNED,
                                            SemanticType::integer(16), t1, t0);
            block.append(instruction);
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            m_refusals++;
        }
        {   // a behaviour of another group on a float to integer conversion 
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(d);
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_TO_UNSIGNED,
                                            SemanticType::integer(32), t1, t0);
            instruction.setBehavior((SemanticOperation::Behavior)15);   // above the convert values
            block.append(instruction);
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            m_refusals++;
        }
    }

    TestObjectTestA64LoweringConvert() : m_scannedWords(0), m_seenRegisters(0), m_refusals(0) {}

    virtual void test()
    {
        testCoverage();
        testRounding();
        testFloatConvert();
        testIntegerToFloat();
        testNearestAway();
        testFloatToInteger();
        testRefusals();
        printf("A64 lowering convert tests passed (%u words scanned, %u registers, %u refusals)\n",
               (unsigned)m_scannedWords, (unsigned)m_seenRegisters, (unsigned)m_refusals);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, the register tokens seen, the refusals
    uint m_scannedWords;
    uint m_seenRegisters;
    uint m_refusals;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringConvert g_globalTestA64LoweringConvert;
