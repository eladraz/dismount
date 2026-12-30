/*
 * TestRV64LoweringBits.cpp
 *
 * Tests of the bit operations of the RV64 lowering (RV64LoweringBits.cpp): the
 * leading and trailing zero counts, the population count, the byte reversal and
 * the bit reversal.
 *
 *   - the coverage predicate over the operations and the types;
 *   - the exact words of a few Zbb shapes (the 64 and 32 bit forms, the 16 bit
 *     counts with their width correction, the sentinel of the 8 bit trailing
 *     count, the byte swap), written as text and assembled by RiscvAssemblerStream
 *     (the oracle); the base form of the 8 bit byte swap, which is no code;
 *   - the refusals: a byte reversal of a bit, and a destination of another width;
 *   - the synthetic table entries of the five operations (LoweringCasesInteger.h,
 *     every width of 8 to 64 bits, the edges and the random samples), each run
 *     on the lift-back backend and on the native backend, for the Zba and Zbb
 *     set and for the base set. The results are the interpreter's, and the native
 *     runs print SKIP on a host which is not riscv64 Linux.
 *
 * The temporaries of the blocks are at 0x200 + 16 * n and the state is s11
 * (x27): the slot of temporary n is at displacement 0x200 + 16 * n - 2048 from
 * s11. The guest registers of the synthetic table are the AMD64 numbering.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringCasesInteger.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

using integercases::IntegerCase;
using integercases::IntegerCaseTable;

namespace {

// The cases the synthetic run must pass on every backend that runs (the lift-back
// on every host, the native runs on riscv64 Linux). Raised as the lowering gains
// widths or operations; a drop of the count fails
const uint kRequireBitsCases = 620;

// The five operations of this group
const SemanticOperation::Operation kBitOperations[] = {
    SemanticOperation::OP_COUNT_LEADING_ZEROS,
    SemanticOperation::OP_COUNT_TRAILING_ZEROS,
    SemanticOperation::OP_POPULATION_COUNT,
    SemanticOperation::OP_BYTE_SWAP,
    SemanticOperation::OP_BIT_REVERSE,
};
const uint kBitOperationCount = sizeof(kBitOperations) / sizeof(kBitOperations[0]);

// The widths of the group (a bit is counted and reversed, not byte swapped)
const uint kWidths[] = { 1, 8, 16, 32, 64 };
const uint kWidthCount = sizeof(kWidths) / sizeof(kWidths[0]);

// The register map of the tests: the state s11 and the base s10, the guest
// registers at 0x1000 + 8 * id, the temporaries at 0x200 + 16 * n, the program
// counter at 0x100 and the exit reason at 0x110 (the map of the synthetic runs)
class BitsRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x1000 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The displacement from s11 of the slot of temporary n
int slotOf(uint temporary)
{
    return (int)(0x200 + 16 * temporary) - 2048;
}

// The RV64 features of the tests: the base (RV64GC), or the base with Zbb
RiscvFeatureSet features(bool withZbb)
{
    RiscvFeatureSet set;
    TESTS_ASSERT(set.parse(withZbb ? "rv64gc_zbb" : "rv64gc"));
    return set;
}

// The word of one line of text, as RiscvAssemblerStream encodes it at 0x1000
uint32 assemble(const char* text, bool withZbb)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              features(withZbb), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines,
                uint count, bool withZbb)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i], withZbb))
            return false;
    }
    return true;
}

// Every word of the code decodes with the stream disassembler for the feature set
bool allDecode(const cBuffer& code, bool withZbb)
{
    for (uint i = 0; i < code.getSize() / 4; i++)
    {
        const uint32 word = wordAt(code, i);
        uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
        cBuffer data(bytes, 4);
        cMemoryStream stream(data);
        RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, features(withZbb));
        bool valid = true;
        XSTL_TRY
        {
            OpcodePtr opcode = disassembler.next();
            TESTS_ASSERT(opcode->getOpcodeSize() == 4);
        }
        XSTL_CATCH(DisassemblerInvalidOpcodeException&)
        {
            valid = false;
        }
        if (!valid)
            return false;
    }
    return true;
}

// The lowering of one block: the bit group (through lowerOperation, as the walk
// does), without the fall-through and the exits
class BitsBlock : public RV64BlockLowering {
public:
    BitsBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
              SemanticLoweredBlock& result, bool withZbb) :
        RV64BlockLowering(block, map, result, features(withZbb), false,
                          cString("dismount_module_base"))
    {
    }
    void operation(const SemanticInstruction& instruction)
    {
        lowerOperation(instruction);
    }
    void finish()
    {
        finishBlock();
    }
};

// Lower every instruction of the block in order and return the result
SemanticLoweredBlock lowerAll(const SemanticBlock& block, bool withZbb)
{
    SemanticLoweredBlock result;
    const BitsRegisterMap map;
    BitsBlock lowering(block, map, result, withZbb);
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        lowering.operation(*i);
    lowering.finish();
    return result;
}

// A block of one guest instruction at 0x1000
SemanticBlock newBlock(OpcodeSubsystems::DisassemblerType guest)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The message of the exception of a lowering, or empty when it is not refused
cString refusalOf(const SemanticBlock& block)
{
    cString message;
    XSTL_TRY
    {
        lowerAll(block, false);
    }
    XSTL_CATCH(cException& e)
    {
        message = cString(e.getMessage());
    }
    return message;
}

// The one-operation block: the destination temporary 2, the source temporary 0
SemanticBlock bitBlock(SemanticOperation::Operation operation, uint bits)
{
    SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticInstruction instruction(operation, SemanticType::integer(bits),
        SemanticOperand::temporary(2, SemanticType::integer(bits)),
        SemanticOperand::temporary(0, SemanticType::integer(bits)));
    block.append(instruction);
    return block;
}

// The IR operation of an entry of the synthetic table, one of the five
bool isBitOperation(SemanticOperation::Operation operation)
{
    for (uint o = 0; o < kBitOperationCount; o++)
    {
        if (kBitOperations[o] == operation)
            return true;
    }
    return false;
}

// The synthetic run of one backend: every entry of the five operations, each
// sample lowered and run, and compared with the interpreter. A backend which is
// not available prints SKIP with its reason
void runSynthetic(const char* label, loweringdiff::LoweringBackend& backend,
                  const IntegerCaseTable& table)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        printf("SKIP: %s: %s\n", label, text.getBuffer());
        return;
    }
    const ArchitectureDescriptionPtr guest = ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
    backend.setModuleRelative(false);
    backend.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    const BitsRegisterMap registerMap;
    uint entries = 0;
    uint run = 0;
    uint failed = 0;
    for (uint e = 0; e < table.getCount(); e++)
    {
        const IntegerCase& entry = table.getCase(e);
        if (!isBitOperation(entry.m_operation))
            continue;
        entries++;
        char name[160];
        IntegerCaseTable::describe(entry, name, sizeof(name));
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        IntegerCaseTable::buildBlock(entry, block);
        SemanticLoweredBlock lowered;
        cString refusal;
        if (!loweringdiff::lowerPrepared(backend, guest, block, registerMap, lowered, refusal))
        {
            cSArray<char> text = refusal.getASCIIstring();
            printf("%s refused: %s: %s\n", label, name, text.getBuffer());
            run += entry.m_sampleCount;
            failed += entry.m_sampleCount;
            continue;
        }
        for (uint s = 0; s < entry.m_sampleCount; s++)
        {
            loweringdiff::PreparedInput inputs[3];
            const uint count = IntegerCaseTable::getInputs(entry, table.getSample(entry, s),
                                                           inputs);
            cString failure;
            const loweringdiff::PreparedStatus status = loweringdiff::runPreparedCase(
                    backend, lowered, registerMap, block, guest, inputs, count,
                    integercases::DEST, entry.m_bits, failure);
            run++;
            if (status != loweringdiff::PREPARED_PASSED)
            {
                cSArray<char> text = failure.getASCIIstring();
                fprintf(stderr, "TestRV64LoweringBits: %s %s: %s\n", label, name, text.getBuffer());
                failed++;
            }
        }
    }
    printf("%s: %llu entries, %llu run, %llu failed\n", label,
           (unsigned long long)entries, (unsigned long long)run,
           (unsigned long long)failed);
    TESTS_ASSERT(failed == 0);
    TESTS_ASSERT(entries > 0);
    TESTS_ASSERT(run >= kRequireBitsCases);
}

// The feature sets of the native and the lift-back runs: the hardware set (Zba
// and Zbb), and the base
RiscvFeatureSet hardwareFeatures()
{
    RiscvFeatureSet set;
    set.add(RiscvFeatures::FEAT_ZBA);
    set.add(RiscvFeatures::FEAT_ZBB);
    return set;
}

class TestObjectTestRV64LoweringBits : public cTestObject {
public:
    // The predicate: the five operations of 1 to 64 bit integers (the byte
    // reversal from 8 bits), and no other operation or type
    void testPredicate()
    {
        for (uint o = 0; o < kBitOperationCount; o++)
        {
            for (uint w = 0; w < kWidthCount; w++)
            {
                const bool supported = rv64lowering::isSupportedBits(kBitOperations[o],
                                                                     SemanticType::integer(kWidths[w]));
                const bool isSwap = (kBitOperations[o] == SemanticOperation::OP_BYTE_SWAP);
                TESTS_ASSERT(supported == (!isSwap || (kWidths[w] >= 8)));
            }
            TESTS_ASSERT(!rv64lowering::isSupportedBits(kBitOperations[o],
                                                        SemanticType::floating(SemanticType::FLOAT_SINGLE)));
        }
        TESTS_ASSERT(!rv64lowering::isSupportedBits(SemanticOperation::OP_ADD, SemanticType::integer(32)));
        TESTS_ASSERT(!rv64lowering::isSupportedBits(SemanticOperation::OP_COUNT_LEADING_SIGN_BITS,
                                                    SemanticType::integer(32)));
    }

    // The exact words of the Zbb shapes, and of the 8 bit base byte swap (no code)
    void testExactWords()
    {
        // The 64 bit leading zeros: one clz
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_COUNT_LEADING_ZEROS, 64), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "ld a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sd a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "clz a0, a0", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 3, true));
        }
        // The 32 bit trailing zeros: the word form
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_COUNT_TRAILING_ZEROS, 32), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lwu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sw a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "ctzw a0, a0", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 3, true));
        }
        // The 16 bit population count: the 64 bit form of the zero extended value
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_POPULATION_COUNT, 16), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lhu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sh a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "cpop a0, a0", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 3, true));
        }
        // The 16 bit leading zeros: the 64 bit count less the 48 bits above
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_COUNT_LEADING_ZEROS, 16), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lhu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sh a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "clz a0, a0", "addi a0, a0, -48", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 4, true));
        }
        // The 8 bit trailing zeros: the sentinel bit at 8, then the 64 bit count
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_COUNT_TRAILING_ZEROS, 8), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lbu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sb a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "addi t1, zero, 256", "or a0, a0, t1", "ctz a0, a0", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 5, true));
        }
        // The 16 bit byte swap: rev8, then the shift down to the 16 bits
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_BYTE_SWAP, 16), true);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lhu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sh a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, "rev8 a0, a0", "srli a0, a0, 48", store };
            TESTS_ASSERT(sameAsText(lowered, lines, 4, true));
        }
        // The 8 bit byte swap is the identity: a load and a store, in both sets
        {
            const SemanticLoweredBlock lowered = lowerAll(
                bitBlock(SemanticOperation::OP_BYTE_SWAP, 8), false);
            char load[32], store[32];
            snprintf(load, sizeof(load), "lbu a0, %d(s11)", slotOf(0));
            snprintf(store, sizeof(store), "sb a0, %d(s11)", slotOf(2));
            const char* lines[] = { load, store };
            TESTS_ASSERT(sameAsText(lowered, lines, 2, false));
        }
        // The base and the Zbb words of one shape decode with their own set only
        {
            const SemanticLoweredBlock base = lowerAll(
                bitBlock(SemanticOperation::OP_POPULATION_COUNT, 64), false);
            TESTS_ASSERT(allDecode(base.m_code, false));
            TESTS_ASSERT(base.m_code.getSize() > 4);
            const SemanticLoweredBlock zbb = lowerAll(
                bitBlock(SemanticOperation::OP_POPULATION_COUNT, 64), true);
            TESTS_ASSERT(allDecode(zbb.m_code, true));
            TESTS_ASSERT(zbb.m_code.getSize() < base.m_code.getSize());
        }
    }

    // The refusals: a byte reversal of a bit, and a destination of another width
    void testRefusals()
    {
        uint refused = 0;
        {
            const cString message = refusalOf(bitBlock(SemanticOperation::OP_BYTE_SWAP, 1));
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction count(SemanticOperation::OP_COUNT_LEADING_ZEROS, SemanticType::integer(32),
                SemanticOperand::temporary(2, SemanticType::integer(16)),
                SemanticOperand::temporary(0, SemanticType::integer(32)));
            block.append(count);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the destination is not of the width of the operand")) < message.length());
            refused++;
        }
        TESTS_ASSERT(refused == 2);
    }

    // The synthetic entries of the five operations, on the lift-back backend and
    // the native backend, for the Zba and Zbb set and for the base set
    void testSynthetic()
    {
        const IntegerCaseTable table;
        loweringdiff::RV64NativeBackend native;
        native.setFeatures(hardwareFeatures());
        runSynthetic("bits rv64 native", native, table);
        native.setFeatures(RiscvFeatureSet());
        runSynthetic("bits rv64-base native", native, table);

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(hardwareFeatures());
        runSynthetic("bits rv64 lift-back", liftBack, table);
        liftBack.setFeatures(RiscvFeatureSet());
        runSynthetic("bits rv64-base lift-back", liftBack, table);
    }

    virtual void test()
    {
        testPredicate();
        testExactWords();
        testRefusals();
        testSynthetic();
        printf("RV64 lowering bits tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringBits g_globalTestRV64LoweringBits;
