/*
 * TestA64LoweringWide.cpp
 *
 * Tests of the 128 bit and vector integer group of the A64 lowering
 * (A64LoweringWide.cpp): the coverage predicate against a table written here,
 * the disjointness of the predicates of the groups (no operation and type is
 * claimed by two groups), the exact words of the operations for the operands
 * of each kind (slots, constants, immediates), the refusals, and a check of the
 * words: every store and load of the slots is decoded from its disassembly and
 * must use the offset of a 16 byte slot and stay inside the bytes of the slot
 * that it names. The expected words are assembled by the text assembler
 * (ArmAssemblerStream) from the text written here; the register rule is the one
 * of the register contract (A64Lowering.h).
 *
 * The temporaries of the blocks are at 0x300 + 16 * n; the state is x28 and the
 * memory base is x27.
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
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

// The predicates of the groups (A64BlockLowering.h), declared here for the
// disjointness check
namespace a64lowering {
bool isSupportedCore(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedMemory(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedModule(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedAlu(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedInteger(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedFloat(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedConvert(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedFloatRules(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedWide(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedVector(SemanticOperation::Operation operation, const SemanticType& type);
bool isSupportedAtomic(SemanticOperation::Operation operation, const SemanticType& type);
} // namespace a64lowering

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class WideRegisterMap : public SemanticRegisterMap {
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

// The word of a fall-through jump before its reference is resolved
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

// One register token of a disassembly: x9..x17, the state and the base, and v0..v7 and
// v16..v31 (the w, s, d, q, h and b names are the same registers)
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

// The slot access of a disassembled word: the bytes it moves, and its offset from x28
// (false for an access of another base). The mnemonic gives the size, the operand
// the register's width; the offset is the one of the bracket
bool slotAccess(const cString& text, bool& isStore, uint& size, int64& offset)
{
    const cSArray<char> ascii = text.getASCIIstring();
    const char* s = ascii.getBuffer();
    const char* bracket = strstr(s, "[x28");
    if (bracket == NULL)
        return false;
    isStore = (s[0] == 's') && (s[1] == 't');
    if (!isStore && !((s[0] == 'l') && (s[1] == 'd')))
        return false;
    const char* at = strchr(bracket, '#');
    if (at == NULL)
    {
        offset = 0;
    } else
    {
        const bool negative = (at[1] == '-');
        const char* digits = negative ? at + 2 : at + 1;
        int64 value = 0;
        if ((digits[0] == '0') && (digits[1] == 'x'))
            sscanf(digits + 2, "%llx", (unsigned long long*)&value);
        else
            sscanf(digits, "%lld", (long long*)&value);
        offset = negative ? -value : value;
    }
    // The size: the register of the operand (q, d, x, w, s, h, b) or the 'b' and 'h' forms
    const char* mnemonic = s;
    const char* operand = strchr(s, ' ');
    if (operand == NULL)
        return false;
    if (mnemonic[3] == 'b' && (mnemonic[2] == 'r' || mnemonic[2] == 'u') && mnemonic[4] == ' ')
        size = 1;
    if (mnemonic[3] == 'h' && (mnemonic[2] == 'r' || mnemonic[2] == 'u') && mnemonic[4] == ' ')
        size = 2;
    switch (operand[1])
    {
    case 'q': size = 16; break;
    case 'd': case 'x': size = 8; break;
    case 'w': case 's': size = size == 0 ? 4 : size; break;
    case 'h': size = 2; break;
    case 'b': size = 1; break;
    default: break;
    }
    return true;
}

// True when the access is inside one 16 byte slot of the temporaries of the blocks
// (0x300 + 16 * n, n = 0..3, the most any block here uses)
bool inSlots(int64 offset, uint size)
{
    if ((offset < 0x300) || (offset + size > 0x340))
        return false;
    const uint slot = (uint)((offset - 0x300) / 16);
    return (offset + size) <= (int64)(0x300 + 16 * (slot + 1));
}

// The features of the tests: the base set (no optional feature)
ArmFeatureSet baseFeatures()
{
    return ArmFeatureSet();
}

class TestObjectTestA64LoweringWide : public cTestObject {
public:
    TestObjectTestA64LoweringWide() : m_scannedWords(0), m_slotAccesses(0), m_predicateChecks(0) {}

    // Lower a block; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, WideRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the
    // fall-through jump; every word is scanned for the registers of the contract, and
    // every slot access is decoded and must be inside its slot
    template <uint N>
    void checkBlock(const SemanticBlock& block, const ArmFeatureSet& features,
                    const char* const (&texts)[N])
    {
        A64Lowering lowering;
        lowering.setFeatures(features);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, WideRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));

        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            const uint32 word = wordAt(result.m_code, i);
            scanWord(word, i * 4, 28, 27, registers, disallowed);
            m_scannedWords++;
            // The slot accesses: the 16 byte ones at 16 byte offsets, all inside a slot
            bool isStore = false;
            uint size = 0;
            int64 offset = 0;
            if (slotAccess(disassemble(word, i * 4), isStore, size, offset))
            {
                TESTS_ASSERT(inSlots(offset, size));
                if (size == 16)
                    TESTS_ASSERT((offset % 16) == 0);
                m_slotAccesses++;
            }
        }
        TESTS_ASSERT(disallowed == 0);
    }

    // The coverage of the group by the result type: the operations which the wide group
    // claims, for fourteen types (the columns). A '1' is claimed, the other types are the
    // memory group's, the core's, or refused
    void testPredicates()
    {
        const SemanticType types[] = {
            SemanticType::integer(1), SemanticType::integer(8), SemanticType::integer(16),
            SemanticType::integer(32), SemanticType::integer(64), SemanticType::integer(128),
            SemanticType::floating(SemanticType::FLOAT_HALF),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::floating(SemanticType::FLOAT_DOUBLE),
            SemanticType::vector(SemanticType::integer(32), 2),
            SemanticType::vector(SemanticType::integer(32), 4),
            SemanticType::vector(SemanticType::integer(64), 2),
            SemanticType::vector(SemanticType::integer(16), 8),
            SemanticType::vector(SemanticType::floating(SemanticType::FLOAT_HALF), 4)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        //                                i1 i8 i16 i32 i64 i128 f16 f32 f64 v2i32 v4i32 v2i64 v8i16 v4f16
        const bool valueOps[TYPES]    = {  0, 0, 0,  0,  0,  1,  1,  0,  0,  0,   1,   1,   1,   1 };
        const bool zeroExtend[TYPES]  = {  0, 0, 0,  0,  0,  1,  0,  0,  0,  0,   0,   0,   0,   0 };
        const bool bitcast[TYPES]     = {  1, 1, 1,  1,  1,  1,  1,  1,  1,  1,   1,   1,   1,   1 };
        const bool concat[TYPES]      = {  0, 0, 1,  1,  1,  1,  1,  1,  1,  1,   1,   1,   1,   1 };
        const bool broadcast[TYPES]   = {  0, 0, 0,  0,  0,  0,  0,  0,  0,  1,   1,   1,   1,   1 };
        const bool logic[TYPES]       = {  0, 0, 0,  0,  0,  1,  0,  0,  0,  1,   1,   1,   1,   1 };
        const bool minMax[TYPES]      = {  0, 0, 0,  0,  0,  0,  0,  0,  0,  1,   1,   1,   1,   0 };
        const bool none[TYPES]        = {  0, 0, 0,  0,  0,  0,  0,  0,  0,  0,   0,   0,   0,   0 };

        struct Row {
            SemanticOperation::Operation m_operation;
            const bool* m_claimed;
        };
        const Row rows[] = {
            { SemanticOperation::OP_MOVE, valueOps },
            { SemanticOperation::OP_LOAD, valueOps },
            { SemanticOperation::OP_STORE, valueOps },
            { SemanticOperation::OP_ZERO_EXTEND, zeroExtend },
            { SemanticOperation::OP_TRUNCATE, none },
            { SemanticOperation::OP_BITCAST, bitcast },
            { SemanticOperation::OP_CONCAT, concat },
            { SemanticOperation::OP_EXTRACT, bitcast },
            { SemanticOperation::OP_INSERT, bitcast },
            { SemanticOperation::OP_BROADCAST, broadcast },
            { SemanticOperation::OP_AND, logic },
            { SemanticOperation::OP_OR, logic },
            { SemanticOperation::OP_XOR, logic },
            { SemanticOperation::OP_NOT, logic },
            { SemanticOperation::OP_AND_NOT, logic },
            { SemanticOperation::OP_BITWISE_SELECT, logic },
            { SemanticOperation::OP_MINIMUM_SIGNED, minMax },
            { SemanticOperation::OP_MINIMUM_UNSIGNED, minMax },
            { SemanticOperation::OP_MAXIMUM_SIGNED, minMax },
            { SemanticOperation::OP_MAXIMUM_UNSIGNED, minMax }
        };

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint claimedPairs = 0;
        for (uint r = 0; r < sizeof(rows) / sizeof(rows[0]); r++)
        {
            for (uint t = 0; t < TYPES; t++)
            {
                TESTS_ASSERT(a64lowering::isSupportedWide(rows[r].m_operation, types[t]) ==
                             (rows[r].m_claimed[t] != 0));
                claimedPairs += rows[r].m_claimed[t] ? 1 : 0;
                m_predicateChecks++;
            }
        }
        TESTS_ASSERT(claimedPairs > 0);

        // Every operation and type: at most one group claims it, and the target is the
        // OR of the groups
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            for (uint t = 0; t < TYPES; t++)
            {
                const SemanticType& type = types[t];
                const bool claims[] = {
                    a64lowering::isSupportedCore(operation, type),
                    a64lowering::isSupportedMemory(operation, type),
                    a64lowering::isSupportedModule(operation, type),
                    a64lowering::isSupportedAlu(operation, type),
                    a64lowering::isSupportedInteger(operation, type),
                    a64lowering::isSupportedFloat(operation, type),
                    a64lowering::isSupportedConvert(operation, type),
                    a64lowering::isSupportedFloatRules(operation, type),
                    a64lowering::isSupportedWide(operation, type),
                    a64lowering::isSupportedVector(operation, type),
                    a64lowering::isSupportedAtomic(operation, type)
                };
                uint count = 0;
                bool any = false;
                for (uint g = 0; g < sizeof(claims) / sizeof(claims[0]); g++)
                {
                    count += claims[g] ? 1 : 0;
                    any = any || claims[g];
                }
                TESTS_ASSERT(count <= 1);
                TESTS_ASSERT(lowering.getTarget()->isSupported(operation, type) == any);
                m_predicateChecks++;
            }
        }
    }

    // The exact words of the operations: the slots, the constants and the immediates
    void testWords()
    {
        {   // 128 bit move: the q register of the slot to the slot
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t0 = block.newTemporary(v);
            const SemanticOperand t1 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, v, t1, t0));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // 128 bit load from guest memory: the address in x9, the q register from [x27, x9]
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(128));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD,
                                             SemanticType::integer(128), t1, address));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr q0, [x27, x9]",
                                          "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // 128 bit store: the value first (x9 may be a constant's), then the address
            SemanticBlock block = newBlock();
            const SemanticType v2 = SemanticType::vector(SemanticType::integer(64), 2);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(v2);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, v2, SemanticOperand(),
                                             address, value));
            const char* const texts[] = { "ldr q0, [x28, #0x310]", "ldr x9, [x28, #0x300]",
                                          "str q0, [x27, x9]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // an ordered 128 bit load: the fence after the access
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(128));
            SemanticInstruction load(SemanticOperation::OP_LOAD, SemanticType::integer(128),
                                     t1, address);
            load.setMemoryOrder(SemanticOperation::ORDER_ACQUIRE);
            block.append(load);
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr q0, [x27, x9]",
                                          "dmb ish", "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // 16 bit float move: the bits as an integer
            SemanticBlock block = newBlock();
            const SemanticType f16 = SemanticType::floating(SemanticType::FLOAT_HALF);
            const SemanticOperand t0 = block.newTemporary(f16);
            const SemanticOperand t1 = block.newTemporary(f16);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, f16, t1, t0));
            const char* const texts[] = { "ldrh w10, [x28, #0x300]", "strh w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // zero extension of a 64 bit scalar: the high qword is zero (movi, then ins)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(128));
            block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                                             SemanticType::integer(128), t1, t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "movi v0.16b, #0x0",
                                          "ins v0.d[0], x10", "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // zero extension of 128 bits to 128 bits: the value itself (the q register copied)
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(128));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(128));
            block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                                             SemanticType::integer(128), t1, t0));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // bit cast of a float to an integer of its size
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::floating(SemanticType::FLOAT_DOUBLE));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(64));
            block.append(SemanticInstruction(SemanticOperation::OP_BITCAST,
                                             SemanticType::integer(64), t1, t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "str x10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // lane 2 of four 32 bit lanes: the high qword, then the low 32 bits
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::vector(SemanticType::integer(32), 4));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
            block.append(SemanticInstruction(SemanticOperation::OP_EXTRACT,
                                             SemanticType::integer(32), t1, t0,
                                             SemanticOperand::immediate(2, SemanticType::integer(32))));
            const char* const texts[] = { "ldr x10, [x28, #0x308]", "ubfx x10, x10, #0, #32",
                                          "str w10, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // insert of a 16 bit lane 1 into eight 16 bit lanes: a byte offset of 2
            SemanticBlock block = newBlock();
            const SemanticType v8 = SemanticType::vector(SemanticType::integer(16), 8);
            const SemanticOperand base = block.newTemporary(v8);
            const SemanticOperand inserted = block.newTemporary(SemanticType::integer(16));
            const SemanticOperand result = block.newTemporary(v8);
            block.append(SemanticInstruction(SemanticOperation::OP_INSERT, v8, result, base,
                                             inserted,
                                             SemanticOperand::immediate(1, SemanticType::integer(32))));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldrh w9, [x28, #0x310]",
                                          "str q0, [x28, #0x320]", "strh w9, [x28, #0x322]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // broadcast of a 32 bit scalar to four lanes: dup
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(32));
            const SemanticOperand t1 = block.newTemporary(SemanticType::vector(SemanticType::integer(32), 4));
            block.append(SemanticInstruction(SemanticOperation::OP_BROADCAST,
                                             SemanticType::vector(SemanticType::integer(32), 4),
                                             t1, t0));
            const char* const texts[] = { "ldr w9, [x28, #0x300]", "dup v0.4s, w9",
                                          "str q0, [x28, #0x310]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // and of two 128 bit values
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t0 = block.newTemporary(v);
            const SemanticOperand t1 = block.newTemporary(v);
            const SemanticOperand t2 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_AND, v, t2, t0, t1));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldr q1, [x28, #0x310]",
                                          "and v0.16b, v0.16b, v1.16b", "str q0, [x28, #0x320]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // and-not: ~s0 & s1 is bic d, s1, s0
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t0 = block.newTemporary(v);
            const SemanticOperand t1 = block.newTemporary(v);
            const SemanticOperand t2 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_AND_NOT, v, t2, t0, t1));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldr q1, [x28, #0x310]",
                                          "bic v0.16b, v1.16b, v0.16b", "str q0, [x28, #0x320]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // select: the mask is s0 (v0), bsl takes s1 where it is set
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t0 = block.newTemporary(v);
            const SemanticOperand t1 = block.newTemporary(v);
            const SemanticOperand t2 = block.newTemporary(v);
            const SemanticOperand t3 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_BITWISE_SELECT, v, t3,
                                             t0, t1, t2));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldr q1, [x28, #0x310]",
                                          "ldr q2, [x28, #0x320]", "bsl v0.16b, v1.16b, v2.16b",
                                          "str q0, [x28, #0x330]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // unsigned maximum of two 64 bit lanes: the mask of a > b, the select takes a
            SemanticBlock block = newBlock();
            const SemanticType v2 = SemanticType::vector(SemanticType::integer(64), 2);
            const SemanticOperand t0 = block.newTemporary(v2);
            const SemanticOperand t1 = block.newTemporary(v2);
            const SemanticOperand t2 = block.newTemporary(v2);
            block.append(SemanticInstruction(SemanticOperation::OP_MAXIMUM_UNSIGNED, v2, t2, t0, t1));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldr q1, [x28, #0x310]",
                                          "cmhi v2.2d, v0.2d, v1.2d", "bsl v2.16b, v0.16b, v1.16b",
                                          "str q2, [x28, #0x320]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // signed minimum of sixteen 8 bit lanes
            SemanticBlock block = newBlock();
            const SemanticType v16 = SemanticType::vector(SemanticType::integer(8), 16);
            const SemanticOperand t0 = block.newTemporary(v16);
            const SemanticOperand t1 = block.newTemporary(v16);
            const SemanticOperand t2 = block.newTemporary(v16);
            block.append(SemanticInstruction(SemanticOperation::OP_MINIMUM_SIGNED, v16, t2, t0, t1));
            const char* const texts[] = { "ldr q0, [x28, #0x300]", "ldr q1, [x28, #0x310]",
                                          "smin v0.16b, v0.16b, v1.16b", "str q0, [x28, #0x320]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // concatenation of two 64 bit parts: the low part first, ins d[0] and d[1]
            SemanticBlock block = newBlock();
            const SemanticOperand low = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand high = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand result = block.newTemporary(SemanticType::integer(128));
            block.append(SemanticInstruction(SemanticOperation::OP_CONCAT,
                                             SemanticType::integer(128), result, low, high));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "ins v0.d[0], x9", "ins v0.d[1], x10",
                                          "str q0, [x28, #0x320]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // the 128 bit constant 5: the low qword in x9, the high one (zero) in x10
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t1 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, v, t1,
                                             SemanticOperand::immediate(5, v)));
            const char* const texts[] = { "movz x9, #0x5", "movz x10, #0x0", "ins v0.d[0], x9",
                                          "ins v0.d[1], x10", "str q0, [x28, #0x300]" };
            checkBlock(block, baseFeatures(), texts);
        }
        {   // the 128 bit constant -1 (all ones): movi, no integer register
            SemanticBlock block = newBlock();
            const SemanticType v = SemanticType::integer(128);
            const SemanticOperand t1 = block.newTemporary(v);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, v, t1,
                                             SemanticOperand::immediate(-1, v)));
            const char* const texts[] = { "movi v0.16b, #0xff", "str q0, [x28, #0x300]" };
            checkBlock(block, baseFeatures(), texts);
        }
    }

    // The refusals: the operation and the reason are named, and nothing is written
    void testRefusals()
    {
        const SemanticType i128 = SemanticType::integer(128);
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType v2i32 = SemanticType::vector(SemanticType::integer(32), 2);
        const struct {
            SemanticOperation::Operation m_operation;
            SemanticType m_type;
            int m_build;   // which of the refusals below
            const char* m_message;
        } cases[] = {
            { SemanticOperation::OP_EXTRACT, SemanticType::integer(32), 0,
              "the position is not a constant" },
            { SemanticOperation::OP_EXTRACT, i128, 1,
              "an extraction of 128 bits at a position other than 0 is not implemented" },
            { SemanticOperation::OP_INSERT, i128, 2,
              "an insertion into 128 bits is implemented for the whole bytes only" },
            { SemanticOperation::OP_CONCAT, i128, 3,
              "the parts of the concatenation are not its size" },
            { SemanticOperation::OP_ZERO_EXTEND, i128, 4,
              "the zero extension of vectors is not implemented" },
            { SemanticOperation::OP_MOVE, i128, 5,
              "a move between a wide value and a narrow one" },
            { SemanticOperation::OP_LOAD, i128, 6,
              "the guest address is not an integer of 1 to 64 bits" },
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            SemanticBlock block = newBlock();
            SemanticInstruction instruction;
            switch (cases[i].m_build)
            {
            case 0: {
                // The position is a slot, not a constant
                const SemanticOperand t0 = block.newTemporary(SemanticType::vector(SemanticType::integer(32), 4));
                const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
                const SemanticOperand p = block.newTemporary(SemanticType::integer(32));
                instruction = SemanticInstruction(SemanticOperation::OP_EXTRACT, cases[i].m_type,
                                                  t1, t0, p);
                break;
            }
            case 1: {
                const SemanticOperand t0 = block.newTemporary(i128);
                const SemanticOperand t1 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_EXTRACT, i128, t1, t0,
                                                  SemanticOperand::immediate(8, SemanticType::integer(32)));
                break;
            }
            case 2: {
                const SemanticOperand t0 = block.newTemporary(i128);
                const SemanticOperand t1 = block.newTemporary(SemanticType::integer(8));
                const SemanticOperand t2 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_INSERT, i128, t2, t0, t1,
                                                  SemanticOperand::immediate(4, SemanticType::integer(32)));
                break;
            }
            case 3: {
                const SemanticOperand t0 = block.newTemporary(SemanticType::integer(64));
                const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
                const SemanticOperand t2 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_CONCAT, i128, t2, t0, t1);
                break;
            }
            case 4: {
                const SemanticOperand t0 = block.newTemporary(v2i32);
                const SemanticOperand t1 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, i128, t1, t0);
                break;
            }
            case 5: {
                const SemanticOperand t0 = block.newTemporary(i64);
                const SemanticOperand t1 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_MOVE, i128, t1, t0);
                break;
            }
            default: {
                const SemanticOperand t0 = block.newTemporary(i128);
                const SemanticOperand t1 = block.newTemporary(i128);
                instruction = SemanticInstruction(SemanticOperation::OP_LOAD, i128, t1, t0);
                break;
            }
            }
            block.append(instruction);
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString(cases[i].m_message)) < message.length());
        }
    }

    // The checks ran on the words, and they are not vacuous
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords > 60);
        TESTS_ASSERT(m_slotAccesses > 40);
        TESTS_ASSERT(m_predicateChecks > 250);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

    virtual void test()
    {
        testPredicates();
        testWords();
        testRefusals();
        testRegisterScan();
        printf("A64 lowering wide tests passed (%u words scanned)\n", (unsigned)m_scannedWords);
    }

private:
    // The words scanned by the register check, the slot accesses decoded, the predicate checks
    uint m_scannedWords;
    uint m_slotAccesses;
    uint m_predicateChecks;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringWide g_globalTestA64LoweringWide;
