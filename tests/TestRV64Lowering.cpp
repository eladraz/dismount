/*
 * TestRV64Lowering.cpp
 *
 * Tests of the RV64 lowering skeleton:
 *
 *   - the factory returns an RV64Lowering for the RISC-V 64 bit guest, and
 *     refuses the 32 bit one;
 *   - the target description is the 128 bit RISC-V 64 processor, and the
 *     legalizer refuses a count of leading sign bits (no group writes code
 *     yet), and
 *     lowerBlock() throws naming RV64, the operation and the guest address;
 *   - the state and memory base must be s1-s11;
 *   - getEntryFrm() for three guests and the four dynamic modes, against the
 *     rm encodings of the RISC-V unprivileged specification written out here,
 *     and RMM (frm 4) for the RISC-V guests only;
 *   - getStateBias() is 2048;
 *   - the default feature set (RV64GC) and the module base symbol defaults.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// A register map: the state in s11 (x27) and the base in s10 (x26) by default,
// the guest registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n,
// none in a target register
class TestRegisterMap : public SemanticRegisterMap {
public:
    TestRegisterMap(uint state, uint base) : m_state(state), m_base(base) {}
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return m_state; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return m_base; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    uint m_state;
    uint m_base;
};

// The id of the RISC-V integer register xn of the register map
uint regId(uint n)
{
    return (uint)riscvdis::RISCV_REG_X0 + n;
}

// The 64 bit immediate of the test blocks
SemanticOperand imm(int64 value)
{
    return SemanticOperand::immediate(value, SemanticType::integer(64));
}

// A block of one guest instruction at 0x1000: a count of leading sign bits of an
// immediate, an operation no group of the lowering writes yet
void buildUnlowered(SemanticBlock& block)
{
    const SemanticType type = SemanticType::integer(64);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(SemanticInstruction(SemanticOperation::OP_COUNT_LEADING_SIGN_BITS, type,
                                     block.newTemporary(type), imm(1), imm(2)));
}

// The guests of getEntryFrm() and the dynamic modes, with their frm values
const OpcodeSubsystems::DisassemblerType FRM_GUESTS[] = {
    OpcodeSubsystems::DISASSEMBLER_RISCV_64,
    OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
    OpcodeSubsystems::DISASSEMBLER_INTEL_32
};
const uint FRM_GUESTS_COUNT = sizeof(FRM_GUESTS) / sizeof(FRM_GUESTS[0]);

// The rm encodings of the four dynamic modes: RNE 000, RTZ 001, RDN 010, RUP 011
struct FrmExpectation {
    SemanticOperation::RoundingMode m_mode;
    uint m_frm;
};
const FrmExpectation FRM_TABLE[] = {
    { SemanticOperation::ROUND_NEAREST_EVEN,    0 },
    { SemanticOperation::ROUND_TOWARD_ZERO,     1 },
    { SemanticOperation::ROUND_TOWARD_NEGATIVE, 2 },
    { SemanticOperation::ROUND_TOWARD_POSITIVE, 3 }
};
const uint FRM_TABLE_COUNT = sizeof(FRM_TABLE) / sizeof(FRM_TABLE[0]);

class TestObjectTestRV64Lowering : public cTestObject {
public:
    // The factory returns an RV64Lowering for the 64 bit guest, and has no
    // lowering for the 32 bit one
    void testFactory()
    {
        SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        TESTS_ASSERT(dynamic_cast<RV64Lowering*>(lowering.getPointer()) != NULL);
        TESTS_EXCEPTION(SemanticLoweringFactory::getLowering(
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_32));
    }

    // The target is the 128 bit RISC-V 64 processor
    void testTarget()
    {
        RV64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        TESTS_ASSERT(target->getType() == OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        TESTS_ASSERT(target->getMaximumVectorBits() == 128);
        TESTS_ASSERT(target->isLittleEndian());
        TESTS_ASSERT(target->takesFloatEnvironmentAtEntry());
    }

    // The legalizer refuses a count of leading sign bits for the RV64 target (no
    // group writes it yet), and lowerBlock() throws a failure which names RV64, the
    // operation and the guest address
    void testRefusals()
    {
        ArchitectureDescriptionPtr guest = ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        RV64Lowering lowering;
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        buildUnlowered(block);

        SemanticLegalizer legalizer(guest, lowering.getTarget());
        bool refused = false;
        cString message;
        XSTL_TRY
        {
            legalizer.legalize(block);
        }
        XSTL_CATCH(cException& e)
        {
            refused = true;
            message = cString(e.getMessage());
        }
        TESTS_ASSERT(refused);
        TESTS_ASSERT(message.find(cString("not supported")) < message.length());

        SemanticBlock lowered(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        buildUnlowered(lowered);
        TestRegisterMap map(regId(27), regId(26));
        SemanticLoweredBlock result;
        bool thrown = false;
        cString text;
        XSTL_TRY
        {
            lowering.lowerBlock(lowered, map, result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            text = cString(e.getMessage());
        }
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(text.find(cString("RV64 lowering: operation")) < text.length());
        TESTS_ASSERT(text.find(cString("at guest 0x1000")) < text.length());
    }

    // The state and the memory base are validated: s1-s11 only, distinct
    void testRegisterMap()
    {
        RV64Lowering lowering;
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        buildUnlowered(block);
        SemanticLoweredBlock result;

        // s0 (x8) is not a state register; x10 (a0) is not a base register
        TestRegisterMap badState(regId(8), regId(26));
        TestRegisterMap badBase(regId(27), regId(10));
        TestRegisterMap sameRegister(regId(27), regId(27));
        const TestRegisterMap* maps[] = { &badState, &badBase, &sameRegister };
        const uint MAPS_COUNT = sizeof(maps) / sizeof(maps[0]);
        for (uint m = 0; m < MAPS_COUNT; m++)
        {
            bool refused = false;
            cString text;
            XSTL_TRY
            {
                lowering.lowerBlock(block, *maps[m], result);
            }
            XSTL_CATCH(cException& e)
            {
                refused = true;
                text = cString(e.getMessage());
            }
            TESTS_ASSERT(refused);
            if (m < 2)
                TESTS_ASSERT(text.find(cString("the state and memory base must be s1-s11")) <
                             text.length());
        }
    }

    // getEntryFrm() for the guests and the dynamic modes; RMM is checked below
    void testEntryFrm()
    {
        uint checked = 0;
        for (uint m = 0; m < FRM_TABLE_COUNT; m++)
            for (uint g = 0; g < FRM_GUESTS_COUNT; g++)
            {
                TESTS_ASSERT(RV64Lowering::getEntryFrm(FRM_GUESTS[g],
                                FRM_TABLE[m].m_mode) == FRM_TABLE[m].m_frm);
                checked++;
            }
        TESTS_ASSERT(checked == 12);

        // RMM is frm 4 on a RISC-V guest (32 and 64 bit); the ARM and IA-32
        // control registers have no RMM, so the guests of those are refused
        TESTS_ASSERT(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                                SemanticOperation::ROUND_NEAREST_AWAY) == 4);
        TESTS_ASSERT(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_RISCV_32,
                                SemanticOperation::ROUND_NEAREST_AWAY) == 4);
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
                                SemanticOperation::ROUND_NEAREST_AWAY));
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                SemanticOperation::ROUND_NEAREST_AWAY));
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                SemanticOperation::ROUND_NEAREST_AWAY));
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                                SemanticOperation::ROUND_TO_ODD));
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                                SemanticOperation::ROUND_DYNAMIC));
        TESTS_EXCEPTION(RV64Lowering::getEntryFrm(OpcodeSubsystems::DISASSEMBLER_ARM_64_BE,
                                SemanticOperation::ROUND_NEAREST_EVEN));
    }

    // The state register holds the state plus 2048
    void testStateBias()
    {
        TESTS_ASSERT(RV64Lowering::getStateBias() == 2048);
    }

    // The default features are RV64GC (no Zba), the near links are off, and
    // the module base symbol and the module mode have their defaults
    void testFeaturesAndModuleBase()
    {
        RV64Lowering lowering;
        TESTS_ASSERT(lowering.getFeatures().has(RiscvFeatures::FEAT_M));
        TESTS_ASSERT(lowering.getFeatures().has(RiscvFeatures::FEAT_F));
        TESTS_ASSERT(lowering.getFeatures().has(RiscvFeatures::FEAT_D));
        TESTS_ASSERT(lowering.getFeatures().has(RiscvFeatures::FEAT_ZAAMO));
        TESTS_ASSERT(!lowering.getFeatures().has(RiscvFeatures::FEAT_ZBA));
        TESTS_ASSERT(!lowering.isNearLinks());
        TESTS_ASSERT(lowering.getModuleBaseSymbol() == cString("dismount_module_base"));
        TESTS_ASSERT(!lowering.isModuleRelative());

        lowering.setNearLinks(true);
        lowering.setModuleRelative(true);
        lowering.setModuleBaseSymbol(cString("module_base"));
        TESTS_ASSERT(lowering.isNearLinks());
        TESTS_ASSERT(lowering.isModuleRelative());
        TESTS_ASSERT(lowering.getModuleBaseSymbol() == cString("module_base"));
        TESTS_EXCEPTION(lowering.setModuleBaseSymbol(cString("B_1000")));
        TESTS_EXCEPTION(lowering.setModuleBaseSymbol(cString("")));
    }

    virtual void test()
    {
        testFactory();
        testTarget();
        testRefusals();
        testRegisterMap();
        testEntryFrm();
        testStateBias();
        testFeaturesAndModuleBase();
        printf("RV64 lowering skeleton tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64Lowering g_globalTestRV64Lowering;
