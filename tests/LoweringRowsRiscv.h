/*
 * LoweringRowsRiscv.h
 *
 * The RISC-V rows of the differential tests of the lowerings: the rows of the
 * RV64GC guest's mnemonic set (tests/riscv/RiscvSemanticRows64.inc, with the
 * call, atomic, fused and module rows), and their row source (the guest side of
 * a suite). Shared by the AMD64 suite (TestSemanticLoweringRiscv.cpp) and the
 * A64 suite (TestA64LoweringRiscv.cpp), so each set of rows is compiled once.
 * The row source is the RowSource of the rows: the guest state (RV64GC), the
 * setup and the inputs of each row, the exit it takes and the NaN rule. Its
 * register map is the RiscvStateLayout of the AMD64 suite. The A64 suite
 * derives from the class and overrides the register map (RiscvA64StateLayout)
 * and the refusals (a row the lowering refuses is skipped with its reason). The
 * rows are run by the driver of LoweringDifferential.h. The atomic rows of the
 * AMD64 suite (the lr/sc sequences and the stress) are in
 * TestSemanticLoweringRiscv.cpp only.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGROWSRISCV_H
#define __TBA_DISMOUNT_TESTS_LOWERINGROWSRISCV_H

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/os/thread.h"
#include "xStl/stream/ioStream.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "LoweringDifferential.h"

namespace loweringdiff {
namespace riscvrows {

using namespace riscvdis;

// The mnemonics of the rows (defined in LoweringRowsRiscv.cpp), 99 in all
extern const char* const MNEMONICS[];
extern const uint MNEMONIC_COUNT;

// The mnemonics of the RV64I base instructions (defined in LoweringRowsRiscv.cpp).
// They are the set of the AMD64 suite's RV64I rows (gRv64iMnemonics in
// TestSemanticLowering.cpp), which the census MNEMONICS doesn't cover in full
extern const char* const RV64I_MNEMONICS[];
extern const uint RV64I_MNEMONIC_COUNT;

using loweringdiff::CASES_PER_ROW;
using loweringdiff::STATE_BUFFER_SIZE;
using loweringdiff::STATE_CLEAR_SIZE;

// The module mode runs every row at these bases (the first one is 0, where the
// module code is the absolute code). They are page aligned
const uint64 MODULE_BASES[] = { 0, 0x70000000000ULL, 0x7F1234500000ULL };

// The guest memory window of the rows, and the base the memory rows use
// The guest memory window of the rows, and the base the memory rows use
const uint64 WINDOW_BASE = 0x80100000ULL;
const uint WINDOW_SIZE = 0x4000;
const uint64 WINDOW_DEFAULT_BASE = WINDOW_BASE + 0x2000;

// The guest address of the rows
const uint64 ROW_ADDRESS = 0x80001000ULL;

// The values the random inputs take one time in four
const uint64 EDGE_VALUES[] = {
    0, 1, 2, 3, ~(uint64)0, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL,
    0x80000000ULL, 0x7FFFFFFFULL, 0xFFFFFFFFULL, 0x100000000ULL,
    0xFFFFFFFF80000000ULL, 0x7FF8000000000000ULL, 0xFFF0000000000000ULL,
    0x7FF0000000000001ULL, 0x3FF0000000000000ULL, 0x7FC00000ULL,
    0x7F800000ULL, 0xFF800000ULL, 0x3F800000ULL, 0xFFFFFFFFFFFF8000ULL,
    0x7FFFFFFFFFFFFFFEULL, 0xFFFFFFFF7FC00000ULL, 0xFFFFFFFFFF800000ULL
};
const uint EDGE_COUNT = sizeof(EDGE_VALUES) / sizeof(EDGE_VALUES[0]);

enum { REG_T0 = 5, REG_T1 = 6, REG_T2 = 7, REG_A0 = 10, REG_A1 = 11,
       REG_A2 = 12, REG_A3 = 13 };

struct RowSetup
{
    bool m_hasX[32];
    uint64 m_x[32];
    bool m_hasF[32];
    uint64 m_f[32];
    bool m_hasMem[WINDOW_SIZE];
    uint8 m_mem[WINDOW_SIZE];
    // A setup memory byte is outside the guest memory window
    bool m_memOutside;
    // The setup has a key of the CFI guest (ssp, elp, cfi)
    bool m_cfi;
    // The name of a key the parser doesn't know ("" when all are known)
    const char* m_unknown;
};

enum RowExit { EXIT_LABEL, EXIT_INDIRECT_BRANCH, EXIT_INDIRECT_CALL, EXIT_INDIRECT_RETURN };

struct RowWords
{
    uint32 m_words[4];
    uint m_sizes[4];
    uint m_count;
    uint m_total;
};

// The variants of a row: the row as it is, the row with rm = 0 in place of the
// dynamic rm (7), and a row of the module suite's module rows
const uint VARIANT_NORMAL = 0;
const uint VARIANT_RNE = 1;
const uint VARIANT_MODULE = 2;

// The helpers of the row source (defined in LoweringRowsRiscv.cpp)
int memoryBase(const char* text);
uint32 addressMask(const char* text);
int rowMnemonic(const char* text);
bool parseSetup(const char* text, RowSetup& setup, int rebase, uint64 delta);
RowWords splitWords(const char* code);
RowExit lastExit(const RowWords& words);
bool isMemoryRow(const RowWords& words);
bool isDynamicRounding(const RowWords& words);
bool hasStaticRounding(const RowWords& words);

// The words of a row: the bytes of the row, with rm = 0 for the RNE variant
RowWords rowWords(const loweringdiff::RowDesc& row);

// The rows of the suite (the base rows, the calls, the atomics, the fused and,
// for the module suite, the module rows). Shared with TestA64LoweringRiscv.cpp
void considerAllRiscv(loweringdiff::LoweringSuite& suite, bool isModule);

// The RV64I rows: the 4 byte rows of the table whose mnemonic is in RV64I_MNEMONICS
// (the suite's mnemonics are RV64I_MNEMONICS, and the rows of the calls, the
// atomics and the fused forms are not in it)
void considerRv64iRows(loweringdiff::LoweringSuite& suite);

// The rows: { code bytes (hex, memory order), text, setup, expected }. The
// expected text is not used: the oracle is the interpreter
struct RiscvRow {
    const char* m_code;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};

// The guest side of the suites: the rows of the RV64GC guest. The module suite
// lowers module-relative code (its guest is module-relative) and interprets the
// rows at each module base; the other suite is absolute
class RiscvRowSource : public loweringdiff::RowSource {
public:
    RiscvRowSource(bool isModule) :
        m_isModule(isModule),
        m_guest(new RiscvArchitecture(RiscvInstructionSet::RISCV_RV64, 128, false)),
        m_oracleGuest(new RiscvArchitecture(RiscvInstructionSet::RISCV_RV64, 128, false)),
        m_random(EDGE_VALUES, EDGE_COUNT),
        m_base(-1), m_addresses(0)
    {
        if (isModule)
            static_cast<RiscvArchitecture*>(m_guest.getPointer())->setModuleRelative(true);
    }

    virtual ArchitectureDescriptionPtr guest(bool forLowering) const
    {
        return forLowering ? m_guest : m_oracleGuest;
    }
    virtual OpcodeSubsystems::DisassemblerType blockArchitecture() const
    {
        return OpcodeSubsystems::DISASSEMBLER_RISCV_64;
    }
    virtual bool moduleRelative() const { return m_isModule; }
    virtual uint moduleBaseCount() const
    {
        return m_isModule ? (sizeof(MODULE_BASES) / sizeof(MODULE_BASES[0])) : 1;
    }
    virtual uint64 moduleBase(uint index) const
    {
        return m_isModule ? MODULE_BASES[index] : 0;
    }
    virtual uint64 rowAddress() const { return ROW_ADDRESS; }
    virtual uint windowSize() const { return WINDOW_SIZE; }
    // The module rows have their window at the module address of their first
    // auipc plus 0x1000 (see MODULE_ROWS)
    virtual uint64 windowBase(const loweringdiff::RowDesc& row, uint64 moduleBase) const
    {
        if (row.m_variant != VARIANT_MODULE)
            return WINDOW_BASE;
        return ROW_ADDRESS + moduleBase + 0x1000;
    }
    virtual const SemanticRegisterMap& registerMap() const { return m_layout; }
    virtual bool interpreterTrapIsExit() const { return true; }
    virtual bool foldedLabelAllowed() const { return m_isModule; }

    virtual loweringdiff::RunKind expectedExit(const loweringdiff::RowDesc& row) const
    {
        switch (lastExit(rowWords(row)))
        {
        case EXIT_LABEL: return loweringdiff::RUN_LABEL;
        case EXIT_INDIRECT_BRANCH: return loweringdiff::RUN_BRANCH;
        case EXIT_INDIRECT_CALL: return loweringdiff::RUN_CALL;
        default: return loweringdiff::RUN_RETURN;
        }
    }

    // The floating point results compare by their NaN class (no vector results)
    virtual loweringdiff::NanRule nanRule(const loweringdiff::RowDesc& row) const
    {
        (void)row;
        return loweringdiff::NanRule();
    }

    // A static rounding mode the lowering refuses is a skip of the row (the
    // rows of the rounding modes other than RNE, and their RNE copies)
    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        cSArray<char> message = refusal.getASCIIstring();
        if (!hasStaticRounding(rowWords(row)) ||
            (strstr(message.getBuffer(), "is implemented") == NULL))
            return false;
        snprintf(m_reason, sizeof(m_reason), "static rounding mode refused by the lowering%s: %s",
                 (row.m_variant == VARIANT_RNE) ? " (RNE copy of a dyn row)" : "",
                 message.getBuffer());
        reason = m_reason;
        return true;
    }

    // The compared registers: x1-x31 and f0-f31
    virtual void registerChecks(cList<loweringdiff::RegisterCheck>& checks) const
    {
        using namespace riscvdis;
        for (uint i = 1; i < 32; i++)
            addCheck(checks, RISCV_REG_X0 + i, loweringdiff::CHECK_INTEGER, "x%u", i);
        for (uint i = 0; i < 32; i++)
            addCheck(checks, RISCV_REG_F0 + i, loweringdiff::CHECK_FLOAT, "f%u", i);
    }

    // The checks of a row before its cases: the CSR reads, the memory base and
    // the setup (the base is moved into the window when the setup's is outside)
    virtual loweringdiff::RowStatus begin(const loweringdiff::RowDesc& row, cString& reason)
    {
        const RiscvRow& data = *static_cast<const RiscvRow*>(row.m_data);
        const RowWords words = rowWords(row);
        if (words.m_count == 0)
        {
            reason = "the row has no instruction";
            return loweringdiff::ROW_FAILED;
        }
        // A CSR instruction (SYSTEM with funct3 != 0) reads or writes fcsr. The
        // lowering doesn't maintain fflags (documented, as FPSR on A64)
        for (uint i = 0; i < words.m_count; i++)
        {
            if ((words.m_sizes[i] == 4) && ((words.m_words[i] & 0x7F) == 0x73) &&
                (((words.m_words[i] >> 12) & 7) != 0))
            {
                reason = "fflags: a CSR read of fcsr, not maintained by the lowering (documented)";
                return loweringdiff::ROW_SKIPPED;
            }
        }

        // The memory rows: the base of the setup is moved into the window
        // (keeping its low 12 bits), with the memory of the setup, when the
        // setup's base is outside it. The instruction only uses base + offset
        const bool memoryRow = isMemoryRow(words);
        const int base = memoryRow ? memoryBase(row.m_text) : -1;
        if (memoryRow && (base < 0))
        {
            reason = "a memory row without a base register";
            return loweringdiff::ROW_FAILED;
        }
        if (!parseSetup(data.m_setup, m_setup, -1, 0))
        {
            reason = m_setup.m_unknown;
            return loweringdiff::ROW_FAILED;
        }
        // A base outside the safe range of the window (0x800 bytes from each
        // end, see below) is moved to the default base, with the memory of
        // the setup: the access is the same relative to the base
        if ((base >= 0) && m_setup.m_hasX[base] &&
            ((m_setup.m_x[base] < WINDOW_BASE + 0x800) ||
             (m_setup.m_x[base] >= WINDOW_BASE + WINDOW_SIZE - 0x800)))
        {
            const uint64 newBase = WINDOW_DEFAULT_BASE + (m_setup.m_x[base] & 0xFFF);
            const uint64 delta = newBase - m_setup.m_x[base];
            parseSetup(data.m_setup, m_setup, base, delta);
        }
        if (m_setup.m_cfi && (strstr(data.m_expected, "trap:") != NULL))
        {
            reason = "a CFI trap row (shadow stack): the test runs the guest without CFI";
            return loweringdiff::ROW_SKIPPED;
        }
        // (a CFI row on the non-CFI guest doesn't touch its shadow stack, the
        // memory outside the window, so that memory is not needed)
        if (m_setup.m_memOutside && !m_setup.m_cfi)
        {
            reason = "the setup memory is outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }
        if ((base >= 0) && m_setup.m_hasX[base] &&
            ((m_setup.m_x[base] < WINDOW_BASE + 0x800) ||
             (m_setup.m_x[base] >= WINDOW_BASE + WINDOW_SIZE - 0x800)))
        {
            reason = "the setup base register is outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }
        m_base = base;
        m_addresses = addressMask(row.m_text);
        return loweringdiff::ROW_OK;
    }

    // The words of the row, lifted at the address (the next instruction after each one)
    virtual bool lift(const loweringdiff::RowDesc& row, const ArchitectureDescriptionPtr& guest,
                      uint64 address, SemanticBlock& block, cString& failure)
    {
        const RowWords words = rowWords(row);
        RiscvSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64, guest);
        uint64 pc = address;
        for (uint i = 0; i < words.m_count; i++)
        {
            RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(
                    RiscvInstructionSet::RISCV_RV64, words.m_words[i],
                    words.m_sizes[i], pc, RiscvFeatureSet::all());
            if (decoded.getPointer() == NULL)
            {
                failure = "the word doesn't decode";
                return false;
            }
            OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
            if (!lifter.lift(opcode, block))
            {
                failure = "the word doesn't lift";
                return false;
            }
            pc += words.m_sizes[i];
        }
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, address + words.m_total));
        return true;
    }

    // The inputs of one case. Case 0 is the setup (zeros where it has no
    // value). The others are random; the base register of a memory row is
    // the window base, and any other register that addresses memory is a
    // window address (the 'addresses' mask of addressMask())
    virtual void makeCase(const loweringdiff::RowDesc& row, uint c,
                          loweringdiff::CaseInputs& inputs)
    {
        using namespace riscvdis;
        (void)row;
        const bool random = (c != 0);
        for (uint i = 1; i < 32; i++)
        {
            uint64 x = 0;
            if (!random && m_setup.m_hasX[i])
                x = m_setup.m_x[i];
            else if ((int)i == m_base)
                x = WINDOW_DEFAULT_BASE;
            else if (random && ((m_addresses >> i) & 1))
                x = WINDOW_DEFAULT_BASE + (m_random.word() & 0xFF8);
            else
                x = random ? m_random.word() : 0;
            inputs.add(RISCV_REG_X0 + i, x);
        }
        for (uint i = 0; i < 32; i++)
        {
            uint64 f = 0;
            if (!random && m_setup.m_hasF[i])
                f = m_setup.m_f[i];
            else
                f = random ? m_random.word() : 0;
            inputs.add(RISCV_REG_F0 + i, f);
        }
        // fcsr is 0 for every case (see the header)
        inputs.add(RISCV_REG_FCSR, 0);
        for (uint i = 0; i < WINDOW_SIZE; i++)
        {
            if (random)
                inputs.m_window[i] = (uint8)m_random.next();
            else
                inputs.m_window[i] = m_setup.m_hasMem[i] ? m_setup.m_mem[i] : 0;
        }
    }

private:
    static void addCheck(cList<loweringdiff::RegisterCheck>& checks, uint guest,
                         loweringdiff::CheckKind kind, const char* format, uint index)
    {
        loweringdiff::RegisterCheck check;
        check.m_guest = guest;
        check.m_kind = kind;
        snprintf(check.m_name, sizeof(check.m_name), format, index);
        checks.append(check);
    }

    bool m_isModule;
    ArchitectureDescriptionPtr m_guest;
    ArchitectureDescriptionPtr m_oracleGuest;
    loweringdiff::RiscvStateLayout m_layout;
    // The generator of the random inputs of this source (its own stream)
    loweringdiff::EdgeRandom m_random;
    // The setup, the base of the memory row (-1: none) and the registers that
    // address memory of the row being run (set by begin())
    RowSetup m_setup;
    int m_base;
    uint32 m_addresses;
    // The text of a skip reason built from a lowering refusal
    mutable char m_reason[320];
};

} // namespace riscvrows
} // namespace loweringdiff

#endif // __TBA_DISMOUNT_TESTS_LOWERINGROWSRISCV_H
