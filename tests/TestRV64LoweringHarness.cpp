/*
 * TestRV64LoweringHarness.cpp
 *
 * The harness of the RV64 backends, checked without the lowering: small blocks are
 * assembled by hand with the RV64 emitter (RV64Emitter), wrapped as lowered blocks
 * (their words, and one reference for each external), and run on the RV64 backends.
 * The final state is checked against the values the blocks must compute:
 *   - "add": two state slots are added, the sum is stored to a third slot, and the
 *     block leaves through the label stub of its target (reason 0x1000, the pc is
 *     the target address);
 *   - "frm": the block reads frm and stores it (the entry frm of the RISC-V guest in
 *     round to nearest mode, the value of RV64Lowering::getEntryFrm());
 *   - "fault" (native only): a load from a guest address whose host address is an
 *     unmapped page. The fault catcher maps a zero page there and the access retries:
 *     exactly one repair, the loaded zero is stored, and the block exits. On the
 *     lift-back, the access is outside the window: the run fails.
 * The native runs are on a riscv64 Linux host; elsewhere they print "SKIP: <reason>".
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

using loweringdiff::RowMemory;
using loweringdiff::RunResult;
using loweringdiff::RUN_LABEL;

namespace {

// The guest window of the runs and the target of the exits
const uint64 WINDOW_GUEST_BASE = 0x80100000ULL;
const uint WINDOW_BYTES = 0x1000;
const uint64 TARGET_ADDRESS = 0x80001000ULL;
// The unmapped host page of the fault case (the guest address reaches it through the bias)
const uint64 FAULT_HOST_PAGE = 0x7E0000000000ULL;
// The state slots of the blocks: x5, x6 and x7 of the RISC-V layout
const uint SLOT_A = 0x28;
const uint SLOT_B = 0x30;
const uint SLOT_C = 0x38;

// The state and the window of the runs, 8 byte aligned slots
uint64 gState[loweringdiff::STATE_BUFFER_SIZE / 8];
uint8 gWindow[WINDOW_BYTES];

// The state slot at offset off, as an address of the buffer
uint64& slot(uint off)
{
    return *(uint64*)((uint8*)gState + off);
}

// The imm12 of a slot from s11 (the slot at off is at off - 2048)
int slotImm(uint off)
{
    const int imm = (int)off - (int)RV64Lowering::getStateBias();
    TESTS_ASSERT(rv64::RV64Emitter::fitsImm12(imm));
    return imm;
}

// The lowered block of an emitter: its words, and a reference for each external
void toBlock(rv64::RV64Emitter& emitter, SemanticLoweredBlock& block)
{
    emitter.finish();
    block = SemanticLoweredBlock();
    block.m_code = emitter.getCode();
    cList<rv64::RV64Emitter::External> externals = emitter.getExternals();
    for (cList<rv64::RV64Emitter::External>::iterator e = externals.begin(); e != externals.end(); e++)
    {
        SemanticLoweredBlock::LabelDependency dependency;
        dependency.m_name = (*e).m_name;
        dependency.m_offset = (*e).m_offset;
        dependency.m_size = 8;
        dependency.m_fixup = (uint)(*e).m_kind;
        block.m_dependencies.append(dependency);
    }
}

// The block "add": slot C = slot A + slot B, then the exit to TARGET_ADDRESS
void buildAdd(SemanticLoweredBlock& block)
{
    using namespace rv64;
    RV64Emitter e((RiscvFeatureSet()));
    e.load(WD, false, T0, S11, slotImm(SLOT_A));
    e.load(WD, false, T1, S11, slotImm(SLOT_B));
    e.op(RegOp::ADD, T0, T0, T1);
    e.store(WD, T0, S11, slotImm(SLOT_C));
    e.jumpExternal(SemanticLabel::getBlockLabel(TARGET_ADDRESS), T6);
    toBlock(e, block);
}

// The block "frm": slot C = frm, then the exit to TARGET_ADDRESS
void buildFrm(SemanticLoweredBlock& block)
{
    using namespace rv64;
    RV64Emitter e((RiscvFeatureSet()));
    e.csr(CsrOp::RS, T0, 0x002, ZERO);
    e.store(WD, T0, S11, slotImm(SLOT_C));
    e.jumpExternal(SemanticLabel::getBlockLabel(TARGET_ADDRESS), T6);
    toBlock(e, block);
}

// The block "fault": a load of the guest address g (the host address is the faulting
// page), stored to slot C, then the exit to TARGET_ADDRESS
void buildFault(SemanticLoweredBlock& block, uint64 guest)
{
    using namespace rv64;
    RV64Emitter e((RiscvFeatureSet()));
    e.moveImmediate(A0, guest);
    e.op(RegOp::ADD, A0, S10, A0);
    e.load(WD, false, T0, A0, 0);
    e.store(WD, T0, S11, slotImm(SLOT_C));
    e.jumpExternal(SemanticLabel::getBlockLabel(TARGET_ADDRESS), T6);
    toBlock(e, block);
}

// Clear the state and the window of a run
void clearRun()
{
    memset(gState, 0, sizeof(gState));
    memset(gWindow, 0, sizeof(gWindow));
}

// The memory of the runs: the window at the guest base
RowMemory windowMemory()
{
    return RowMemory(gWindow, WINDOW_BYTES, WINDOW_GUEST_BASE);
}

// The address of the window bytes as the backend addresses them (bias + guest)
uint64 windowBias()
{
    return (uint64)(uintptr_t)gWindow - WINDOW_GUEST_BASE;
}

// Check a run that left through the label of TARGET_ADDRESS, with no error
void expectLabelExit(const RunResult& result, const char* name)
{
    if (result.m_error != NULL)
        fprintf(stderr, "TestRV64LoweringHarness: %s: %s\n", name, result.m_error);
    TESTS_ASSERT(result.m_ran);
    TESTS_ASSERT(result.m_error == NULL);
    TESTS_ASSERT(result.m_kind == RUN_LABEL);
    TESTS_ASSERT(result.m_address == TARGET_ADDRESS);
}

// The add block on one backend: 5 + 7 = 12
void runAdd(loweringdiff::LoweringBackend& backend, const SemanticLoweredBlock& block,
            const char* name)
{
    clearRun();
    slot(SLOT_A) = 5;
    slot(SLOT_B) = 7;
    RowMemory memory = windowMemory();
    const RunResult result = backend.run(block, (uint8*)gState, memory);
    expectLabelExit(result, name);
    TESTS_ASSERT(slot(SLOT_C) == 12);
}

// The frm block on one backend: the entry frm of the RISC-V guest in round to nearest
void runFrm(loweringdiff::LoweringBackend& backend, const SemanticLoweredBlock& block,
            const char* name)
{
    clearRun();
    slot(SLOT_C) = 0xDEAD;
    RowMemory memory = windowMemory();
    const RunResult result = backend.run(block, (uint8*)gState, memory);
    expectLabelExit(result, name);
    const uint expected = RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                                                    SemanticOperation::ROUND_NEAREST_EVEN);
    TESTS_ASSERT(slot(SLOT_C) == expected);
}

} // namespace

class TestObjectTestRV64LoweringHarness : public cTestObject {
public:
    virtual void test()
    {
        SemanticLoweredBlock add;
        buildAdd(add);
        SemanticLoweredBlock frm;
        buildFrm(frm);

        // The lift-back runs every host: the three images must agree with the values
        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(RiscvFeatureSet::all());
        runAdd(liftBack, add, "add rv64 lift-back");
        runFrm(liftBack, frm, "frm rv64 lift-back");
        uint liftRuns = 2;

        // The fault on the lift-back: the access is outside the window, the run fails
        SemanticLoweredBlock faultOnLift;
        buildFault(faultOnLift, FAULT_HOST_PAGE - windowBias());
        clearRun();
        RowMemory memory = windowMemory();
        const RunResult failed = liftBack.run(faultOnLift, (uint8*)gState, memory);
        TESTS_ASSERT(failed.m_error != NULL);
        liftRuns++;
        printf("RV64 harness: %u lift-back runs passed\n", (unsigned)liftRuns);

        // The native runs: on a riscv64 Linux host; elsewhere SKIP with the reason
        loweringdiff::RV64NativeBackend native;
        cString whyNot;
        if (!native.available(whyNot))
        {
            cSArray<char> why = whyNot.getASCIIstring();
            printf("SKIP: TestRV64LoweringHarness native runs: %s\n", why.getBuffer());
            return;
        }
        RiscvFeatureSet hardware;
        hardware.add(RiscvFeatures::FEAT_ZBA);
        hardware.add(RiscvFeatures::FEAT_ZBB);
        native.setFeatures(hardware);
        runAdd(native, add, "add rv64 native");
        runFrm(native, frm, "frm rv64 native");

        // The fault on the native run: one repair of the faulting page, and the
        // loaded zero is stored before the exit
        SemanticLoweredBlock fault;
        buildFault(fault, FAULT_HOST_PAGE - windowBias());
        clearRun();
        slot(SLOT_C) = 0xDEAD;
        loweringdiff::RV64NativeBackend::allowFaultRepair(FAULT_HOST_PAGE, 0x1000);
        const uint64 repairsBefore = loweringdiff::RV64NativeBackend::repairedFaultCount();
        const RunResult repaired = native.run(fault, (uint8*)gState, memory);
        loweringdiff::RV64NativeBackend::allowFaultRepair(0, 0);
        expectLabelExit(repaired, "fault rv64 native");
        TESTS_ASSERT(loweringdiff::RV64NativeBackend::repairedFaultCount() == repairsBefore + 1);
        TESTS_ASSERT(slot(SLOT_C) == 0);
        printf("RV64 harness: 3 native runs passed (one repaired fault)\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

TestObjectTestRV64LoweringHarness g_globalTestRV64LoweringHarness;
