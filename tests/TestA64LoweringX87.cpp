/*
 * TestA64LoweringX87.cpp
 *
 * Tests of the 80-bit group of the A64 lowering (A64LoweringX87.cpp): the
 * coverage predicate of the target over the operations and the 80-bit types,
 * the exact words of the moves, loads, stores, concatenations, extensions,
 * sign operations, the select, and the ST(i) register file (a constant index
 * and the 8 slots), the refusals, and a register scan of every word. The
 * expected words are assembled by the text assembler (ArmAssemblerStream) from
 * the text written here, which follows the design of the group: each text is
 * one IR operation of the 10 byte value in its 16-byte slot.
 *
 * The temporaries of the blocks are at 0x300 (the first), 0x310 (the second),
 * 0x320 and 0x330; the state is x28, the memory base x27. The fpr registers of
 * the tests are 16-byte slots at 0x500 + 16 * n, the other registers at
 * 0x100 + 8 * id (the register file must be consecutive 16-byte slots).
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
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The register map of the tests. 'consecutive' keeps the fpr registers as 16-byte
// slots from 0x500 (the register file); otherwise they are at the 8-byte stride of
// the other registers, which the lowering refuses
class X87RegisterMap : public SemanticRegisterMap {
public:
    X87RegisterMap() : m_consecutive(true) {}
    explicit X87RegisterMap(bool consecutive) : m_consecutive(consecutive) {}
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= ia32dis::IA32_REG_FPR0) && (guestRegister <= ia32dis::IA32_REG_FPR7))
        {
            if (m_consecutive)
                return 0x500 + 16 * (guestRegister - ia32dis::IA32_REG_FPR0);
            return 0x100 + 8 * guestRegister;
        }
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    bool m_consecutive;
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

// The text the stream disassembler prints for one word (the register scan)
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

// Check one token of the disassembly: the allowed registers are x9..x17, the state and
// the base, and v0..v7 and v16..v31 (the w, s, d, q, h and b names are the same registers)
void checkToken(const char* text, uint length, uint& registers, uint& disallowed)
{
    if ((length == 2 && strncmp(text, "sp", 2) == 0) ||
        (length == 3 && (strncmp(text, "wsp", 3) == 0 || strncmp(text, "xzr", 3) == 0 ||
                         strncmp(text, "wzr", 3) == 0)) ||
        (length == 2 && strncmp(text, "lr", 2) == 0) ||
        (length == 2 && strncmp(text, "fp", 2) == 0))
    {
        registers++;
        disallowed++;
        return;
    }
    if (length < 2)
        return;
    const char kind = text[0];
    if ((kind != 'x') && (kind != 'w') && (kind != 'v') && (kind != 'q') && (kind != 'd') &&
        (kind != 's') && (kind != 'h') && (kind != 'b'))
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
        allowed = ((number >= 9) && (number <= 17)) || (number == 28) || (number == 27);
    else
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    if (!allowed)
        disallowed++;
}

// The register tokens of the disassembly of one word
void scanWord(uint32 word, uint64 address, uint& registers, uint& disallowed)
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
            checkToken(token, length, registers, disallowed);
        length = 0;
        token = p + 1;
        if (c == 0)
            break;
    }
}

// Start the guest instruction of the block (the fall-through is to 0x1004)
SemanticBlock newBlock()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The operand of an ST(i) index or a count: an integer constant of 32 bits
SemanticOperand constant32(uint64 value)
{
    return SemanticOperand::immediate((int64)value, SemanticType::integer(32));
}

// The operand of the fpr file's register i
SemanticOperand fpr(uint i)
{
    return SemanticOperand::registerOperand(ia32dis::IA32_REG_FPR0 + i, SemanticType::integer(80));
}

class TestObjectTestA64LoweringX87 : public cTestObject {
public:
    TestObjectTestA64LoweringX87() : m_scannedWords(0), m_seenRegisters(0) {}

    // Lower a block with a register map; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, const X87RegisterMap& map, bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, map, result);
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
        lowering.setFeatures(ArmFeatureSet());
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, X87RegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));

        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(result.m_code, i), i * 4, registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
    }

    // The predicate of the target: true for every 80-bit operation that is not a
    // branch, a trap, a helper, a label or a nop (the inline ones and the instruction exits),
    // and the inline ones are exactly the DONE rows of the file comment
    void testCoverage()
    {
        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        const SemanticType extended = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
        const SemanticOperation::Operation inline80[] = {
            SemanticOperation::OP_MOVE, SemanticOperation::OP_BITCAST,
            SemanticOperation::OP_LOAD, SemanticOperation::OP_STORE,
            SemanticOperation::OP_CONCAT, SemanticOperation::OP_ZERO_EXTEND,
            SemanticOperation::OP_SELECT, SemanticOperation::OP_FLOAT_NEGATE,
            SemanticOperation::OP_FLOAT_ABSOLUTE,
            SemanticOperation::OP_READ_REGISTER_INDEXED,
            SemanticOperation::OP_WRITE_REGISTER_INDEXED
        };
        uint covered = 0;
        uint helpers = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            if ((operation == SemanticOperation::OP_NOP) ||
                (operation == SemanticOperation::OP_LABEL) ||
                (operation == SemanticOperation::OP_BRANCH) ||
                (operation == SemanticOperation::OP_BRANCH_CONDITIONAL) ||
                (operation == SemanticOperation::OP_BRANCH_INDIRECT) ||
                (operation == SemanticOperation::OP_CALL) ||
                (operation == SemanticOperation::OP_RETURN) ||
                (operation == SemanticOperation::OP_TRAP) ||
                (operation == SemanticOperation::OP_HELPER))
                continue;
            // Every other operation on an 80-bit value is covered (inline or an exit)
            TESTS_ASSERT(target->isSupported(operation, extended));
            covered++;
            bool isInline = false;
            for (uint s = 0; s < sizeof(inline80) / sizeof(inline80[0]); s++)
                isInline = isInline || (inline80[s] == operation);
            if (!isInline)
                helpers++;
        }
        TESTS_ASSERT(covered > 11);
        TESTS_ASSERT(helpers == covered - 11);
        // The inline rows: no other operation with the 80-bit type of the group
        TESTS_ASSERT(target->isSupported(SemanticOperation::OP_MOVE, SemanticType::integer(80)));
    }

    // A block which is one instruction exit of its guest instruction: the pc store
    // (the address of the instruction), the reason store and the branch to the exit
    void checkInstructionExit(const SemanticBlock& block, uint64 address)
    {
        A64Lowering lowering;
        lowering.setFeatures(ArmFeatureSet());
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, X87RegisterMap(), result);
        TESTS_ASSERT(result.m_code.getSize() == 20);
        char text[64];
        snprintf(text, sizeof(text), "movz x9, #0x%x", (unsigned)address);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled(text, 0));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled("str x9, [x28, #0x400]", 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("movz x10, #0x6", 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("str x10, [x28, #0x408]", 12));
        TESTS_ASSERT(wordAt(result.m_code, 4) == placeholderBranch(16));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
    }

    // A guest instruction with an 80-bit operation which is not inline is one
    // instruction exit: the pc is its own address, there is no number, and its
    // operations lower to nothing. A helper (OP_HELPER) is told apart: its reason
    // is EXIT_HELPER with the number, and its pc is the next guest address
    void testInstructionExits()
    {
        const SemanticType extended = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
        const SemanticType integer64 = SemanticType::integer(64);
        {   // One instruction: FLOAT_ADD of two 80-bit temporaries, with an integer move before
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(extended);
            const SemanticOperand t1 = block.newTemporary(extended);
            const SemanticOperand t2 = block.newTemporary(extended);
            const SemanticOperand i0 = block.newTemporary(integer64);
            const SemanticOperand i1 = block.newTemporary(integer64);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, integer64, i1, i0));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ADD, extended, t2, t0,
                                             t1));
            checkInstructionExit(block, 0x1000);
        }
        {   // A helper in the same place: number 8 (the fpatan of IA-32)
            SemanticBlock block = newBlock();
            block.append(SemanticInstruction(SemanticOperation::OP_HELPER, SemanticType(),
                                             SemanticOperand(),
                                             SemanticOperand::immediate(8, SemanticType::integer(32))));
            A64Lowering lowering;
            lowering.setFeatures(ArmFeatureSet());
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, X87RegisterMap(), result);
            TESTS_ASSERT(result.m_code.getSize() == 4 * 6);
            TESTS_ASSERT(wordAt(result.m_code, 0) == assembled("movz x9, #0x1004", 0));
            TESTS_ASSERT(wordAt(result.m_code, 2) == assembled("movz x10, #0x5", 8));
            TESTS_ASSERT(wordAt(result.m_code, 3) == assembled("movk x10, #0x8, lsl #16", 12));
        }
        {   // The second instruction leaves to the runtime between two inline moves
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                         0x1000), 4);
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(80));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t1, t0));
            block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                         0x1004), 4);
            const SemanticOperand f0 = block.newTemporary(extended);
            const SemanticOperand f1 = block.newTemporary(extended);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MULTIPLY, extended,
                                             f1, f0, f0));
            block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                         0x1008), 4);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t0, t1));
            A64Lowering lowering;
            lowering.setFeatures(ArmFeatureSet());
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, X87RegisterMap(), result);
            // The first guest instruction (4 words), the exit of the second (5 words),
            // the third (4 words) and the fall-through (1 word)
            TESTS_ASSERT(result.m_code.getSize() == 4 * (4 + 5 + 4 + 1));
            TESTS_ASSERT(wordAt(result.m_code, 4) == assembled("movz x9, #0x1004", 16));
            TESTS_ASSERT(wordAt(result.m_code, 5) == assembled("str x9, [x28, #0x400]", 20));
            TESTS_ASSERT(wordAt(result.m_code, 6) == assembled("movz x10, #0x6", 24));
            TESTS_ASSERT(wordAt(result.m_code, 7) == assembled("str x10, [x28, #0x408]", 28));
            TESTS_ASSERT(wordAt(result.m_code, 8) == placeholderBranch(32));
            TESTS_ASSERT(wordAt(result.m_code, 13) == placeholderBranch(52));
        }
    }

    // The moves of a value, a load and a store of guest memory
    void testMovesAndMemory()
    {
        {   // MOVE of an 80-bit value: the qword and the word, through x10 and x11
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(80));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t1, t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "ldrh w11, [x28, #0x308]",
                                          "str x10, [x28, #0x310]", "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // BITCAST of the same slot: a copy, as the MOVE
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(80));
            const SemanticOperand t1 = block.newTemporary(
                                            SemanticType::floating(SemanticType::FLOAT_EXTENDED));
            block.append(SemanticInstruction(SemanticOperation::OP_BITCAST,
                                             SemanticType::floating(SemanticType::FLOAT_EXTENDED),
                                             t1, t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "ldrh w11, [x28, #0x308]",
                                          "str x10, [x28, #0x310]", "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // LOAD of 10 bytes at the guest address in x9: the qword at [x27, x9] and the
            // word at [x27, x9 + 8]
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD,
                                             SemanticType::integer(80), t1, address));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x27, x9]",
                                          "add x9, x9, #8", "ldrh w11, [x27, x9]",
                                          "str x10, [x28, #0x310]", "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // STORE of 10 bytes: the value's slot to [x27, x9] and [x27, x9 + 8]
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_STORE,
                                             SemanticType::integer(80), SemanticOperand(),
                                             address, value));
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "ldrh w11, [x28, #0x318]", "str x10, [x27, x9]",
                                          "add x9, x9, #8", "strh w11, [x27, x9]" };
            checkBlock(block, texts);
        }
        {   // An ordered LOAD: the address in x16 (x27 + x9), ldar of the qword and ldarh of
            // the word at x16 + 8
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            SemanticInstruction load(SemanticOperation::OP_LOAD,
                                     SemanticType::integer(80), t1, address);
            load.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            block.append(load);
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "add x16, x27, x9",
                                          "ldar x10, [x16]", "add x16, x16, #8",
                                          "ldarh w11, [x16]", "str x10, [x28, #0x310]",
                                          "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // An ordered STORE: stlr of the qword and stlrh of the word
            SemanticBlock block = newBlock();
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(SemanticType::integer(80));
            SemanticInstruction store(SemanticOperation::OP_STORE,
                                      SemanticType::integer(80), SemanticOperand(),
                                      address, value);
            store.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            block.append(store);
            const char* const texts[] = { "ldr x9, [x28, #0x300]", "ldr x10, [x28, #0x310]",
                                          "ldrh w11, [x28, #0x318]", "add x16, x27, x9",
                                          "stlr x10, [x16]", "add x16, x16, #8",
                                          "stlrh w11, [x16]" };
            checkBlock(block, texts);
        }
        {   // A constant MOVE: the low qword is the immediate, the word is 0 for a
        // positive value and all ones (the sign) for a negative one
            SemanticBlock block = newBlock();
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t1,
                                             SemanticOperand::immediate(5,
                                                                        SemanticType::integer(80))));
            const char* const texts[] = { "movz x10, #0x5", "movz w11, #0x0",
                                          "str x10, [x28, #0x300]", "str x11, [x28, #0x308]" };
            checkBlock(block, texts);
        }
        {   // A negative constant: the word is 0xffff
            SemanticBlock block = newBlock();
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t1,
                                             SemanticOperand::immediate(-1,
                                                                        SemanticType::integer(80))));
            const char* const texts[] = { "movn x10, #0x0", "movz w11, #0xffff",
                                          "str x10, [x28, #0x300]", "str x11, [x28, #0x308]" };
            checkBlock(block, texts);
        }
    }

    // The concatenation, the zero extension and the sign operations
    void testValues()
    {
        {   // CONCAT of an immediate qword and an immediate word: the constants of the lifter
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_CONCAT,
                                             SemanticType::integer(80), t0,
                                             SemanticOperand::immediate(1, SemanticType::integer(64)),
                                             SemanticOperand::immediate(0x4000,
                                                                        SemanticType::integer(16))));
            const char* const texts[] = { "movz x10, #1", "movz w11, #0x4000",
                                          "str x10, [x28, #0x300]", "str x11, [x28, #0x308]" };
            checkBlock(block, texts);
        }
        {   // ZERO_EXTEND of a 32 bit value: the low qword is the value, the word is 0
            SemanticBlock block = newBlock();
            const SemanticOperand t0 = block.newTemporary(SemanticType::integer(32));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                                             SemanticType::integer(80), t1, t0));
            const char* const texts[] = { "ldr w10, [x28, #0x300]", "movz x11, #0",
                                          "str x10, [x28, #0x310]", "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // FLOAT_NEGATE: the sign bit of the word (bit 15 of the 16 bits)
            SemanticBlock block = newBlock();
            const SemanticType extended = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand t0 = block.newTemporary(extended);
            const SemanticOperand t1 = block.newTemporary(extended);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_NEGATE, extended, t1,
                                             t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "ldrh w11, [x28, #0x308]",
                                          "eor x11, x11, #0x8000", "str x10, [x28, #0x310]",
                                          "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // FLOAT_ABSOLUTE: the sign bit cleared
            SemanticBlock block = newBlock();
            const SemanticType extended = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand t0 = block.newTemporary(extended);
            const SemanticOperand t1 = block.newTemporary(extended);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_ABSOLUTE, extended, t1,
                                             t0));
            const char* const texts[] = { "ldr x10, [x28, #0x300]", "ldrh w11, [x28, #0x308]",
                                          "and x11, x11, #0x7fff", "str x10, [x28, #0x310]",
                                          "str x11, [x28, #0x318]" };
            checkBlock(block, texts);
        }
        {   // SELECT: the mask of the condition, each qword is (a & mask) | (b & ~mask)
            SemanticBlock block = newBlock();
            const SemanticType extended = SemanticType::floating(SemanticType::FLOAT_EXTENDED);
            const SemanticOperand c = block.newTemporary(SemanticType::integer(1));
            const SemanticOperand a = block.newTemporary(extended);
            const SemanticOperand b = block.newTemporary(extended);
            const SemanticOperand d = block.newTemporary(extended);
            block.append(SemanticInstruction(SemanticOperation::OP_SELECT, extended, d, c, a, b));
            const char* const texts[] = { "ldrb w12, [x28, #0x300]", "neg x12, x12",
                                          "ldr x10, [x28, #0x310]", "ldrh w11, [x28, #0x318]",
                                          "ldr x13, [x28, #0x320]", "ldrh w14, [x28, #0x328]",
                                          "and x10, x10, x12", "bic x13, x13, x12",
                                          "orr x10, x10, x13", "and x11, x11, x12",
                                          "bic x14, x14, x12", "orr x11, x11, x14",
                                          "str x10, [x28, #0x330]", "str x11, [x28, #0x338]" };
            checkBlock(block, texts);
        }
    }

    // The ST(i) register file: a constant index (and the 8 slots of the file)
    void testRegisterFile()
    {
        {   // READ_REGISTER_INDEXED of ST(3): the slot at 0x500 + 16 * ((3 & 7))
            SemanticBlock block = newBlock();
            const SemanticType integer80 = SemanticType::integer(80);
            const SemanticOperand t0 = block.newTemporary(integer80);
            block.append(SemanticInstruction(SemanticOperation::OP_READ_REGISTER_INDEXED,
                                             integer80, t0, fpr(0), constant32(3),
                                             constant32(8)));
            const char* const texts[] = { "movz w13, #3", "and w13, w13, #0x7",
                                          "lsl x13, x13, #4", "movz x15, #0x500",
                                          "add x14, x13, x15", "add x14, x14, x28",
                                          "ldr x10, [x14]", "ldrh w11, [x14, #8]",
                                          "str x10, [x28, #0x300]", "str x11, [x28, #0x308]" };
            checkBlock(block, texts);
        }
        {   // WRITE_REGISTER_INDEXED of ST(3) from a temporary: the address, then the value
            SemanticBlock block = newBlock();
            const SemanticType integer80 = SemanticType::integer(80);
            const SemanticOperand t0 = block.newTemporary(integer80);
            block.append(SemanticInstruction(SemanticOperation::OP_WRITE_REGISTER_INDEXED,
                                             integer80, fpr(0), constant32(3), constant32(8),
                                             t0));
            const char* const texts[] = { "movz w13, #3", "and w13, w13, #0x7",
                                          "lsl x13, x13, #4", "movz x15, #0x500",
                                          "add x14, x13, x15", "add x14, x14, x28",
                                          "ldr x10, [x28, #0x300]", "ldrh w11, [x28, #0x308]",
                                          "str x10, [x14]", "str x11, [x14, #8]" };
            checkBlock(block, texts);
        }
    }

    // The refusals: a module relative constant of 80 bits, a register file which is not
    // consecutive, and a register count which is not 8
    void testRefusals()
    {
        bool thrown = false;
        {   // A MODULE_RELATIVE 80-bit constant is refused (its value depends on the base)
            SemanticBlock block = newBlock();
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(80));
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                                             SemanticType::integer(80), t1,
                                             SemanticOperand::immediate(5,
                                                    SemanticType::integer(80),
                                                    SemanticOperand::MODULE_RELATIVE)));
            const cString message = lowerFailure(block, X87RegisterMap(), thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(strstr(message.getASCIIstring().getBuffer(),
                                "an 80 bit module relative constant is not implemented") != NULL);
        }
        {   // The fpr registers at the 8-byte stride of the others: no register file
            SemanticBlock block = newBlock();
            const SemanticType integer80 = SemanticType::integer(80);
            const SemanticOperand t0 = block.newTemporary(integer80);
            block.append(SemanticInstruction(SemanticOperation::OP_READ_REGISTER_INDEXED,
                                             integer80, t0, fpr(0), constant32(3),
                                             constant32(8)));
            const cString message = lowerFailure(block, X87RegisterMap(false), thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(strstr(message.getASCIIstring().getBuffer(),
                                "the x87 registers are not consecutive") != NULL);
        }
        {   // The register file has 8 registers: a count of 4 is refused
            SemanticBlock block = newBlock();
            const SemanticType integer80 = SemanticType::integer(80);
            const SemanticOperand t0 = block.newTemporary(integer80);
            block.append(SemanticInstruction(SemanticOperation::OP_READ_REGISTER_INDEXED,
                                             integer80, t0, fpr(0), constant32(3),
                                             constant32(4)));
            const cString message = lowerFailure(block, X87RegisterMap(), thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(strstr(message.getASCIIstring().getBuffer(),
                                "the x87 register file is not 8 registers") != NULL);
        }
    }

    virtual void test()
    {
        testCoverage();
        testInstructionExits();
        testMovesAndMemory();
        testValues();
        testRegisterFile();
        testRefusals();
        printf("A64 lowering x87 tests passed (%u words scanned, %u register tokens)\n",
               (unsigned)m_scannedWords, (unsigned)m_seenRegisters);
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
TestObjectTestA64LoweringX87 g_globalTestA64LoweringX87;
