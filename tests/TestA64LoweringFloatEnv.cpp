/*
 * TestA64LoweringFloatEnv.cpp
 *
 * Tests of the float control register rule of the SemanticLegalizer. The A64
 * target takes its float environment from the entry state of a block, so a
 * block where an operation that depends on the environment follows a write of
 * the guest control register (RISC-V fcsr, ARM FPCR, IA-32 MXCSR) is refused
 * with "the float control register is written inside the block". The AMD64
 * target follows the control register and must keep lowering the same block.
 *
 *   Part 1  RISC-V (fsrm, csrw fcsr, then a dynamic or a static float
 *           operation): the dynamic operation after the write is refused, the
 *           static one is accepted, and so is the write at the end.
 *   Part 2  ARM (msr fpcr, then frinti or fadd, which read the flush to zero
 *           field): refused after the write, accepted before it, at the end of
 *           the block, or before an integer operation.
 *   Part 3  IA-32 / AMD64 (ldmxcsr, then addss): refused for the A64 target,
 *           accepted for the AMD64 target.
 *
 * Every row compares the outcome of the legalizer with the expected one: the
 * legalization is accepted, refused with the rule text, or refused for another
 * reason (which is a failure of the row). The encodings are the ones of the
 * architecture manuals; the lifted blocks are checked by the outcome only.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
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
#include "dismount/proc/arm/A64Lowering.h"

namespace {

// The text of the refusal of the rule
const char* const FLOAT_CONTROL_TEXT =
                        "the float control register is written inside the block";

// The outcomes of the legalizer on a block
enum Outcome {
    OUTCOME_ACCEPTED,
    OUTCOME_REFUSED_FLOAT_CONTROL,
    OUTCOME_REFUSED_OTHER
};

const char* outcomeName(Outcome outcome)
{
    switch (outcome)
    {
    case OUTCOME_ACCEPTED: return "accepted";
    case OUTCOME_REFUSED_FLOAT_CONTROL: return "refused (float control)";
    default: return "refused (other reason)";
    }
}

// The addresses of the lifted blocks
const uint64 RISCV_ADDRESS = 0x10000;
const uint64 ARM_ADDRESS = 0x1000;
const uint64 IA32_ADDRESS = 0x401000;

// The A64 target of the rule (the description of the lowering)
ArchitectureDescriptionPtr getA64Target()
{
    A64Lowering lowering;
    return lowering.getTarget();
}

// Legalize 'block' for 'target' and return the outcome
Outcome legalizeOutcome(const ArchitectureDescriptionPtr& guest,
                        const ArchitectureDescriptionPtr& target,
                        SemanticBlock& block)
{
    SemanticLegalizer legalizer(guest, target);
    try
    {
        legalizer.legalize(block);
        return OUTCOME_ACCEPTED;
    } catch (cException& e)
    {
        cString message(e.getMessage());
        cSArray<char> ascii = message.getASCIIstring();
        if (strstr(ascii.getBuffer(), FLOAT_CONTROL_TEXT) != NULL)
            return OUTCOME_REFUSED_FLOAT_CONTROL;
        return OUTCOME_REFUSED_OTHER;
    }
}

// The RISC-V guest: RV64GC with the floating point extensions
ArchitectureDescriptionPtr getRiscvGuest()
{
    return ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
}

// Decode and lift the RV64 words at RISCV_ADDRESS. False when one doesn't
// decode or lift
bool liftRiscv(const ArchitectureDescriptionPtr& guest, const uint32* words,
               uint count, SemanticBlock& block)
{
    RiscvSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64, guest);
    uint64 pc = RISCV_ADDRESS;
    for (uint i = 0; i < count; i++)
    {
        RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(
                RiscvInstructionSet::RISCV_RV64, words[i], 4, pc,
                RiscvFeatureSet::all());
        if (decoded.getPointer() == NULL)
            return false;
        OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
        if (!lifter.lift(opcode, block))
            return false;
        pc += 4;
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, pc));
    return true;
}

// The ARM guest: AArch64 with the default vector and streaming lengths
ArchitectureDescriptionPtr getArmGuest()
{
    return ArchitectureDescriptionPtr(new Arm64Architecture(128, 128));
}

OpcodePtr asOpcode(const ArmOpcodePtr& opcode)
{
    return OpcodePtr((Opcode*)opcode.getPointer(), SMARTPTR_DESTRUCT_NONE);
}

// Decode and lift the AArch64 words at ARM_ADDRESS. False when one doesn't
// decode or lift
bool liftArm(const ArchitectureDescriptionPtr& guest, const uint32* words,
             uint count, SemanticBlock& block)
{
    ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, guest);
    uint64 pc = ARM_ADDRESS;
    for (uint i = 0; i < count; i++)
    {
        ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
                ArmInstructionSet::ARM_A64, words[i], 4, pc,
                ArmFeatureSet::all());
        if (decoded.getPointer() == NULL)
            return false;
        if (!lifter.lift(asOpcode(decoded), block))
            return false;
        pc += 4;
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_64, pc));
    return true;
}

// Lift one AMD64 instruction of 'bytes' (exactly 'size' bytes) at IA32_ADDRESS
bool liftAmd64(const uint8* bytes, uint size, uint64 address,
               SemanticBlock& block)
{
    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    cBuffer buffer(bytes, size);
    cMemoryStream stream(buffer);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_AMD_64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, address));
    OpcodePtr opcode = disassembler->next();
    if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != size))
        return false;
    return lifter.lift(opcode, block);
}

// The AMD64 guest
ArchitectureDescriptionPtr getAmd64Guest()
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

} // namespace

class TestObjectTestA64LoweringFloatEnv : public cTestObject {
public:
    TestObjectTestA64LoweringFloatEnv() : m_failures(0) {}

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        testTargetProperty();
        testRiscv();
        testArm();
        testAmd64();
        TESTS_ASSERT(m_failures == failuresBefore);
        cout << "A64 lowering float environment tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // Compare the outcome of a row with the expected one. A mismatch is a
    // failure of the row, and it prints the row
    void expect(const char* row, Outcome actual, Outcome expected)
    {
        if (actual == expected)
            return;
        char line[256];
        snprintf(line, sizeof(line), "FAILED %s: %s, expected %s", row,
                 outcomeName(actual), outcomeName(expected));
        cout << line << endl;
        m_failures++;
    }

    // Only the A64 target takes the environment at the block entry
    void testTargetProperty()
    {
        TESTS_ASSERT(getA64Target()->takesFloatEnvironmentAtEntry());
        TESTS_ASSERT(!getAmd64Guest()->takesFloatEnvironmentAtEntry());
    }

    // Part 1: RISC-V. fsrm a1 = csrrw zero, frm, a1; csrw fcsr, a1 =
    // csrrw zero, fcsr, a1; fcvt.w.d a0, fa0 with rm = dyn (7) or rtz (1);
    // fadd.d fa0, fa1, fa2 with rm = dyn; addi a2, a2, 1
    void testRiscv()
    {
        const uint32 fsrmA1 = 0x00259073;
        const uint32 csrwFcsrA1 = 0x00359073;
        const uint32 fcvtWDynamic = 0xC2057553;
        const uint32 fcvtWTowardZero = 0xC2051553;
        const uint32 faddDDynamic = 0x02C5F553;
        const uint32 addiA2 = 0x00160613;
        const ArchitectureDescriptionPtr guest = getRiscvGuest();
        const ArchitectureDescriptionPtr target = getA64Target();

        uint32 rows[3];
        // The dynamic conversion after the write: refused
        rows[0] = fsrmA1; rows[1] = fcvtWDynamic;
        expect("riscv fsrm;fcvt.w.d dyn",
               legalizeRiscv(guest, target, rows, 2),
               OUTCOME_REFUSED_FLOAT_CONTROL);
        // The write at the end of the block: accepted
        rows[0] = fsrmA1;
        expect("riscv fsrm alone", legalizeRiscv(guest, target, rows, 1),
               OUTCOME_ACCEPTED);
        // The dynamic conversion before the write: accepted
        rows[0] = fcvtWDynamic; rows[1] = fsrmA1;
        expect("riscv fcvt.w.d dyn;fsrm",
               legalizeRiscv(guest, target, rows, 2), OUTCOME_ACCEPTED);
        // A static rounding after the write doesn't read the mode: accepted
        rows[0] = fsrmA1; rows[1] = fcvtWTowardZero;
        expect("riscv fsrm;fcvt.w.d rtz",
               legalizeRiscv(guest, target, rows, 2), OUTCOME_ACCEPTED);
        // An integer operation after the write: accepted
        rows[0] = fsrmA1; rows[1] = addiA2;
        expect("riscv fsrm;addi", legalizeRiscv(guest, target, rows, 2),
               OUTCOME_ACCEPTED);
        // csrw fcsr, then a dynamic add: refused
        rows[0] = csrwFcsrA1; rows[1] = faddDDynamic;
        expect("riscv csrw fcsr;fadd.d dyn",
               legalizeRiscv(guest, target, rows, 2),
               OUTCOME_REFUSED_FLOAT_CONTROL);
        // A static conversion does not hide the write from a later dynamic
        // add: refused
        rows[0] = fsrmA1; rows[1] = fcvtWTowardZero; rows[2] = faddDDynamic;
        expect("riscv fsrm;fcvt.w.d rtz;fadd.d dyn",
               legalizeRiscv(guest, target, rows, 3),
               OUTCOME_REFUSED_FLOAT_CONTROL);
    }

    // Lift the RISC-V words and legalize them for the target
    Outcome legalizeRiscv(const ArchitectureDescriptionPtr& guest,
                          const ArchitectureDescriptionPtr& target,
                          const uint32* words, uint count)
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        if (!liftRiscv(guest, words, count, block))
            return OUTCOME_REFUSED_OTHER;
        return legalizeOutcome(guest, target, block);
    }

    // Part 2: ARM. msr fpcr, x0 = 0xD51B4400; frinti d0, d1 = 0x1E67C020;
    // fadd d0, d1, d2 = 0x1E622820; add x1, x1, x2 = 0x8B020021
    void testArm()
    {
        const uint32 msrFpcrX0 = 0xD51B4400;
        const uint32 frintiD0D1 = 0x1E67C020;
        const uint32 faddD0 = 0x1E622820;
        const uint32 addX1 = 0x8B020021;
        const ArchitectureDescriptionPtr guest = getArmGuest();
        const ArchitectureDescriptionPtr target = getA64Target();

        // frinti reads the rounding mode: refused after the write
        uint32 rows[2] = { msrFpcrX0, frintiD0D1 };
        expect("arm msr fpcr;frinti", legalizeArm(guest, target, rows, 2),
               OUTCOME_REFUSED_FLOAT_CONTROL);
        // fadd reads the flush to zero field: refused after the write
        rows[1] = faddD0;
        expect("arm msr fpcr;fadd", legalizeArm(guest, target, rows, 2),
               OUTCOME_REFUSED_FLOAT_CONTROL);
        // frinti before the write: accepted
        rows[0] = frintiD0D1;
        rows[1] = msrFpcrX0;
        expect("arm frinti;msr fpcr", legalizeArm(guest, target, rows, 2),
               OUTCOME_ACCEPTED);
        // The write at the end of the block: accepted
        expect("arm msr fpcr alone", legalizeArm(guest, target, rows + 1, 1),
               OUTCOME_ACCEPTED);
        // An integer operation after the write: accepted
        rows[0] = msrFpcrX0;
        rows[1] = addX1;
        expect("arm msr fpcr;add", legalizeArm(guest, target, rows, 2),
               OUTCOME_ACCEPTED);
    }

    Outcome legalizeArm(const ArchitectureDescriptionPtr& guest,
                        const ArchitectureDescriptionPtr& target,
                        const uint32* words, uint count)
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        if (!liftArm(guest, words, count, block))
            return OUTCOME_REFUSED_OTHER;
        return legalizeOutcome(guest, target, block);
    }

    // Part 3: IA-32 / AMD64. ldmxcsr [rax] = 0F AE 10; addss xmm0, xmm1 = F3 0F
    // 58 C1. The A64 target refuses the add after the load of MXCSR, the AMD64
    // target (which follows MXCSR) accepts the block
    void testAmd64()
    {
        static const uint8 ldmxcsr[] = { 0x0F, 0xAE, 0x10 };
        static const uint8 addss[] = { 0xF3, 0x0F, 0x58, 0xC1 };
        const ArchitectureDescriptionPtr guest = getAmd64Guest();
        const ArchitectureDescriptionPtr amd64 = getAmd64Guest();

        expect("amd64 ldmxcsr;addss on A64",
               legalizeAmd64(guest, getA64Target(), ldmxcsr, 3, addss, 4),
               OUTCOME_REFUSED_FLOAT_CONTROL);
        expect("amd64 ldmxcsr;addss on AMD64",
               legalizeAmd64(guest, amd64, ldmxcsr, 3, addss, 4),
               OUTCOME_ACCEPTED);
        expect("amd64 ldmxcsr alone on A64",
               legalizeAmd64(guest, getA64Target(), ldmxcsr, 3, NULL, 0),
               OUTCOME_ACCEPTED);
        expect("amd64 addss;ldmxcsr on A64",
               legalizeAmd64(guest, getA64Target(), addss, 4, ldmxcsr, 3),
               OUTCOME_ACCEPTED);
    }

    Outcome legalizeAmd64(const ArchitectureDescriptionPtr& guest,
                          const ArchitectureDescriptionPtr& target,
                          const uint8* first, uint firstSize,
                          const uint8* second, uint secondSize)
    {
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        if (!liftAmd64(first, firstSize, IA32_ADDRESS, block))
            return OUTCOME_REFUSED_OTHER;
        if ((second != NULL) &&
            !liftAmd64(second, secondSize, IA32_ADDRESS + firstSize, block))
            return OUTCOME_REFUSED_OTHER;
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64,
                IA32_ADDRESS + firstSize + ((second != NULL) ? secondSize : 0)));
        return legalizeOutcome(guest, target, block);
    }

    uint m_failures;
};

// Instance test object
TestObjectTestA64LoweringFloatEnv g_globalTestA64LoweringFloatEnv;
