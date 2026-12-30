/*
 * TestRV64LoweringMemory.cpp
 *
 * Tests of the RV64 memory group (RV64LoweringMemory.cpp):
 *
 *   - the moves, zero and sign extensions and truncations of integers of 1 to
 *     64 bits, and the moves of floats and vectors as their bits, at the exact
 *     words of the instructions (the slot accesses, the shifts that extend);
 *   - the guest loads and stores: the host address in a0 (the memory base plus
 *     the guest address), the value in a1, and the fences of each memory order;
 *   - the fences of the FENCE_* sets, a sequential fence, and FENCE_INSTRUCTION
 *     (no word);
 *   - the coverage: the predicate of each operation and type, and the refusal
 *     of the operations and widths the group doesn't write (128 bit forms, and
 *     the extensions in the wrong direction).
 *
 * The words are compared with RiscvAssemblerStream, which assembles the text of
 * each instruction as LLVM writes it. Block exits are not written by this
 * group, so each block here holds one instruction, lowered through the entry
 * point of the group (lowerOperation()).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// A register map: the state in s11 (x27), the base in s10 (x26), the guest
// registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n. The
// temporary n of a test is at the displacement 0x300 + 16n - 2048 from s11
class TestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 27;
    }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 26;
    }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 base features of the tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text
uint32 assemble(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines, uint count)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i]))
            return false;
    }
    return true;
}

// The group, one instruction at a time: the entry point of the lowering
class MemoryBlock : public RV64BlockLowering {
public:
    MemoryBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
                SemanticLoweredBlock& result, const RiscvFeatureSet& features) :
        RV64BlockLowering(block, map, result, features, false,
                          cString("dismount_module_base"))
    {
    }

    // Lower the first instruction of the block (the only one) and finish it
    void lowerFirst(const SemanticBlock& block)
    {
        lowerOperation(*block.getInstructions().begin());
        finishBlock();
    }
};

// Append an instruction at guest 0x1000 (the lowering reports the address of a
// refusal). The block owns the temporaries the instruction refers to
void append(SemanticBlock& block, const SemanticInstruction& instruction)
{
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
}

// Lower the block (one instruction) with the features
void lowerBlock(const SemanticBlock& block, SemanticLoweredBlock& result,
                const RiscvFeatureSet& features = baseFeatures())
{
    const TestRegisterMap map;
    MemoryBlock lowering(block, map, result, features);
    lowering.lowerFirst(block);
}

// True when lowering the block is refused, with the operation and the guest
// address in the failure text
bool refused(const SemanticBlock& block)
{
    SemanticLoweredBlock result;
    bool thrown = false;
    cString text;
    XSTL_TRY
    {
        lowerBlock(block, result);
    }
    XSTL_CATCH(cException& e)
    {
        thrown = true;
        text = cString(e.getMessage());
    }
    return thrown && (text.find(cString("RV64 lowering: operation")) < text.length()) &&
           (text.find(cString("at guest 0x1000")) < text.length());
}

class TestObjectTestRV64LoweringMemory : public cTestObject {
public:
    // The moves and the extensions of the integers: the slot loads at the width
    // of the source and the stores at the width of the result
    void testIntegers()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i16 = SemanticType::integer(16);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i1 = SemanticType::integer(1);

        // MOVE i64; MOVE i8 and i1 (a byte, a boolean is 0 or 1)
        {
            const char* lines[] = { "ld a1, -1280(s11)", "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i64);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i64, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "sb a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i8);
            SemanticOperand dst = block.newTemporary(i8);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i8, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "sb a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i1);
            SemanticOperand dst = block.newTemporary(i1);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i1, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        // ZERO_EXTEND i8 to i64: the byte load is the zero extension
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i8);
            SemanticOperand dst = block.newTemporary(i64);
            append(block, SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, i64, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        // SIGN_EXTEND i8 to i64: shifted to the top and back (56 bits)
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "slli a1, a1, 56",
                                    "srai a1, a1, 56", "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i8);
            SemanticOperand dst = block.newTemporary(i64);
            append(block, SemanticInstruction(SemanticOperation::OP_SIGN_EXTEND, i64, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 4));
        }
        // SIGN_EXTEND i32 to i64: addiw 0 (the word form sign extends)
        {
            const char* lines[] = { "lwu a1, -1280(s11)", "addiw a1, a1, 0",
                                    "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i32);
            SemanticOperand dst = block.newTemporary(i64);
            append(block, SemanticInstruction(SemanticOperation::OP_SIGN_EXTEND, i64, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 3));
        }
        // SIGN_EXTEND i1 to i8: a set boolean becomes all ones (shifted by 63)
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "slli a1, a1, 63",
                                    "srai a1, a1, 63", "sb a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i1);
            SemanticOperand dst = block.newTemporary(i8);
            append(block, SemanticInstruction(SemanticOperation::OP_SIGN_EXTEND, i8, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 4));
        }
        // TRUNCATE i64 to i16: the low halfword is the narrow load
        {
            const char* lines[] = { "lhu a1, -1280(s11)", "sh a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i16);
            append(block, SemanticInstruction(SemanticOperation::OP_TRUNCATE, i16, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        // TRUNCATE i64 to i1: bit 0 of the low byte
        {
            const char* lines[] = { "lbu a1, -1280(s11)", "andi a1, a1, 1",
                                    "sb a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i1);
            append(block, SemanticInstruction(SemanticOperation::OP_TRUNCATE, i1, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 3));
        }
        // A 32 bit constant truncated to 8 bits: the constant of 8 bits
        {
            const char* lines[] = { "addi a1, zero, 127", "sb a1, -1280(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand dst = block.newTemporary(i8);
            const SemanticOperand constant = SemanticOperand::immediate(0x7F, i32);
            append(block, SemanticInstruction(SemanticOperation::OP_TRUNCATE, i8, dst, constant));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
    }

    // The floats and the vectors move as their bits, in the integer registers
    void testBits()
    {
        const SemanticType f32 = SemanticType::floating(SemanticType::FLOAT_SINGLE);
        const SemanticType f64 = SemanticType::floating(SemanticType::FLOAT_DOUBLE);
        const SemanticType v2i32 = SemanticType::vector(SemanticType::integer(32), 2);
        {
            const char* lines[] = { "lwu a1, -1280(s11)", "sw a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(f32);
            SemanticOperand dst = block.newTemporary(f32);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, f32, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        {
            const char* lines[] = { "ld a1, -1280(s11)", "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(f64);
            SemanticOperand dst = block.newTemporary(f64);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, f64, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
        {
            const char* lines[] = { "ld a1, -1280(s11)", "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(v2i32);
            SemanticOperand dst = block.newTemporary(v2i32);
            append(block, SemanticInstruction(SemanticOperation::OP_MOVE, v2i32, dst, src));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 2));
        }
    }

    // The guest accesses: the address in a0 (loaded from its slot), the host
    // address 'add a0, s10, a0', the value in a1, and the fences of the order
    void testAccesses()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i8 = SemanticType::integer(8);
        // LOAD i32, relaxed: no fence
        {
            const char* lines[] = { "ld a0, -1280(s11)", "add a0, s10, a0",
                                    "lwu a1, 0(a0)", "sw a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i32);
            append(block, SemanticInstruction(SemanticOperation::OP_LOAD, i32, dst, address));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 4));
        }
        // LOAD i64, acquire (RCsc): fence w, r; the load; fence r, rw
        {
            const char* lines[] = { "ld a0, -1280(s11)", "add a0, s10, a0",
                                    "fence w, r", "ld a1, 0(a0)", "fence r, rw",
                                    "sd a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i64);
            SemanticInstruction load(SemanticOperation::OP_LOAD, i64, dst, address);
            load.setMemoryOrder(SemanticOperation::ORDER_ACQUIRE);
            append(block, load);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 6));
        }
        // LOAD i8, sequential: fence rw, rw; the load; fence r, rw
        {
            const char* lines[] = { "ld a0, -1280(s11)", "add a0, s10, a0",
                                    "fence rw, rw", "lbu a1, 0(a0)", "fence r, rw",
                                    "sb a1, -1264(s11)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i8);
            SemanticInstruction load(SemanticOperation::OP_LOAD, i8, dst, address);
            load.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            append(block, load);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 6));
        }
        // STORE i8, relaxed: the address, the value in a1, then the byte store
        {
            const char* lines[] = { "ld a0, -1280(s11)", "lbu a1, -1264(s11)",
                                    "add a0, s10, a0", "sb a1, 0(a0)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand value = block.newTemporary(i8);
            append(block, SemanticInstruction(SemanticOperation::OP_STORE, i8,
                                              SemanticOperand(), address, value));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 4));
        }
        // STORE i32, release: fence rw, w before the store
        {
            const char* lines[] = { "ld a0, -1280(s11)", "lwu a1, -1264(s11)",
                                    "add a0, s10, a0", "fence rw, w", "sw a1, 0(a0)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand value = block.newTemporary(i32);
            SemanticInstruction store(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                      address, value);
            store.setMemoryOrder(SemanticOperation::ORDER_RELEASE);
            append(block, store);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 5));
        }
        // STORE i64, sequential: the same fence before the store
        {
            const char* lines[] = { "ld a0, -1280(s11)", "ld a1, -1264(s11)",
                                    "add a0, s10, a0", "fence rw, w", "sd a1, 0(a0)" };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            SemanticOperand value = block.newTemporary(i64);
            SemanticInstruction store(SemanticOperation::OP_STORE, i64, SemanticOperand(),
                                      address, value);
            store.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            append(block, store);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(sameAsText(result, lines, 5));
        }
    }

    // The fences: pred and succ from the FENCE_* bits; a sequential fence is the
    // full one; FENCE_INSTRUCTION writes nothing
    void testFences()
    {
        const uint sets[] = {
            SemanticOperation::FENCE_BEFORE_LOADS | SemanticOperation::FENCE_AFTER_STORES,
            SemanticOperation::FENCE_BEFORE_STORES | SemanticOperation::FENCE_AFTER_STORES,
            SemanticOperation::FENCE_BEFORE_LOADS | SemanticOperation::FENCE_AFTER_LOADS,
            SemanticOperation::FENCE_ALL
        };
        const char* texts[] = { "fence r, w", "fence w, w", "fence r, r", "fence rw, rw" };
        for (uint c = 0; c < 4; c++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction fence(SemanticOperation::OP_FENCE, SemanticType(),
                                      SemanticOperand());
            fence.setFenceAccess((uint8)sets[c]);
            append(block, fence);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            const char* lines[] = { texts[c] };
            TESTS_ASSERT(sameAsText(result, lines, 1));
        }
        // A sequential fence is the full one, whatever its sets
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction fence(SemanticOperation::OP_FENCE, SemanticType(),
                                      SemanticOperand());
            fence.setFenceAccess((uint8)SemanticOperation::FENCE_AFTER_STORES);
            fence.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            append(block, fence);
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            const char* lines[] = { "fence rw, rw" };
            TESTS_ASSERT(sameAsText(result, lines, 1));
        }
        // FENCE_INSTRUCTION: no word
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            append(block, SemanticInstruction(SemanticOperation::OP_FENCE_INSTRUCTION,
                                              SemanticType(), SemanticOperand()));
            SemanticLoweredBlock result;
            lowerBlock(block, result);
            TESTS_ASSERT(result.m_code.getSize() == 0);
        }
    }

    // The coverage: the predicate covers the 8 to 64 bit forms (and the bits of
    // the floats and vectors); the lowering refuses the 128 bit forms and the
    // extensions in the wrong direction, naming the operation and the address
    void testCoverage()
    {
        const SemanticType i128 = SemanticType::integer(128);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i64 = SemanticType::integer(64);
        TESTS_ASSERT(rv64lowering::isSupportedMemory(SemanticOperation::OP_LOAD, i8));
        TESTS_ASSERT(rv64lowering::isSupportedMemory(SemanticOperation::OP_STORE, i64));
        TESTS_ASSERT(rv64lowering::isSupportedMemory(SemanticOperation::OP_MOVE,
                                                     SemanticType::integer(1)));
        TESTS_ASSERT(rv64lowering::isSupportedMemory(SemanticOperation::OP_FENCE,
                                                     SemanticType()));
        TESTS_ASSERT(!rv64lowering::isSupportedMemory(SemanticOperation::OP_LOAD, i128));
        TESTS_ASSERT(!rv64lowering::isSupportedMemory(SemanticOperation::OP_ZERO_EXTEND, i128));
        TESTS_ASSERT(!rv64lowering::isSupportedMemory(SemanticOperation::OP_ADD, i64));

        // A 16 bit float load is refused (the 128 bit loads are the wide group's)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand address = block.newTemporary(i64);
            const SemanticType f16 = SemanticType::floating(SemanticType::FLOAT_HALF);
            SemanticOperand dst = block.newTemporary(f16);
            append(block, SemanticInstruction(SemanticOperation::OP_LOAD, f16, dst, address));
            TESTS_ASSERT(refused(block));
        }
        // A truncation to a wider type, and an extension to a narrower one
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i8);
            SemanticOperand dst = block.newTemporary(i64);
            append(block, SemanticInstruction(SemanticOperation::OP_TRUNCATE, i64, dst, src));
            TESTS_ASSERT(refused(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticOperand src = block.newTemporary(i64);
            SemanticOperand dst = block.newTemporary(i8);
            append(block, SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, i8, dst, src));
            TESTS_ASSERT(refused(block));
        }
    }

    virtual void test()
    {
        testIntegers();
        testBits();
        testAccesses();
        testFences();
        testCoverage();
        printf("RV64 lowering memory tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringMemory g_globalTestRV64LoweringMemory;
