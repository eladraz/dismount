/*
 * TestRV64LoweringConvert.cpp
 *
 * Tests of the conversion group of the RV64 lowering (RV64LoweringConvert.cpp):
 *
 *   - the coverage predicate over the operations and the widths;
 *   - the exact words of four blocks (a widening, a narrowing in the nearest away
 *     mode, an integer to float conversion of a sign extended byte, and the round
 *     to odd narrowing) against the text assembler, and the frm field is never
 *     written by a block;
 *   - the words of a round to an integral value decode;
 *   - the refusals of the round to odd where it has no instruction;
 *   - the entries of the synthetic float table (LoweringCasesFloat): the round to an
 *     integral value (PART_ROUND) and the conversions (PART_CONVERT), each run
 *     against the interpreter on the lift-back backend (every host, both feature
 *     sets) and on the native backend (riscv64 Linux only; "SKIP" elsewhere). The
 *     round to odd narrowing is the f64 to f32 entry of the table with its mode
 *     changed (the samples are the same). The RV64 backends enter a block with the
 *     round to nearest even frm, so the dynamic entries run in that mode; the other
 *     dynamic modes are not exercised by these suites.
 *
 * The expected words are written as text and assembled by RiscvAssemblerStream,
 * which is the oracle. The temporaries are at 0x300 + 16 * n and the state is s11
 * (x27), the memory base s10 (x26), so the slot of temporary n is at displacement
 * 0x300 + 16 * n - 2048 from s11.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"
#include "LoweringCasesFloat.h"

namespace {

// The rows the synthetic suites must pass on each backend (the lift-back and, on a
// riscv64 host, the native run). Raised to the counts of the lowering as it lands
const uint kRequireConvertRows = 101569;
const uint kRequireRoundRows = 2850;

// The register map of the tests: the guest integer registers at 8 * index, the
// floating point ones from 0x2000, the temporaries at 0x300 + 16 * n
class ConvertRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= riscvdis::RISCV_REG_X0) && (guestRegister <= riscvdis::RISCV_REG_X31))
            return (guestRegister - riscvdis::RISCV_REG_X0) * 8;
        if ((guestRegister >= riscvdis::RISCV_REG_F0) && (guestRegister <= riscvdis::RISCV_REG_F31))
            return 0x2000 + (guestRegister - riscvdis::RISCV_REG_F0) * 8;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 base features of the word tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The word of one line of text, as RiscvAssemblerStream encodes it at 0x1000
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

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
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

// Decode one word with the stream disassembler (RV64, base features): false
// when the word is an invalid instruction
bool decodes(uint32 word)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, baseFeatures());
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
    return valid;
}

// True when a word writes frm (CSRRW, CSRRS or CSRRC of the CSR 0x002)
bool writesFrm(uint32 w)
{
    return ((w & 0x7F) == 0x73) && (((w >> 12) & 7) != 0) && ((w >> 20) == 0x002);
}

// The lowering of one block: the instructions of the block through lowerOperation,
// without the fall-through and the exits (the block group's)
class ConvertBlock : public RV64BlockLowering {
public:
    ConvertBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
                 SemanticLoweredBlock& result) :
        RV64BlockLowering(block, map, result, baseFeatures(), false,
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
SemanticLoweredBlock lowerAll(const SemanticBlock& block)
{
    SemanticLoweredBlock result;
    const ConvertRegisterMap map;
    ConvertBlock lowering(block, map, result);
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

// The float type of the width (32 or 64)
SemanticType floatOf(uint bits)
{
    return SemanticType::floating((bits == 64) ? SemanticType::FLOAT_DOUBLE :
                                                 SemanticType::FLOAT_SINGLE);
}

// The displacement from s11 of the slot of temporary n
int slotOf(uint temporary)
{
    return (int)(0x300 + 16 * temporary) - 2048;
}

// The message of the exception of a lowering, or empty when it is not refused
cString refusalOf(const SemanticBlock& block)
{
    cString message;
    XSTL_TRY
    {
        lowerAll(block);
    }
    XSTL_CATCH(cException& e)
    {
        message = cString(e.getMessage());
    }
    return message;
}

// Lower one instruction and check its words against the lines, and that no word
// of the block writes frm
void expectWords(const SemanticInstruction& instruction, const char* const* lines,
                 uint count)
{
    SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.append(instruction);
    const SemanticLoweredBlock result = lowerAll(block);
    TESTS_ASSERT(sameAsText(result, lines, count));
    for (uint i = 0; i < count; i++)
        TESTS_ASSERT(!writesFrm(wordAt(result.m_code, i)));
}

// The counts of a run of the entries on one backend: the samples run, failed, and
// skipped (the backend gave no code), and the messages printed so far
struct Tally {
    Tally() : m_run(0), m_failed(0), m_skipped(0), m_printed(0) {}
    uint m_run;
    uint m_failed;
    uint m_skipped;
    uint m_printed;
};

void printFailure(Tally& tally, const char* name, const char* message)
{
    if (tally.m_printed < 8)
        printf("  %s: %s\n", name, message);
    tally.m_printed++;
}

// Run one entry on a backend: every sample against the interpreter (the
// unlegalized block, from the same inputs). A dynamic entry runs in the round to
// nearest even frm the RV64 backends enter with
void runEntry(const floatcases::FloatCaseTable& table, const floatcases::FloatCase& entry,
              loweringdiff::LoweringBackend& backend, Tally& tally)
{
    const ConvertRegisterMap registerMap;
    const ArchitectureDescriptionPtr guest = floatcases::FloatCaseTable::guestOf(entry);
    backend.setGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    floatcases::FloatCaseTable::buildBlock(entry, block);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                 0x80001000ULL + 4));
    SemanticLoweredBlock lowered;
    cString refusal;
    if (!loweringdiff::lowerPrepared(backend, guest, block, registerMap, lowered, refusal))
    {
        // Every entry of these parts is covered: a refusal is a failure
        cSArray<char> text = refusal.getASCIIstring();
        printFailure(tally, entry.m_name, text.getBuffer());
        tally.m_failed += entry.m_sampleCount;
        return;
    }
    for (uint s = 0; s < entry.m_sampleCount; s++)
    {
        const floatcases::FloatSample& sample = table.getSample(entry, s);
        loweringdiff::PreparedInput inputs[4];
        const uint count = floatcases::FloatCaseTable::getInputs(entry, sample, inputs);
        bool failed = false;
        cString failure;
        loweringdiff::PreparedStatus status = loweringdiff::PREPARED_PASSED;
        for (uint o = 0; (o < entry.m_outputCount) && !failed; o++)
        {
            const floatcases::FloatOutput& output = entry.m_outputs[o];
            status = loweringdiff::runPreparedCase(backend, lowered, registerMap, block,
                                                   guest, inputs, count, output.m_guest,
                                                   output.m_bits, failure);
            if (status == loweringdiff::PREPARED_NOT_RUN)
                break;
            failed = (status == loweringdiff::PREPARED_FAILED);
        }
        if (status == loweringdiff::PREPARED_NOT_RUN)
        {
            tally.m_skipped += entry.m_sampleCount - s;
            cSArray<char> text = failure.getASCIIstring();
            printFailure(tally, entry.m_name, text.getBuffer());
            return;
        }
        tally.m_run++;
        if (failed)
        {
            cSArray<char> text = failure.getASCIIstring();
            printFailure(tally, entry.m_name, text.getBuffer());
            tally.m_failed++;
        }
    }
}

// Run the entries of a part on a backend and report the counts; the native
// backend is skipped with its reason when the host can't run it
void runPart(const floatcases::FloatCaseTable& table, uint part, bool withRoundToOdd,
             loweringdiff::LoweringBackend& backend, const char* label, uint required)
{
    Tally tally;
    uint entries = 0;
    for (uint i = 0; i < table.getCount(); i++)
    {
        const floatcases::FloatCase& entry = table.getCase(i);
        if ((entry.m_part != part) || (entry.m_kind == floatcases::KIND_ARM64_UCVTF))
            continue;
        runEntry(table, entry, backend, tally);
        entries++;
    }
    if (withRoundToOdd)
    {
        // The f64 to f32 entry with the round to odd mode, on the same samples
        for (uint i = 0; i < table.getCount(); i++)
        {
            const floatcases::FloatCase& entry = table.getCase(i);
            if ((entry.m_part == floatcases::PART_CONVERT) &&
                (entry.m_kind == floatcases::KIND_FLOAT_CONVERT) &&
                (entry.m_sourceBits == 64) && (entry.m_bits == 32))
            {
                floatcases::FloatCase odd = entry;
                odd.m_rounding = SemanticOperation::ROUND_TO_ODD;
                odd.m_name = "float convert, round to odd";
                runEntry(table, odd, backend, tally);
                entries++;
                break;
            }
        }
    }
    printf("%s: %llu run, %llu failed, %llu skipped (%llu entries)\n", label,
           (unsigned long long)tally.m_run, (unsigned long long)tally.m_failed,
           (unsigned long long)tally.m_skipped, (unsigned long long)entries);
    TESTS_ASSERT(tally.m_failed == 0);
    TESTS_ASSERT(tally.m_run + tally.m_skipped > 0);
    TESTS_ASSERT(tally.m_run >= required);
}

} // namespace

class TestObjectTestRV64LoweringConvert : public cTestObject {
public:
    // The predicate of the group over the operations and the types
    void testPredicate()
    {
        const SemanticType f32 = floatOf(32);
        const SemanticType f64 = floatOf(64);
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i64 = SemanticType::integer(64);
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_ROUND, f32));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_ROUND, f64));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_CONVERT, f64));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_SIGNED_TO_FLOAT, f32));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_UNSIGNED_TO_FLOAT, f64));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_TO_SIGNED, i8));
        TESTS_ASSERT(rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_TO_UNSIGNED, i64));
        // Not claimed: a half precision float, a result of another width, an
        // operation of another group
        TESTS_ASSERT(!rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_ROUND,
            SemanticType::floating(SemanticType::FLOAT_HALF)));
        TESTS_ASSERT(!rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_TO_SIGNED, f32));
        TESTS_ASSERT(!rv64lowering::isSupportedConvert(SemanticOperation::OP_FLOAT_ADD, f64));
    }

    // The exact words of the widening, the narrowing (RMM), the integer to float
    // conversion of a byte (sign extended) and the round to odd narrowing
    void testWords()
    {
        char l[9][64];
        const char* lines[9];

        // f32 to f64 (dynamic, no rm field use): the value in temporary 0, the result in 2
        {
            snprintf(l[0], 64, "flw ft0, %d(s11)", slotOf(0));
            snprintf(l[1], 64, "fcvt.d.s ft3, ft0");
            snprintf(l[2], 64, "fsd ft3, %d(s11)", slotOf(2));
            lines[0] = l[0]; lines[1] = l[1]; lines[2] = l[2];
            expectWords(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT, floatOf(64),
                            SemanticOperand::temporary(2, floatOf(64)),
                            SemanticOperand::temporary(0, floatOf(32))),
                        lines, 3);
        }
        // f64 to f32, nearest away (the RMM field of fcvt.s.d)
        {
            SemanticInstruction narrow(SemanticOperation::OP_FLOAT_CONVERT, floatOf(32),
                            SemanticOperand::temporary(2, floatOf(32)),
                            SemanticOperand::temporary(0, floatOf(64)));
            narrow.setRoundingMode(SemanticOperation::ROUND_NEAREST_AWAY);
            snprintf(l[0], 64, "fld ft0, %d(s11)", slotOf(0));
            snprintf(l[1], 64, "fcvt.s.d ft3, ft0, rmm");
            snprintf(l[2], 64, "fsw ft3, %d(s11)", slotOf(2));
            lines[0] = l[0]; lines[1] = l[1]; lines[2] = l[2];
            expectWords(narrow, lines, 3);
        }
        // A signed byte to f32 (nearest even): the byte is loaded unsigned, then sign
        // extended to 64 bits and converted by fcvt.s.l
        {
            SemanticInstruction byteToFloat(SemanticOperation::OP_SIGNED_TO_FLOAT, floatOf(32),
                            SemanticOperand::temporary(2, floatOf(32)),
                            SemanticOperand::temporary(1, SemanticType::integer(8)));
            byteToFloat.setRoundingMode(SemanticOperation::ROUND_NEAREST_EVEN);
            snprintf(l[0], 64, "lbu a0, %d(s11)", slotOf(1));
            snprintf(l[1], 64, "slli a0, a0, 56");
            snprintf(l[2], 64, "srai a0, a0, 56");
            snprintf(l[3], 64, "fcvt.s.l ft3, a0, rne");
            snprintf(l[4], 64, "fsw ft3, %d(s11)", slotOf(2));
            lines[0] = l[0]; lines[1] = l[1]; lines[2] = l[2]; lines[3] = l[3]; lines[4] = l[4];
            expectWords(byteToFloat, lines, 5);
        }
        // f64 to f32, round to odd: the truncated value, the LSB set when inexact
        {
            SemanticInstruction odd(SemanticOperation::OP_FLOAT_CONVERT, floatOf(32),
                            SemanticOperand::temporary(2, floatOf(32)),
                            SemanticOperand::temporary(0, floatOf(64)));
            odd.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            snprintf(l[0], 64, "fld ft0, %d(s11)", slotOf(0));
            snprintf(l[1], 64, "csrrw zero, fflags, zero");
            snprintf(l[2], 64, "fcvt.s.d ft3, ft0, rtz");
            snprintf(l[3], 64, "csrrs t0, fflags, zero");
            snprintf(l[4], 64, "andi t0, t0, 1");
            snprintf(l[5], 64, "fmv.x.w t1, ft3");
            snprintf(l[6], 64, "or t1, t1, t0");
            snprintf(l[7], 64, "fmv.w.x ft3, t1");
            snprintf(l[8], 64, "fsw ft3, %d(s11)", slotOf(2));
            lines[0] = l[0]; lines[1] = l[1]; lines[2] = l[2]; lines[3] = l[3];
            lines[4] = l[4]; lines[5] = l[5]; lines[6] = l[6]; lines[7] = l[7];
            lines[8] = l[8];
            expectWords(odd, lines, 9);
        }
        // The round to an integral value: every word decodes and none writes frm
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction round(SemanticOperation::OP_FLOAT_ROUND, floatOf(64),
                            SemanticOperand::temporary(2, floatOf(64)),
                            SemanticOperand::temporary(0, floatOf(64)));
            round.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            block.append(round);
            const SemanticLoweredBlock result = lowerAll(block);
            TESTS_ASSERT(result.m_code.getSize() > 0);
            TESTS_ASSERT((result.m_code.getSize() % 4) == 0);
            for (uint i = 0; i < result.m_code.getSize() / 4; i++)
            {
                TESTS_ASSERT(decodes(wordAt(result.m_code, i)));
                TESTS_ASSERT(!writesFrm(wordAt(result.m_code, i)));
            }
        }
    }

    // The refusals: the round to odd has no instruction except the narrowing
    void testRefusals()
    {
        SemanticInstruction round(SemanticOperation::OP_FLOAT_ROUND, floatOf(64),
                        SemanticOperand::temporary(2, floatOf(64)),
                        SemanticOperand::temporary(0, floatOf(64)));
        round.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
        SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        block.append(round);
        cString message = refusalOf(block);
        cSArray<char> text = message.getASCIIstring();
        TESTS_ASSERT(strstr(text.getBuffer(), "round to odd") != NULL);

        // A widening in the round to odd mode has no instruction
        SemanticInstruction widen(SemanticOperation::OP_FLOAT_CONVERT, floatOf(64),
                        SemanticOperand::temporary(2, floatOf(64)),
                        SemanticOperand::temporary(0, floatOf(32)));
        widen.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
        SemanticBlock widenBlock = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        widenBlock.append(widen);
        cSArray<char> widenText = refusalOf(widenBlock).getASCIIstring();
        TESTS_ASSERT(strstr(widenText.getBuffer(), "round to odd") != NULL);
    }

    // The synthetic entries: the interpreter is the oracle, on each backend
    void testEntries()
    {
        const floatcases::FloatCaseTable table;

        RiscvFeatureSet hardware;
        hardware.add(RiscvFeatures::FEAT_ZBA);
        hardware.add(RiscvFeatures::FEAT_ZBB);

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(hardware);
        runPart(table, floatcases::PART_CONVERT, true, liftBack, "convert rv64 lift-back",
                kRequireConvertRows);
        runPart(table, floatcases::PART_ROUND, false, liftBack, "round rv64 lift-back",
                kRequireRoundRows);
        liftBack.setFeatures(RiscvFeatureSet());
        runPart(table, floatcases::PART_CONVERT, true, liftBack, "convert rv64-base lift-back",
                kRequireConvertRows);
        runPart(table, floatcases::PART_ROUND, false, liftBack, "round rv64-base lift-back",
                kRequireRoundRows);

        loweringdiff::RV64NativeBackend native;
        cString whyNot;
        if (!native.available(whyNot))
        {
            cSArray<char> text = whyNot.getASCIIstring();
            printf("SKIP: convert and round rv64 native: %s\n", text.getBuffer());
            return;
        }
        native.setFeatures(hardware);
        runPart(table, floatcases::PART_CONVERT, true, native, "convert rv64 native",
                kRequireConvertRows);
        runPart(table, floatcases::PART_ROUND, false, native, "round rv64 native",
                kRequireRoundRows);
        native.setFeatures(RiscvFeatureSet());
        runPart(table, floatcases::PART_CONVERT, true, native, "convert rv64-base native",
                kRequireConvertRows);
        runPart(table, floatcases::PART_ROUND, false, native, "round rv64-base native",
                kRequireRoundRows);
    }

    // Return the name of the module
    virtual void test()
    {
        testPredicate();
        testWords();
        testRefusals();
        testEntries();
    }
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringConvert g_globalTestRV64LoweringConvert;
