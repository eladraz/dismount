/*
 * TestA64LoweringInteger.cpp
 *
 * Tests of the integer group of the A64 lowering (A64LoweringInteger.cpp): the
 * coverage predicate swept over the operations and the types (the AMD64 coverage
 * table), the exact words of the divides (the three behaviours, the signed
 * overflow, the fault trap exit), the counts, the byte and bit order, the high
 * multiply of mixed signs, the carry chain, the minimum and maximum, and the
 * saturating arithmetic, the refusals, and a register scan of every word. The
 * expected words are written here as text and assembled by the text assembler
 * (ArmAssemblerStream), which is the oracle: nothing is copied from the lowering.
 * Branch targets in the texts are absolute addresses, computed from the word index.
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

// The predicate of the group (A64LoweringInteger.cpp; the private header is not
// visible from the tests)
namespace a64lowering {
bool isSupportedInteger(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class IntegerRegisterMap : public SemanticRegisterMap {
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

// The word of a branch to its own address: the encoding of an unresolved reference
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
    if ((kind != 'x') && (kind != 'w') && (kind != 'v') && (kind != 'b') &&
        (kind != 'h') && (kind != 's') && (kind != 'd') && (kind != 'q'))
        return;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return;
        number = number * 10 + (uint)(text[i] - '0');
    }
    if (number > 31 || (text[1] == '0' && length > 2))
        return;
    registers++;
    bool allowed = false;
    if (kind == 'v' || kind == 'b' || kind == 'h' || kind == 's' || kind == 'd' || kind == 'q')
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    else
        allowed = ((number >= 9) && (number <= 15)) || (number == state) || (number == base) ||
                  (number == 16) || (number == 17) || (number == 31);
    if (!allowed)
        disallowed++;
}

// Scan the registers of one word: every token of its disassembly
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

// The integer type of a width
SemanticType integerOf(uint bits)
{
    return SemanticType::integer(bits);
}

class TestObjectTestA64LoweringInteger : public cTestObject {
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
            lowering.lowerBlock(block, IntegerRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the fall-through
    // jump (the last word). 'dependencies' is the number of external references: the
    // fall-through, and the exit of a trap. Every word is scanned for the registers
    template <uint N>
    void checkBlock(const SemanticBlock& block, const char* const (&texts)[N],
                    uint dependencies = 1)
    {
        A64Lowering lowering;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, IntegerRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));
        TESTS_ASSERT(result.m_dependencies.length() == dependencies);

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

    // One unary instruction: the source at 0x300, the destination at 0x310
    template <uint N>
    void checkUnary(SemanticOperation::Operation operation, const SemanticType& type,
                    const SemanticType& result, const char* const (&texts)[N])
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(result);
        block.append(SemanticInstruction(operation, type, t1, t0));
        checkBlock(block, texts);
    }

    // One binary instruction: sources at 0x300 and 0x310, destination 0x320. The behaviour
    // is set when it isn't the default
    template <uint N>
    void checkBinary(SemanticOperation::Operation operation, const SemanticType& type,
                     const SemanticType& result, const char* const (&texts)[N],
                     SemanticOperation::Behavior behavior = SemanticOperation::BEHAVIOR_DEFAULT,
                     uint dependencies = 1)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        const SemanticOperand t2 = block.newTemporary(result);
        SemanticInstruction instruction(operation, type, t2, t0, t1);
        instruction.setBehavior(behavior);
        block.append(instruction);
        checkBlock(block, texts, dependencies);
    }

    // The coverage of the group over the operations and the types: the AMD64 table. The
    // predicate is true for the integers of 8 to 64 bits (16 to 64 for the high multiply)
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(1), SemanticType::integer(8), SemanticType::integer(16),
            SemanticType::integer(32), SemanticType::integer(64), SemanticType::integer(128),
            SemanticType::floating(SemanticType::FLOAT_HALF),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::floating(SemanticType::FLOAT_DOUBLE),
            SemanticType::vector(SemanticType::integer(32), 2),
            SemanticType::vector(SemanticType::integer(32), 4)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        // The integers of 8 to 64 bits, the high multiply of 16 to 64 bits
        const bool widths[TYPES] = { 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0 };
        const bool highWidths[TYPES] = { 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0 };

        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            for (uint t = 0; t < TYPES; t++)
            {
                bool expected = false;
                switch (operation)
                {
                case SemanticOperation::OP_DIVIDE_SIGNED:
                case SemanticOperation::OP_DIVIDE_UNSIGNED:
                case SemanticOperation::OP_REMAINDER_SIGNED:
                case SemanticOperation::OP_REMAINDER_UNSIGNED:
                case SemanticOperation::OP_COUNT_LEADING_ZEROS:
                case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
                case SemanticOperation::OP_POPULATION_COUNT:
                case SemanticOperation::OP_BYTE_SWAP:
                case SemanticOperation::OP_BIT_REVERSE:
                case SemanticOperation::OP_ADD_CARRY:
                case SemanticOperation::OP_SUBTRACT_BORROW:
                case SemanticOperation::OP_MINIMUM_SIGNED:
                case SemanticOperation::OP_MINIMUM_UNSIGNED:
                case SemanticOperation::OP_MAXIMUM_SIGNED:
                case SemanticOperation::OP_MAXIMUM_UNSIGNED:
                case SemanticOperation::OP_ADD_SATURATE_SIGNED:
                case SemanticOperation::OP_ADD_SATURATE_UNSIGNED:
                case SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED:
                case SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED:
                    expected = widths[t];
                    break;
                case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
                    expected = highWidths[t];
                    break;
                default:
                    expected = false;
                    break;
                }
                TESTS_ASSERT(a64lowering::isSupportedInteger(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
            }
        }
        // 19 operations x 4 widths, and the high multiply x 3 widths
        TESTS_ASSERT(supported == 19 * 4 + 3);
    }

    // The divides: the three behaviours, the remainder, the 8 bit signed operands extended,
    // and the trap exit of the fault (the divisor zero, the signed overflow)
    void testDivide()
    {
        {   // unsigned 32 bit, the default behaviour (the fault): the division, the trap is
            // written after it, and the store of the quotient follows the fall-through jump
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                "cbz w10, 0x14", "udiv w11, w9, w10", "b 0x28",
                "movz x9, #0x1000", "str x9, [x28, #0x400]",
                "movz x10, #0x4", "str x10, [x28, #0x408]",
                "b 0x24", "str w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_DIVIDE_UNSIGNED, integerOf(32), integerOf(32),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_FAULT, 2);
        }
        {   // signed 32 bit fault: the divisor -1 with the minimum dividend traps too
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                "cbz w10, 0x28", "cmn w10, #1", "b.ne 0x20", "movz w12, #0x8000, lsl #16",
                "cmp w9, w12", "b.eq 0x28", "sdiv w11, w9, w10", "b 0x3c",
                "movz x9, #0x1000", "str x9, [x28, #0x400]",
                "movz x10, #0x4", "str x10, [x28, #0x408]",
                "b 0x38", "str w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_DIVIDE_SIGNED, integerOf(32), integerOf(32),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_FAULT, 2);
        }
        {   // unsigned 32 bit, zero: the native quotient is zero and the remainder the dividend
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                "udiv w11, w9, w10", "str w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_DIVIDE_UNSIGNED, integerOf(32), integerOf(32),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
        }
        {   // unsigned 32 bit remainder: the native zero quotient, and msub gives the dividend
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                "udiv w11, w9, w10", "msub w11, w11, w10, w9", "str w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_REMAINDER_UNSIGNED, integerOf(32), integerOf(32),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
        }
        {   // unsigned 32 bit quotient of ALL_ONES (RISC-V): the all ones for a zero divisor
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                "udiv w11, w9, w10", "cmp w10, #0", "csinv w11, w11, wzr, ne",
                "str w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_DIVIDE_UNSIGNED, integerOf(32), integerOf(32),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES);
        }
        {   // signed 8 bit: the operands are sign extended to 32 bits, the quotient is stored
            // at 8 bits (the minimum divided by -1 gives the minimum, as the store truncates)
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                "sxtb w9, w9", "sxtb w10, w10", "sdiv w11, w9, w10", "strb w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_DIVIDE_SIGNED, integerOf(8), integerOf(8),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
        }
        {   // unsigned 16 bit remainder, zero extended operands
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]",
                "udiv w11, w9, w10", "msub w11, w11, w10, w9", "strh w11, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_REMAINDER_UNSIGNED, integerOf(16), integerOf(16),
                        texts, SemanticOperation::BEHAVIOR_DIVIDE_ZERO);
        }
    }

    // The counts, the byte and bit order: the narrow forms correct the 32 bit operation
    void testCountsAndOrder()
    {
        {   // clz of 8 bits: the 32 bit count less 24
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "clz w9, w9", "sub w9, w9, #24", "strb w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_COUNT_LEADING_ZEROS, integerOf(8), integerOf(8), texts);
        }
        {   // clz of 16 bits
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "clz w9, w9", "sub w9, w9, #16", "strh w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_COUNT_LEADING_ZEROS, integerOf(16), integerOf(16), texts);
        }
        {   // clz of 64 bits, native
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "clz x9, x9", "str x9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_COUNT_LEADING_ZEROS, integerOf(64), integerOf(64), texts);
        }
        {   // ctz of 8 bits: the sentinel bit at the width, rbit and clz
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "orr w9, w9, #0x100", "rbit w9, w9", "clz w9, w9",
                "strb w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_COUNT_TRAILING_ZEROS, integerOf(8), integerOf(8), texts);
        }
        {   // ctz of 32 bits: no sentinel, the zero value gives 32
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "rbit w9, w9", "clz w9, w9", "str w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_COUNT_TRAILING_ZEROS, integerOf(32), integerOf(32), texts);
        }
        {   // popcount of 8 bits: the bytes are counted in v0 and summed
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "fmov d0, x9", "cnt v0.8b, v0.8b", "addv b0, v0.8b",
                "fmov w9, s0", "strb w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_POPULATION_COUNT, integerOf(8), integerOf(8), texts);
        }
        {   // popcount of 64 bits
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "fmov d0, x9", "cnt v0.8b, v0.8b", "addv b0, v0.8b",
                "fmov w9, s0", "str x9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_POPULATION_COUNT, integerOf(64), integerOf(64), texts);
        }
        {   // byte swap: 8 bits is a copy, 16 bits is rev16, 32 and 64 bits rev
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "strb w9, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_BYTE_SWAP, integerOf(8), integerOf(8), texts);
        }
        {
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "rev16 w9, w9", "strh w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_BYTE_SWAP, integerOf(16), integerOf(16), texts);
        }
        {
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "rev x9, x9", "str x9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_BYTE_SWAP, integerOf(64), integerOf(64), texts);
        }
        {   // bit reverse of 8 bits: rbit of the 32 bit word, shifted down by 24
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "rbit w9, w9", "lsr w9, w9, #24", "strb w9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_BIT_REVERSE, integerOf(8), integerOf(8), texts);
        }
        {   // bit reverse of 64 bits
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "rbit x9, x9", "str x9, [x28, #0x310]"
            };
            checkUnary(SemanticOperation::OP_BIT_REVERSE, integerOf(64), integerOf(64), texts);
        }
    }

    // The high half of the signed by unsigned product: the 64 bit product for up to 32 bits,
    // the unsigned high half less the unsigned operand for 64 bits
    void testMultiplyHigh()
    {
        {
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]", "sxth x9, w9",
                "madd x9, x9, x10, xzr", "asr x9, x9, #16", "strh w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED, integerOf(16),
                        integerOf(16), texts);
        }
        {
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]", "sxtw x9, w9",
                "madd x9, x9, x10, xzr", "asr x9, x9, #32", "str w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED, integerOf(32),
                        integerOf(32), texts);
        }
        {
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "asr x11, x9, #63",
                "and x11, x11, x10", "umulh x9, x9, x10", "sub x9, x9, x11",
                "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED, integerOf(64),
                        integerOf(64), texts);
        }
    }

    // The carry chain: the carry is a boolean in a byte of the third temporary (0x320), and
    // the result is written at 0x330
    void testCarry()
    {
        {   // add with carry, 32 bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            const SemanticOperand t3 = block.newTemporary(integerOf(32));
            block.append(SemanticInstruction(SemanticOperation::OP_ADD_CARRY, integerOf(32),
                                             t3, t0, t1, t2));
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]", "ldrb w11, [x28, #0x320]",
                "and w11, w11, #0x1", "add w9, w9, w10", "add w9, w9, w11",
                "str w9, [x28, #0x330]"
            };
            checkBlock(block, texts);
        }
        {   // add with carry, 64 bits: plain adds, no host flag
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(64));
            const SemanticOperand t1 = block.newTemporary(integerOf(64));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            const SemanticOperand t3 = block.newTemporary(integerOf(64));
            block.append(SemanticInstruction(SemanticOperation::OP_ADD_CARRY, integerOf(64),
                                             t3, t0, t1, t2));
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "ldrb w11, [x28, #0x320]",
                "and w11, w11, #0x1", "add x9, x9, x10", "add x9, x9, x11",
                "str x9, [x28, #0x330]"
            };
            checkBlock(block, texts);
        }
        {   // subtract with borrow, 8 bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(8));
            const SemanticOperand t1 = block.newTemporary(integerOf(8));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            const SemanticOperand t3 = block.newTemporary(integerOf(8));
            block.append(SemanticInstruction(SemanticOperation::OP_SUBTRACT_BORROW, integerOf(8),
                                             t3, t0, t1, t2));
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]", "ldrb w11, [x28, #0x320]",
                "and w11, w11, #0x1", "sub w9, w9, w10", "sub w9, w9, w11",
                "strb w9, [x28, #0x330]"
            };
            checkBlock(block, texts);
        }
    }

    // The minimum and maximum: the compare, and the select of the first operand by the
    // relation (the narrow signed forms are compared after the sign extension)
    void testMinMax()
    {
        {   // signed minimum, 32 bits
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]", "cmp w9, w10",
                "csel w9, w9, w10, le", "str w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MINIMUM_SIGNED, integerOf(32), integerOf(32), texts);
        }
        {   // unsigned maximum, 64 bits
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "cmp x9, x10",
                "csel x9, x9, x10, hs", "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MAXIMUM_UNSIGNED, integerOf(64), integerOf(64), texts);
        }
        {   // signed maximum, 16 bits: sign extended
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]", "sxth w9, w9",
                "sxth w10, w10", "cmp w9, w10", "csel w9, w9, w10, ge", "strh w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MAXIMUM_SIGNED, integerOf(16), integerOf(16), texts);
        }
        {   // unsigned minimum, 8 bits: zero extended
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]", "cmp w9, w10",
                "csel w9, w9, w10, ls", "strb w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_MINIMUM_UNSIGNED, integerOf(8), integerOf(8), texts);
        }
    }

    // The saturating arithmetic: 64 bit forms on the flags, the narrow forms clamped
    void testSaturate()
    {
        {   // unsigned add, 64 bits: the carry sets all ones
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "adds x9, x9, x10",
                "csinv x9, x9, xzr, lo", "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_ADD_SATURATE_UNSIGNED, integerOf(64), integerOf(64),
                        texts);
        }
        {   // unsigned subtract, 64 bits: no borrow keeps the difference, a borrow gives zero
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "subs x9, x9, x10",
                "csel x9, x9, xzr, hs", "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED, integerOf(64),
                        integerOf(64), texts);
        }
        {   // signed add, 64 bits: the minimum or the maximum by the wrapped sign, on V
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "movz x11, #0x8000, lsl #48",
                "movn x12, #0x8000, lsl #48", "adds x9, x9, x10", "csel x11, x12, x11, mi",
                "csel x9, x11, x9, vs", "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_ADD_SATURATE_SIGNED, integerOf(64), integerOf(64),
                        texts);
        }
        {   // signed subtract, 64 bits
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]", "movz x11, #0x8000, lsl #48",
                "movn x12, #0x8000, lsl #48", "subs x9, x9, x10", "csel x11, x12, x11, mi",
                "csel x9, x11, x9, vs", "str x9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED, integerOf(64),
                        integerOf(64), texts);
        }
        {   // signed add, 8 bits: sign extended, added, clamped to 127 and -128
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]", "sxtb x9, w9",
                "sxtb x10, w10", "add x9, x9, x10", "movz x11, #0x7f", "cmp x9, x11",
                "csel x9, x9, x11, le", "movn x12, #0x7f", "cmp x9, x12",
                "csel x9, x9, x12, ge", "strb w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_ADD_SATURATE_SIGNED, integerOf(8), integerOf(8), texts);
        }
        {   // unsigned add, 16 bits: zero extended, clamped to 0xffff
            const char* const texts[] = {
                "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]", "add x9, x9, x10",
                "movz x11, #0xffff", "cmp x9, x11", "csel x9, x9, x11, ls",
                "strh w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_ADD_SATURATE_UNSIGNED, integerOf(16), integerOf(16),
                        texts);
        }
        {   // unsigned subtract, 8 bits: the borrow gives zero
            const char* const texts[] = {
                "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]", "subs x9, x9, x10",
                "csel x9, x9, xzr, hs", "strb w9, [x28, #0x320]"
            };
            checkBinary(SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED, integerOf(8),
                        integerOf(8), texts);
        }
    }

    // The coverage of the refusals: a 1 bit operand, the 8 bit high multiply, a divide
    // behaviour which is not one, a destination of another width
    void testRefusals()
    {
        {   // a boolean divide is not in the group
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(1));
            const SemanticOperand t1 = block.newTemporary(integerOf(1));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            block.append(SemanticInstruction(SemanticOperation::OP_DIVIDE_UNSIGNED, integerOf(1),
                                             t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) <
                         message.length());
        }
        {   // the 8 bit high multiply is refused, as on AMD64
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(8));
            const SemanticOperand t1 = block.newTemporary(integerOf(8));
            const SemanticOperand t2 = block.newTemporary(integerOf(8));
            block.append(SemanticInstruction(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED,
                                             integerOf(8), t2, t0, t1));
            bool thrown = false;
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
        }
        {   // a behaviour of another operation is not a divide behaviour
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(32));
            SemanticInstruction divide(SemanticOperation::OP_DIVIDE_SIGNED, integerOf(32), t2, t0, t1);
            divide.setBehavior(SemanticOperation::BEHAVIOR_SCALE_INTEGER);
            block.append(divide);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("is not a divide behaviour")) < message.length());
        }
        {   // a destination of another width
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(16));
            block.append(SemanticInstruction(SemanticOperation::OP_MINIMUM_UNSIGNED, integerOf(32),
                                             t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the destination is not of the width")) <
                         message.length());
        }
    }

    // The scan ran on every word of the blocks above, and it is not vacuous
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords > 150);
        TESTS_ASSERT(m_seenRegisters > 0);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("udiv w11, w9, w10", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 0);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("msub x20, x9, x10, x11", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 4);
        TESTS_ASSERT(disallowed == 1);
    }

    TestObjectTestA64LoweringInteger() : m_scannedWords(0), m_seenRegisters(0) {}

    virtual void test()
    {
        testCoverage();
        testDivide();
        testCountsAndOrder();
        testMultiplyHigh();
        testCarry();
        testMinMax();
        testSaturate();
        testRefusals();
        testRegisterScan();
        printf("A64 lowering integer tests passed (%u words scanned)\n", (unsigned)m_scannedWords);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, and the register tokens seen
    uint m_scannedWords;
    uint m_seenRegisters;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringInteger g_globalTestA64LoweringInteger;
