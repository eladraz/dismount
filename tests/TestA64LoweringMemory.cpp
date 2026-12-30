/*
 * TestA64LoweringMemory.cpp
 *
 * Tests of the data movement group of the A64 lowering (A64LoweringMemory.cpp):
 * the coverage predicate of the target walked over the operations and the
 * widths, the exact words of the moves, the extensions and the truncations
 * for every width pair, the loads and stores of guest memory and of the slots
 * with each memory order (with and without FEAT_LRCPC), the fences, the
 * refusals, and a register scan of every word. The expected words are
 * assembled by the text assembler (ArmAssemblerStream) from the text written
 * here; the register rule is the one of the register contract (A64Lowering.h).
 *
 * The temporaries of the blocks are at 0x300 (the first), 0x310 (the second)
 * and 0x320 (the third); the state is x28 and the memory base is x27.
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

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class MemoryRegisterMap : public SemanticRegisterMap {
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

// The word of a fall-through jump before its reference is resolved: a branch to its own
// address, so the field is zero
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

// The reference of the result to a label, NULL when there is none
const SemanticLoweredBlock::LabelDependency* findDependency(
                                const SemanticLoweredBlock& result, const cString& name)
{
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = result.m_dependencies.begin();
         d != result.m_dependencies.end(); d++)
    {
        if ((*d).m_name == name)
            return &(*d);
    }
    return NULL;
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

// Check one token of the disassembly: the allowed registers are x9..x17, the state and the
// base, and v0..v7 and v16..v31 (the w, s, d, q, h and b names are the same registers)
void checkToken(const char* text, uint length, uint state, uint base,
                uint& registers, uint& disallowed)
{
    if (isToken(text, length, "sp") || isToken(text, length, "wsp") ||
        isToken(text, length, "xzr") || isToken(text, length, "wzr") ||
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

// The features of a target with FEAT_LRCPC (ldapr) or the base ones
ArmFeatureSet baseFeatures()
{
    return ArmFeatureSet();
}

ArmFeatureSet lrcpcFeatures()
{
    ArmFeatureSet features;
    features.add(ArmFeatures::FEAT_LRCPC);
    return features;
}

class TestObjectTestA64LoweringMemory : public cTestObject {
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
            lowering.lowerBlock(block, MemoryRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the
    // fall-through jump to 0x1004 (the last word, whose reference is B_1004). Every
    // word is scanned for the registers of the contract
    template <uint N>
    void checkBlock(const SemanticBlock& block, const ArmFeatureSet& features,
                    const char* const (&texts)[N])
    {
        A64Lowering lowering;
        lowering.setFeatures(features);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, MemoryRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));
        const SemanticLoweredBlock::LabelDependency* fall =
                                    findDependency(result, cString("B_1004"));
        TESTS_ASSERT(fall != NULL && fall->m_offset == 4 * N);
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

    // The coverage of the target: the memory operations for each type (the 128 bit
    // forms and the 16 bit floats are the wide group's, and are refused here)
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(1), SemanticType::integer(8), SemanticType::integer(16),
            SemanticType::integer(32), SemanticType::integer(64), SemanticType::integer(128),
            SemanticType::floating(SemanticType::FLOAT_HALF),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::floating(SemanticType::FLOAT_DOUBLE),
            SemanticType::vector(SemanticType::integer(32), 2),
            SemanticType::vector(SemanticType::integer(32), 4),
            SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_HALF), 4)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        // The value types (moves, loads, stores: the 128 bit forms and the 16 bit floats
        // are the wide group's) and the integer types (extensions, truncations)
        const bool valueTypes[TYPES] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
        const bool integerTypes[TYPES] = { 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        const SemanticOperation::Operation core[] = {
            SemanticOperation::OP_NOP, SemanticOperation::OP_HINT,
            SemanticOperation::OP_LABEL, SemanticOperation::OP_BRANCH,
            SemanticOperation::OP_BRANCH_CONDITIONAL,
            SemanticOperation::OP_BRANCH_INDIRECT, SemanticOperation::OP_CALL,
            SemanticOperation::OP_RETURN, SemanticOperation::OP_TRAP,
            SemanticOperation::OP_HELPER
        };
        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            bool isCore = false;
            for (uint c = 0; c < sizeof(core) / sizeof(core[0]); c++)
                isCore = isCore || (core[c] == operation);
            for (uint t = 0; t < TYPES; t++)
            {
                bool expected = false;
                switch (operation)
                {
                case SemanticOperation::OP_FENCE:
                case SemanticOperation::OP_FENCE_INSTRUCTION:
                    expected = true;
                    break;
                case SemanticOperation::OP_MOVE:
                case SemanticOperation::OP_LOAD:
                case SemanticOperation::OP_STORE:
                    expected = valueTypes[t];
                    break;
                case SemanticOperation::OP_ZERO_EXTEND:
                    // The 128 bit integer is the wide group's (a scalar zero extension)
                    expected = integerTypes[t] || (t == 5);
                    break;
                case SemanticOperation::OP_SIGN_EXTEND:
                case SemanticOperation::OP_TRUNCATE:
                    expected = integerTypes[t];
                    break;
                // The integer ALU operations are TestA64LoweringAlu.cpp's
                case SemanticOperation::OP_ADD:
                case SemanticOperation::OP_SUBTRACT:
                case SemanticOperation::OP_AND:
                case SemanticOperation::OP_OR:
                case SemanticOperation::OP_XOR:
                case SemanticOperation::OP_NOT:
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
                case SemanticOperation::OP_COMPARE:
                case SemanticOperation::OP_SELECT:
                    continue;
                // The integer group's operations are TestA64LoweringInteger.cpp's
                case SemanticOperation::OP_DIVIDE_SIGNED:
                case SemanticOperation::OP_DIVIDE_UNSIGNED:
                case SemanticOperation::OP_REMAINDER_SIGNED:
                case SemanticOperation::OP_REMAINDER_UNSIGNED:
                case SemanticOperation::OP_COUNT_LEADING_ZEROS:
                case SemanticOperation::OP_COUNT_TRAILING_ZEROS:
                case SemanticOperation::OP_POPULATION_COUNT:
                case SemanticOperation::OP_BYTE_SWAP:
                case SemanticOperation::OP_BIT_REVERSE:
                case SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED:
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
                    continue;
                default:
                    // The operations of the other groups are those groups' tests
                    continue;
                }
                TESTS_ASSERT(target->isSupported(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
            }
        }
        // 3 value operations x 12 types, 3 extensions x 5 (and the 128 bit zero extension),
        // 2 fences x 12
        TESTS_ASSERT(supported == 3 * 12 + 3 * 5 + 1 + 2 * 12);
    }

    // MOVE of every width: the source at its own width, zero extended, the boolean's bit 0
    void testMoves()
    {
        {   // i8 to i8, and i64 to i64
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(8));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(8));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(8),
                                             t1, t0));
            const char* const texts[] = { "ldrb w10, [x28, #0x300]", "strb w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i64 and the 64 bit float and vector: the same integer path
            const SemanticType types[] = {
                SemanticType::integer(64), SemanticType::floating(SemanticType::FLOAT_DOUBLE),
                SemanticType::vector(SemanticType::integer(32), 2)
            };
            for (uint i = 0; i < 3; i++)
            {
                SemanticBlock block = newBlock();
                const SemanticOperand t0 = block.newTemporary(types[i]);
                const SemanticOperand t1 = block.newTemporary(types[i]);
                block.append(SemanticInstruction(SemanticOperation::OP_MOVE, types[i], t1, t0));
                const char* const texts[] = { "ldr x10, [x28, #0x300]", "str x10, [x28, #0x310]" };
                checkBlock(block, baseFeatures(), texts);
            }
        }
        {   // f32: the 32 bit path
            SemanticBlock block = newBlock();
            const SemanticType f32 = SemanticType::floating(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(f32);
            const SemanticOperand t1 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, f32, t1, t0));
            const char* const texts[] = { "ldr w10, [x28, #0x300]", "str w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i1 from i8: the low bit only
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(8));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(1));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(1),
                                             t1, t0));
            const char* const texts[] = { "ldrb w10, [x28, #0x300]", "ubfx w10, w10, #0, #1",
                                          "strb w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i16 from i8: zero extended in the register, stored as 16 bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(8));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(16));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(16),
                                             t1, t0));
            const char* const texts[] = { "ldrb w10, [x28, #0x300]", "strh w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // a constant: the immediate of its own width
            SemanticBlock block = newBlock();
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(32),
                                             t1, SemanticOperand::immediate(0x1234,
                                                        SemanticType::integer(32))));
            const char* const texts[] = { "movz w10, #0x1234", "str w10, [x28, #0x300]" };
            checkBlock(block, baseFeatures(), texts);
        }
    }

    // ZERO_EXTEND, SIGN_EXTEND and TRUNCATE: the source is loaded zero extended, extended in
    // the register, and stored at the width of the destination
    void testExtensions()
    {
        struct Case {
            SemanticOperation::Operation m_operation;
            uint m_destination;
            uint m_source;
            const char* m_texts[3];
            uint m_count;
        };
        const Case cases[] = {
            { SemanticOperation::OP_ZERO_EXTEND, 16, 8,
              { "ldrb w10, [x28, #0x300]", "strh w10, [x28, #0x310]" }, 2 },
            { SemanticOperation::OP_ZERO_EXTEND, 64, 32,
              { "ldr w10, [x28, #0x300]", "str x10, [x28, #0x310]" }, 2 },
            { SemanticOperation::OP_SIGN_EXTEND, 16, 8,
              { "ldrb w10, [x28, #0x300]", "sxtb x10, w10", "strh w10, [x28, #0x310]" }, 3 },
            { SemanticOperation::OP_SIGN_EXTEND, 64, 32,
              { "ldr w10, [x28, #0x300]", "sxtw x10, w10", "str x10, [x28, #0x310]" }, 3 },
            { SemanticOperation::OP_SIGN_EXTEND, 64, 16,
              { "ldrh w10, [x28, #0x300]", "sxth x10, w10", "str x10, [x28, #0x310]" }, 3 },
            { SemanticOperation::OP_SIGN_EXTEND, 32, 1,
              { "ldrb w10, [x28, #0x300]", "neg x10, x10", "str w10, [x28, #0x310]" }, 3 },
            { SemanticOperation::OP_SIGN_EXTEND, 8, 8,
              { "ldrb w10, [x28, #0x300]", "strb w10, [x28, #0x310]" }, 2 },
            { SemanticOperation::OP_TRUNCATE, 8, 64,
              { "ldr x10, [x28, #0x300]", "strb w10, [x28, #0x310]" }, 2 },
            { SemanticOperation::OP_TRUNCATE, 16, 64,
              { "ldr x10, [x28, #0x300]", "strh w10, [x28, #0x310]" }, 2 },
            { SemanticOperation::OP_TRUNCATE, 1, 32,
              { "ldr w10, [x28, #0x300]", "ubfx w10, w10, #0, #1", "strb w10, [x28, #0x310]" }, 3 },
            { SemanticOperation::OP_TRUNCATE, 1, 1,
              { "ldrb w10, [x28, #0x300]", "strb w10, [x28, #0x310]" }, 2 }
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const Case& c = cases[i];
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(c.m_source));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(c.m_destination));
            block.append(SemanticInstruction(c.m_operation,
                                             SemanticType::integer(c.m_destination), t1, t0));
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, MemoryRegisterMap(), result);
            // The words of the case, then the fall-through
            for (uint w = 0; w < c.m_count; w++)
                TESTS_ASSERT(wordAt(result.m_code, w) == assembled(c.m_texts[w], 4 * w));
            TESTS_ASSERT(result.m_code.getSize() == 4 * (c.m_count + 1));
            TESTS_ASSERT(wordAt(result.m_code, c.m_count) == placeholderBranch(4 * c.m_count));
            m_scannedWords += c.m_count + 1;
        }
    }

    // Loads of guest memory: [base, x9] with the address in x9 (32 bit addresses zero extended)
    void testLoads()
    {
        {   // i8, the address from a slot
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(8));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, SemanticType::integer(8),
                                             t1, address));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldrb w10, [x27, x9]",
                                          "strb w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i64
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(64));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, SemanticType::integer(64),
                                             t1, address));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x27, x9]",
                                          "str x10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // a 32 bit address is zero extended (ldr w9 clears the top half)
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(32));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, SemanticType::integer(32),
                                             t1, address));
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "ldr w10, [x27, x9]",
                                          "str w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // a boolean: bit 0 of the byte
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(1));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, SemanticType::integer(1),
                                             t1, address));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldrb w10, [x27, x9]",
                                          "ubfx w10, w10, #0, #1", "strb w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // f32 through the integer path, and a constant address
            SemanticBlock block = newBlock();
            const SemanticType f32 = SemanticType::floating(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t1 = block.newTemporary(f32);
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, f32, t1,
                                             SemanticOperand::immediate(0x1234,
                                                        SemanticType::integer(64))));
            const char* const texts[] = { "movz x9, #0x1234", "ldr w10, [x27, x9]",
                                          "str w10, [x28, #0x300]" };
            checkBlock(block, baseFeatures(), texts);
        }
    }

    // Ordered loads: the base-only address in x16, ldar, and ldapr with FEAT_LRCPC for
    // ORDER_ACQUIRE_PROCESSOR_CONSISTENT
    void testOrderedLoads()
    {
        struct Case {
            SemanticOperation::MemoryOrder m_order;
            uint m_bits;
            bool m_lrcpc;
            const char* m_access;
        };
        const Case cases[] = {
            { SemanticOperation::ORDER_ACQUIRE, 32, false, "ldar w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE, 32, true, "ldar w10, [x16]" },
            { SemanticOperation::ORDER_SEQUENTIAL, 64, false, "ldar x10, [x16]" },
            { SemanticOperation::ORDER_RELEASE, 8, false, "ldarb w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_RELEASE, 16, false, "ldarh w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, 8, false, "ldarb w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, 8, true, "ldaprb w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, 32, false, "ldar w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, 32, true, "ldapr w10, [x16]" },
            { SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, 64, true, "ldapr x10, [x16]" }
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const Case& c = cases[i];
            SemanticBlock block = newBlock();
            const SemanticType type = SemanticType::integer(c.m_bits);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(type);
            SemanticInstruction load(SemanticOperation::OP_LOAD, type, t1, address);
            load.setMemoryOrder(c.m_order);
            block.append(load);
            // The address, the base-only address, the ordered load, the destination store
            A64Lowering lowering;
            lowering.setFeatures(c.m_lrcpc ? lrcpcFeatures() : baseFeatures());
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, MemoryRegisterMap(), result);
            TESTS_ASSERT(result.m_code.getSize() == 4 * 5);
            TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("ldr x9, [x28, #0x300]", 0));
            TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("add x16, x27, x9", 4));
            TESTS_ASSERT(wordAt(result.m_code, 2) == assembled(c.m_access, 8));
            const char* store = (c.m_bits == 8) ? "strb w10, [x28, #0x310]" :
                                (c.m_bits == 16) ? "strh w10, [x28, #0x310]" :
                                (c.m_bits == 32) ? "str w10, [x28, #0x310]" :
                                                   "str x10, [x28, #0x310]";
            TESTS_ASSERT(wordAt(result.m_code, 3) == assembled(store, 12));
            TESTS_ASSERT(wordAt(result.m_code, 4) == placeholderBranch(16));
            m_scannedWords += 5;
        }
    }

    // Stores of guest memory: str relaxed, stlr for the other orders (x16 base-only)
    void testStores()
    {
        {   // i8 relaxed: the address, then the value, then the store
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(8));
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, SemanticType::integer(8),
                                             SemanticOperand(), address, value));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "strb w10, [x27, x9]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i64 relaxed
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(64));
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, SemanticType::integer(64),
                                             SemanticOperand(), address, value));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "str x10, [x27, x9]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i32 with release: stlr at the base-only address
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(32));
            SemanticInstruction store(SemanticOperation::OP_STORE, SemanticType::integer(32),
                                      SemanticOperand(), address, value);
            store.setMemoryOrder(SemanticOperation::ORDER_RELEASE);
            block.append(store);
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr w10, [x28, #0x310]",
                                          "add x16, x27, x9", "stlr w10, [x16]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i64 sequential: stlr
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(64));
            SemanticInstruction store(SemanticOperation::OP_STORE, SemanticType::integer(64),
                                      SemanticOperand(), address, value);
            store.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            block.append(store);
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "add x16, x27, x9", "stlr x10, [x16]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // i16 from a constant value, the address from a constant too
            SemanticBlock block = newBlock();
            const SemanticType i16 = SemanticType::integer(16);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, i16, SemanticOperand(),
                                             SemanticOperand::immediate(0x1234,
                                                        SemanticType::integer(64)),
                                             SemanticOperand::immediate(0x5678, i16)));
            const char* const texts[] = { "movz x9, #0x1234", "movz w10, #0x5678",
                                          "strh w10, [x27, x9]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // a boolean value: its byte
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(1));
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, SemanticType::integer(1),
                                             SemanticOperand(), address, value));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldrb w10, [x28, #0x310]",
                                          "strb w10, [x27, x9]" };
            checkBlock(block, baseFeatures(), texts);
        }
    }

    // Fences: dmb ishld for the loads before the fence, dmb ishst for the stores
    // before stores, dmb ish otherwise (and for every sequential fence)
    void testFences()
    {
        struct Case {
            uint m_access;
            SemanticOperation::MemoryOrder m_order;
            const char* m_text;
        };
        const Case cases[] = {
            { 0x05, SemanticOperation::ORDER_RELAXED, "dmb ishld" },
            { 0x0D, SemanticOperation::ORDER_ACQUIRE, "dmb ishld" },
            { 0x0A, SemanticOperation::ORDER_RELEASE, "dmb ishst" },
            { 0x06, SemanticOperation::ORDER_RELAXED, "dmb ish" },
            { 0x0F, SemanticOperation::ORDER_SEQUENTIAL, "dmb ish" },
            { 0x08, SemanticOperation::ORDER_RELAXED, "dmb ish" },
            { 0x05, SemanticOperation::ORDER_SEQUENTIAL, "dmb ish" },
            { 0x01, SemanticOperation::ORDER_RELAXED, "dmb ishld" },
            { 0x09, SemanticOperation::ORDER_RELAXED, "dmb ishld" },
            { 0x0E, SemanticOperation::ORDER_RELAXED, "dmb ish" }
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            SemanticBlock block = newBlock();
            SemanticInstruction fence(SemanticOperation::OP_FENCE, SemanticType(),
                                      SemanticOperand());
            fence.setFenceAccess((uint8)cases[i].m_access);
            fence.setMemoryOrder(cases[i].m_order);
            block.append(fence);
            const char* const texts[] = { cases[i].m_text };
            checkBlock(block, baseFeatures(), texts);
        }
        // The fence of the instruction stream emits nothing
        SemanticBlock block = newBlock();
        block.append(SemanticInstruction(SemanticOperation::OP_FENCE_INSTRUCTION,
                                         SemanticType(), SemanticOperand()));
        A64Lowering lowering;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, MemoryRegisterMap(), result);
        TESTS_ASSERT(result.m_code.getSize() == 4);
        TESTS_ASSERT(wordAt(result.m_code, 0) == placeholderBranch(0));
        m_scannedWords += 1;
    }

    // The refusals: 128 bit forms and 16 bit floats are the other groups', and an
    // extension or a truncation of the wrong direction, or from a wide source, is refused
    void testRefusals()
    {
        // The 80 bit float load: the operation and the width are named (the 128 bit and
        // the 16 bit forms are the wide group's)
        {
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticType f80 = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand t1 = block.newTemporary(f80);
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, f80, t1, address));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("A64 lowering: operation load<80 bits> at guest 0x1000: "))
                         == 0);
        }
        // An 80 bit float move
        {
            SemanticBlock block = newBlock();
            const SemanticType f80 = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand t0 = block.newTemporary(f80);
            const SemanticOperand t1 = block.newTemporary(f80);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, f80, t1, t0));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("move<80 bits>")) < message.length());
        }
        // A store of an 80 bit float
        {
            SemanticBlock block = newBlock();
            const SemanticType f80 = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(f80);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, f80, SemanticOperand(),
                                             address, value));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("store<80 bits>")) < message.length());
        }
        // A zero extension into a narrower destination
        {
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(16));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(8));
            block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                                             SemanticType::integer(8), t1, t0));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the destination is narrower than the source")) <
                         message.length());
        }
        // A truncation from a 128 bit source, a float or a vector is a narrower load of
        // the first bytes of the slot
        {
            const SemanticType sources[] = {
                SemanticType::integer(128), SemanticType::floating(SemanticType::FLOAT_DOUBLE),
                SemanticType::vector(SemanticType::integer(32), 4)
            };
            for (uint i = 0; i < 3; i++)
            {
                SemanticBlock block = newBlock();
                const SemanticOperand t0 = block.newTemporary(sources[i]);
                const SemanticOperand t1 = block.newTemporary(SemanticType::integer(64));
                block.append(SemanticInstruction(SemanticOperation::OP_TRUNCATE,
                                                 SemanticType::integer(64), t1, t0));
                const char* const texts[] = { "ldr x10, [x28, #0x300]", "str x10, [x28, #0x310]" };
                checkBlock(block, baseFeatures(), texts);
            }
        }
        // A 128 bit guest address
        {
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(128));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(8));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD,
                                             SemanticType::integer(8), t1, address));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the guest address is not an integer")) <
                         message.length());
        }
    }

    // The scan ran on every word of the blocks above, and it is not vacuous
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords > 80);
        TESTS_ASSERT(m_seenRegisters > 0);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("ldar w10, [x16]", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 2);
        TESTS_ASSERT(disallowed == 0);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("ldr x20, [x27, x9]", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 1);
    }

    TestObjectTestA64LoweringMemory() : m_scannedWords(0), m_seenRegisters(0) {}

    virtual void test()
    {
        testCoverage();
        testMoves();
        testExtensions();
        testLoads();
        testOrderedLoads();
        testStores();
        testFences();
        testRefusals();
        testRegisterScan();
        printf("A64 lowering memory tests passed (%u words scanned)\n", (unsigned)m_scannedWords);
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
TestObjectTestA64LoweringMemory g_globalTestA64LoweringMemory;
