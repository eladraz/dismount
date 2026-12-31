/*
 * LoweringDifferential.h
 *
 * The target-neutral part of the differential tests of the lowerings. A row of
 * a guest is lifted, legalized for a target, lowered by a LoweringBackend and
 * run on the target; the same row is interpreted unlegalized (the oracle), and
 * the two states are compared: the registers of the guest (integers, flags,
 * vectors or floats, with a NaN rule), the guest memory window, and the exit
 * (a jump to a label, a branch, call or return to an address, or a trap with
 * its kind and number).
 *
 * The parts of a suite are:
 *   - a RowSource: the guest side. It holds the rows of the corpora (the test
 *     file builds the RowDesc of each row), skips and refuses rows, lifts the
 *     words of a row, gives the inputs of each case, the registers compared,
 *     the exit each row takes and the NaN rule. The guest state layout is one
 *     of the register maps below;
 *   - a LoweringBackend: the target side. It lowers a legalized block into a
 *     SemanticLoweredBlock and runs it on the state and the memory window.
 *     Amd64NativeBackend runs the code on x86-64 Linux. Other backends (A64
 *     native, the lift-back of the A64 code) implement the same interface;
 *   - a LoweringSuite: the driver. It runs the cases of each row, counts the
 *     outcomes and prints the report.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGDIFFERENTIAL_H
#define __TBA_DISMOUNT_TESTS_LOWERINGDIFFERENTIAL_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/array.h"
#include "xStl/exceptions.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/proc/arm/ArmFeatures.h"

class cVirtualMemory;

namespace loweringdiff {

// How a run left the code: to a guest label (a fall through, or a branch to a
// constant address), or to a guest address by a branch, call or return, or a
// trap. RUN_UNKNOWN is an exit the backend can't name (never expected)
// RUN_HELPER: the code left to a helper exit (a helper number of the guest).
// RUN_INSTRUCTION: the code left the whole guest instruction to the runtime
// (see compareInstructionCase)
enum RunKind { RUN_LABEL, RUN_BRANCH, RUN_CALL, RUN_RETURN, RUN_TRAP, RUN_UNKNOWN,
               RUN_HELPER, RUN_INSTRUCTION };

// The size of the state a case clears, the buffer the state lives in (at least
// the clear and the temporaries of the layouts), the cases of a row, the largest
// guest memory window and the largest number of register inputs of a case
const uint STATE_CLEAR_SIZE = 0x10000;
const uint STATE_BUFFER_SIZE = 0x40000;
const uint CASES_PER_ROW = 8;
const uint MAX_WINDOW_SIZE = 0x4000;
const uint MAX_CASE_INPUTS = 96;

// The temporary pool of the pooled differential runs (A64Lowering::setTemporaryRegisters):
// x0..x8 and x19..x26. The corpora run without pinned slots, so the whole pool is free
const uint32 TEMPORARY_POOL_ALL = 0x07F801FFu;

// The guest memory window of a run: the bytes of the window, which the run
// reads and writes, the guest address of the first byte, and the module base
// (zero for absolute code; the code of a module addresses its labels relative
// to it)
class RowMemory {
public:
    RowMemory() : m_bytes(NULL), m_size(0), m_base(0), m_moduleBase(0) {}
    RowMemory(uint8* bytes, uint size, uint64 base, uint64 moduleBase = 0) :
        m_bytes(bytes), m_size(size), m_base(base), m_moduleBase(moduleBase) {}
    uint8* m_bytes;
    uint m_size;
    uint64 m_base;
    uint64 m_moduleBase;
};

// The outcome of a run of lowered code
struct RunResult {
    RunResult() : m_ran(false), m_error(NULL), m_kind(RUN_UNKNOWN), m_address(0),
                  m_trapKind(0), m_trapNumber(0), m_helperNumber(0) {}
    // False when the host gave no code to run (no run happened)
    bool m_ran;
    // A failure of the run itself (the code could not be followed to its exit,
    // an instruction did not lift): the case fails with this text. NULL when none
    const char* m_error;
    // The kind of exit
    RunKind m_kind;
    // The guest address the run left to (the next address of the interpreter)
    uint64 m_address;
    // The kind and the number of a trap (RUN_TRAP)
    uint64 m_trapKind;
    uint64 m_trapNumber;
    // The helper number of a helper exit (RUN_HELPER)
    uint64 m_helperNumber;
};

/*
 * The target of a lowering test. Lowering turns a legalized block into code;
 * running it reads and writes the guest state and the guest memory window the
 * way the register map says:
 *   - the state is the block of the map's offsets, addressed through the host
 *     register stateRegister() (the lowering contract: the map must use it);
 *   - the memory window is addressed through memoryBaseRegister(), the bias
 *     (the window's address minus its guest base) is the value of that register;
 *   - the exit reason and the program counter of a run are the state slots of
 *     the map (getExitReasonOffset(), getProgramCounterOffset()); a label exit
 *     stores the label's address relative to the module base.
 * Code is lowered first, and run afterwards with the block lowered by the same
 * backend (run() may link it on the first use). run() is not thread safe for a
 * block not run before: run it once on one thread first.
 */
class LoweringBackend {
public:
    virtual ~LoweringBackend() {}

    // The name of the backend, for the messages
    virtual cString name() const = 0;

    // The target description the blocks are legalized for
    virtual ArchitectureDescriptionPtr target() const = 0;

    // Return true when the backend can run code on this host. Otherwise whyNot
    // says why (the suite prints it and runs nothing)
    virtual bool available(cString& whyNot) const = 0;

    // The host register that holds the state, and the one that holds the bias
    // of the memory window (the register contract of the lowering)
    virtual uint stateRegister() const = 0;
    virtual uint memoryBaseRegister() const = 0;

    // The module-relative mode of the code lowered from now on (see RowMemory)
    virtual void setModuleRelative(bool moduleRelative) = 0;

    // The guest architecture of the rows (the suite tells it before the rows run).
    // The A64 backends need it for the FPCR of the entry; the others ignore it
    virtual void setGuest(OpcodeSubsystems::DisassemblerType guest) { (void)guest; }

    // The mode the ROUND_DYNAMIC operations of the code run in (the guest's
    // dynamic rounding mode, from the control register the state holds). The A64
    // backends enter the code with it; the others ignore it (they run the host's
    // mode). The default of the A64 backends is ROUND_NEAREST_EVEN
    virtual void setDynamicRounding(SemanticOperation::RoundingMode mode) { (void)mode; }
    // The guest runs on one thread: the rows are legalized with the single threaded
    // guest option of the SemanticLegalizer (the default is false). Only the A64
    // backends pass it on; the others ignore it
    virtual void setSingleThreadedGuest(bool singleThreaded) { (void)singleThreaded; }
    virtual bool singleThreadedGuest() const { return false; }
    /*
     * The pinned slots of the lowering (A64Lowering::setPinnedSlots). Only the A64
     * backends run pinned code: any other backend refuses a configuration with pins
     */
    virtual void setPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots)
    {
        if (slots.getSize() != 0)
            XSTL_THROW(cException, XSTL_STRING("this backend runs no pinned slots"));
    }
    /*
     * The temporary registers of the lowering (A64Lowering::setTemporaryRegisters).
     * Only the A64 backends run a pool: any other backend refuses a non-empty one
     */
    virtual void setTemporaryRegisters(uint32 registers)
    {
        if (registers != 0)
            XSTL_THROW(cException, XSTL_STRING("this backend runs no temporary registers"));
    }

    /*
     * Lower a legalized block with the register map. Return false and the
     * refusal text when the lowering refuses the block (or the map uses other
     * registers than the contract)
     */
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal) = 0;

    /*
     * Run lowered code: the state is the state buffer (16 byte aligned), the
     * memory is the window the code addresses. The result says where the run
     * left, in guest terms. m_ran is false when the host can't map the code
     */
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory) = 0;
};

// The backend of x86-64 Linux: the lowering runs as the machine code of the host
// (the guest state in r15, the window bias in r14). Elsewhere the lowering still
// works, but run() gives no code and available() is false
class Amd64NativeBackend : public LoweringBackend {
public:
    Amd64NativeBackend();
    virtual ~Amd64NativeBackend();
    virtual cString name() const;
    virtual ArchitectureDescriptionPtr target() const;
    virtual bool available(cString& whyNot) const;
    virtual uint stateRegister() const;
    virtual uint memoryBaseRegister() const;
    virtual void setModuleRelative(bool moduleRelative);
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal);
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory);

private:
    // Link the code into executable memory (the cached block of run())
    bool link(const SemanticLoweredBlock& code);
    void unlink();

    bool m_moduleRelative;
    // The state slots of the register map of the last lowering
    uint m_pcSlot;
    uint m_exitSlot;
    // The linked block, its memory and its entry (valid while m_linked)
    bool m_linked;
    SemanticLoweredBlock m_linkedBlock;
    uint m_linkedPcSlot;
    uint m_linkedExitSlot;
    void* m_memory;
    uint m_memorySize;
    uint m_moduleSlotOffset;
    void (*m_function)(void* state, void* bias);
};

// Where the parts of an A64 image are (the offsets from its first byte): the
// lowered block, the exit stub, and the module base slot (a page of its own)
struct A64ImageLayout {
    A64ImageLayout() : m_blockOffset(0), m_exitOffset(0), m_slotOffset(0), m_size(0) {}
    uint m_blockOffset;
    uint m_exitOffset;
    uint m_slotOffset;
    uint m_size;
};

// The backend of the A64 target on arm64 Linux and Apple: the lowered block is
// placed in executable memory with an entry stub (void entry(state, bias)), an
// exit stub, and one stub per label the block refers to. The state is x28 and the
// memory bias x27. available() is false on the other hosts (SKIP reason), and
// on an arm64 host without executable memory ("SKIP: no executable memory")
class A64NativeBackend : public LoweringBackend {
public:
    A64NativeBackend();
    virtual ~A64NativeBackend();
    virtual cString name() const;
    virtual ArchitectureDescriptionPtr target() const;
    virtual bool available(cString& whyNot) const;
    virtual uint stateRegister() const;
    virtual uint memoryBaseRegister() const;
    virtual void setModuleRelative(bool moduleRelative);
    virtual void setGuest(OpcodeSubsystems::DisassemblerType guest);
    // The dynamic rounding mode the entry FPCR is built with (the default is
    // ROUND_NEAREST_EVEN); see LoweringBackend::setDynamicRounding
    virtual void setDynamicRounding(SemanticOperation::RoundingMode mode);
    // The single threaded guest option of the legalizer (see LoweringBackend)
    virtual void setSingleThreadedGuest(bool singleThreaded);
    virtual bool singleThreadedGuest() const;
    /*
     * The features the code is lowered with. The default is the features of
     * A64Lowering() (the host's), so the litmus tests can lower the baseline
     * (load-exclusive loops) on a host with FEAT_LSE too
     */
    void setFeatures(const ArmFeatureSet& features);
    /*
     * The pinned slots of the lowering (A64Lowering::setPinnedSlots). The entry
     * stub loads the pinned registers from their slots and the exit stub stores
     * them, so the run sees the slots
     */
    void setPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots);
    // The temporary registers of the lowering (see LoweringBackend)
    virtual void setTemporaryRegisters(uint32 registers);
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal);
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory);

private:
    bool link(const SemanticLoweredBlock& code);
    void unlink();

    bool m_moduleRelative;
    OpcodeSubsystems::DisassemblerType m_guest;
    SemanticOperation::RoundingMode m_dynamicMode;
    bool m_singleThreaded;
    ArmFeatureSet m_features;
    cArray<A64Lowering::PinnedSlot> m_pinnedSlots;
    // The temporary registers of the lowering (setTemporaryRegisters)
    uint32 m_temporaries;
    // The state slots of the register map of the last lowering
    uint m_pcSlot;
    uint m_exitSlot;
    // The linked block, its region and its entry (valid while m_linked)
    bool m_linked;
    SemanticLoweredBlock m_linkedBlock;
    uint m_linkedPcSlot;
    uint m_linkedExitSlot;
    OpcodeSubsystems::DisassemblerType m_linkedGuest;
    SemanticOperation::RoundingMode m_linkedDynamicMode;
    A64ImageLayout m_layout;
    cVirtualMemory* m_region;
    void (*m_function)(void* state, void* bias);
};

// The A64 target run by the lift-back: the words of the lowered block are decoded
// and lifted by the A64 lifter and interpreted, instruction by instruction, with
// the state at x28 and the window bias at x27. The stubs run as they are written
// (the label stubs store the same slots as on the host), and the run stops at the
// exit stub. Available on every host; it is never counted as a native run
class A64LiftBackBackend : public LoweringBackend {
public:
    A64LiftBackBackend();
    virtual ~A64LiftBackBackend();
    virtual cString name() const;
    virtual ArchitectureDescriptionPtr target() const;
    virtual bool available(cString& whyNot) const;
    virtual uint stateRegister() const;
    virtual uint memoryBaseRegister() const;
    virtual void setModuleRelative(bool moduleRelative);
    virtual void setGuest(OpcodeSubsystems::DisassemblerType guest);
    // The dynamic rounding mode of the entry (as A64NativeBackend)
    virtual void setDynamicRounding(SemanticOperation::RoundingMode mode);
    // The single threaded guest option of the legalizer (see LoweringBackend)
    virtual void setSingleThreadedGuest(bool singleThreaded);
    virtual bool singleThreadedGuest() const;
    // The features the code is lowered with (as A64NativeBackend::setFeatures)
    void setFeatures(const ArmFeatureSet& features);
    // The pinned slots of the lowering (see A64NativeBackend::setPinnedSlots)
    void setPinnedSlots(const cArray<A64Lowering::PinnedSlot>& slots);
    // The temporary registers of the lowering (see LoweringBackend)
    virtual void setTemporaryRegisters(uint32 registers);
    virtual bool lower(const SemanticBlock& block,
                       const SemanticRegisterMap& registerMap,
                       SemanticLoweredBlock& out, cString& refusal);
    virtual RunResult run(const SemanticLoweredBlock& code, uint8* state,
                          RowMemory& memory);

private:
    bool m_moduleRelative;
    OpcodeSubsystems::DisassemblerType m_guest;
    SemanticOperation::RoundingMode m_dynamicMode;
    bool m_singleThreaded;
    ArmFeatureSet m_features;
    cArray<A64Lowering::PinnedSlot> m_pinnedSlots;
    uint32 m_temporaries;
    uint m_pcSlot;
    uint m_exitSlot;
    // The image of the last block (valid while m_linked)
    bool m_linked;
    SemanticLoweredBlock m_linkedBlock;
    uint m_linkedPcSlot;
    uint m_linkedExitSlot;
    OpcodeSubsystems::DisassemblerType m_linkedGuest;
    SemanticOperation::RoundingMode m_linkedDynamicMode;
    A64ImageLayout m_layout;
    cBuffer m_image;
};

// A pseudo random generator of the tests: xorshift64 with a fixed seed. One
// case in four takes one of the edge values of the table
class EdgeRandom {
public:
    EdgeRandom(const uint64* edges, uint edgeCount);
    uint64 next();
    uint64 word();
private:
    uint64 m_state;
    const uint64* m_edges;
    uint m_edgeCount;
};

// The state layout of the A64 guest: x0-x30 and sp at 8 bytes,
// the flags at 8 bytes, the vector registers at 16 bytes, fpcr and fpsr; the
// temporaries at 16 bytes from 0x10000. The program counter is at 0x100, the
// exit reason at 0x110. The state register is r15, the memory base is r14
class ArmStateLayout : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const;
    virtual uint getStateRegister() const;
    virtual uint getTemporaryOffset(uint temporary) const;
    virtual uint getMemoryBaseRegister() const;
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The state layout of the RV64 guest: x0-x31 at 8 bytes, the other registers
// at 0x1000 + 8 * id, the temporaries at 16 bytes from 0x200. The program counter
// is at 0x100, the exit reason at 0x110. r15 and r14 as ArmStateLayout
class RiscvStateLayout : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const;
    virtual uint getStateRegister() const;
    virtual uint getTemporaryOffset(uint temporary) const;
    virtual uint getMemoryBaseRegister() const;
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The same layouts for the A64 target: the state register is x28 and the memory
// base x27 (the a64::Reg numbers of the lowering contract, not host registers)
class ArmA64StateLayout : public ArmStateLayout {
public:
    virtual uint getStateRegister() const { return 28; }
    virtual uint getMemoryBaseRegister() const { return 27; }
};

class RiscvA64StateLayout : public RiscvStateLayout {
public:
    virtual uint getStateRegister() const { return 28; }
    virtual uint getMemoryBaseRegister() const { return 27; }
};

// One row of a suite, as the suite gives it to the driver. m_data is the
// suite's own row data (valid during the call)
struct RowDesc {
    RowDesc() : m_text(NULL), m_index(0), m_variant(0), m_data(NULL) {}
    // The text of the row (the mnemonic first)
    const char* m_text;
    // The position of its mnemonic in the suite's table
    uint m_index;
    // A variant of the row, the suite's meaning
    uint m_variant;
    // The suite's row data
    const void* m_data;
};

// The outcome of the checks of a row before its cases
enum RowStatus { ROW_OK, ROW_SKIPPED, ROW_FAILED };

// How a register is compared: an integer (exact, of m_bits bits), a flag (bit 0),
// a 128 bit vector (with the NaN rule of the row), a 64 bit float (its NaN class)
// or an 80 bit extended value (its 64 bit significand and the 16 bit word)
enum CheckKind { CHECK_INTEGER, CHECK_FLAG, CHECK_VECTOR, CHECK_FLOAT, CHECK_EXTENDED };

// A register compared after a run, with its name for the messages
struct RegisterCheck {
    RegisterCheck() : m_guest(0), m_kind(CHECK_INTEGER), m_bits(64) { m_name[0] = 0; }
    uint m_guest;
    CheckKind m_kind;
    // The width of a CHECK_INTEGER (the other bits of the slot are not compared)
    uint m_bits;
    char m_name[16];
};

// One input of a case: a guest register with its value (the high half is used
// for the 16 byte registers) and the bytes the state holds for it
struct RegisterInput {
    uint m_guest;
    uint m_bytes;
    uint64 m_lo;
    uint64 m_hi;
};

// The inputs of a case: the registers, and the guest memory window
struct CaseInputs {
    CaseInputs() : m_count(0) {}
    // Add an input (bytes is 8 or 16)
    void add(uint guest, uint64 lo, uint64 hi = 0, uint bytes = 8);
    uint m_count;
    RegisterInput m_inputs[MAX_CASE_INPUTS];
    uint8 m_window[MAX_WINDOW_SIZE];
};

// The NaN rule of a row's vector results: the width of its scalar NaN result
// (0: none) and the width of the lanes of a vector result (0: exact lanes). The
// NaN sign and payload follow the documented deviation of each lowering
struct NanRule {
    NanRule() : m_scalarWidth(0), m_laneWidth(0) {}
    uint m_scalarWidth;
    uint m_laneWidth;
};

/*
 * The guest side of a suite. The driver calls it for each row, in this order:
 * begin() (the skips, the refusals and the setup), lift() (the row for the
 * lowering, then for the oracle of each base), then makeCase() for each case.
 * The other methods are asked once per row or once per suite.
 */
class RowSource {
public:
    virtual ~RowSource() {}

    // The guest of the lowering (the legalized copy, lifted with the suite's
    // module mode) or of the oracle (absolute); the architecture of the blocks
    virtual ArchitectureDescriptionPtr guest(bool forLowering) const = 0;
    virtual OpcodeSubsystems::DisassemblerType blockArchitecture() const = 0;
    // The code of the suite is module-relative (see RowMemory)
    virtual bool moduleRelative() const = 0;
    // The bases the rows run at: moduleBaseCount() values of moduleBase(index)
    virtual uint moduleBaseCount() const { return 1; }
    virtual uint64 moduleBase(uint index) const { (void)index; return 0; }
    // The guest address of the row, and the guest memory window of a run
    virtual uint64 rowAddress() const = 0;
    virtual uint windowSize() const = 0;
    virtual uint64 windowBase(const RowDesc& row, uint64 moduleBase) const = 0;

    // The checks of a row: the skips and the failures (reason gives the text),
    // and the setup of its cases
    virtual RowStatus begin(const RowDesc& row, cString& reason) = 0;
    // Lift the row at address into block (the next address after its words)
    virtual bool lift(const RowDesc& row, const ArchitectureDescriptionPtr& guest,
                      uint64 address, SemanticBlock& block, cString& failure) = 0;
    // The inputs of a case (case 0 is the setup)
    virtual void makeCase(const RowDesc& row, uint caseIndex, CaseInputs& inputs) = 0;
    // The exit a row takes: RUN_LABEL, RUN_BRANCH, RUN_CALL, RUN_RETURN or RUN_TRAP
    virtual RunKind expectedExit(const RowDesc& row) const = 0;
    // The NaN rule of the vector results of a row
    virtual NanRule nanRule(const RowDesc& row) const = 0;
    // True when the lowering may leave a row to an instruction exit (the row's guest
    // instruction is completed by SemanticInterpreter::runGuestInstruction)
    virtual bool instructionExitAllowed(const RowDesc& row) const { (void)row; return false; }
    // Does a refusal of the legalizer or the lowering skip the row (reason set)
    virtual bool refusalSkip(const RowDesc& row, const cString& refusal,
                             cString& reason) const = 0;
    // The registers compared after each run (in order)
    virtual void registerChecks(cList<RegisterCheck>& checks) const = 0;
    // The register map of the state
    virtual const SemanticRegisterMap& registerMap() const = 0;
    // Does an interpreter trap count as an exit of the row whatever its expected
    // exit (the trap is then compared as a trap)
    virtual bool interpreterTrapIsExit() const = 0;
    // Is an indirect branch to a constant address allowed to exit by its label
    // (the module code folds it into a direct jump)
    virtual bool foldedLabelAllowed() const = 0;
};

// The report of a suite: the prefixes of its lines and its mnemonics
struct SuiteConfig {
    // The prefix of the failure messages on stderr
    const char* m_tag;
    // The line of the rows ("arm64 rows", "riscv module rows")
    const char* m_rowsLabel;
    // The line of the rows when the backend is not available
    const char* m_unavailableLabel;
    // The label of the skip and coverage lines ("arm64", "riscv")
    const char* m_label;
    // The line after a passing suite ("Semantic lowering arm64 tests passed")
    const char* m_passedLine;
    // The mnemonics of the suite (each needs a passing row)
    const char* const* m_mnemonics;
    uint m_mnemonicCount;
    // The coverage lines count the rows refused for a rounding mode
    bool m_countsRoundingRefusals;
    // The lowering covers part of the rows: the refused rows are skipped with
    // their reason, each reason is counted in the report, and a mnemonic needs
    // no passing row (the A64 suites while the lowering groups land)
    bool m_partialLowering;
};

// The driver of a suite: runs the rows, counts them and reports them
class LoweringSuite {
public:
    LoweringSuite(const SuiteConfig& config, RowSource& source,
                  LoweringBackend& backend);

    // Return true when the backend can run code. Otherwise print the
    // unavailable line and return false: the suite runs no row
    bool available();

    // Run one row: its cases on the backend against the oracle, and count it
    void runRow(const RowDesc& row);

    // Print the rows and the coverage, then check the suite (the asserts)
    void report();

    // The rows that ran (passed or failed) and the rows that passed
    uint runRows() const { return m_run; }
    uint passedRows() const { return m_passedRows; }

private:
    // The skip reasons of the suite and the rows each one skipped
    struct ReasonCount {
        cString m_reason;
        uint m_count;
    };

    void countSkip(const RowDesc& row, const cString& reason);
    void reportFailure(const RowDesc& row, const char* message);
    void reportCase(const RowDesc& row, const char* message);
    // The cases of a row at one base: ROW_OK, ROW_FAILED, or ROW_SKIPPED (reason)
    RowStatus runCases(const RowDesc& row, uint64 moduleBase, const SemanticBlock& oracle,
                       const SemanticLoweredBlock& lowered,
                       const cList<RegisterCheck>& checks, NanRule nan, cString& reason);
    bool compareCase(const RowDesc& row, const SemanticBlock& oracle,
                     const RunResult& native, const uint8* state,
                     const CaseInputs& inputs, const uint8* nativeWindow, uint64 base,
                     uint64 moduleBase, const cList<RegisterCheck>& checks, NanRule nan,
                     uint windowSize);
    bool compareExit(const RowDesc& row, const SemanticInterpreter& interpreter,
                     SemanticInterpreter::ExitReason reason, const RunResult& native);
    bool compareRegisters(const RowDesc& row, const SemanticInterpreter& interpreter,
                          const uint8* state, const cList<RegisterCheck>& checks,
                          NanRule nan);
    // A case whose code left to an instruction exit (RUN_INSTRUCTION): see the definition
    bool compareInstructionCase(const RowDesc& row, const SemanticBlock& oracle,
                           const RunResult& native, const uint8* state,
                           const CaseInputs& inputs, uint64 base,
                           const cList<RegisterCheck>& checks, NanRule nan,
                           uint windowSize, const uint8* oracleWindow,
                           const SemanticInterpreter& interpreter,
                           SemanticInterpreter::ExitReason reason);

    const SuiteConfig& m_config;
    RowSource& m_source;
    LoweringBackend& m_backend;
    // The rows that ran, failed and were skipped
    uint m_run;
    uint m_failed;
    uint m_skipped;
    // The instruction exits checked, and the ones of an interpreter trap or fault (not checked)
    uint m_instructionRuns;
    uint m_instructionUnchecked;
    uint m_passedRows;
    // The passing, skipped and rounding refused rows of each mnemonic
    cSArray<uint> m_passed;
    cSArray<uint> m_rowSkipped;
    cSArray<uint> m_roundingSkipped;
    // The skipped rows of each reason (in the order they were first seen)
    cList<ReasonCount> m_reasons;
};

/*
 * The prepared blocks: one block (a single operation, built by the test) run
 * with given guest register inputs, without a row source. The block is lowered
 * for the backend's target, the lowered code runs on the state of the register
 * map, and the unlegalized block is interpreted from the same inputs (the
 * oracle). The exit and one destination register are compared.
 */

// A register input of a prepared block: the guest register and its 64 bit value
struct PreparedInput {
    uint m_guest;
    uint64 m_value;
};

// The outcome of the interpreter on a prepared block: why it stopped, the next
// address (the trapping instruction's address for a trap), the trap kind and
// number, and the destination register masked to the width of the block
struct PreparedOutcome {
    PreparedOutcome() : m_reason(SemanticInterpreter::EXIT_FALL_THROUGH), m_next(0),
                        m_trapKind(0), m_trapNumber(0), m_destination(0) {}
    SemanticInterpreter::ExitReason m_reason;
    uint64 m_next;
    uint64 m_trapKind;
    uint64 m_trapNumber;
    uint64 m_destination;
};

// The status of a case run on a backend
enum PreparedStatus { PREPARED_PASSED, PREPARED_FAILED, PREPARED_NOT_RUN };

// Interpret an unlegalized block of the guest from the register inputs (the
// memory of the block is empty). 'destination' is the register compared, masked
// to 'bits' bits
void interpretPrepared(const ArchitectureDescriptionPtr& guest, const SemanticBlock& block,
                       const PreparedInput* inputs, uint inputCount, uint destination,
                       uint bits, PreparedOutcome& outcome);

// Legalize a copy of the block for the backend's target and lower it with the
// register map. Return false with the refusal text (the legalizer's or the
// lowering's) when either refuses the block
bool lowerPrepared(LoweringBackend& backend, const ArchitectureDescriptionPtr& guest,
                   const SemanticBlock& block, const SemanticRegisterMap& registerMap,
                   SemanticLoweredBlock& lowered, cString& refusal);

// Run the lowered block on the inputs and compare it with the oracle (the
// unlegalized block, interpreted from the same inputs): the exit (a fall through
// is a label exit to the next address; a trap is compared by its kind, number and
// address) and the destination register. 'failure' gets the difference (or the
// reason the backend gave no code, with PREPARED_NOT_RUN)
PreparedStatus runPreparedCase(LoweringBackend& backend, const SemanticLoweredBlock& lowered,
                               const SemanticRegisterMap& registerMap,
                               const SemanticBlock& oracle,
                               const ArchitectureDescriptionPtr& guest,
                               const PreparedInput* inputs, uint inputCount,
                               uint destination, uint bits, cString& failure);

} // namespace loweringdiff

#endif // __TBA_DISMOUNT_TESTS_LOWERINGDIFFERENTIAL_H
