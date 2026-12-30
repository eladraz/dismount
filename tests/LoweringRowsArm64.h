/*
 * LoweringRowsArm64.h
 *
 * The ARM64 rows of the differential tests of the A64 lowering: the corpora of
 * the A64 semantics and the disassembler rows of the Lua 5.4.7 guest's mnemonic
 * set, and their row source (the guest side of a suite). Shared by the AMD64
 * suite (TestSemanticLoweringArm64.cpp) and the A64 suite
 * (TestA64LoweringArm64.cpp), so each set of rows is compiled once. The row
 * source is the RowSource of the rows: the guest state (AArch64), the setup and
 * the inputs of each row, the exit it takes and the NaN rule. Its register map
 * is the ArmStateLayout of the AMD64 suite. The A64 suite derives from the
 * class and overrides the register map (ArmA64StateLayout) and the refusals (a
 * row the lowering refuses is skipped with its reason). The rows are run by the
 * driver of LoweringDifferential.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGROWSARM64_H
#define __TBA_DISMOUNT_TESTS_LOWERINGROWSARM64_H

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "LoweringDifferential.h"

namespace loweringdiff {
namespace arm64rows {

// The mnemonics of the rows (defined in LoweringRowsArm64.cpp), 109 in all
extern const char* const MNEMONICS[];
extern const uint MNEMONIC_COUNT;

// The guest address of the rows, and the window of the guest memory (the
// addresses the memory rows use). The memory of the host is the window's copy
const uint64 ROW_ADDRESS = 0x10000ULL;
const uint64 WINDOW_BASE = 0x4000ULL;
const uint WINDOW_SIZE = 0x1000;
// The base register the memory rows get when the corpus gives no value
const uint64 WINDOW_DEFAULT_BASE = 0x4800ULL;

const uint64 EDGE_VALUES[] = {
    0, 1, 2, 3, ~(uint64)0, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL,
    0x80000000ULL, 0x7FFFFFFFULL, 0xFFFFFFFFULL, 0x100000000ULL,
    0xFFFFFFFF80000000ULL, 0x7FF8000000000000ULL, 0xFFF0000000000000ULL,
    0x7FF0000000000001ULL, 0x3FF0000000000000ULL, 0x7FC00000ULL,
    0x7F800000ULL, 0xFF800000ULL, 0x3F800000ULL, 0xFFFFFFFFFFFF8000ULL,
    0x7FFFFFFFFFFFFFFEULL
};
const uint EDGE_COUNT = sizeof(EDGE_VALUES) / sizeof(EDGE_VALUES[0]);

struct RowSetup
{
    bool m_hasX[31];
    uint64 m_x[31];
    bool m_hasSp;
    uint64 m_sp;
    bool m_hasZ[32];
    uint64 m_zLo[32];
    uint64 m_zHi[32];
    bool m_hasNzcv;
    uint m_nzcv;
    uint64 m_fpcr;
    uint64 m_fpsr;
    bool m_hasMem[WINDOW_SIZE];
    uint8 m_mem[WINDOW_SIZE];
    // The name of a key the parser doesn't know ("" when all are known)
    const char* m_unknown;
    // The name of a memory byte outside the window ("" when all are inside)
    bool m_memOutside;
};

// The rows of the suite: the base rows (the A64 corpora and the macro rows)
void considerAll(loweringdiff::LoweringSuite& suite);

// The rows of the suite and the helpers of the row source (defined in
// LoweringRowsArm64.cpp)

// The row data of a row (the words, count, setup and expected text) and the helpers
// of the row source (defined in LoweringRowsArm64.cpp)
// The words of a row (count of them), its text, its setup and its expected
// state (only the "exit=fault" marker is read)
struct ArmRowData
{
    uint32 m_words[4];
    uint m_count;
    const char* m_setup;
    const char* m_expected;
};

uint mnemonicLength(const char* text);
bool parseSetup(const char* text, RowSetup& setup);
uint nanWidth(const char* text, uint mnemonicLen);
uint vectorNaNWidth(const char* text);
bool hasHalfOperand(const char* text);
loweringdiff::RunKind expectedExitKind(const char* text);
bool isLoweredSystemRegister(const char* text);
bool isBaseRegister(const char* text, uint index);

// The row source of the ARM64 rows (see the file comment)
class ArmRowSource : public loweringdiff::RowSource {
public:
    ArmRowSource() :
        m_guest(new Arm64Architecture(128, 128)),
        m_random(EDGE_VALUES, EDGE_COUNT),
        m_memoryRow(false)
    {
    }

    virtual ArchitectureDescriptionPtr guest(bool forLowering) const
    {
        (void)forLowering;
        return m_guest;
    }
    virtual OpcodeSubsystems::DisassemblerType blockArchitecture() const
    {
        return OpcodeSubsystems::DISASSEMBLER_ARM_64_LE;
    }
    virtual bool moduleRelative() const { return false; }
    virtual uint64 rowAddress() const { return ROW_ADDRESS; }
    virtual uint windowSize() const { return WINDOW_SIZE; }
    virtual uint64 windowBase(const loweringdiff::RowDesc& row, uint64 moduleBase) const
    {
        (void)row;
        (void)moduleBase;
        return WINDOW_BASE;
    }
    virtual const SemanticRegisterMap& registerMap() const { return m_layout; }
    virtual bool interpreterTrapIsExit() const { return false; }
    virtual bool foldedLabelAllowed() const { return false; }
    virtual loweringdiff::RunKind expectedExit(const loweringdiff::RowDesc& row) const
    {
        return expectedExitKind(row.m_text);
    }
    virtual loweringdiff::NanRule nanRule(const loweringdiff::RowDesc& row) const
    {
        const uint length = mnemonicLength(row.m_text);
        loweringdiff::NanRule nan;
        nan.m_scalarWidth = nanWidth(row.m_text, length);
        nan.m_laneWidth = vectorNaNWidth(row.m_text);
        return nan;
    }
    virtual bool refusalSkip(const loweringdiff::RowDesc& row, const cString& refusal,
                             cString& reason) const
    {
        (void)row;
        (void)refusal;
        (void)reason;
        return false;
    }

    // The compared registers: x0-x30, sp, the flags, v0-v31 (the low 128 bits)
    virtual void registerChecks(cList<loweringdiff::RegisterCheck>& checks) const
    {
        using namespace armdis;
        for (uint i = 0; i < 31; i++)
            addCheck(checks, ARM64_REG_X0 + i, loweringdiff::CHECK_INTEGER, "x%u", i);
        addCheck(checks, ARM64_REG_SP, loweringdiff::CHECK_INTEGER, "sp", 0);
        addCheck(checks, ARM64_REG_N, loweringdiff::CHECK_FLAG, "n", 0);
        addCheck(checks, ARM64_REG_Z, loweringdiff::CHECK_FLAG, "z", 0);
        addCheck(checks, ARM64_REG_C, loweringdiff::CHECK_FLAG, "c", 0);
        addCheck(checks, ARM64_REG_V, loweringdiff::CHECK_FLAG, "v", 0);
        for (uint i = 0; i < 32; i++)
            addCheck(checks, ARM64_REG_Z0 + i, loweringdiff::CHECK_VECTOR, "v%u", i);
    }

    // The skips, the failures and the setup of a row (the order of the checks
    // of the corpus rows: the literal loads, the half precision rows, the
    // expected faults, the system registers, the cache maintenance, the setup)
    virtual loweringdiff::RowStatus begin(const loweringdiff::RowDesc& row, cString& reason)
    {
        const ArmRowData& data = *static_cast<const ArmRowData*>(row.m_data);
        const uint length = mnemonicLength(row.m_text);
        const bool isMemory = (length >= 2) &&
            (((row.m_text[0] == 'l') && (row.m_text[1] == 'd')) ||
             ((row.m_text[0] == 's') && (row.m_text[1] == 't')));
        // A literal load reads the code (outside the window): not a memory row
        // of this test
        if (isMemory && (strstr(row.m_text, "[") == NULL) &&
            (strncmp(row.m_text, "ld", 2) == 0))
        {
            reason = "a literal load reads the code, outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }

        // The half precision rows: the legalizer refuses the 16-bit operations
        // (the Lua guest uses none; the float lowering covers single and double)
        const bool isFloatMnemonic = (row.m_text[0] == 'f') ||
            (strncmp(row.m_text, "scvtf", 5) == 0) || (strncmp(row.m_text, "ucvtf", 5) == 0);
        if (isFloatMnemonic && hasHalfOperand(row.m_text))
        {
            reason = "half precision: the legalizer and the lowering refuse the 16-bit operations (the Lua guest uses none)";
            return loweringdiff::ROW_SKIPPED;
        }

        // A row which expects a guest memory fault: the lowered code has no
        // bounds check (a fault is the runtime's, not the block's)
        if ((data.m_expected != NULL) && (strstr(data.m_expected, "exit=fault") != NULL))
        {
            reason = "the corpus expects a guest memory fault, which the lowered code doesn't check";
            return loweringdiff::ROW_SKIPPED;
        }

        // The system registers the lowering has code for: NZCV, FPCR, FPSR,
        // TPIDR_EL0, TPIDRRO_EL0 and DCZID_EL0 (the runtime serves these; the
        // guests of the tests read no other). The others are a helper call
        // the lowering refuses, or an encoding the legalizer refuses
        if ((strncmp(row.m_text, "mrs ", 4) == 0) || (strncmp(row.m_text, "msr ", 4) == 0))
        {
            if (!isLoweredSystemRegister(row.m_text))
            {
                reason = "a system register or PSTATE field the lowering has no code for (the runtime serves NZCV, FPCR, FPSR, TPIDR_EL0, TPIDRRO_EL0 and DCZID_EL0)";
                return loweringdiff::ROW_SKIPPED;
            }
        }
        // Cache maintenance: dc zva is lowered (the zero block); the others
        // (civac, cvac, ivac...) have no lowering yet, and the Lua guest uses none
        if ((strncmp(row.m_text, "dc ", 3) == 0) && (strncmp(row.m_text, "dc zva", 6) != 0))
        {
            reason = "cache maintenance other than dc zva: no lowering (the guests of the tests use dc zva only)";
            return loweringdiff::ROW_SKIPPED;
        }

        if (!parseSetup(data.m_setup, m_setup))
        {
            reason = m_setup.m_unknown;
            return loweringdiff::ROW_FAILED;
        }
        if (m_setup.m_memOutside)
        {
            reason = "the setup memory is outside the guest memory window";
            return loweringdiff::ROW_SKIPPED;
        }
        // dc zva stores the block of its address register: a memory row too
        // (the LSE atomics, cas and swp, address their register too)
        m_memoryRow = isMemory || (strncmp(row.m_text, "dc ", 3) == 0) ||
            (strncmp(row.m_text, "cas", 3) == 0) || (strncmp(row.m_text, "swp", 3) == 0);
        return loweringdiff::ROW_OK;
    }

    // The A64 words of the row, decoded and lifted at the address
    virtual bool lift(const loweringdiff::RowDesc& row,
                      const ArchitectureDescriptionPtr& guest, uint64 address,
                      SemanticBlock& block, cString& failure)
    {
        const ArmRowData& data = *static_cast<const ArmRowData*>(row.m_data);
        ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, guest);
        for (uint i = 0; i < data.m_count; i++)
        {
            ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
                    ArmInstructionSet::ARM_A64, data.m_words[i], 4,
                    address + 4 * i, ArmFeatureSet::all());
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
        }
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, address + 4 * data.m_count));
        return true;
    }

    // The inputs of one case. Case 0 is the setup (zeros where it has no
    // value). The others are random, the memory rows keep their base
    // registers in the window
    virtual void makeCase(const loweringdiff::RowDesc& row, uint c,
                          loweringdiff::CaseInputs& inputs)
    {
        using namespace armdis;
        const bool random = (c != 0);
        const uint64 defaultSp = 0x8000;
        uint64 x[31];
        for (uint i = 0; i < 31; i++)
        {
            if (m_setup.m_hasX[i] && !(random && !m_memoryRow))
                x[i] = m_setup.m_x[i];
            else if (m_memoryRow)
                x[i] = isBaseRegister(row.m_text, i) ? WINDOW_DEFAULT_BASE : 0;
            else
                x[i] = random ? m_random.word() : 0;
        }
        uint64 sp = 0;
        if (m_setup.m_hasSp && !(random && !m_memoryRow))
            sp = m_setup.m_sp;
        else if (m_memoryRow)
            sp = isBaseRegister(row.m_text, 31) ? WINDOW_DEFAULT_BASE : 0;
        else
            sp = random ? m_random.word() : defaultSp;
        uint nzcv = 0;
        if (m_setup.m_hasNzcv && !random)
            nzcv = m_setup.m_nzcv;
        else
            nzcv = random ? (uint)(m_random.next() & 15) : 0;
        for (uint i = 0; i < 31; i++)
            inputs.add(ARM64_REG_X0 + i, x[i]);
        inputs.add(ARM64_REG_SP, sp);
        // The interpreter starts at the row address
        inputs.add(ARM64_REG_PC, ROW_ADDRESS);
        inputs.add(ARM64_REG_N, (nzcv >> 3) & 1);
        inputs.add(ARM64_REG_Z, (nzcv >> 2) & 1);
        inputs.add(ARM64_REG_C, (nzcv >> 1) & 1);
        inputs.add(ARM64_REG_V, nzcv & 1);
        // The lowering assumes FPCR = 0 (round to nearest, no flush to zero,
        // default NaN off): the Lua guest and the runtime run with it. The
        // setup's FPCR is ignored, and FPSR (the cumulative flags, not kept by
        // the lowering) is not compared
        inputs.add(ARM64_REG_FPCR, 0);
        inputs.add(ARM64_REG_FPSR, 0);
        for (uint i = 0; i < 32; i++)
        {
            uint64 lo = 0, hi = 0;
            if (m_setup.m_hasZ[i] && !random)
            {
                lo = m_setup.m_zLo[i];
                hi = m_setup.m_zHi[i];
            } else
            {
                lo = random ? m_random.word() : 0;
                hi = random ? m_random.word() : 0;
            }
            inputs.add(ARM64_REG_Z0 + i, lo, hi, 16);
        }
        for (uint i = 0; i < WINDOW_SIZE; i++)
        {
            if (random)
                inputs.m_window[i] = (uint8)m_random.next();
            else
                inputs.m_window[i] = m_setup.m_hasMem[i] ? m_setup.m_mem[i] : 0;
        }
    }

private:
    // Add a register check (the name is printed with the index when it has a '%')
    static void addCheck(cList<loweringdiff::RegisterCheck>& checks, uint guest,
                         loweringdiff::CheckKind kind, const char* format, uint index)
    {
        loweringdiff::RegisterCheck check;
        check.m_guest = guest;
        check.m_kind = kind;
        snprintf(check.m_name, sizeof(check.m_name), format, index);
        checks.append(check);
    }

    ArchitectureDescriptionPtr m_guest;
    loweringdiff::ArmStateLayout m_layout;
    loweringdiff::EdgeRandom m_random;
    // The setup and the memory kind of the row being run (set by begin())
    RowSetup m_setup;
    bool m_memoryRow;
};

} // namespace arm64rows
} // namespace loweringdiff

#endif // __TBA_DISMOUNT_TESTS_LOWERINGROWSARM64_H
