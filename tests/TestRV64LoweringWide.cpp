/*
 * TestRV64LoweringWide.cpp
 *
 * Tests of the 128 bit integer values and the bit casts of the RV64 lowering
 * (RV64LoweringWide.cpp):
 *
 *   - the exact words of a 128 bit move, a zero extension to 128 bits, and a
 *     bit cast of 32 bits, written as text and assembled by RiscvAssemblerStream
 *     (the oracle);
 *   - the synthetic wide table (LoweringCasesWide.h): every entry is one block
 *     of the guest with 128 bit vector registers, legalized for the RV64 target
 *     and lowered, then run on the native backend (riscv64 Linux only) and on
 *     the lift-back backend (every host), for the Zba and Zbb set and for the
 *     base set. The results of each trial are compared with the interpreter:
 *     the exit, the x and v registers, the memory, and a canary check of the
 *     state outside the slots of the block. An entry the lowering does not
 *     cover yet (the legalizer's "not supported by the target", or the "is not
 *     implemented" refusal of a group) is skipped and counted per reason. The
 *     vector lane operations are the lanes group's, so they are skipped here.
 *
 * The state is s11 (x27) and the memory base s10 (x26): the guest registers x at
 * 8 * n, the program counter at 0x100, the exit reason at 0x110, the temporaries
 * from 0x200 (16 bytes each), the vector registers v0-v31 at 0x1800 (16 bytes
 * each), and the other registers at 0x1000 + 8 * id. The state is filled with a
 * canary before each trial.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringCasesWide.h"
#include "LoweringBackendRv64.h"
#include "LoweringDifferential.h"

using namespace riscvdis;
using loweringdiff::RowMemory;
using loweringdiff::RunResult;
using loweringdiff::RUN_LABEL;
using widecases::WideCase;
using widecases::WideCaseTable;
using widecases::WideSample;

namespace {

// The entries the native run must pass on a riscv64 host, and the entries the
// lift-back must pass on every host. Each lowering group that covers more of the
// table raises its constant to the new passed count, so a drop of the count fails
const uint kRequireNativeWideEntries = 1991;
const uint kRequireLiftBackWideEntries = 1991;

// The state of a run (see the file comment)
const uint STATE_WORDS = 0x400;
const uint64 CANARY = 0xC0A1C0A1C0A1C0A1ULL;
const uint TEMP_BASE = 0x200;
const uint VECTOR_BASE = 0x1800;

class RV64WideRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_V0) && (guestRegister <= RISCV_REG_V31))
            return VECTOR_BASE + (guestRegister - RISCV_REG_V0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return 27; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return TEMP_BASE + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return 26; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The guest memory of the interpreter: the window of a trial at the guest base
class WideMemory : public SemanticMemory {
public:
    WideMemory() { memset(m_bytes, 0, sizeof(m_bytes)); }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address < widecases::GUEST_BASE) ||
            (address + size > widecases::GUEST_BASE + widecases::MEMORY_SIZE))
            return false;
        memcpy(buffer, &m_bytes[address - widecases::GUEST_BASE], size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address < widecases::GUEST_BASE) ||
            (address + size > widecases::GUEST_BASE + widecases::MEMORY_SIZE))
            return false;
        memcpy(&m_bytes[address - widecases::GUEST_BASE], buffer, size);
        return true;
    }
    uint8 m_bytes[widecases::MEMORY_SIZE];
};

// The RV64 base features, and the set with Zba and Zbb added
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

RiscvFeatureSet zbbFeatures()
{
    RiscvFeatureSet features = baseFeatures();
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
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

// Append an instruction at guest 0x1000 (the lowering reports the address of a refusal)
void append(SemanticBlock& block, const SemanticInstruction& instruction)
{
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
}

// The group, one instruction at a time (the entry point of the lowering): the
// fall through of the block is not written, only the instruction
class WideBlock : public RV64BlockLowering {
public:
    WideBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
              SemanticLoweredBlock& result, const RiscvFeatureSet& features) :
        RV64BlockLowering(block, map, result, features, false,
                          cString("dismount_module_base"))
    {
    }

    void lowerFirst(const SemanticBlock& block)
    {
        lowerOperation(*block.getInstructions().begin());
        finishBlock();
    }
};

// Lower the one instruction of a block with the base set
void lowerBlock(const SemanticBlock& block, SemanticLoweredBlock& result)
{
    RV64WideRegisterMap map;
    WideBlock lowering(block, map, result, baseFeatures());
    lowering.lowerFirst(block);
}

// The exact words of the group: a 128 bit move, a zero extension of 8 bits to 128
// bits, a bit cast of 32 bits, a concatenation of two bytes, and the AND of two 64
// bit vectors. The temporaries are at 0x200, 0x210 and 0x220, so the displacements
// from s11 (whose bias is 2048) are -1536, -1520 and -1504
void testExactWords()
{
    const SemanticType i128 = SemanticType::integer(128);
    const SemanticType i16 = SemanticType::integer(16);
    const SemanticType i8 = SemanticType::integer(8);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType v8x8 = SemanticType::vector(SemanticType::integer(8), 8);
    {
        const char* lines[] = { "ld t0, -1536(s11)", "sd t0, -1520(s11)",
                                "ld t0, -1528(s11)", "sd t0, -1512(s11)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand src = block.newTemporary(i128);
        SemanticOperand dst = block.newTemporary(i128);
        append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i128, dst, src));
        SemanticLoweredBlock result;
        lowerBlock(block, result);
        TESTS_ASSERT(sameAsText(result, lines, 4));
    }
    {
        const char* lines[] = { "lbu t0, -1536(s11)", "sd t0, -1520(s11)",
                                "sd zero, -1512(s11)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand src = block.newTemporary(i8);
        SemanticOperand dst = block.newTemporary(i128);
        append(block, SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, i128, dst, src));
        SemanticLoweredBlock result;
        lowerBlock(block, result);
        TESTS_ASSERT(sameAsText(result, lines, 3));
    }
    {
        const char* lines[] = { "lwu t0, -1536(s11)", "sw t0, -1520(s11)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand src = block.newTemporary(i32);
        SemanticOperand dst = block.newTemporary(i32);
        append(block, SemanticInstruction(SemanticOperation::OP_BITCAST, i32, dst, src));
        SemanticLoweredBlock result;
        lowerBlock(block, result);
        TESTS_ASSERT(sameAsText(result, lines, 2));
    }
    {
        const char* lines[] = { "lbu t0, -1536(s11)", "lbu t1, -1520(s11)",
                                "slli t1, t1, 8", "or t0, t0, t1", "sh t0, -1504(s11)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand low = block.newTemporary(i8);
        SemanticOperand high = block.newTemporary(i8);
        SemanticOperand dst = block.newTemporary(i16);
        append(block, SemanticInstruction(SemanticOperation::OP_CONCAT, i16, dst, low, high));
        SemanticLoweredBlock result;
        lowerBlock(block, result);
        TESTS_ASSERT(sameAsText(result, lines, 5));
    }
    {
        const char* lines[] = { "ld t0, -1536(s11)", "ld t1, -1520(s11)", "and t0, t0, t1",
                                "sd t0, -1504(s11)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand a = block.newTemporary(v8x8);
        SemanticOperand b = block.newTemporary(v8x8);
        SemanticOperand dst = block.newTemporary(v8x8);
        append(block, SemanticInstruction(SemanticOperation::OP_AND, v8x8, dst, a, b));
        SemanticLoweredBlock result;
        lowerBlock(block, result);
        TESTS_ASSERT(sameAsText(result, lines, 4));
    }
}

// The entries of the table on one backend: passed, failed, skipped, and the trials
class WideRun {
public:
    WideRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_entries(0), m_passed(0), m_failed(0),
        m_skipped(0), m_trials(0) {}

    void runTable(const WideCaseTable& table);
    void report();

    uint getEntries() const { return m_entries; }
    uint getPassed() const { return m_passed; }
    uint getFailed() const { return m_failed; }
    uint getSkipped() const { return m_skipped; }

private:
    void countSkip(const cString& reason);
    bool runEntry(const WideCase& entry, const WideCaseTable& table,
                  const SemanticBlock& legalized, const SemanticLoweredBlock& lowered,
                  cString& failure, bool& ran);

    const char* m_label;
    loweringdiff::LoweringBackend& m_backend;
    uint m_entries;
    uint m_passed;
    uint m_failed;
    uint m_skipped;
    uint m_trials;
    cList<cString> m_reasons;
};

// A refusal that skips an entry: the legalizer has no rule for the operation, or
// a group of the RV64 lowering does not cover the operation or the form
bool isRefusalSkip(const cString& refusal)
{
    cSArray<char> text = refusal.getASCIIstring();
    const char* message = text.getBuffer();
    return (strstr(message, "not supported by the target") != NULL) ||
           ((strncmp(message, "RV64 lowering: operation ", 25) == 0) &&
            (strstr(message, "is not implemented") != NULL));
}

void WideRun::countSkip(const cString& reason)
{
    m_skipped++;
    for (cList<cString>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
        if (*r == reason)
            return;
    m_reasons.append(reason);
}

// The state of a run: the canary, the inputs of the registers and the memory
uint64 gStateStorage[STATE_WORDS + 2];

uint8* alignedState()
{
    return (uint8*)(((size_t)gStateStorage + 15) & ~(size_t)15);
}

// The width in bits of each temporary of a block, from the operands that use it
cArray<uint> temporaryWidths(const SemanticBlock& block)
{
    cArray<uint> widths(block.getTemporariesCount());
    for (uint t = 0; t < widths.getSize(); t++)
        widths[t] = 0;
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        SemanticOperand operands[1 + SemanticInstruction::MAX_SOURCES];
        operands[0] = (*i).getDestination();
        for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
            operands[1 + s] = (*i).getSource(s);
        for (uint o = 0; o < 1 + SemanticInstruction::MAX_SOURCES; o++)
        {
            if ((operands[o].getKind() != SemanticOperand::KIND_TEMPORARY) ||
                (operands[o].getIndex() >= widths.getSize()))
                continue;
            if (widths[operands[o].getIndex()] == 0)
                widths[operands[o].getIndex()] = operands[o].getType().getTotalBits();
        }
    }
    return widths;
}

bool WideRun::runEntry(const WideCase& entry, const WideCaseTable& table,
                       const SemanticBlock& legalized, const SemanticLoweredBlock& lowered,
                       cString& failure, bool& ran)
{
    const cArray<uint> widths = temporaryWidths(legalized);
    static uint8 window[widecases::MEMORY_SIZE];
    static WideMemory interpreted;
    const ArchitectureDescriptionPtr guest = widecases::guestArchitecture();
    const uint temps = legalized.getTemporariesCount();
    RV64WideRegisterMap map;
    ran = true;
    uint compared = 0;
    for (uint trial = 0; trial < widecases::TRIALS; trial++)
    {
        WideSample sample;
        table.makeSample(entry, trial, sample);
        uint8* state = alignedState();
        uint64* words = (uint64*)state;
        for (uint i = 0; i < STATE_WORDS; i++)
            words[i] = CANARY;
        words[map.getStateOffset(RISCV_REG_X0) / 8] = 0;
        for (uint i = 1; i < 32; i++)
            words[map.getStateOffset(RISCV_REG_X0 + i) / 8] = sample.m_x[i];
        for (uint v = 0; v < 32; v++)
        {
            const uint offset = map.getStateOffset(RISCV_REG_V0 + v) / 8;
            words[offset] = sample.m_vector[v][0];
            words[offset + 1] = sample.m_vector[v][1];
        }
        static uint8 image[widecases::MEMORY_SIZE];
        WideCaseTable::fillMemory(sample, image, widecases::MEMORY_SIZE);
        memcpy(window, image, widecases::MEMORY_SIZE);

        // The oracle: the unlegalized block, interpreted from the same inputs
        memcpy(interpreted.m_bytes, window, widecases::MEMORY_SIZE);
        SemanticInterpreter interpreter(guest, interpreted);
        for (uint i = 1; i < 32; i++)
            interpreter.setRegister(RISCV_REG_X0 + i, SemanticValue(sample.m_x[i]));
        for (uint v = 0; v < 32; v++)
        {
            SemanticValue value;
            value.setWord(0, sample.m_vector[v][0]);
            value.setWord(1, sample.m_vector[v][1]);
            interpreter.setRegister(RISCV_REG_V0 + v, value);
        }
        SemanticBlock oracle = entry.m_block;
        const SemanticInterpreter::ExitReason reason = interpreter.run(oracle);
        if ((reason == SemanticInterpreter::EXIT_MEMORY_FAULT) ||
            (reason == SemanticInterpreter::EXIT_UNDEFINED))
            continue;

        RowMemory memory(window, widecases::MEMORY_SIZE, widecases::GUEST_BASE, 0);
        const RunResult result = m_backend.run(lowered, state, memory);
        if (!result.m_ran)
        {
            ran = false;
            return true;
        }
        char text[256];
        bool failed = false;
        if (result.m_error != NULL)
        {
            failure = cString(result.m_error);
            failed = true;
        } else if ((result.m_kind != RUN_LABEL) ||
                   (result.m_address != interpreter.getNextAddress()))
        {
            snprintf(text, sizeof(text), "the exit differs from the interpreter (next 0x%llx)",
                     (unsigned long long)interpreter.getNextAddress());
            failure = cString(text);
            failed = true;
        }
        for (uint i = 1; i < 32 && !failed; i++)
        {
            const uint64 actual = words[map.getStateOffset(RISCV_REG_X0 + i) / 8];
            const uint64 expected = interpreter.getRegister(RISCV_REG_X0 + i).getWord(0);
            if (actual != expected)
            {
                snprintf(text, sizeof(text), "x%llu differs (lowered 0x%llx, interpreter 0x%llx)",
                         (unsigned long long)i, (unsigned long long)actual,
                         (unsigned long long)expected);
                failure = cString(text);
                failed = true;
            }
        }
        for (uint v = 0; v < 32 && !failed; v++)
        {
            const uint offset = map.getStateOffset(RISCV_REG_V0 + v) / 8;
            const SemanticValue expected = interpreter.getRegister(RISCV_REG_V0 + v);
            if ((words[offset] != expected.getWord(0)) ||
                (words[offset + 1] != expected.getWord(1)))
            {
                snprintf(text, sizeof(text), "v%llu differs", (unsigned long long)v);
                failure = cString(text);
                failed = true;
            }
        }
        if (!failed && (memcmp(window, interpreted.m_bytes, widecases::MEMORY_SIZE) != 0))
        {
            failure = cString("the memory differs");
            failed = true;
        }
        // The canary: a stray write outside the slots of the block is a failure (the
        // high qword of a temporary of 64 bits or less is not written)
        for (uint w = 0; !failed && (w < STATE_WORDS); w++)
        {
            const uint offset = w * 8;
            // The guest registers x, the program counter and the exit reason are written
            // by the block, and so are the vector registers
            if ((offset < 0x100) || (offset == 0x100) || (offset == 0x110) ||
                ((offset >= VECTOR_BASE) && (offset < VECTOR_BASE + 32 * 16)))
                continue;
            bool mustBeCanary = true;
            if ((offset >= TEMP_BASE) && (offset < TEMP_BASE + 16 * temps))
            {
                const uint index = (offset - TEMP_BASE) / 16;
                const bool isHigh = ((offset - TEMP_BASE) % 16) == 8;
                const uint bits = widths[index];
                mustBeCanary = isHigh && (bits != 0) && (bits <= 64);
            }
            if (mustBeCanary && (words[w] != CANARY))
            {
                snprintf(text, sizeof(text), "a stray write at state offset 0x%x (value 0x%llx)",
                         (unsigned)offset, (unsigned long long)words[w]);
                failure = cString(text);
                failed = true;
            }
        }
        if (failed)
            return false;
        compared++;
    }
    m_trials += compared;
    if (compared != widecases::TRIALS)
    {
        failure = cString("fewer trials compared than the table has");
        return false;
    }
    return true;
}

void WideRun::runTable(const WideCaseTable& table)
{
    const ArchitectureDescriptionPtr guest = widecases::guestArchitecture();
    m_backend.setModuleRelative(false);
    m_backend.setGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const cList<WideCase>& cases = table.getCases();
    for (cList<WideCase>::iterator c = cases.begin(); c != cases.end(); c++)
    {
        const WideCase& entry = *c;
        m_entries++;
        cSArray<char> nameText = entry.m_name.getASCIIstring();
        const char* name = nameText.getBuffer();
        // The block as the backend lowers it: legalized for its target, then lowered
        SemanticBlock legalized(entry.m_block);
        SemanticLoweredBlock lowered;
        cString refusal;
        bool isLowered = false;
        try
        {
            SemanticLegalizer legalizer(guest, m_backend.target());
            legalizer.legalize(legalized);
            RV64WideRegisterMap map;
            isLowered = m_backend.lower(legalized, map, lowered, refusal);
        } catch (cException& exception)
        {
            refusal = cString(exception.getMessage());
        }
        if (!isLowered)
        {
            if (isRefusalSkip(refusal))
            {
                countSkip(refusal);
                continue;
            }
            cSArray<char> text = refusal.getASCIIstring();
            cout << "TestRV64LoweringWide: " << m_label << " " << name << ": " << text.getBuffer()
                 << endl;
            m_failed++;
            continue;
        }
        cString failure;
        bool ran = false;
        const bool passed = runEntry(entry, table, legalized, lowered, failure, ran);
        if (!ran)
        {
            countSkip(cString("no executable memory (the host won't map it)"));
            continue;
        }
        if (passed)
        {
            m_passed++;
        } else
        {
            cSArray<char> text = failure.getASCIIstring();
            cout << "TestRV64LoweringWide: " << m_label << " " << name << ": " << text.getBuffer()
                 << endl;
            m_failed++;
        }
    }

}

void WideRun::report()
{
    cout << m_label << ": " << m_entries << " entries, " << m_passed << " passed, "
         << m_failed << " failed, " << m_skipped << " skipped" << endl;
    cout << m_label << " trials compared: " << m_trials << endl;
    for (cList<cString>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        cSArray<char> text = (*r).getASCIIstring();
        cout << m_label << " skip reason: " << text.getBuffer() << endl;
    }
}

// Run the table on one backend. An unavailable backend prints its reason and runs
// nothing. The run asserts that no entry failed and that at least requiredPassed
// entries passed
void runOn(const WideCaseTable& table, loweringdiff::LoweringBackend& backend,
           const char* label, uint requiredPassed)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 entries, 0 passed, 0 failed, 0 skipped (" << text.getBuffer()
             << ")" << endl;
        return;
    }
    WideRun run(label, backend);
    run.runTable(table);
    run.report();
    TESTS_ASSERT(run.getEntries() == table.getCount());
    TESTS_ASSERT(run.getPassed() + run.getFailed() + run.getSkipped() == table.getCount());
    TESTS_ASSERT(run.getFailed() == 0);
    TESTS_ASSERT(run.getPassed() >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestRV64LoweringWide : public cTestObject {
public:
    virtual void test()
    {
        testExactWords();

        WideCaseTable table;
        const RiscvFeatureSet base = baseFeatures();
        const RiscvFeatureSet full = zbbFeatures();

        loweringdiff::RV64NativeBackend nativeBase;
        nativeBase.setFeatures(base);
        runOn(table, nativeBase, "wide rv64-base native", kRequireNativeWideEntries);
        loweringdiff::RV64NativeBackend nativeFull;
        nativeFull.setFeatures(full);
        runOn(table, nativeFull, "wide rv64 native", kRequireNativeWideEntries);

        loweringdiff::RV64LiftBackBackend liftBackBase;
        liftBackBase.setFeatures(base);
        runOn(table, liftBackBase, "wide rv64-base lift-back", kRequireLiftBackWideEntries);
        loweringdiff::RV64LiftBackBackend liftBackFull;
        liftBackFull.setFeatures(full);
        runOn(table, liftBackFull, "wide rv64 lift-back", kRequireLiftBackWideEntries);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringWide g_globalTestRV64LoweringWide;
