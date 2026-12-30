/*
 * TestA64LoweringAlu.cpp
 *
 * Tests of the ALU group of the A64 lowering (A64LoweringAlu.cpp): the coverage
 * predicate swept over the operations and the types, the exact words of the
 * arithmetic, the logic operations, the multiplies, the shifts and rotates
 * (variable and constant counts, the counts of the width or more), the compares
 * (every integer condition, signed and unsigned, sub-32 bit operands) and the
 * selects, the refusals, and a register scan of every word. The expected words
 * are written here as text and assembled by the text assembler
 * (ArmAssemblerStream), which is the oracle: nothing is copied from the lowering.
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

// The predicate of the group (A64LoweringAlu.cpp; the private header is not
// visible from the tests)
namespace a64lowering {
bool isSupportedAlu(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class AluRegisterMap : public SemanticRegisterMap {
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

// The integer type of a width
SemanticType integerOf(uint bits)
{
    return SemanticType::integer(bits);
}

class TestObjectTestA64LoweringAlu : public cTestObject {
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
            lowering.lowerBlock(block, AluRegisterMap(), result);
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
        lowering.lowerBlock(block, AluRegisterMap(), result);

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

    // One unary operation: the source at 0x300, the destination at 0x310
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

    // One binary operation with two temporaries: sources at 0x300 and 0x310, destination 0x320
    template <uint N>
    void checkBinary(SemanticOperation::Operation operation, const SemanticType& type,
                     const SemanticType& result, const char* const (&texts)[N],
                     SemanticOperation::Condition condition = SemanticOperation::COND_NONE)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        const SemanticOperand t2 = block.newTemporary(result);
        SemanticInstruction instruction(operation, type, t2, t0, t1);
        instruction.setCondition(condition);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // One binary operation with a constant second source (the count or the operand): the
    // source at 0x300 and the destination at 0x310
    template <uint N>
    void checkConstant(SemanticOperation::Operation operation, const SemanticType& type,
                       uint64 constant, const SemanticType& result,
                       const char* const (&texts)[N],
                       SemanticOperation::Condition condition = SemanticOperation::COND_NONE)
    {
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(result);
        SemanticInstruction instruction(operation, type, t1, t0,
                                        SemanticOperand::immediate((int64)constant, type));
        instruction.setCondition(condition);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // The coverage of the group over the operations and the types. The predicate is true
    // for exactly the pairs lowered here: the logic operations, the compares and the selects
    // on the booleans and the integers, the others on the integers of 8 to 64 bits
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
        // The types of the logic, compare and select forms (booleans and 8 to 64 bits)
        const bool withBoolean[TYPES] = { 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0 };
        // The types of the arithmetic, multiply, shift and rotate forms (8 to 64 bits)
        const bool integersOnly[TYPES] = { 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0 };

        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            for (uint t = 0; t < TYPES; t++)
            {
                bool expected = false;
                switch (operation)
                {
                case SemanticOperation::OP_AND:
                case SemanticOperation::OP_OR:
                case SemanticOperation::OP_XOR:
                case SemanticOperation::OP_NOT:
                case SemanticOperation::OP_COMPARE:
                case SemanticOperation::OP_SELECT:
                    expected = withBoolean[t];
                    break;
                case SemanticOperation::OP_ADD:
                case SemanticOperation::OP_SUBTRACT:
                case SemanticOperation::OP_NEGATE:
                case SemanticOperation::OP_AND_NOT:
                case SemanticOperation::OP_MULTIPLY:
                case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED:
                case SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED:
                case SemanticOperation::OP_SHIFT_LEFT:
                case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
                case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
                case SemanticOperation::OP_ROTATE_LEFT:
                case SemanticOperation::OP_ROTATE_RIGHT:
                    expected = integersOnly[t];
                    break;
                default:
                    expected = false;
                    break;
                }
                TESTS_ASSERT(a64lowering::isSupportedAlu(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
            }
        }
        // 6 operations x 5 types (booleans to 64 bits), 12 operations x 4 types (8 to 64 bits)
        TESTS_ASSERT(supported == 6 * 5 + 12 * 4);
    }

    // ADD, SUBTRACT: registers, the immediate forms, and the constants which need a register
    void testAddSubtract()
    {
        {   // 32 bit registers
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "add w9, w9, w10", "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_ADD, integerOf(32), integerOf(32), texts);
        }
        {   // 64 bit registers
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "sub x9, x9, x10", "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_SUBTRACT, integerOf(64), integerOf(64), texts);
        }
        {   // 8 bit: the immediate of 12 bits, the result stored as a byte
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "add w9, w9, #5",
                                          "strb w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_ADD, integerOf(8), 5, integerOf(8), texts);
        }
        {   // 16 bit: a constant of 12 bits shifted by 12
            const char* const texts[] = { "ldrh w9, [x28, #0x300]", "sub w9, w9, #3, lsl #12",
                                          "strh w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_SUBTRACT, integerOf(16), 0x3000, integerOf(16),
                          texts);
        }
        {   // 32 bit constant with no immediate form: movz and movk, then the register add
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "movz w10, #0x2345",
                                          "movk w10, #0x1, lsl #16", "add w9, w9, w10",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_ADD, integerOf(32), 0x12345, integerOf(32),
                          texts);
        }
    }

    // AND, OR, XOR, NOT, NEGATE, AND_NOT
    void testLogic()
    {
        {   // 8 bit and: byte loads and the byte store
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "and w9, w9, w10", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_AND, integerOf(8), integerOf(8), texts);
        }
        {   // 16 bit or
            const char* const texts[] = { "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]",
                                          "orr w9, w9, w10", "strh w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_OR, integerOf(16), integerOf(16), texts);
        }
        {   // 64 bit xor
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "eor x9, x9, x10", "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_XOR, integerOf(64), integerOf(64), texts);
        }
        {   // a logic immediate: 0xff encodes
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "and w9, w9, #0xff",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_AND, integerOf(32), 0xff, integerOf(32), texts);
        }
        {   // a boolean and, the byte of each operand
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "and w9, w9, w10", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_AND, integerOf(1), integerOf(1), texts);
        }
        {   // a boolean not flips its bit
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "eor w9, w9, #0x1",
                                          "strb w9, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_NOT, integerOf(1), integerOf(1), texts);
        }
        {   // a 32 bit not is orn with the zero register
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "orn w9, wzr, w9",
                                          "str w9, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_NOT, integerOf(32), integerOf(32), texts);
        }
        {   // 64 bit negate
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "neg x9, x9",
                                          "str x9, [x28, #0x310]" };
            checkUnary(SemanticOperation::OP_NEGATE, integerOf(64), integerOf(64), texts);
        }
        {   // ~s0 & s1 is s1 & ~s0: bic with the operands in that order
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "bic w10, w10, w9", "str w10, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_AND_NOT, integerOf(32), integerOf(32), texts);
        }
    }

    // MULTIPLY and the high halves of the products
    void testMultiply()
    {
        {   // the low half of 32 bits
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "mul w9, w9, w10", "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY, integerOf(32), integerOf(32), texts);
        }
        {   // the high half of 64 bits, unsigned and signed
            const char* const unsignedTexts[] = { "ldr x9, [x28, #0x300]",
                                                  "ldr x10, [x28, #0x310]",
                                                  "umulh x9, x9, x10", "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED, integerOf(64),
                        integerOf(64), unsignedTexts);
            const char* const signedTexts[] = { "ldr x9, [x28, #0x300]",
                                                "ldr x10, [x28, #0x310]",
                                                "smulh x9, x9, x10", "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED, integerOf(64),
                        integerOf(64), signedTexts);
        }
        {   // the high half of 32 bits: the widening product, shifted right by the width
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "smull x11, w9, w10", "asr x9, x11, #32",
                                          "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED, integerOf(32), integerOf(32),
                        texts);
        }
        {   // the high half of 8 bits: the operands are extended before the widening product
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "umull x11, w9, w10", "lsr x9, x11, #8",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED, integerOf(8), integerOf(8),
                        texts);
        }
        {   // the high half of 16 bits, signed
            const char* const texts[] = { "ldrh w9, [x28, #0x300]", "ldrh w10, [x28, #0x310]",
                                          "sxth w9, w9", "sxth w10, w10", "smull x11, w9, w10",
                                          "asr x9, x11, #16", "strh w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_MULTIPLY_HIGH_SIGNED, integerOf(16), integerOf(16),
                        texts);
        }
    }

    // The shifts: the variable counts clamp to the width, the constant ones fold
    void testShifts()
    {
        {   // a variable left shift of 32 bits: the count of the width or more gives 0
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "lsl w9, w9, w10", "cmp x10, #32",
                                          "csel w9, w9, wzr, lo", "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_SHIFT_LEFT, integerOf(32), integerOf(32), texts);
        }
        {   // a variable logical right shift of 64 bits
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "lsr x9, x9, x10", "cmp x10, #64",
                                          "csel x9, x9, xzr, lo", "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, integerOf(64), integerOf(64),
                        texts);
        }
        {   // a variable arithmetic shift of 32 bits: the count is clamped to 31
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "mov x11, #31", "cmp x10, #32",
                                          "csel x10, x10, x11, lo", "asr w9, w9, w10",
                                          "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, integerOf(32),
                        integerOf(32), texts);
        }
        {   // an 8 bit arithmetic shift: the value sign extended, the count clamped to 7
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "sxtb w9, w9", "mov x11, #7", "cmp x10, #8",
                                          "csel x10, x10, x11, lo", "asr w9, w9, w10",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, integerOf(8), integerOf(8),
                        texts);
        }
        {   // a constant left shift: the immediate form
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "lsl w9, w9, #4",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_SHIFT_LEFT, integerOf(32), 4, integerOf(32),
                          texts);
        }
        {   // a constant count of the width gives 0
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "mov w9, #0",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_SHIFT_LEFT, integerOf(32), 32, integerOf(32),
                          texts);
        }
        {   // a constant arithmetic count above the width gives the sign
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "sxtb w9, w9",
                                          "asr w9, w9, #7", "strb w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, integerOf(8), 40,
                          integerOf(8), texts);
        }
    }

    // The rotates: the 32 and 64 bit forms are rorv and extr; 8 and 16 bits are composed
    void testRotates()
    {
        {   // a variable rotate right of 32 bits
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "ror w9, w9, w10", "str w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_ROTATE_RIGHT, integerOf(32), integerOf(32), texts);
        }
        {   // a variable rotate left of 64 bits: the count is negated, then rorv
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "neg x10, x10", "ror x9, x9, x10",
                                          "str x9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_ROTATE_LEFT, integerOf(64), integerOf(64), texts);
        }
        {   // a constant rotate right: the extr form
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ror w9, w9, #5",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_ROTATE_RIGHT, integerOf(32), 5, integerOf(32),
                          texts);
        }
        {   // a constant rotate left by 5 is a rotate right by 27
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ror w9, w9, #27",
                                          "str w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_ROTATE_LEFT, integerOf(32), 5, integerOf(32),
                          texts);
        }
        {   // an 8 bit variable rotate right: (v >> n) | (v << (-n mod 8)), then the byte mask
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "and w10, w10, #0x7", "lsr w11, w9, w10",
                                          "neg w12, w10", "and w12, w12, #0x7",
                                          "lsl w12, w9, w12", "orr w9, w11, w12", "uxtb w9, w9",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_ROTATE_RIGHT, integerOf(8), integerOf(8), texts);
        }
        {   // a 16 bit constant rotate left by 3 is a rotate right by 13
            const char* const texts[] = { "ldrh w9, [x28, #0x300]", "lsr w11, w9, #13",
                                          "lsl w12, w9, #3", "orr w9, w11, w12", "uxth w9, w9",
                                          "strh w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_ROTATE_LEFT, integerOf(16), 3, integerOf(16),
                          texts);
        }
    }

    // OP_COMPARE: the conditions, the signed ones on the sign extended sub-32 bit values,
    // the constant operands, and the constant results
    void testCompares()
    {
        {   // equal on 32 bit registers
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "cmp w9, w10", "cset w9, eq", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, integerOf(32), integerOf(1), texts,
                        SemanticOperation::COND_EQUAL);
        }
        {   // a signed less than against a constant of 12 bits
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "cmp w9, #7", "cset w9, lt",
                                          "strb w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_COMPARE, integerOf(32), 7, integerOf(1), texts,
                          SemanticOperation::COND_SIGNED_LESS);
        }
        {   // a signed compare of 8 bits: both operands sign extended
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "sxtb w9, w9",
                                          "ldrb w10, [x28, #0x310]", "sxtb w10, w10",
                                          "cmp w9, w10", "cset w9, lt",
                                          "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, integerOf(8), integerOf(1), texts,
                        SemanticOperation::COND_SIGNED_LESS);
        }
        {   // an unsigned compare against 4096, which has no compare immediate: a register
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "movz x10, #0x1000",
                                          "cmp x9, x10", "cset w9, hs", "strb w9, [x28, #0x310]" };
            checkConstant(SemanticOperation::OP_COMPARE, integerOf(64), 0x1000, integerOf(1),
                          texts, SemanticOperation::COND_UNSIGNED_GREATER_EQUAL);
        }
        {   // booleans compare as their bit 0
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ubfx w9, w9, #0, #1",
                                          "ldrb w10, [x28, #0x310]", "ubfx w10, w10, #0, #1",
                                          "cmp w9, w10", "cset w9, eq", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, integerOf(1), integerOf(1), texts,
                        SemanticOperation::COND_EQUAL);
        }
        {   // a signed boolean is -1 when its bit 0 is set (the interpreter's sign extension)
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "sbfx w9, w9, #0, #1",
                                          "ldrb w10, [x28, #0x310]", "sbfx w10, w10, #0, #1",
                                          "cmp w9, w10", "cset w9, lt", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, integerOf(1), integerOf(1), texts,
                        SemanticOperation::COND_SIGNED_LESS);
        }
        {   // the constant results: always is 1
            const char* const texts[] = { "mov w9, #1", "strb w9, [x28, #0x320]" };
            checkBinary(SemanticOperation::OP_COMPARE, integerOf(32), integerOf(1), texts,
                        SemanticOperation::COND_ALWAYS);
        }
    }

    // OP_SELECT: a variable condition (a byte, any nonzero is true) and a constant one
    void testSelects()
    {
        {   // the boolean condition in a byte, the selected 32 bit values
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(1));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(32));
            const SemanticOperand t3 = block.newTemporary(integerOf(32));
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, integerOf(32), t3,
                                             t0, t1, t2));
            const char* const texts[] = { "ldrb w9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "ldr w11, [x28, #0x320]", "cmp w9, #0",
                                          "csel w9, w10, w11, ne", "str w9, [x28, #0x330]" };
            checkBlock(block, texts);
        }
        {   // a constant true condition: the first value is copied
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(64));
            const SemanticOperand t1 = block.newTemporary(integerOf(64));
            const SemanticOperand t2 = block.newTemporary(integerOf(64));
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, integerOf(64), t2,
                                             SemanticOperand::immediate(1, integerOf(1)), t0,
                                             t1));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "str x9, [x28, #0x320]" };
            checkBlock(block, texts);
        }
    }

    // The refusals: the operation of another group, a type which is not in the group, the
    // conditions which are not an integer compare, a count of the wrong width
    void testRefusals()
    {
        {   // a 1 bit shift is not in the group: refused by the lowering
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(1));
            const SemanticOperand t1 = block.newTemporary(integerOf(1));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            block.append(SemanticInstruction(SemanticOperation::OP_SHIFT_LEFT, integerOf(1), t2,
                                             t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("<1 bits> at guest 0x1000: ")) < message.length());
        }
        {   // a vector rotate is not in the group (and no vector group lowers it)
            SemanticBlock block = newBlock();
            const SemanticType vector = SemanticType::vector(SemanticType::integer(32), 4);
            const SemanticOperand t0 = block.newTemporary(vector);
            const SemanticOperand t1 = block.newTemporary(vector);
            block.append(SemanticInstruction(SemanticOperation::OP_ROTATE_LEFT, vector, t1, t0, t0));
            bool thrown = false;
            lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
        }
        {   // a condition which is not an integer relation
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(1));
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, integerOf(32), t2, t0, t1);
            compare.setCondition(SemanticOperation::COND_NEGATIVE);
            block.append(compare);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("this condition is not an integer compare")) <
                         message.length());
        }
        {   // a shift count which is a 128 bit value
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(128));
            const SemanticOperand t2 = block.newTemporary(integerOf(32));
            block.append(SemanticInstruction(SemanticOperation::OP_SHIFT_LEFT, integerOf(32), t2,
                                             t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the shift count is not an integer")) <
                         message.length());
        }
        {   // a destination of another width
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(integerOf(32));
            const SemanticOperand t1 = block.newTemporary(integerOf(32));
            const SemanticOperand t2 = block.newTemporary(integerOf(16));
            block.append(SemanticInstruction(SemanticOperation::OP_ADD, integerOf(32), t2, t0, t1));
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
        TESTS_ASSERT(m_scannedWords > 120);
        TESTS_ASSERT(m_seenRegisters > 0);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("cmp x10, #32", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 1);
        TESTS_ASSERT(disallowed == 0);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("add x20, x9, x10", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 1);
    }

    TestObjectTestA64LoweringAlu() : m_scannedWords(0), m_seenRegisters(0) {}

    virtual void test()
    {
        testCoverage();
        testAddSubtract();
        testLogic();
        testMultiply();
        testShifts();
        testRotates();
        testCompares();
        testSelects();
        testRefusals();
        testRegisterScan();
        printf("A64 lowering ALU tests passed (%u words scanned)\n", (unsigned)m_scannedWords);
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
TestObjectTestA64LoweringAlu g_globalTestA64LoweringAlu;
