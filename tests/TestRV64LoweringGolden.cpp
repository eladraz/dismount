/*
 * TestRV64LoweringGolden.cpp
 *
 * The golden record of the RV64 lowering. Every block of the test corpora of
 * TestSemanticLoweringGolden.cpp is lifted, legalized for the RV64 target and
 * lowered with RV64Lowering::lowerBlock(), at two feature sets: the base RV64GC,
 * and RV64GC with Zba and Zbb. The results are folded into one FNV-1a 64 hash
 * per suite and feature set: for each lowered block, its code bytes, its labels
 * (name, offset) and its dependencies (name, offset, kind), in row order. A row
 * that is refused (by the lift, the legalizer or the lowering) folds its refusal
 * text instead. Nothing is executed, so the test runs on every host, and the
 * numbers are folded byte by byte in little endian order.
 *
 * The constants below are the values of the current RV64 lowering. A change of
 * the emitted code changes them: such a change must update them on purpose,
 * with the reason in its commit. The counts (blocks, refusals) are asserted with
 * the hashes, so a row that starts or stops lowering is seen as well. The
 * hashes are checked with clang only (see check()).
 *
 * The state register is s11 and the memory base s10 (the lowering contract).
 *
 * Suites (each one at the base and at zba-zbb):
 *   rv64i          the RV64I rows of riscv/RiscvSemanticRows64.inc
 *   rv64gc         the RV64GC rows of the mnemonic set, the call, tail, atomic
 *                  and fused rows; the dynamic rounding rows also as rm = 0
 *   rv64gc-module  the same rows with module-relative lifting and lowering, and
 *                  the module rows
 *   arm64          the A64 corpora (arm/Arm64SemanticRows.inc and the SIMD
 *                  rows), the hand-written rows of the A64 lowering test, and the
 *                  disassembler rows of the mnemonics the lowering covers
 *   arm64-carry    adc, adcs, sbc, sbcs, ngc and ngcs, 32 and 64 bit
 *   ia32-carry     the IA-32 adc and sbb rows
 *   integer        the synthetic integer tables (LoweringCasesInteger)
 *   x87            the x87 corpus lines (semantics/corpus/x87_edge.asm and
 *                  ia32/corpus/x87.asm): the lines the RV64 lowering covers are
 *                  lowered, the others are refused; both counts are pinned
 *   float          every entry of the floating point table (LoweringCasesFloat.h)
 *   wide           every entry of the wide table (LoweringCasesWide.h), lowered
 *                  as the RV64 wide test lowers it (no legalization)
 *
 * The float and the wide suites use the shared case builders of the tables, so
 * the golden record and the lowering tests run the same blocks.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/data/datastream.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLifter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"

// The row corpora (macro tables only)
#include "arm/Arm64SemanticRows.inc"
#include "arm/Arm64SimdSemanticRowsFloat.inc"
#include "arm/Arm64SimdSemanticRowsInteger.inc"
#include "arm/Arm64TestRows.inc"
#include "arm/Arm64SimdTestRows.inc"
#include "riscv/RiscvSemanticRows64.inc"

// The backend free case tables (their builders, no copy)
#include "LoweringCasesFloat.h"
#include "LoweringCasesWide.h"

using namespace riscvdis;

namespace {

// ----------------------------------------------------------------------
// The row formats
// ----------------------------------------------------------------------

// { {words}, count, text, setup, expected } (setup and expected are not used)
struct CorpusRow {
    uint32 m_words[4];
    uint m_count;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};

// The disassembler rows: { address, word, text } and { address, word, text, features }
struct TextRow3 {
    uint64 m_address;
    uint32 m_word;
    const char* m_text;
};
struct TextRow4 {
    uint64 m_address;
    uint32 m_word;
    const char* m_text;
    const char* m_features;
};

// { code (hex, memory order), text, setup, expected } (setup and expected are not used)
struct RiscvRow {
    const char* m_code;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};

// The guest address of every lifted row, and the fall through address after it
const uint64 GOLDEN_ADDRESS = 0x80001000ULL;
// The host registers of the lowering contract: the state (s11) and the memory base (s10)
const uint GOLDEN_STATE_REG = 27;
const uint GOLDEN_BASE_REG = 26;
// The guest address of the IA-32 rows
const uint64 IA32_ADDRESS = 0x401000ULL;

// The mnemonics the lowering of the A64 disassembler rows covers
const char* const TEXT_MNEMONICS[] = {
    "and", "mvn", "eor", "bic", "ldurb", "stur", "sturb", "ldursb", "sturh",
    "smull", "adcs", "adr", "bics", "ldaxr", "stlxr", "ldxr", "stxr", "ldar",
    "stlr", "ldurh", "ldursw", "umsubl", "mrs", "msr"
};
const char* const TEXT4_MNEMONICS[] = { "fcsel", "fccmp" };

// ----------------------------------------------------------------------
// The fold: FNV-1a 64 over explicit bytes
// ----------------------------------------------------------------------
class GoldenFold
{
public:
    GoldenFold() : m_hash(0xCBF29CE484222325ULL) {}

    void addByte(uint8 value)
    {
        m_hash = (m_hash ^ (uint64)value) * 0x100000001B3ULL;
    }
    void addNumber(uint64 value)
    {
        for (uint i = 0; i < 8; i++)
            addByte((uint8)(value >> (8 * i)));
    }
    void addText(const char* text)
    {
        addNumber((uint64)strlen(text));
        for (const char* p = text; *p != 0; p++)
            addByte((uint8)*p);
    }
    uint64 getValue() const { return m_hash; }

private:
    uint64 m_hash;
};

// One suite: the blocks and the refusals it folds, and their hash
class GoldenSuite
{
public:
    GoldenSuite(const RiscvFeatureSet& features, const char* name) :
        m_features(features), m_blocks(0), m_refused(0)
    {
        const bool isZbaZbb = features.has(RiscvFeatures::FEAT_ZBA) &&
                              features.has(RiscvFeatures::FEAT_ZBB);
        snprintf(m_name, sizeof(m_name), "%s %s", name,
                 isZbaZbb ? "zba-zbb" : "base");
    }

    const char* getName() const { return m_name; }
    const RiscvFeatureSet& getFeatures() const { return m_features; }
    uint getBlocks() const { return m_blocks; }
    uint getRefused() const { return m_refused; }
    uint64 getHash() const { return m_fold.getValue(); }

    // Fold a lowered block: the code bytes, the labels and the dependencies
    void addBlock(SemanticLoweredBlock& lowered)
    {
        m_blocks++;
        m_fold.addByte(0x01);
        m_fold.addNumber(lowered.m_code.getSize());
        for (uint i = 0; i < lowered.m_code.getSize(); i++)
            m_fold.addByte((uint8)lowered.m_code[i]);
        m_fold.addNumber(lowered.m_labels.length());
        for (cList<SemanticLoweredBlock::LabelDefinition>::iterator l =
                lowered.m_labels.begin(); l != lowered.m_labels.end(); l++)
        {
            addString((*l).m_name);
            m_fold.addNumber((*l).m_offset);
        }
        m_fold.addNumber(lowered.m_dependencies.length());
        for (cList<SemanticLoweredBlock::LabelDependency>::iterator d =
                lowered.m_dependencies.begin(); d != lowered.m_dependencies.end(); d++)
        {
            addString((*d).m_name);
            m_fold.addNumber((*d).m_offset);
            m_fold.addNumber((uint64)(*d).m_kind);
        }
    }

    // Fold a refusal: its text
    void addRefusal(const char* message)
    {
        m_refused++;
        m_fold.addByte(0x02);
        m_fold.addText(message);
    }
    void addRefusal(cException& exception)
    {
        cString copy(exception.getMessage());
        cSArray<char> text = copy.getASCIIstring();
        addRefusal(text.getBuffer());
    }

private:
    void addString(const cString& text)
    {
        cSArray<char> ascii = text.getASCIIstring();
        m_fold.addText(ascii.getBuffer());
    }

    char m_name[64];
    RiscvFeatureSet m_features;
    uint m_blocks;
    uint m_refused;
    GoldenFold m_fold;
};

// ----------------------------------------------------------------------
// The lowering of one legalized block
// ----------------------------------------------------------------------

// The RV64 target: the target of the legalizer and of the lowering
ArchitectureDescriptionPtr getTarget()
{
    return RV64Lowering().getTarget();
}

// The AMD64 description, as the guest of the integer blocks
ArchitectureDescriptionPtr getAmd64Guest()
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

// Legalize the block for the RV64 target (unless 'legalize' is false), lower it
// with the register map and fold the result. A refusal of either step is folded
// as its text
void foldLowering(GoldenSuite& suite, SemanticBlock& block,
                  const ArchitectureDescriptionPtr& guest,
                  const SemanticRegisterMap& registerMap, bool moduleRelative,
                  bool legalize = true)
{
    try
    {
        if (legalize)
        {
            SemanticLegalizer legalizer(guest, getTarget());
            legalizer.legalize(block);
        }
        RV64Lowering lowering;
        lowering.setModuleRelative(moduleRelative);
        lowering.setFeatures(suite.getFeatures());
        SemanticLoweredBlock lowered;
        lowering.lowerBlock(block, registerMap, lowered);
        suite.addBlock(lowered);
    } catch (cException& exception)
    {
        suite.addRefusal(exception);
    }
}

// The state layout of the RISC-V rows:
// x0-x31 at 0, the program counter at 0x100, the exit reason at 0x110, the
// temporaries at 0x200 (16 bytes each), the other registers at 0x1000 + 8 * id
class RiscvStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the integer blocks: the registers at 0x400 + 8 * id
class IntegerStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x400 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 8; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the A64 carry rows: the registers at 0x1000 + 8 * id,
// the temporaries at 0x200 (16 bytes each)
class Arm64CarryStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the float blocks (the layout of the float tests): x0-x31
// at 0, the program counter at 0x100, the exit reason at 0x110, f0-f31 at 0x2000
// (8 bytes each), the temporaries (16 bytes each) at 0x400, the other registers
// at 0x3000 + 8 * id
class FloatStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_F0) && (guestRegister <= RISCV_REG_F31))
            return 0x2000 + (guestRegister - RISCV_REG_F0) * 8;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x400 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the A64 ucvtf block (the layout of the float tests): x0-x30
// at 8 bytes, z0-z31 (d0-d31 are their low halves) at 0x2000 (16 bytes each),
// the temporaries at 0x400 (16 bytes each), the other registers at 0x3000 + 8 * id
class Arm64FloatStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= armdis::ARM64_REG_X0) &&
            (guestRegister <= armdis::ARM64_REG_X30))
            return (guestRegister - armdis::ARM64_REG_X0) * 8;
        if ((guestRegister >= armdis::ARM64_REG_Z0) &&
            (guestRegister <= armdis::ARM64_REG_Z31))
            return 0x2000 + (guestRegister - armdis::ARM64_REG_Z0) * 16;
        if ((guestRegister >= armdis::ARM64_REG_D0) &&
            (guestRegister <= armdis::ARM64_REG_D31))
            return 0x2000 + (guestRegister - armdis::ARM64_REG_D0) * 16;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x400 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the wide blocks (the layout of the wide tests): x0-x31 at 0
// (8 bytes each), the program counter at 0x100, the exit reason at 0x110, the
// temporaries from 0x200 (16 bytes each), the other registers at 0x1000 + 8 * id,
// v0-v31 at 0x1800 (16 bytes each)
class WideStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_V0) && (guestRegister <= RISCV_REG_V31))
            return 0x1800 + (guestRegister - RISCV_REG_V0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

static const char* const gRv64iMnemonics[] = {
    "add", "sub", "and", "or", "xor", "addi", "andi", "ori", "xori",
    "addw", "subw", "addiw",
    "sll", "srl", "sra", "slli", "srli", "srai",
    "sllw", "srlw", "sraw", "slliw", "srliw", "sraiw",
    "slt", "sltu", "slti", "sltiu",
    "lui", "auipc",
    "lb", "lh", "lw", "ld", "lbu", "lhu", "lwu",
    "sb", "sh", "sw", "sd",
    "beq", "bne", "blt", "bge", "bltu", "bgeu",
    "jal", "jalr"
};

const RiscvRow CALL_ROWS[] = {
    { "97100000e7800001", "call symbol", "", "" },
    { "1713000067000301", "tail symbol", "", "" },
};

const RiscvRow FUSED_ROWS[] = {
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=3ff0000000000001 f2=3fefffffffffffff f3=bff0000000000000", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=7ff0000000000001 f2=3ff0000000000000 f3=7ff8000000000002", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=0000000000000000 f2=7ff0000000000000 f3=7ff8000000000005", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=0000000000000000 f2=7ff0000000000000 f3=7ff0000000000001", "" },
    { "4385201a", "fmadd.d fa0, ft1, ft2, ft3, rne", "f1=3ff0000000000001 f2=3fefffffffffffff f3=bff0000000000000", "" },
    { "47f5201a", "fmsub.d fa0, ft1, ft2, ft3", "f1=7ff8000000000001 f2=3ff0000000000000 f3=7ff0000000000001", "" },
    { "4bf5201a", "fnmsub.d fa0, ft1, ft2, ft3", "f1=fff8000000000001 f2=0000000000000000 f3=3ff0000000000000", "" },
    { "4ff5201a", "fnmadd.d fa0, ft1, ft2, ft3", "f1=7ff8000000000001 f2=7ff0000000000002 f3=3ff0000000000000", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=7f800001 f2=3f800000 f3=7fc00002", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=3f800001 f2=3f7fffff f3=bf800000", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=00000000 f2=7f800000 f3=7f800001", "" },
};

const RiscvRow ATOMIC_ROWS[] = {
    { "2fa50510", "lr.w a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c518", "sc.w a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50510afa6c518", "lr.w a0, (a1) ; sc.w a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50510afa6c5182fa7c518", "lr.w a0, (a1) ; sc.w a3, a2, (a1) ; sc.w a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50514", "lr.w.aq a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51c", "sc.w.aq a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50514afa6c51c", "lr.w.aq a0, (a1) ; sc.w.aq a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50514afa6c51c2fa7c51c", "lr.w.aq a0, (a1) ; sc.w.aq a3, a2, (a1) ; sc.w.aq a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50512", "lr.w.rl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51a", "sc.w.rl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50512afa6c51a", "lr.w.rl a0, (a1) ; sc.w.rl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50512afa6c51a2fa7c51a", "lr.w.rl a0, (a1) ; sc.w.rl a3, a2, (a1) ; sc.w.rl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50516", "lr.w.aqrl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51e", "sc.w.aqrl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50516afa6c51e", "lr.w.aqrl a0, (a1) ; sc.w.aqrl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50516afa6c51e2fa7c51e", "lr.w.aqrl a0, (a1) ; sc.w.aqrl a3, a2, (a1) ; sc.w.aqrl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50510", "lr.d a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c518", "sc.d a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50510afb6c518", "lr.d a0, (a1) ; sc.d a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50510afb6c5182fb7c518", "lr.d a0, (a1) ; sc.d a3, a2, (a1) ; sc.d a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50514", "lr.d.aq a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51c", "sc.d.aq a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50514afb6c51c", "lr.d.aq a0, (a1) ; sc.d.aq a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50514afb6c51c2fb7c51c", "lr.d.aq a0, (a1) ; sc.d.aq a3, a2, (a1) ; sc.d.aq a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50512", "lr.d.rl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51a", "sc.d.rl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50512afb6c51a", "lr.d.rl a0, (a1) ; sc.d.rl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50512afb6c51a2fb7c51a", "lr.d.rl a0, (a1) ; sc.d.rl a3, a2, (a1) ; sc.d.rl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50516", "lr.d.aqrl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51e", "sc.d.aqrl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50516afb6c51e", "lr.d.aqrl a0, (a1) ; sc.d.aqrl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50516afb6c51e2fb7c51e", "lr.d.aqrl a0, (a1) ; sc.d.aqrl a3, a2, (a1) ; sc.d.aqrl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
};

const char* const MNEMONICS[] = {
    "add", "addi", "addiw", "addw", "and", "andi", "auipc", "beq", "beqz",
    "bge", "bgeu", "bgez", "bgtz", "blez", "blt", "bltu", "bltz", "bne",
    "bnez", "call", "div", "divu", "fadd.d", "fclass.d", "fcvt.d.l",
    "fcvt.d.lu", "fcvt.d.s", "fcvt.d.w", "fcvt.l.d", "fcvt.s.d", "fdiv.d",
    "feq.d", "fld", "fle.d", "flt.d", "flw", "fmul.d", "fmv.d", "fmv.d.x",
    "fmv.x.d", "fneg.d", "fsd", "fsub.d", "fsw", "j", "jalr", "jr", "lb",
    "lbu", "ld", "lh", "lhu", "li", "lui", "lw", "lwu", "mul", "mulhu", "mv",
    "neg", "negw", "not", "or", "ori", "rem", "remu", "remuw", "remw", "ret",
    "sb", "sd", "seqz", "sext.w", "sgtz", "sh", "sll", "slli", "slliw",
    "sllw", "slt", "slti", "sltiu", "sltu", "snez", "sra", "srai", "sraiw",
    "srl", "srli", "srliw", "sub", "subw", "sw", "tail", "xor", "xori",
    "fcvt.lu.d", "fcvt.w.d", "mulh", "mulw",
    "fsgnj.d", "fsgnjn.d",
    "lr.w", "lr.w.aq", "lr.w.rl", "lr.w.aqrl",
    "lr.d", "lr.d.aq", "lr.d.rl", "lr.d.aqrl",
    "sc.w", "sc.w.aq", "sc.w.rl", "sc.w.aqrl",
    "sc.d", "sc.d.aq", "sc.d.rl", "sc.d.aqrl",
    "fmin.s", "fmin.d", "fmax.s", "fmax.d",
    "fsgnjx.d", "fence",
    "fmadd.d", "fmadd.s", "fmsub.d", "fnmadd.d", "fnmsub.d",
    "amoswap.w", "amoswap.w.aq", "amoswap.w.rl", "amoswap.w.aqrl",
    "amoswap.d", "amoswap.d.aq", "amoswap.d.rl", "amoswap.d.aqrl",
    "amoswap.b", "amoswap.b.aq", "amoswap.b.rl", "amoswap.b.aqrl",
    "amoswap.h", "amoswap.h.aq", "amoswap.h.rl", "amoswap.h.aqrl", "amoadd.w",
    "amoadd.w.aq", "amoadd.w.rl", "amoadd.w.aqrl", "amoadd.d", "amoadd.d.aq",
    "amoadd.d.rl", "amoadd.d.aqrl", "amoadd.b", "amoadd.b.aq", "amoadd.b.rl",
    "amoadd.b.aqrl", "amoadd.h", "amoadd.h.aq", "amoadd.h.rl",
    "amoadd.h.aqrl", "amoxor.w", "amoxor.w.aq", "amoxor.w.rl",
    "amoxor.w.aqrl", "amoxor.d", "amoxor.d.aq", "amoxor.d.rl",
    "amoxor.d.aqrl", "amoxor.b", "amoxor.b.aq", "amoxor.b.rl",
    "amoxor.b.aqrl", "amoxor.h", "amoxor.h.aq", "amoxor.h.rl",
    "amoxor.h.aqrl", "amoand.w", "amoand.w.aq", "amoand.w.rl",
    "amoand.w.aqrl", "amoand.d", "amoand.d.aq", "amoand.d.rl",
    "amoand.d.aqrl", "amoand.b", "amoand.b.aq", "amoand.b.rl",
    "amoand.b.aqrl", "amoand.h", "amoand.h.aq", "amoand.h.rl",
    "amoand.h.aqrl", "amoor.w", "amoor.w.aq", "amoor.w.rl", "amoor.w.aqrl",
    "amoor.d", "amoor.d.aq", "amoor.d.rl", "amoor.d.aqrl", "amoor.b",
    "amoor.b.aq", "amoor.b.rl", "amoor.b.aqrl", "amoor.h", "amoor.h.aq",
    "amoor.h.rl", "amoor.h.aqrl", "amomin.w", "amomin.w.aq", "amomin.w.rl",
    "amomin.w.aqrl", "amomin.d", "amomin.d.aq", "amomin.d.rl",
    "amomin.d.aqrl", "amomin.b", "amomin.b.aq", "amomin.b.rl",
    "amomin.b.aqrl", "amomin.h", "amomin.h.aq", "amomin.h.rl",
    "amomin.h.aqrl", "amomax.w", "amomax.w.aq", "amomax.w.rl",
    "amomax.w.aqrl", "amomax.d", "amomax.d.aq", "amomax.d.rl",
    "amomax.d.aqrl", "amomax.b", "amomax.b.aq", "amomax.b.rl",
    "amomax.b.aqrl", "amomax.h", "amomax.h.aq", "amomax.h.rl",
    "amomax.h.aqrl", "amominu.w", "amominu.w.aq", "amominu.w.rl",
    "amominu.w.aqrl", "amominu.d", "amominu.d.aq", "amominu.d.rl",
    "amominu.d.aqrl", "amominu.b", "amominu.b.aq", "amominu.b.rl",
    "amominu.b.aqrl", "amominu.h", "amominu.h.aq", "amominu.h.rl",
    "amominu.h.aqrl", "amomaxu.w", "amomaxu.w.aq", "amomaxu.w.rl",
    "amomaxu.w.aqrl", "amomaxu.d", "amomaxu.d.aq", "amomaxu.d.rl",
    "amomaxu.d.aqrl", "amomaxu.b", "amomaxu.b.aq", "amomaxu.b.rl",
    "amomaxu.b.aqrl", "amomaxu.h", "amomaxu.h.aq", "amomaxu.h.rl",
    "amomaxu.h.aqrl", "amocas.w", "amocas.d", "amocas.b", "amocas.b.aq",
    "amocas.b.rl", "amocas.b.aqrl", "amocas.h", "amocas.h.aq", "amocas.h.rl",
    "amocas.h.aqrl"
};

const uint MNEMONIC_COUNT = sizeof(MNEMONICS) / sizeof(MNEMONICS[0]);

const RiscvRow MODULE_ROWS[] = {
    { "1715000083350510", "auipc a0, 0x1 ; ld a1, 0x100(a0)", "", "" },
    { "17150000171600002330c510", "auipc a0, 0x1 ; auipc a2, 0x1 ; sd a2, 0x100(a0)", "", "" },
    { "17150000171600002330c5108335051067800500", "auipc a0, 0x1 ; auipc a2, 0x1 ; sd a2, 0x100(a0) ; ld a1, 0x100(a0) ; jr a1", "", "" },
    { "1715000013050501", "auipc a0, 0x1 ; addi a0, a0, 0x10", "", "" },
    { "17150000b305c540", "auipc a0, 0x1 ; sub a1, a0, a2", "", "" },
    { "17150000b335c500", "auipc a0, 0x1 ; sltu a1, a0, a2", "", "" },
    { "171500009375f507", "auipc a0, 0x1 ; andi a1, a0, 0x7f", "", "" },
    { "171500009345f5ff33e6a500", "auipc a0, 0x1 ; xori a1, a0, -1 ; or a2, a1, a0", "", "" },
    { "171500009315850393d58543", "auipc a0, 0x1 ; slli a1, a0, 56 ; srai a1, a1, 56", "", "" },
    { "171500002300a5102310a5102320a51083450510", "auipc a0, 0x1 ; sb a0, 0x100(a0) ; sh a0, 0x100(a0) ; sw a0, 0x100(a0) ; lbu a1, 0x100(a0)", "", "" },
    { "171500009b0505001316050213560602", "auipc a0, 0x1 ; addiw a1, a0, 0 ; slli a2, a0, 32 ; srli a2, a2, 32", "", "" },
    { "1715000017160000b315c500", "auipc a0, 0x1 ; auipc a2, 0x1 ; sll a1, a0, a2", "", "" },
    { "1715000017160000b355a600", "auipc a0, 0x1 ; auipc a2, 0x1 ; srl a1, a2, a0", "", "" },
};

struct RowWords
{
    uint32 m_words[4];
    uint m_sizes[4];
    uint m_count;
    uint m_total;
};

int hexDigit(char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

RowWords splitWords(const char* code)
{
    RowWords out;
    out.m_count = 0;
    out.m_total = 0;
    uint8 bytes[16];
    const uint length = (uint)(strlen(code) / 2);
    for (uint i = 0; i < length && i < 16; i++)
        bytes[i] = (uint8)((hexDigit(code[2 * i]) << 4) | hexDigit(code[2 * i + 1]));
    uint offset = 0;
    while (offset < length && out.m_count < 4)
    {
        const uint size = ((bytes[offset] & 3) == 3) ? 4 : 2;
        uint32 word = 0;
        for (uint b = 0; b < size; b++)
            word |= (uint32)bytes[offset + b] << (8 * b);
        out.m_words[out.m_count] = word;
        out.m_sizes[out.m_count] = size;
        out.m_count++;
        offset += size;
    }
    out.m_total = offset;
    return out;
}

int mnemonicIndex(const char* name, uint length)
{
    for (uint i = 0; i < MNEMONIC_COUNT; i++)
    {
        if ((strlen(MNEMONICS[i]) == length) && (strncmp(MNEMONICS[i], name, length) == 0))
            return (int)i;
    }
    return -1;
}

int rowMnemonic(const char* text)
{
    uint length = 0;
    while ((text[length] != 0) && (text[length] != ' '))
        length++;
    int index = mnemonicIndex(text, length);
    if (index >= 0)
        return index;
    if ((length > 2) && (text[0] == 'c') && (text[1] == '.'))
    {
        const char* name = text + 2;
        uint stripped = length - 2;
        if ((stripped >= 4) && (strncmp(name, "addi", 4) == 0))
            return mnemonicIndex("addi", 4);
        index = mnemonicIndex(name, stripped);
        if ((index < 0) && (stripped > 2) && (strncmp(name + stripped - 2, "sp", 2) == 0))
            index = mnemonicIndex(name, stripped - 2);
        return index;
    }
    return -1;
}

bool isDynamicRounding(const RowWords& words)
{
    for (uint i = 0; i < words.m_count; i++)
    {
        const uint32 w = words.m_words[i];
        if ((words.m_sizes[i] == 4) && ((w & 0x7F) == 0x53) && (((w >> 12) & 7) == 7))
            return true;
    }
    return false;
}

// The state layout of the A64 rows: x0-x30 at 0x1000, the flags at 0x1100, sp at
// 0x1120, fpcr and fpsr after them, the vector registers at 0x1400 (16 bytes
// each), the other registers at 0x8000, the temporaries at 0x10000 (16 bytes)
const uint STATE_X = 0x1000;
const uint STATE_FLAGS = 0x1100;
const uint STATE_SP = 0x1120;
const uint STATE_FPCR = 0x1128;
const uint STATE_FPSR = 0x1130;
const uint STATE_VECTOR = 0x1400;
const uint STATE_OTHER = 0x8000;
const uint STATE_TEMPORARY = 0x10000;
const uint STATE_PC = 0x100;
const uint STATE_EXIT = 0x110;

uint stateOffset(uint guestRegister)
{
    using namespace armdis;
    if ((guestRegister >= ARM64_REG_X0) && (guestRegister <= ARM64_REG_X30))
        return STATE_X + (guestRegister - ARM64_REG_X0) * 8;
    if ((guestRegister >= ARM64_REG_W0) && (guestRegister <= ARM64_REG_W30))
        return STATE_X + (guestRegister - ARM64_REG_W0) * 8;
    if (guestRegister == ARM64_REG_SP)
        return STATE_SP;
    if (guestRegister == ARM64_REG_N)
        return STATE_FLAGS;
    if (guestRegister == ARM64_REG_Z)
        return STATE_FLAGS + 8;
    if (guestRegister == ARM64_REG_C)
        return STATE_FLAGS + 16;
    if (guestRegister == ARM64_REG_V)
        return STATE_FLAGS + 24;
    if (guestRegister == ARM64_REG_FPCR)
        return STATE_FPCR;
    if (guestRegister == ARM64_REG_FPSR)
        return STATE_FPSR;
    if ((guestRegister >= ARM64_REG_Z0) && (guestRegister <= ARM64_REG_Z31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_Z0) * 16;
    if ((guestRegister >= ARM64_REG_V0) && (guestRegister <= ARM64_REG_V31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_V0) * 16;
    if ((guestRegister >= ARM64_REG_Q0) && (guestRegister <= ARM64_REG_Q31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_Q0) * 16;
    if ((guestRegister >= ARM64_REG_D0) && (guestRegister <= ARM64_REG_D31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_D0) * 16;
    if ((guestRegister >= ARM64_REG_S0) && (guestRegister <= ARM64_REG_S31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_S0) * 16;
    if ((guestRegister >= ARM64_REG_H0) && (guestRegister <= ARM64_REG_H31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_H0) * 16;
    if ((guestRegister >= ARM64_REG_B0) && (guestRegister <= ARM64_REG_B31))
        return STATE_VECTOR + (guestRegister - ARM64_REG_B0) * 16;
    return STATE_OTHER + guestRegister * 8;
}

class Arm64StateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return stateOffset(guestRegister);
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return STATE_TEMPORARY + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return STATE_PC; }
    virtual uint getExitReasonOffset() const { return STATE_EXIT; }
};

#define ARM_FUSED_ROWS \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff0000000000001 v2=3ff0000000000000 v3=7ff8000000000002", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=7ff0000000000002 v3=3ff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff8000000000005", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=7ff0000000000000 v2=3ff0000000000000 v3=fff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=fff8000000000001 v2=0000000000000000 v3=3ff0000000000000", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=0000000000000000 v2=0000000000000000 v3=7ff8000000000003", "" }, \
{ {0x1F420C20}, 1, "fmadd d0, d1, d2, d3", "v1=3ff0000000000001 v2=3fefffffffffffff v3=bff0000000000000", "" }, \
{ {0x1F428C20}, 1, "fmsub d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F428C20}, 1, "fmsub d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff8000000000005", "" }, \
{ {0x1F620C20}, 1, "fnmadd d0, d1, d2, d3", "v1=7ff8000000000001 v2=3ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F628C20}, 1, "fnmsub d0, d1, d2, d3", "v1=0000000000000000 v2=7ff0000000000000 v3=7ff0000000000001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7f800001 v2=3f800000 v3=7fc00002", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7fc00001 v2=3f800000 v3=7f800001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7fc00001 v2=7f800002 v3=3f800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7fc00005", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7f800001", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=7f800000 v2=3f800000 v3=ff800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=ffc00001 v2=00000000 v3=3f800000", "" }, \
{ {0x1F020C20}, 1, "fmadd s0, s1, s2, s3", "v1=3f800001 v2=3f7fffff v3=bf800000", "" }, \
{ {0x1F028C20}, 1, "fmsub s0, s1, s2, s3", "v1=7fc00001 v2=7f800002 v3=3f800000", "" }, \
{ {0x1F220C20}, 1, "fnmadd s0, s1, s2, s3", "v1=00000000 v2=7f800000 v3=7f800001", "" }, \
{ {0x1F228C20}, 1, "fnmsub s0, s1, s2, s3", "v1=ffc00001 v2=00000000 v3=3f800000", "" }

#define ARM_VECTOR_FLOAT_ROWS \
{ {0x4E62D420}, 1, "fadd v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x4E22D420}, 1, "fadd v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x4EE2D420}, 1, "fsub v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x4EA2D420}, 1, "fsub v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62DC20}, 1, "fmul v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22DC20}, 1, "fmul v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62FC20}, 1, "fdiv v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22FC20}, 1, "fdiv v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6EE0F820}, 1, "fneg v0.2d, v1.2d", "", "" }, \
{ {0x6EA0F820}, 1, "fneg v0.4s, v1.4s", "", "" }, \
{ {0x4E62D421}, 1, "fadd v1.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22FC21}, 1, "fdiv v1.4s, v1.4s, v2.4s", "", "" }, \
{ {0x0E22D420}, 1, "fadd v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x0EA2D420}, 1, "fsub v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2E22DC20}, 1, "fmul v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2E22FC20}, 1, "fdiv v0.2s, v1.2s, v2.2s", "", "" }, \
{ {0x2EA0F820}, 1, "fneg v0.2s, v1.2s", "", "" }, \
{ {0x0E22D421}, 1, "fadd v1.2s, v1.2s, v2.2s", "", "" }, \
{ {0x0F829020}, 1, "fmul v0.2s, v1.2s, v2.s[0]", "", "" }

#define ARM_VECTOR_COMPARE_ROWS \
{ {0x4E62E420}, 1, "fcmeq v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6E22E420}, 1, "fcmge v0.4s, v1.4s, v2.4s", "", "" }, \
{ {0x6E62E420}, 1, "fcmge v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6EE2E420}, 1, "fcmgt v0.2d, v1.2d, v2.2d", "", "" }, \
{ {0x6EE1E441}, 1, "fcmgt v1.2d, v2.2d, v1.2d", "", "" }, \
{ {0x4EE0D820}, 1, "fcmeq v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x4EA0C820}, 1, "fcmgt v0.4s, v1.4s, #0.0", "", "" }, \
{ {0x6EE0C820}, 1, "fcmge v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x6EE0D820}, 1, "fcmle v0.2d, v1.2d, #0.0", "", "" }, \
{ {0x6EA0D820}, 1, "fcmle v0.4s, v1.4s, #0.0", "", "" }, \
{ {0x4EA0E820}, 1, "fcmlt v0.4s, v1.4s, #0.0", "", "" }

#define ARM_VECTOR_CONVERT_ROWS \
{ {0x4E61D820}, 1, "scvtf v0.2d, v1.2d", "", "" }, \
{ {0x6E61D820}, 1, "ucvtf v0.2d, v1.2d", "", "" }, \
{ {0x4E21D820}, 1, "scvtf v0.4s, v1.4s", "", "" }, \
{ {0x6E21D820}, 1, "ucvtf v0.4s, v1.4s", "", "" }, \
{ {0x4F5FE420}, 1, "scvtf v0.2d, v1.2d, #33", "", "" }, \
{ {0x6F39E420}, 1, "ucvtf v0.4s, v1.4s, #7", "", "" }, \
{ {0x4F3DE420}, 1, "scvtf v0.4s, v1.4s, #3", "", "" }, \
{ {0x6F7FE420}, 1, "ucvtf v0.2d, v1.2d, #1", "", "" }, \
{ {0x4E61D821}, 1, "scvtf v1.2d, v1.2d", "", "" }

#define ARM_VECTOR_FCVT_ROWS \
{ {0x0E617820}, 1, "fcvtl v0.2d, v1.2s", "", "" }, \
{ {0x4E617862}, 1, "fcvtl2 v2.2d, v3.4s", "", "" }, \
{ {0x0E616820}, 1, "fcvtn v0.2s, v1.2d", "", "" }, \
{ {0x4E616820}, 1, "fcvtn2 v0.4s, v1.2d", "", "" }

#define SYSTEM_REGISTER_ROWS \
    { {0xd53bd040}, 1, "mrs x0, tpidr_el0", "", "" }, \
    { {0xd53b00e5}, 1, "mrs x5, dczid_el0", "", "" }, \
    { {0xd51bd040}, 1, "msr tpidr_el0, x0", "x0=feedface", "" }, \
    { {0xd51bd040, 0xd53bd041}, 2, "msr tpidr_el0, x0 ; mrs x1, tpidr_el0", "x0=feedfacecafe", "" }, \
    { {0x8802fc23}, 1, "stlxr w2, w3, [x1]", "x1=4000 x3=1234567890 mem=4000:1011121314151617", "" }

#define ARM_NAN_ROWS \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=3ff0000000000000 v2=7ff0000000000001", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff0000000000001", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=fff0000000000001 v2=0000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=0000000000000000 v2=8000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=8000000000000000 v2=0000000000000000", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff0000000000002", "" }, \
    { {0x1e626820}, 1, "fmaxnm d0, d1, d2", "v1=7ff8000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=3f800000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=3f800000 v2=7f800001", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7fc00001 v2=7f800001", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=7fc00002", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7fc00001 v2=7fc00002", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=ff800001 v2=00000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=00000000 v2=80000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=80000000 v2=00000000", "" }, \
    { {0x1e226820}, 1, "fmaxnm s0, s1, s2", "v1=7f800001 v2=7f800002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=3ff0000000000000 v2=7ff0000000000001", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff0000000000001", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=7ff8000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=fff0000000000001 v2=0000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=0000000000000000 v2=8000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=8000000000000000 v2=0000000000000000", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff0000000000001 v2=7ff0000000000002", "" }, \
    { {0x1e627820}, 1, "fminnm d0, d1, d2", "v1=7ff8000000000001 v2=3ff0000000000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=3f800000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=3f800000 v2=7f800001", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7fc00001 v2=7f800001", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=7fc00002", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7fc00001 v2=7fc00002", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=ff800001 v2=00000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=00000000 v2=80000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=80000000 v2=00000000", "" }, \
    { {0x1e227820}, 1, "fminnm s0, s1, s2", "v1=7f800001 v2=7f800002", "" }



        static const CorpusRow selectRows[] = {
            { { 0x6e671cc5 }, 1, "bsl v5.16b, v6.16b, v7.16b", "", NULL },
            { { 0x6eab1d49 }, 1, "bit v9.16b, v10.16b, v11.16b", "", NULL },
            { { 0x6eee1dac }, 1, "bif v12.16b, v13.16b, v14.16b", "", NULL },
            { { 0x2e651c83 }, 1, "bsl v3.8b, v4.8b, v5.8b", "", NULL },
            { { 0x2eb61eb4 }, 1, "bit v20.8b, v21.8b, v22.8b", "", NULL },
            { { 0x2ee01ffe }, 1, "bif v30.8b, v31.8b, v0.8b", "", NULL },
            { { 0x6e621d22 }, 1, "bsl v2.16b, v9.16b, v2.16b", "", NULL },
            { { 0x2e601c00 }, 1, "bsl v0.8b, v0.8b, v0.8b", "", NULL },
        };

        static const CorpusRow minmaxRows[] = {
            { { 0x2ea764c5 }, 1, "umax v5.2s, v6.2s, v7.2s", "", NULL },
            { { 0x6ea76cc5 }, 1, "umin v5.4s, v6.4s, v7.4s", "", NULL },
            { { 0x0e236441 }, 1, "smax v1.8b, v2.8b, v3.8b", "", NULL },
            { { 0x4e236c41 }, 1, "smin v1.16b, v2.16b, v3.16b", "", NULL },
            { { 0x2e636441 }, 1, "umax v1.4h, v2.4h, v3.4h", "", NULL },
            { { 0x6e636c41 }, 1, "umin v1.8h, v2.8h, v3.8h", "", NULL },
            { { 0x4ea664a4 }, 1, "smax v4.4s, v5.4s, v6.4s", "", NULL },
            { { 0x0ea66ca4 }, 1, "smin v4.2s, v5.2s, v6.2s", "", NULL },
            { { 0x2e30a820 }, 1, "umaxv b0, v1.8b", "", NULL },
            { { 0x6e31a820 }, 1, "uminv b0, v1.16b", "", NULL },
            { { 0x0e70a862 }, 1, "smaxv h2, v3.4h", "", NULL },
            { { 0x4eb1a862 }, 1, "sminv s2, v3.4s", "", NULL },
            { { 0x6e70a862 }, 1, "umaxv h2, v3.8h", "", NULL },
            { { 0x6eb1a862 }, 1, "uminv s2, v3.4s", "", NULL },
            { { 0x4e30a821 }, 1, "smaxv b1, v1.16b", "", NULL },
        };

        static const CorpusRow saturateRows[] = {
            { { 0x6ee70cc5 }, 1, "uqadd v5.2d, v6.2d, v7.2d", "", NULL },
            { { 0x6ee32c41 }, 1, "uqsub v1.2d, v2.2d, v3.2d", "", NULL },
            { { 0x4ee62ca4 }, 1, "sqsub v4.2d, v5.2d, v6.2d", "", NULL },
            { { 0x4ee60ca4 }, 1, "sqadd v4.2d, v5.2d, v6.2d", "", NULL },
            { { 0x6eeb2d49 }, 1, "uqsub v9.2d, v10.2d, v11.2d", "", NULL },
            { { 0x6efe0fe0 }, 1, "uqadd v0.2d, v31.2d, v30.2d", "", NULL },
            { { 0x2ea32c41 }, 1, "uqsub v1.2s, v2.2s, v3.2s", "", NULL },
            { { 0x0e260ca4 }, 1, "sqadd v4.8b, v5.8b, v6.8b", "", NULL },
            { { 0x0e662ca4 }, 1, "sqsub v4.4h, v5.4h, v6.4h", "", NULL },
            { { 0x2e2b2d49 }, 1, "uqsub v9.8b, v10.8b, v11.8b", "", NULL },
            { { 0x0ebe0fe0 }, 1, "sqadd v0.2s, v31.2s, v30.2s", "", NULL },
        };

// The x87 state layout and the corpus reading
namespace x87 {
using namespace ia32dis;

class X87RegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= IA32_REG_FPR0) && (guestRegister <= IA32_REG_FPR7))
            return 0x2000 + (guestRegister - IA32_REG_FPR0) * 16;
        if ((guestRegister >= IA32_REG_XMM0) && (guestRegister <= IA32_REG_XMM7))
            return 0x3000 + (guestRegister - IA32_REG_XMM0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return GOLDEN_STATE_REG; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x4000 + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return GOLDEN_BASE_REG; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

class X87AsmStack : public StackInterface {
public:
    X87AsmStack(FirstPassBinaryPtr& binary, uint size) :
        StackInterface(*binary, true, size) {}
    RegisterAllocationTable gNull;
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return gNull; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return gNull; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; }
};

bool assembleInstruction(const char* text, cBuffer& bytes)
{
    try
    {
        FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_INTEL_32, false));
        binary->createNewBlockWithoutChange(0,
                StackInterfacePtr(new X87AsmStack(binary, 4)));
        binary->changeBasicBlock(0);
        AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(text);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
        const cBuffer& data = binary->getCurrentBlockData();
        if (data.getSize() == 0)
            return false;
        bytes = cBuffer(data.getSize());
        for (uint i = 0; i < data.getSize(); i++)
            bytes[i] = data[i];
        return true;
    } catch (cException&)
    {
        return false;
    }
}

FILE* openCorpusFile(const char* relative)
{
    char path[512];
    const char* file = __FILE__;
    // The separator of __FILE__ is a backslash with some compilers
    const char* slash = strrchr(file, '/');
    const char* backslash = strrchr(file, '\\');
    if ((backslash != NULL) && ((slash == NULL) || (backslash > slash)))
        slash = backslash;
    if (slash != NULL)
    {
        const size_t directory = (size_t)(slash - file) + 1;
        if (directory + strlen(relative) + 1 <= sizeof(path))
        {
            memcpy(path, file, directory);
            strcpy(path + directory, relative);
            FILE* f = fopen(path, "r");
            if (f != NULL)
                return f;
        }
    }
    static const char* const prefixes[] = { "tests/", "" };
    for (uint i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
    {
        if (strlen(prefixes[i]) + strlen(relative) + 1 > sizeof(path))
            continue;
        strcpy(path, prefixes[i]);
        strcat(path, relative);
        FILE* f = fopen(path, "r");
        if (f != NULL)
            return f;
    }
    return NULL;
}

bool readCorpusLines(const char* relative, cList<cString>& lines)
{
    FILE* f = openCorpusFile(relative);
    if (f == NULL)
        return false;
    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), f) != NULL)
        lines.append(cString(buffer));
    fclose(f);
    return true;
}

} // namespace x87


// ----------------------------------------------------------------------
// The RISC-V suites
// ----------------------------------------------------------------------

// The RISC-V guest: RV64 with 128 bit vectors and no CFI, module mode when asked
ArchitectureDescriptionPtr getRiscvGuest(bool moduleRelative)
{
    RiscvArchitecture* architecture = new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false);
    if (moduleRelative)
        architecture->setModuleRelative(true);
    return ArchitectureDescriptionPtr(architecture);
}

// Lift the instructions of a row, each at the address of the one before plus
// its size. Return NULL, or the reason of the refusal
const char* liftRiscvWords(const RowWords& words,
                           const ArchitectureDescriptionPtr& guest,
                           SemanticBlock& block)
{
    RiscvSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64, guest);
    uint64 pc = GOLDEN_ADDRESS;
    for (uint i = 0; i < words.m_count; i++)
    {
        RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(
                RiscvInstructionSet::RISCV_RV64, words.m_words[i],
                words.m_sizes[i], pc, RiscvFeatureSet::all());
        if (decoded.getPointer() == NULL)
            return "the word doesn't decode";
        OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
        if (!lifter.lift(opcode, block))
            return "the word doesn't lift";
        pc += words.m_sizes[i];
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS + words.m_total));
    return NULL;
}

// Lift and lower the instructions of a row
void foldRiscvWords(GoldenSuite& suite, const RowWords& words,
                    const ArchitectureDescriptionPtr& guest, bool moduleRelative)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const char* failure = (words.m_count == 0) ? "the row has no instruction" :
                          liftRiscvWords(words, guest, block);
    if (failure != NULL)
    {
        suite.addRefusal(failure);
        return;
    }
    RiscvStateMap registerMap;
    foldLowering(suite, block, guest, registerMap, moduleRelative);
}

// A row of the mnemonic set. A dynamic rounding row is also folded as the copy
// with rm = 0 (round to nearest even), the rounding the lowering implements
void foldRiscvRow(GoldenSuite& suite, const RiscvRow& row,
                  const ArchitectureDescriptionPtr& guest, bool moduleRelative)
{
    RowWords words = splitWords(row.m_code);
    foldRiscvWords(suite, words, guest, moduleRelative);
    if (isDynamicRounding(words))
    {
        RowWords nearest = words;
        for (uint i = 0; i < nearest.m_count; i++)
        {
            const uint32 w = nearest.m_words[i];
            if ((nearest.m_sizes[i] == 4) && ((w & 0x7F) == 0x53) &&
                (((w >> 12) & 7) == 7))
                nearest.m_words[i] &= ~(uint32)(7u << 12);
        }
        foldRiscvWords(suite, nearest, guest, moduleRelative);
    }
}

// The RV64I rows: an 8 hex digit row whose mnemonic is an RV64I base instruction
bool isRv64iRow(const RiscvRow& row)
{
    if (strlen(row.m_code) != 8)
        return false;
    uint length = 0;
    while ((row.m_text[length] != 0) && (row.m_text[length] != ' '))
        length++;
    const uint count = sizeof(gRv64iMnemonics) / sizeof(gRv64iMnemonics[0]);
    for (uint i = 0; i < count; i++)
    {
        if ((strlen(gRv64iMnemonics[i]) == length) &&
            (strncmp(gRv64iMnemonics[i], row.m_text, length) == 0))
            return true;
    }
    return false;
}

// The RV64I base rows of the table
GoldenSuite foldRv64i(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "rv64i");
    const ArchitectureDescriptionPtr guest = getRiscvGuest(false);
    const RiscvRow rows[] = { RISCV64_SEMANTIC_ROWS };
    for (const RiscvRow* row = rows; row->m_text != NULL; row++)
    {
        if (isRv64iRow(*row))
            foldRiscvWords(suite, splitWords(row->m_code), guest, false);
    }
    return suite;
}

// The RV64GC rows: the table rows of the mnemonic set, then the call, atomic and
// fused rows. In module mode the module rows follow (each folded once)
GoldenSuite foldRiscvSuite(const char* name, bool moduleRelative,
                           const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, name);
    const ArchitectureDescriptionPtr guest = getRiscvGuest(moduleRelative);
    const RiscvRow rows[] = { RISCV64_SEMANTIC_ROWS };
    for (const RiscvRow* row = rows; row->m_text != NULL; row++)
    {
        if (rowMnemonic(row->m_text) >= 0)
            foldRiscvRow(suite, *row, guest, moduleRelative);
    }
    for (uint i = 0; i < sizeof(CALL_ROWS) / sizeof(CALL_ROWS[0]); i++)
    {
        if (rowMnemonic(CALL_ROWS[i].m_text) >= 0)
            foldRiscvRow(suite, CALL_ROWS[i], guest, moduleRelative);
    }
    for (uint i = 0; i < sizeof(ATOMIC_ROWS) / sizeof(ATOMIC_ROWS[0]); i++)
    {
        if (rowMnemonic(ATOMIC_ROWS[i].m_text) >= 0)
            foldRiscvRow(suite, ATOMIC_ROWS[i], guest, moduleRelative);
    }
    for (uint i = 0; i < sizeof(FUSED_ROWS) / sizeof(FUSED_ROWS[0]); i++)
    {
        if (rowMnemonic(FUSED_ROWS[i].m_text) >= 0)
            foldRiscvRow(suite, FUSED_ROWS[i], guest, moduleRelative);
    }
    if (moduleRelative)
    {
        for (uint i = 0; i < sizeof(MODULE_ROWS) / sizeof(MODULE_ROWS[0]); i++)
        {
            if (rowMnemonic(MODULE_ROWS[i].m_text) >= 0)
                foldRiscvWords(suite, splitWords(MODULE_ROWS[i].m_code), guest, true);
        }
    }
    return suite;
}

// ----------------------------------------------------------------------
// The A64 suites
// ----------------------------------------------------------------------

// The A64 guest of the corpora
ArchitectureDescriptionPtr getArm64Guest()
{
    return ArchitectureDescriptionPtr(new Arm64Architecture(128, 128));
}

// Lift the words of a row, each at the address of the one before plus 4. Return
// NULL, or the reason of the refusal
const char* liftArm64Words(const uint32* words, uint count,
                           const ArchitectureDescriptionPtr& guest,
                           SemanticBlock& block)
{
    ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, guest);
    for (uint i = 0; i < count; i++)
    {
        ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
                ArmInstructionSet::ARM_A64, words[i], 4,
                GOLDEN_ADDRESS + 4 * i, ArmFeatureSet::all());
        if (decoded.getPointer() == NULL)
            return "the word doesn't decode";
        OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
        if (!lifter.lift(opcode, block))
            return "the word doesn't lift";
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS + 4 * count));
    return NULL;
}

// Lift and lower the words of a row
void foldArm64Words(GoldenSuite& suite, const uint32* words, uint count,
                    const ArchitectureDescriptionPtr& guest,
                    const SemanticRegisterMap& registerMap)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    const char* failure = liftArm64Words(words, count, guest, block);
    if (failure != NULL)
    {
        suite.addRefusal(failure);
        return;
    }
    foldLowering(suite, block, guest, registerMap, false);
}

// True if the text's mnemonic is one of 'set'
bool mnemonicIn(const char* text, const char* const* set, uint count)
{
    uint length = 0;
    while ((text[length] != 0) && (text[length] != ' '))
        length++;
    for (uint i = 0; i < count; i++)
    {
        if ((strlen(set[i]) == length) && (strncmp(set[i], text, length) == 0))
            return true;
    }
    return false;
}

// The rows of a corpus table, all of them
void foldArm64Corpus(GoldenSuite& suite, const CorpusRow* rows, uint count)
{
    const ArchitectureDescriptionPtr guest = getArm64Guest();
    Arm64StateMap registerMap;
    for (uint i = 0; i < count; i++)
        foldArm64Words(suite, rows[i].m_words, rows[i].m_count, guest, registerMap);
}

// The A64 suite: every row of the corpora and of the hand-written tables of the
// A64 lowering test. The disassembler rows are taken for their mnemonics only
GoldenSuite foldArm64(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "arm64");
    static const CorpusRow semantic[] = { ARM64_SEMANTIC_ROWS };
    foldArm64Corpus(suite, semantic, sizeof(semantic) / sizeof(semantic[0]));
    static const CorpusRow simdFloat[] = { ARM64_SIMD_ROWS_FLOAT };
    foldArm64Corpus(suite, simdFloat, sizeof(simdFloat) / sizeof(simdFloat[0]));
    static const CorpusRow simdInteger[] = { ARM64_SIMD_ROWS_INTEGER };
    foldArm64Corpus(suite, simdInteger, sizeof(simdInteger) / sizeof(simdInteger[0]));
    static const CorpusRow systemRegisters[] = { SYSTEM_REGISTER_ROWS };
    foldArm64Corpus(suite, systemRegisters, sizeof(systemRegisters) / sizeof(systemRegisters[0]));
    static const CorpusRow nanRows[] = { ARM_NAN_ROWS };
    foldArm64Corpus(suite, nanRows, sizeof(nanRows) / sizeof(nanRows[0]));
    static const CorpusRow fusedRows[] = { ARM_FUSED_ROWS };
    foldArm64Corpus(suite, fusedRows, sizeof(fusedRows) / sizeof(fusedRows[0]));
    static const CorpusRow vectorFloat[] = { ARM_VECTOR_FLOAT_ROWS };
    foldArm64Corpus(suite, vectorFloat, sizeof(vectorFloat) / sizeof(vectorFloat[0]));
    static const CorpusRow vectorCompare[] = { ARM_VECTOR_COMPARE_ROWS };
    foldArm64Corpus(suite, vectorCompare, sizeof(vectorCompare) / sizeof(vectorCompare[0]));
    static const CorpusRow vectorConvert[] = { ARM_VECTOR_CONVERT_ROWS };
    foldArm64Corpus(suite, vectorConvert, sizeof(vectorConvert) / sizeof(vectorConvert[0]));
    static const CorpusRow fcvtRows[] = { ARM_VECTOR_FCVT_ROWS };
    foldArm64Corpus(suite, fcvtRows, sizeof(fcvtRows) / sizeof(fcvtRows[0]));
    foldArm64Corpus(suite, selectRows, sizeof(selectRows) / sizeof(selectRows[0]));
    foldArm64Corpus(suite, minmaxRows, sizeof(minmaxRows) / sizeof(minmaxRows[0]));
    foldArm64Corpus(suite, saturateRows, sizeof(saturateRows) / sizeof(saturateRows[0]));

    const ArchitectureDescriptionPtr guest = getArm64Guest();
    Arm64StateMap registerMap;
    static const TextRow3 text3[] = { ARM64_TEXT_ROWS };
    for (uint i = 0; i < sizeof(text3) / sizeof(text3[0]); i++)
    {
        if (mnemonicIn(text3[i].m_text, TEXT_MNEMONICS,
                       sizeof(TEXT_MNEMONICS) / sizeof(TEXT_MNEMONICS[0])))
            foldArm64Words(suite, &text3[i].m_word, 1, guest, registerMap);
    }
    static const TextRow4 text4[] = { ARM64_SIMD_TEXT_ROWS };
    for (uint i = 0; i < sizeof(text4) / sizeof(text4[0]); i++)
    {
        if (mnemonicIn(text4[i].m_text, TEXT4_MNEMONICS,
                       sizeof(TEXT4_MNEMONICS) / sizeof(TEXT4_MNEMONICS[0])))
            foldArm64Words(suite, &text4[i].m_word, 1, guest, registerMap);
    }
    return suite;
}

// The A64 adc, adcs, sbc, sbcs, ngc and ngcs words, 32 and 64 bit
GoldenSuite foldArm64Carry(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "arm64-carry");
    static const uint32 words[] = {
        0x9a020020, 0x1a020020, 0xba020020, 0x3a020020,
        0xda020020, 0x5a020020, 0xfa020020, 0x7a020020,
        0xda0203e0, 0x5a0203e0, 0xfa0203e0, 0x7a0203e0
    };
    const ArchitectureDescriptionPtr guest = getArm64Guest();
    Arm64CarryStateMap registerMap;
    for (uint i = 0; i < sizeof(words) / sizeof(words[0]); i++)
        foldArm64Words(suite, &words[i], 1, guest, registerMap);
    return suite;
}

// ----------------------------------------------------------------------
// The IA-32 adc and sbb rows
// ----------------------------------------------------------------------

struct Ia32Row
{
    uint8 m_bytes[4];
    uint m_size;
};

// Lift one IA-32 instruction of 'size' bytes at IA32_ADDRESS. Return NULL, or
// the reason of the refusal
const char* liftIa32Bytes(uint8* bytes, uint size, SemanticBlock& block)
{
    cBuffer buffer(bytes, size);
    cMemoryStream stream(buffer);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_32, IA32_ADDRESS));
    OpcodePtr opcode = disassembler->next();
    if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != size))
        return "the row does not decode";
    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                              IA32SemanticLifter::SEGMENTS_FLAT);
    if (!lifter.lift(opcode, block))
        return "the row does not lift";
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + size));
    return NULL;
}

GoldenSuite foldIa32Carry(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "ia32-carry");
    static const Ia32Row rows[] = {
        { { 0x11, 0xD8, 0, 0 }, 2 },        // adc eax,ebx
        { { 0x19, 0xD8, 0, 0 }, 2 },        // sbb eax,ebx
        { { 0x10, 0xD8, 0, 0 }, 2 },        // adc al,bl
        { { 0x66, 0x19, 0xD8, 0 }, 3 },     // sbb ax,bx
        { { 0x83, 0xD0, 0x01, 0 }, 3 },     // adc eax,1
        { { 0x83, 0xDA, 0x00, 0 }, 3 }      // sbb edx,0
    };
    const ArchitectureDescriptionPtr guest(new IA32Architecture(
                                OpcodeSubsystems::DISASSEMBLER_INTEL_32));
    IntegerStateMap registerMap;
    for (uint i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
    {
        uint8 bytes[4];
        for (uint b = 0; b < 4; b++)
            bytes[b] = rows[i].m_bytes[b];
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        const char* failure = liftIa32Bytes(bytes, rows[i].m_size, block);
        if (failure != NULL)
            suite.addRefusal(failure);
        else
            foldLowering(suite, block, guest, registerMap, false);
    }
    return suite;
}

// ----------------------------------------------------------------------
// The integer tables
// ----------------------------------------------------------------------

// The guest registers of the integer blocks: the two sources, the destination
// and the carry
const uint SRC0 = ia32dis::AMD64_REG_RSI;
const uint SRC1 = ia32dis::AMD64_REG_RDI;
const uint DEST = ia32dis::AMD64_REG_R8;
const uint CARRY = ia32dis::AMD64_REG_R9;

// The block of one operation of 'bits' bits, at the guest address
void buildIntegerBlock(SemanticBlock& block, SemanticOperation::Operation operation,
                       uint bits, SemanticOperation::Behavior behavior, bool isBinary)
{
    const SemanticType type = SemanticType::integer(bits);
    const SemanticOperand x1 = SemanticOperand::registerOperand(SRC0, type);
    const SemanticOperand x2 = SemanticOperand::registerOperand(SRC1, type);
    const SemanticOperand x3 = SemanticOperand::registerOperand(DEST, type);
    block.beginGuestInstruction(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS), 4);
    SemanticInstruction instruction = isBinary ?
        SemanticInstruction(operation, type, x3, x1, x2) :
        SemanticInstruction(operation, type, x3, x1);
    instruction.setBehavior(behavior);
    block.append(instruction);
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS + 4));
}

// The block of OP_ADD_CARRY or OP_SUBTRACT_BORROW: DEST = SRC0 op SRC1 op carry.
// The carry is the register CARRY when constantCarry is negative, else a constant
void buildCarryBlock(SemanticBlock& block, uint bits, int constantCarry,
                     SemanticOperation::Operation operation)
{
    const SemanticType type = SemanticType::integer(bits);
    const SemanticType boolean = SemanticType::integer(1);
    const SemanticOperand x1 = SemanticOperand::registerOperand(SRC0, type);
    const SemanticOperand x2 = SemanticOperand::registerOperand(SRC1, type);
    const SemanticOperand x3 = SemanticOperand::registerOperand(DEST, type);
    const SemanticOperand carry = (constantCarry < 0) ?
        SemanticOperand::registerOperand(CARRY, boolean) :
        SemanticOperand::immediate(constantCarry, boolean);
    block.beginGuestInstruction(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS), 4);
    block.append(SemanticInstruction(operation, type, x3, x1, x2, carry));
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS + 4));
}

// Lower one integer block and fold it
void foldIntegerBlock(GoldenSuite& suite, SemanticBlock& block)
{
    IntegerStateMap registerMap;
    foldLowering(suite, block, getAmd64Guest(), registerMap, false);
}

void foldIntegerOperation(GoldenSuite& suite, SemanticOperation::Operation operation,
                          uint bits, SemanticOperation::Behavior behavior, bool isBinary)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    buildIntegerBlock(block, operation, bits, behavior, isBinary);
    foldIntegerBlock(suite, block);
}

void foldCarryOperation(GoldenSuite& suite, SemanticOperation::Operation operation,
                        uint bits, int constantCarry)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    buildCarryBlock(block, bits, constantCarry, operation);
    foldIntegerBlock(suite, block);
}

// Every table of the integer test, every width: the divisions and remainders
// with their three behaviours, the bit operations, the high product, the
// minimum and maximum, the saturation, the carry and the borrow
GoldenSuite foldInteger(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "integer");
    static const uint widths[] = { 8, 16, 32, 64 };
    static const uint narrow[] = { 8, 16, 32 };

    static const SemanticOperation::Operation divisions[] = {
        SemanticOperation::OP_DIVIDE_UNSIGNED, SemanticOperation::OP_DIVIDE_SIGNED,
        SemanticOperation::OP_REMAINDER_UNSIGNED, SemanticOperation::OP_REMAINDER_SIGNED
    };
    static const SemanticOperation::Behavior behaviors[] = {
        SemanticOperation::BEHAVIOR_DIVIDE_FAULT,
        SemanticOperation::BEHAVIOR_DIVIDE_ZERO,
        SemanticOperation::BEHAVIOR_DIVIDE_ALL_ONES
    };
    for (uint o = 0; o < sizeof(divisions) / sizeof(divisions[0]); o++)
        for (uint b = 0; b < sizeof(behaviors) / sizeof(behaviors[0]); b++)
            for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
                foldIntegerOperation(suite, divisions[o], widths[w], behaviors[b], true);

    static const SemanticOperation::Operation bitOperations[] = {
        SemanticOperation::OP_POPULATION_COUNT, SemanticOperation::OP_COUNT_LEADING_ZEROS,
        SemanticOperation::OP_COUNT_TRAILING_ZEROS, SemanticOperation::OP_BYTE_SWAP,
        SemanticOperation::OP_BIT_REVERSE
    };
    for (uint o = 0; o < sizeof(bitOperations) / sizeof(bitOperations[0]); o++)
        for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
            foldIntegerOperation(suite, bitOperations[o], widths[w],
                                 SemanticOperation::BEHAVIOR_DEFAULT, false);

    static const uint highWidths[] = { 16, 32, 64 };
    for (uint w = 0; w < sizeof(highWidths) / sizeof(highWidths[0]); w++)
        foldIntegerOperation(suite, SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED,
                             highWidths[w], SemanticOperation::BEHAVIOR_DEFAULT, true);

    static const SemanticOperation::Operation minMax[] = {
        SemanticOperation::OP_MINIMUM_SIGNED, SemanticOperation::OP_MAXIMUM_SIGNED,
        SemanticOperation::OP_MINIMUM_UNSIGNED, SemanticOperation::OP_MAXIMUM_UNSIGNED
    };
    for (uint o = 0; o < sizeof(minMax) / sizeof(minMax[0]); o++)
        for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
            foldIntegerOperation(suite, minMax[o], widths[w],
                                 SemanticOperation::BEHAVIOR_DEFAULT, true);

    static const SemanticOperation::Operation saturate[] = {
        SemanticOperation::OP_ADD_SATURATE_SIGNED, SemanticOperation::OP_ADD_SATURATE_UNSIGNED,
        SemanticOperation::OP_SUBTRACT_SATURATE_SIGNED,
        SemanticOperation::OP_SUBTRACT_SATURATE_UNSIGNED
    };
    for (uint o = 0; o < sizeof(saturate) / sizeof(saturate[0]); o++)
    {
        foldIntegerOperation(suite, saturate[o], 64, SemanticOperation::BEHAVIOR_DEFAULT, true);
        for (uint w = 0; w < sizeof(narrow) / sizeof(narrow[0]); w++)
            foldIntegerOperation(suite, saturate[o], narrow[w],
                                 SemanticOperation::BEHAVIOR_DEFAULT, true);
    }

    // The carry in a register, and the constants 0 and 1
    for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
    {
        foldCarryOperation(suite, SemanticOperation::OP_ADD_CARRY, widths[w], -1);
        foldCarryOperation(suite, SemanticOperation::OP_ADD_CARRY, widths[w], 0);
        foldCarryOperation(suite, SemanticOperation::OP_ADD_CARRY, widths[w], 1);
        foldCarryOperation(suite, SemanticOperation::OP_SUBTRACT_BORROW, widths[w], -1);
        foldCarryOperation(suite, SemanticOperation::OP_SUBTRACT_BORROW, widths[w], 0);
        foldCarryOperation(suite, SemanticOperation::OP_SUBTRACT_BORROW, widths[w], 1);
    }
    return suite;
}

// ----------------------------------------------------------------------
// The x87 corpus lines
// ----------------------------------------------------------------------

// The instruction of a corpus line: the text before ';', without trailing
// blanks. Return false for the lines which are not an instruction
bool x87Instruction(const char* line, char* text, uint size)
{
    const char* p = line;
    while ((*p == ' ') || (*p == '\t'))
        p++;
    if ((*p == 0) || (*p == ';') || (*p == '\n') || (strncmp(p, "bits", 4) == 0))
        return false;
    uint length = 0;
    while ((p[length] != 0) && (p[length] != ';') && (p[length] != '\n') &&
           (length < size - 1))
    {
        text[length] = p[length];
        length++;
    }
    text[length] = 0;
    while ((length > 0) && (text[length - 1] == ' '))
        text[--length] = 0;
    return length > 0;
}

// Assemble, lift, legalize and lower one corpus line. A line which doesn't
// assemble is not an instruction of the corpus and is not folded
void foldX87Line(GoldenSuite& suite, const char* line)
{
    char text[256];
    if (!x87Instruction(line, text, sizeof(text)))
        return;
    cBuffer bytes;
    if (!x87::assembleInstruction(text, bytes))
        return;

    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                              IA32SemanticLifter::SEGMENTS_FLAT);
    const ArchitectureDescriptionPtr guest = lifter.getArchitecture();
    cMemoryStream stream(bytes);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_32, IA32_ADDRESS));
    OpcodePtr opcode = disassembler->next();
    if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != bytes.getSize()))
    {
        suite.addRefusal("the bytes do not decode");
        return;
    }
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
    if (!lifter.lift(opcode, block))
    {
        suite.addRefusal("the instruction does not lift");
        return;
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + bytes.getSize()));
    x87::X87RegisterMap registerMap;
    foldLowering(suite, block, guest, registerMap, false);
}

// The lines of the two x87 corpora, in file order
GoldenSuite foldX87(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "x87");
    static const char* const files[] = {
        "semantics/corpus/x87_edge.asm",
        "ia32/corpus/x87.asm"
    };
    for (uint f = 0; f < sizeof(files) / sizeof(files[0]); f++)
    {
        cList<cString> lines;
        if (!x87::readCorpusLines(files[f], lines))
        {
            suite.addRefusal("the corpus file is not found");
            continue;
        }
        for (cList<cString>::iterator l = lines.begin(); l != lines.end(); l++)
        {
            cSArray<char> text = (*l).getASCIIstring();
            foldX87Line(suite, text.getBuffer());
        }
    }
    return suite;
}

// ----------------------------------------------------------------------
// The floating point and wide tables
// ----------------------------------------------------------------------

// Every entry of the floating point table, in table order (the five parts are
// contiguous). Each entry is one block, built with the shared builder, given its
// fall through as the tests do (the ucvtf entry keeps the fall through of its
// lifted word), legalized for RV64 with the guest of the entry and lowered
GoldenSuite foldFloat(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "float");
    const floatcases::FloatCaseTable table;
    for (uint e = 0; e < table.getCount(); e++)
    {
        const floatcases::FloatCase& entry = table.getCase(e);
        const bool isArm = (entry.m_kind == floatcases::KIND_ARM64_UCVTF);
        const ArchitectureDescriptionPtr guest = floatcases::FloatCaseTable::guestOf(entry);
        SemanticBlock block(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        floatcases::FloatCaseTable::buildBlock(entry, block);
        if (!isArm)
        {
            block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, GOLDEN_ADDRESS + 4));
        }
        if (isArm)
        {
            const Arm64FloatStateMap registerMap;
            foldLowering(suite, block, guest, registerMap, false);
        }
        else
        {
            const FloatStateMap registerMap;
            foldLowering(suite, block, guest, registerMap, false);
        }
    }
    return suite;
}

// Every entry of the wide table, in table order. Each block is lowered as the
// RV64 wide test lowers it: it is not legalized
GoldenSuite foldWide(const RiscvFeatureSet& features)
{
    GoldenSuite suite(features, "wide");
    const widecases::WideCaseTable table;
    const cList<widecases::WideCase>& cases = table.getCases();
    const ArchitectureDescriptionPtr guest = widecases::guestArchitecture();
    const WideStateMap registerMap;
    for (cList<widecases::WideCase>::iterator c = cases.begin(); c != cases.end(); c++)
    {
        SemanticBlock block((*c).m_block);
        foldLowering(suite, block, guest, registerMap, false, false);
    }
    return suite;
}

// ----------------------------------------------------------------------
// The test object
// ----------------------------------------------------------------------

// The feature sets of the golden record: the base RV64GC, and RV64GC with Zba
// and Zbb added to it
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

RiscvFeatureSet zbaZbbFeatures()
{
    RiscvFeatureSet features = baseFeatures();
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

class TestObjectTestRV64LoweringGolden : public cTestObject {
public:
    TestObjectTestRV64LoweringGolden() : m_failures(0) {}

    virtual void test()
    {
        const RiscvFeatureSet base = baseFeatures();
        const RiscvFeatureSet zbaZbb = zbaZbbFeatures();

        check(foldRv64i(base), 230, 0, 0x4ae4e0597518499c);
        check(foldRiscvSuite("rv64gc", false, base), 1170, 0, 0x7a94c343c8583b5c);
        check(foldRiscvSuite("rv64gc-module", true, base), 1183, 0, 0x694aebc88c06999d);
        check(foldArm64(base), 5426, 1946, 0x8464f74157893398);
        check(foldArm64Carry(base), 12, 0, 0xa381d68d358de2c4);
        check(foldIa32Carry(base), 6, 0, 0xc0b6f099db6eb08f);
        check(foldInteger(base), 127, 0, 0x572eeac2eeb285ad);
        check(foldX87(base), 145, 7890, 0x3f6262d1624d41dc);
        check(foldFloat(base), 570, 0, 0x94d972e55d516f69);
        check(foldWide(base), 1911, 106, 0x0ce7795a3c1ffd22);

        check(foldRv64i(zbaZbb), 230, 0, 0xb0e1fb7bcc22eca3);
        check(foldRiscvSuite("rv64gc", false, zbaZbb), 1170, 0, 0x99f2481b515e0618);
        check(foldRiscvSuite("rv64gc-module", true, zbaZbb), 1183, 0, 0xcc45832fbfeb34cb);
        check(foldArm64(zbaZbb), 5426, 1946, 0x5ef7c1b9c3546a08);
        check(foldArm64Carry(zbaZbb), 12, 0, 0xa381d68d358de2c4);
        check(foldIa32Carry(zbaZbb), 6, 0, 0x071fea6e460028b2);
        check(foldInteger(zbaZbb), 127, 0, 0x2a9294126708cf8c);
        check(foldX87(zbaZbb), 145, 7890, 0x3f6262d1624d41dc);
        check(foldFloat(zbaZbb), 570, 0, 0x94d972e55d516f69);
        check(foldWide(zbaZbb), 1911, 106, 0xa86549dbd05f065c);

        TESTS_ASSERT(m_failures == 0);
        cout << "RV64 lowering golden tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // Print the suite and compare it with the recorded values (the blocks, the
    // refusals and the hash)
    void check(const GoldenSuite& suite, uint blocks, uint refused, uint64 hash)
    {
        char line[200];
        snprintf(line, sizeof(line), "golden %s: %llu blocks, %llu refused, hash 0x%016llx",
                 suite.getName(), (unsigned long long)suite.getBlocks(),
                 (unsigned long long)suite.getRefused(),
                 (unsigned long long)suite.getHash());
        cout << line << endl;
        // As in TestSemanticLoweringGolden.cpp: the numbers of the temporaries
        // of the lifted blocks follow the order in which the compiler evaluates
        // the arguments of a call, so the hash is that of the compilers which
        // evaluate them from left to right. With the others only the counts
        // are checked
#if defined(__clang__)
        const bool isHashChecked = true;
#else
        const bool isHashChecked = false;
#endif
        if ((suite.getBlocks() == blocks) && (suite.getRefused() == refused) &&
            (!isHashChecked || (suite.getHash() == hash)))
            return;
        fprintf(stderr, "TestRV64LoweringGolden: %s differs: actual %llu blocks, "
                "%llu refused, hash 0x%016llx; expected %llu blocks, %llu refused, "
                "hash 0x%016llx\n", suite.getName(),
                (unsigned long long)suite.getBlocks(),
                (unsigned long long)suite.getRefused(),
                (unsigned long long)suite.getHash(),
                (unsigned long long)blocks, (unsigned long long)refused,
                (unsigned long long)hash);
        m_failures++;
    }

    uint m_failures;
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringGolden g_globalTestRV64LoweringGolden;
