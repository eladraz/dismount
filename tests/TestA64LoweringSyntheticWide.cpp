/*
 * TestA64LoweringSyntheticWide.cpp
 *
 * The synthetic wide table (LoweringCasesWide.h), run through the A64 lowering.
 * Each entry is one block of the RV64 guest with 128 bit vector registers, legalized
 * for the A64 target and lowered, then run on two backends, each printing its own
 * line:
 *   - "wide a64 native": the lowered code runs on the host (arm64 Linux and Apple).
 *     Elsewhere the backend is unavailable and says why;
 *   - "wide a64 lift-back": the words are decoded and lifted by the A64 lifter and
 *     interpreted (every host). It is never counted as a native run.
 * The inputs of an entry are its trials (the registers x1-x31, v0-v31, the guest
 * memory), and the expected results are the interpreter's: the exit, the registers
 * (x and v), the memory, and a canary check of the state outside the registers,
 * the program counter, the exit slots and the temporaries. An entry counts once,
 * as passed or failed; each trial is compared.
 *
 * An entry the A64 lowering refuses (the legalizer's "not supported by the target",
 * or an "A64 lowering:" refusal) is skipped and counted per refusal reason; the
 * first rows of each reason are printed. Any other refusal is a failure.
 *
 * The known failures are the entries whose A64 result (or refusal) differs from the
 * interpreter's and which match a class of the list below (by a part of the entry's
 * name and of the failure message), with the finding the class shows. They are
 * counted and printed as "known failure", and the inputs of the first entry of each
 * class are printed. A listed entry that passes is a failure (the list must follow
 * the code), and a failure outside the list is a failure.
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
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "LoweringCasesWide.h"
#include "LoweringDifferential.h"

using namespace riscvdis;
using loweringdiff::RowMemory;
using loweringdiff::RunResult;
using loweringdiff::RUN_LABEL;
using widecases::WideCase;
using widecases::WideCaseTable;
using widecases::WideSample;

namespace {

// The entries the native run must pass on an arm64 host, and the entries the
// lift-back must pass on every host. Each lowering group that covers more of the
// table raises its constant to the new passed count, so a drop of the count fails.
// The lift-back count is the measured one (x86-64 Linux). The native count is not
// measured yet (no arm64 host here): it stays 0 until the arm64 run pins it
const uint kRequireNativeWideEntries = 0;
const uint kRequireLiftBackWideEntries = 1985;

// The skipped entries listed per refusal reason
const uint kListedSkipRows = 3;

// The guest state of the runs (the lowering contract: x28 is the state, x27 the
// memory base). The registers x0-x31 at 8 * n, the program counter at 0x100, the
// exit reason at 0x110, the temporaries from 0x200 (16 bytes each), the other
// registers at 0x1000 + 8 * id, the vector registers v0-v31 at 0x1800 (16 bytes
// each). The state is STATE_WORDS words, filled with a canary before each trial
const uint STATE_WORDS = 0x400;
const uint64 CANARY = 0xC0A1C0A1C0A1C0A1ULL;
const uint TEMP_BASE = 0x200;
const uint VECTOR_BASE = 0x1800;

class A64WideRegisterMap : public SemanticRegisterMap {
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
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return TEMP_BASE + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The guest memory of the interpreter: the window of a trial at the guest base
class A64WideMemory : public SemanticMemory {
public:
    A64WideMemory() { memset(m_bytes, 0, sizeof(m_bytes)); }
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

// The refusals that skip an entry: the legalizer's (the target has no lowering of
// the operation) and the A64 lowering's (an operation it has not covered yet)
bool isRefusalSkip(const cString& refusal)
{
    cSArray<char> text = refusal.getASCIIstring();
    const char* message = text.getBuffer();
    return (strstr(message, "not supported by the target") != NULL) ||
           (strncmp(message, "A64 lowering:", 13) == 0);
}

// The skips of one reason: the entries that skip
struct SkipReason {
    cString m_reason;
    uint m_entries;
};

// A known failure class: the entries whose name contains m_name, and whose failure
// message contains m_message, with the finding the class shows (the A64 lowering or
// legalizer, not the test: the comparison is the interpreter's)
struct KnownFailure {
    const char* m_name;
    const char* m_message;
    const char* m_finding;
};

// The known failures of the A64 target: the legalizer refuses the 7 bit registers of
// a concatenation (the 7 bit guest registers are not widened for the A64 target). A
// listed entry that passes is a failure of the test
const KnownFailure kKnownFailures[] = {
    { "concat [truncate i1, concat i8", "is not widened",
      "the legalizer refuses a 7 bit register of a concatenation" }
};
const uint kKnownFailureCount = sizeof(kKnownFailures) / sizeof(kKnownFailures[0]);

// The storage of the state of a run (alignedState() gives its 16 byte aligned part)
const uint STATE_BYTES = STATE_WORDS * 8;
uint64 gStateStorage[STATE_BYTES / 8 + 2];

uint8* alignedState()
{
    return (uint8*)(((size_t)gStateStorage + 15) & ~(size_t)15);
}

// The width in bits of each temporary of a block, by its index, from the types of the
// operands that define or use it (the legalizer adds temporaries, so the count and the
// widths come from the block that is lowered, not from the table entry)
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

// The known failure class of a failing entry (its name and message), or -1
int findKnown(const char* name, const char* message)
{
    for (uint i = 0; i < kKnownFailureCount; i++)
        if ((strstr(name, kKnownFailures[i].m_name) != NULL) &&
            (strstr(message, kKnownFailures[i].m_message) != NULL))
            return (int)i;
    return -1;
}

// Is the entry of a known failure class (whatever its result)
bool isKnownName(const char* name)
{
    for (uint i = 0; i < kKnownFailureCount; i++)
        if (strstr(name, kKnownFailures[i].m_name) != NULL)
            return true;
    return false;
}

// One run of the table on one backend: the entries, the failures, the skips
class WideRun {
public:
    WideRun(const char* label, loweringdiff::LoweringBackend& backend) :
        m_label(label), m_backend(backend), m_entries(0), m_passed(0), m_failed(0),
        m_known(0), m_skipped(0), m_trials(0)
    {
        for (uint i = 0; i < kKnownFailureCount; i++)
            m_classCount[i] = 0;
    }

    void runTable(const WideCaseTable& table);
    void report();

    uint getEntries() const { return m_entries; }
    uint getPassed() const { return m_passed; }
    uint getFailed() const { return m_failed; }
    uint getKnown() const { return m_known; }
    uint getSkipped() const { return m_skipped; }

private:
    void countSkip(const char* name, const cString& reason);
    bool runEntry(const WideCase& entry, const WideCaseTable& table,
                  const SemanticBlock& legalized, const SemanticLoweredBlock& lowered,
                  const SemanticRegisterMap& map, cString& failure, WideSample& failing,
                  bool& ran);
    void reportFailure(const char* name, const char* message);
    void recordKnown(int known, const char* name, const char* message,
                     const WideSample* failing);

    const char* m_label;
    loweringdiff::LoweringBackend& m_backend;
    // The entries (passed, failed, known failures, skipped), and the trials compared
    uint m_entries;
    uint m_passed;
    uint m_failed;
    uint m_known;
    uint m_skipped;
    uint m_trials;
    // The known failures of each class (the inputs of its first entry are printed)
    uint m_classCount[kKnownFailureCount];
    cList<SkipReason> m_reasons;
};

void WideRun::countSkip(const char* name, const cString& reason)
{
    m_skipped++;
    uint entries = 0;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        if ((*r).m_reason == reason)
        {
            (*r).m_entries++;
            entries = (*r).m_entries;
        }
    }
    if (entries == 0)
    {
        SkipReason first;
        first.m_reason = reason;
        first.m_entries = 1;
        m_reasons.append(first);
        entries = 1;
    }
    if (entries <= kListedSkipRows)
    {
        cSArray<char> text = reason.getASCIIstring();
        cout << m_label << " skip: " << name << ": " << text.getBuffer() << endl;
    }
}

void WideRun::reportFailure(const char* name, const char* message)
{
    cout << "TestA64LoweringSyntheticWide: " << m_label << " " << name << ": " << message
         << endl;
}

// The inputs of a trial, printed for a failure: x1-x31 and v0-v31 (low, high)
void printInputs(const char* label, const char* name, const WideSample& sample)
{
    char line[4096];
    uint used = (uint)snprintf(line, sizeof(line), "%s %s: inputs", label, name);
    for (uint i = 1; i < 32; i++)
        used += (uint)snprintf(line + used, sizeof(line) - used, " x%llu=0x%llx",
                               (unsigned long long)i,
                               (unsigned long long)sample.m_x[i]);
    for (uint v = 0; v < 32; v++)
        used += (uint)snprintf(line + used, sizeof(line) - used, " v%llu=0x%llx:0x%llx",
                               (unsigned long long)v,
                               (unsigned long long)sample.m_vector[v][0],
                               (unsigned long long)sample.m_vector[v][1]);
    cout << line << endl;
}

// The entries of a trial run: the trials of the entry on the lowered code against the
// interpreter. Return false with the first difference in 'failure' (and the trial's
// inputs in 'failing'). 'ran' is false when the backend gave no code to run
bool WideRun::runEntry(const WideCase& entry, const WideCaseTable& table,
                       const SemanticBlock& legalized, const SemanticLoweredBlock& lowered,
                       const SemanticRegisterMap& map, cString& failure, WideSample& failing,
                       bool& ran)
{
    // The canary rule of the temporaries of the block that was lowered
    const cArray<uint> widths = temporaryWidths(legalized);
    static uint8 window[widecases::MEMORY_SIZE];
    static A64WideMemory interpreted;
    const ArchitectureDescriptionPtr guest = widecases::guestArchitecture();
    const uint temps = legalized.getTemporariesCount();
    ran = true;
    uint compared = 0;
    for (uint trial = 0; trial < widecases::TRIALS; trial++)
    {
        WideSample sample;
        table.makeSample(entry, trial, sample);
        // The state: the canary, then the inputs of the registers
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
        widecases::WideCaseTable::fillMemory(sample, window, widecases::MEMORY_SIZE);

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
        }
        else if ((result.m_kind != RUN_LABEL) ||
                 (result.m_address != interpreter.getNextAddress()))
        {
            snprintf(text, sizeof(text), "the exit (kind %d, address 0x%llx) differs from "
                     "the interpreter (next 0x%llx)", (int)result.m_kind,
                     (unsigned long long)result.m_address,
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
                snprintf(text, sizeof(text), "x%llu differs (lowered 0x%llx, interpreter "
                         "0x%llx)", (unsigned long long)i, (unsigned long long)actual,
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
                snprintf(text, sizeof(text), "v%llu differs (lowered 0x%llx:0x%llx, "
                         "interpreter 0x%llx:0x%llx)", (unsigned long long)v,
                         (unsigned long long)words[offset],
                         (unsigned long long)words[offset + 1],
                         (unsigned long long)expected.getWord(0),
                         (unsigned long long)expected.getWord(1));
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
        // temporaries of 16 bytes or less keep their high qword)
        for (uint w = 0; !failed && (w < STATE_WORDS); w++)
        {
            const uint offset = w * 8;
            if ((offset < 0x100) || (offset == 0x100) || (offset == 0x110))
                continue;
            if ((offset >= VECTOR_BASE) && (offset < VECTOR_BASE + 32 * 16))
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
                snprintf(text, sizeof(text), "a stray write at state offset 0x%x (value "
                         "0x%llx, the block has %u temporaries)", (unsigned)offset,
                         (unsigned long long)words[w], (unsigned)temps);
                failure = cString(text);
                failed = true;
            }
        }
        if (failed)
        {
            failing = sample;
            return false;
        }
        compared++;
    }
    m_trials += compared;
    if (compared != widecases::TRIALS)
    {
        char text[128];
        snprintf(text, sizeof(text), "%llu of %llu trials compared", (unsigned long long)compared,
                 (unsigned long long)widecases::TRIALS);
        failure = cString(text);
        return false;
    }
    return true;
}

// A known failure: counted and printed; the inputs of the first entry of its class
void WideRun::recordKnown(int known, const char* name, const char* message,
                          const WideSample* failing)
{
    cout << m_label << " known failure: " << name << ": " << message << " ("
         << kKnownFailures[known].m_finding << ")" << endl;
    if ((m_classCount[known] == 0) && (failing != NULL))
        printInputs(m_label, name, *failing);
    m_classCount[known]++;
    m_known++;
}

void WideRun::runTable(const WideCaseTable& table)
{
    const ArchitectureDescriptionPtr guest = widecases::guestArchitecture();
    m_backend.setModuleRelative(false);
    m_backend.setGuest(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    A64WideRegisterMap registerMap;
    const cList<WideCase>& cases = table.getCases();
    for (cList<WideCase>::iterator c = cases.begin(); c != cases.end(); c++)
    {
        const WideCase& entry = *c;
        m_entries++;
        cSArray<char> nameText = entry.m_name.getASCIIstring();
        const char* name = nameText.getBuffer();
        // The block as the backend lowers it: legalized for its target (the legalizer
        // may add temporaries), then lowered. The same steps as lowerPrepared()
        SemanticBlock legalized(entry.m_block);
        SemanticLoweredBlock lowered;
        cString refusal;
        bool isLowered = false;
        try
        {
            SemanticLegalizer legalizer(guest, m_backend.target());
            legalizer.legalize(legalized);
            isLowered = m_backend.lower(legalized, registerMap, lowered, refusal);
        } catch (cException& exception)
        {
            refusal = cString(exception.getMessage());
        }
        if (!isLowered)
        {
            if (isRefusalSkip(refusal))
            {
                countSkip(name, refusal);
                continue;
            }
            cSArray<char> text = refusal.getASCIIstring();
            const int known = findKnown(name, text.getBuffer());
            if (known < 0)
            {
                reportFailure(name, text.getBuffer());
                m_failed++;
            } else
                recordKnown(known, name, text.getBuffer(), NULL);
            continue;
        }
        cString failure;
        WideSample failing;
        bool ran = false;
        const bool passed = runEntry(entry, table, legalized, lowered, registerMap, failure,
                                     failing, ran);
        if (!ran)
        {
            countSkip(name, cString("no executable memory (the host won't map it)"));
            continue;
        }
        cSArray<char> text = failure.getASCIIstring();
        if (passed && isKnownName(name))
        {
            // A listed entry that passes: the list must follow the code
            reportFailure(name, "a known failure passes: remove it from the list");
            m_failed++;
        } else if (passed)
            m_passed++;
        else
        {
            const int known = findKnown(name, text.getBuffer());
            if (known < 0)
            {
                reportFailure(name, text.getBuffer());
                printInputs(m_label, name, failing);
                m_failed++;
            } else
                recordKnown(known, name, text.getBuffer(), &failing);
        }
    }
}

void WideRun::report()
{
    cout << m_label << ": " << m_entries << " entries, " << m_passed << " passed, "
         << m_failed << " failed, " << m_known << " known failure, " << m_skipped
         << " skipped" << endl;
    cout << m_label << " trials compared: " << m_trials << endl;
    for (uint i = 0; i < kKnownFailureCount; i++)
        if (m_classCount[i] != 0)
            cout << m_label << " known failure class (" << m_classCount[i] << " entries): "
                 << kKnownFailures[i].m_finding << endl;
    for (cList<SkipReason>::iterator r = m_reasons.begin(); r != m_reasons.end(); r++)
    {
        cSArray<char> text = (*r).m_reason.getASCIIstring();
        cout << m_label << " skip reason (" << (*r).m_entries << " entries): "
             << text.getBuffer() << endl;
    }
}

// Run the table on one backend. An unavailable backend prints its reason and runs
// nothing. The run asserts that no entry failed outside the known failures, and that
// at least requiredPassed entries passed
void runOn(const WideCaseTable& table, loweringdiff::LoweringBackend& backend,
           const char* label, uint requiredPassed)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        cout << label << ": 0 entries, 0 passed, 0 failed, 0 known failure, 0 skipped ("
             << text.getBuffer() << ")" << endl;
        return;
    }
    WideRun run(label, backend);
    run.runTable(table);
    run.report();
    // Every entry of the table is run (passed, failed or known) or skipped with its reason
    TESTS_ASSERT(run.getEntries() == table.getCount());
    TESTS_ASSERT(run.getPassed() + run.getFailed() + run.getKnown() + run.getSkipped() ==
                 table.getCount());
    TESTS_ASSERT(run.getFailed() == 0);
    TESTS_ASSERT(run.getPassed() >= requiredPassed);
}

} // namespace

// Instance test object
class TestObjectTestA64LoweringSyntheticWide : public cTestObject {
public:
    virtual void test()
    {
        WideCaseTable table;
        loweringdiff::A64NativeBackend native;
        runOn(table, native, "wide a64 native", kRequireNativeWideEntries);
        loweringdiff::A64LiftBackBackend liftBack;
        runOn(table, liftBack, "wide a64 lift-back", kRequireLiftBackWideEntries);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestA64LoweringSyntheticWide g_globalTestA64LoweringSyntheticWide;
