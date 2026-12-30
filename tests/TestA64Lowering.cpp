/*
 * TestA64Lowering.cpp
 *
 * Tests of the A64 lowering skeleton:
 *
 *   - the factory returns an A64Lowering for the little endian ARM64 guest, and
 *     refuses the big endian one;
 *   - the target description covers the core operations (NOP, HINT, LABEL, the
 *     branches, traps and helpers) for every type, and no other operation, so
 *     the legalizer refuses a RISC-V bit deposit for the A64 target, and lowerBlock()
 *     throws naming A64;
 *   - getEntryFpcr() for the guests and the rounding modes, against the
 *     constants written out here (RMode in bits 23:22, DN in bit 25);
 *   - patchFixup() for each fixup kind, against the words of the Arm ARM
 *     encodings (the expected words are written out here);
 *   - the feature set and the module base symbol defaults and setters.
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
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "xStl/os/processorFeatures.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The state and memory base registers of the test register map
const uint TEST_STATE_REGISTER = 28;
const uint TEST_BASE_REGISTER = 27;

// A register map: state in x28, base in x27, the guest registers at
// 0x100 + 8 * id and the temporaries at 0x300 + 16 * n, none in a target
// register
class TestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return TEST_STATE_REGISTER; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return TEST_BASE_REGISTER; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The 64 bit immediate of the test blocks
SemanticOperand imm(int64 value)
{
    return SemanticOperand::immediate(value, SemanticType::integer(64));
}

// A block of one RISC-V guest instruction at 0x1000: a bit deposit of immediates
// (no group of the A64 target lowers it)
void buildRiscvBitDeposit(SemanticBlock& block)
{
    const SemanticType type = SemanticType::integer(64);
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(SemanticInstruction(SemanticOperation::OP_BIT_DEPOSIT, type,
                                     block.newTemporary(type), imm(1), imm(2)));
}

// The guests of getEntryFpcr(): the ones without DN, and the RISC-V ones
const OpcodeSubsystems::DisassemblerType NO_DN_GUESTS[] = {
    OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
    OpcodeSubsystems::DISASSEMBLER_INTEL_32,
    OpcodeSubsystems::DISASSEMBLER_AMD_64
};
const OpcodeSubsystems::DisassemblerType DN_GUESTS[] = {
    OpcodeSubsystems::DISASSEMBLER_RISCV_32,
    OpcodeSubsystems::DISASSEMBLER_RISCV_64
};

// Expected FPCR of the four representable modes, with and without DN (the
// RMode field is bits 23:22: 0x00400000 is 01, 0x00800000 is 10, 0x00C00000 is 11)
struct FpcrExpectation {
    SemanticOperation::RoundingMode m_mode;
    uint32 m_withoutDn;
    uint32 m_withDn;
};
const FpcrExpectation FPCR_TABLE[] = {
    { SemanticOperation::ROUND_NEAREST_EVEN,    0x00000000, 0x02000000 },
    { SemanticOperation::ROUND_TOWARD_ZERO,     0x00C00000, 0x02C00000 },
    { SemanticOperation::ROUND_TOWARD_POSITIVE, 0x00400000, 0x02400000 },
    { SemanticOperation::ROUND_TOWARD_NEGATIVE, 0x00800000, 0x02800000 }
};
const uint FPCR_TABLE_COUNT = sizeof(FPCR_TABLE) / sizeof(FPCR_TABLE[0]);

// The modes with no RMode field
const SemanticOperation::RoundingMode NO_FIELD_MODES[] = {
    SemanticOperation::ROUND_NEAREST_AWAY,
    SemanticOperation::ROUND_TO_ODD,
    SemanticOperation::ROUND_DYNAMIC
};
const uint NO_FIELD_MODES_COUNT = sizeof(NO_FIELD_MODES) / sizeof(NO_FIELD_MODES[0]);

// One fixup kind: a word with a zero field (the base encoding), the place and
// the target addresses, and the word once the field is written (hand-computed
// from the Arm ARM field positions)
struct FixupVector {
    a64::FixupKind m_kind;
    uint32 m_base;
    uint64 m_place;
    uint64 m_target;
    uint32 m_expected;
};
const FixupVector FIXUP_VECTORS[] = {
    // b .+8: imm26 = 2
    { a64::FIXUP_BRANCH26,    0x14000000, 0x1000, 0x1008, 0x14000002 },
    // cbz x0, .+16: imm19 = 4 at bit 5
    { a64::FIXUP_BRANCH19,    0xB4000000, 0x1000, 0x1010, 0xB4000080 },
    // tbz w0, #0, .+8: imm14 = 2 at bit 5
    { a64::FIXUP_BRANCH14,    0x36000000, 0x1000, 0x1008, 0x36000040 },
    // adr x0, .+4: immhi = 1 at bit 5
    { a64::FIXUP_ADR21,       0x10000000, 0x1000, 0x1004, 0x10000020 },
    // adrp x0, page + 2: immlo = 2 at bit 29
    { a64::FIXUP_ADRP21,      0x90000000, 0x1000, 0x3000, 0xD0000000 },
    // add x0, x0, #0x234 (the low 12 bits of the target)
    { a64::FIXUP_ADD_LO12,    0x91000000, 0x1000, 0x1234, 0x9108D000 },
    // ldr x0, [x0, #0x238]: the byte offset over 8 at bit 10
    { a64::FIXUP_LDST64_LO12, 0xF9400000, 0x1000, 0x1238, 0xF9411C00 }
};
const uint FIXUP_VECTORS_COUNT = sizeof(FIXUP_VECTORS) / sizeof(FIXUP_VECTORS[0]);

// The word at offset 0 of a code buffer
uint32 readWord(const cBuffer& code)
{
    return (uint32)code[0] | ((uint32)code[1] << 8) |
           ((uint32)code[2] << 16) | ((uint32)code[3] << 24);
}

class TestObjectTestA64Lowering : public cTestObject {
public:
    // The factory returns an A64Lowering for the little endian guest
    void testFactory()
    {
        SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                    OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        TESTS_ASSERT(dynamic_cast<A64Lowering*>(lowering.getPointer()) != NULL);
        // The big endian guest has no lowering
        TESTS_EXCEPTION(SemanticLoweringFactory::getLowering(
                                    OpcodeSubsystems::DISASSEMBLER_ARM_64_BE));
    }

    // The core operations are covered for every type. The coverage of the other
    // operations is the test of their group (TestA64Lowering<Group>.cpp), and the
    // refusal of what no group writes is checked by testRefusals()
    void testCoreSupported()
    {
        const SemanticType types[] = {
            SemanticType::integer(1),
            SemanticType::integer(8),
            SemanticType::integer(16),
            SemanticType::integer(32),
            SemanticType::integer(64),
            SemanticType::integer(128),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::floating(SemanticType::FLOAT_DOUBLE),
            SemanticType::vector(SemanticType::integer(32), 4)
        };
        const uint SWEEP_TYPES_COUNT = sizeof(types) / sizeof(types[0]);

        // The core operations: the ones of A64Lowering.cpp's coverage table
        const SemanticOperation::Operation core[] = {
            SemanticOperation::OP_NOP, SemanticOperation::OP_HINT,
            SemanticOperation::OP_LABEL, SemanticOperation::OP_BRANCH,
            SemanticOperation::OP_BRANCH_CONDITIONAL,
            SemanticOperation::OP_BRANCH_INDIRECT, SemanticOperation::OP_CALL,
            SemanticOperation::OP_RETURN, SemanticOperation::OP_TRAP,
            SemanticOperation::OP_HELPER
        };
        const uint CORE_COUNT = sizeof(core) / sizeof(core[0]);

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        for (uint c = 0; c < CORE_COUNT; c++)
            for (uint t = 0; t < SWEEP_TYPES_COUNT; t++)
                TESTS_ASSERT(target->isSupported(core[c], types[t]));
    }

    // The legalizer refuses a RISC-V bit deposit for the A64 target, and lowerBlock()
    // throws a failure which names the target
    void testRefusals()
    {
        ArchitectureDescriptionPtr guest = ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        A64Lowering lowering;
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        buildRiscvBitDeposit(block);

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

        // The lowering of a block of one instruction throws, and names A64
        SemanticBlock lowered(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        buildRiscvBitDeposit(lowered);
        TestRegisterMap map;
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
        TESTS_ASSERT(text.find(cString("A64")) < text.length());
    }

    // The entry FPCR of each guest and each representable rounding mode
    void testEntryFpcr()
    {
        uint checked = 0;
        for (uint m = 0; m < FPCR_TABLE_COUNT; m++)
        {
            for (uint g = 0; g < 3; g++)
            {
                TESTS_ASSERT(A64Lowering::getEntryFpcr(NO_DN_GUESTS[g],
                        FPCR_TABLE[m].m_mode) == FPCR_TABLE[m].m_withoutDn);
                checked++;
            }
            for (uint g = 0; g < 2; g++)
            {
                TESTS_ASSERT(A64Lowering::getEntryFpcr(DN_GUESTS[g],
                        FPCR_TABLE[m].m_mode) == FPCR_TABLE[m].m_withDn);
                checked++;
            }
        }
        TESTS_ASSERT(checked == FPCR_TABLE_COUNT * 5);

        // A mode without an RMode field is refused for every guest
        for (uint m = 0; m < NO_FIELD_MODES_COUNT; m++)
        {
            for (uint g = 0; g < 3; g++)
                TESTS_EXCEPTION(A64Lowering::getEntryFpcr(NO_DN_GUESTS[g],
                        NO_FIELD_MODES[m]));
            for (uint g = 0; g < 2; g++)
                TESTS_EXCEPTION(A64Lowering::getEntryFpcr(DN_GUESTS[g],
                        NO_FIELD_MODES[m]));
        }
        // A guest without an entry FPCR is refused
        TESTS_EXCEPTION(A64Lowering::getEntryFpcr(
                OpcodeSubsystems::DISASSEMBLER_STRING,
                SemanticOperation::ROUND_NEAREST_EVEN));
    }

    // With FEAT_AFP the IA-32 and AMD64 entry FPCR has AH (bit 1) set; the ARM and the
    // RISC-V entries are the same as without the feature, and without the feature AH is clear
    void testEntryFpcrAfp()
    {
        ArmFeatureSet afp;
        afp.add(ArmFeatures::FEAT_AFP);
        const uint32 AH = 1u << 1;
        uint checked = 0;
        for (uint m = 0; m < FPCR_TABLE_COUNT; m++)
        {
            const SemanticOperation::RoundingMode mode = FPCR_TABLE[m].m_mode;
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
                    mode, afp) == FPCR_TABLE[m].m_withoutDn);
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                    mode, afp) == (FPCR_TABLE[m].m_withoutDn | AH));
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                    mode, afp) == (FPCR_TABLE[m].m_withoutDn | AH));
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                    mode, afp) == FPCR_TABLE[m].m_withDn);
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                    mode, ArmFeatureSet()) == FPCR_TABLE[m].m_withoutDn);
            TESTS_ASSERT(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                    mode) == FPCR_TABLE[m].m_withoutDn);
            checked += 6;
        }
        TESTS_ASSERT(checked == FPCR_TABLE_COUNT * 6);
        // The mode without an RMode field is still refused with the features
        for (uint m = 0; m < NO_FIELD_MODES_COUNT; m++)
            TESTS_EXCEPTION(A64Lowering::getEntryFpcr(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                    NO_FIELD_MODES[m], afp));
        // The host features: FEAT_AFP exactly when the processor implements FPCR.AH
        TESTS_ASSERT(A64Lowering().getFeatures().has(ArmFeatures::FEAT_AFP) ==
                     cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_AFP));
    }

    // patchFixup() writes the field of each kind, at the offset of the
    // dependency, with the value of the encoding
    void testPatchFixup()
    {
        for (uint i = 0; i < FIXUP_VECTORS_COUNT; i++)
        {
            const FixupVector& v = FIXUP_VECTORS[i];
            // The word with its zero field, as the emitter writes it, at
            // offset 0 (the external refers to the word that follows)
            a64::A64Emitter emitter;
            emitter.addExternal(cString("target"), v.m_kind);
            emitter.emit(v.m_base);
            emitter.finish();

            cBuffer code(4);
            const cBuffer& emitted = emitter.getCode();
            TESTS_ASSERT(emitted.getSize() == 4);
            for (uint b = 0; b < 4; b++)
                code[b] = emitted[b];
            TESTS_ASSERT(readWord(code) == v.m_base);

            // The reference of the emitter, as lowerBlock() records it
            SemanticLoweredBlock::LabelDependency dep;
            dep.m_name = cString("target");
            dep.m_offset = 0;
            dep.m_size = 4;
            dep.m_kind = BinaryDependencies::DEP_RELATIVE;
            dep.m_fixup = (uint)v.m_kind;

            A64Lowering::patchFixup(code, dep, v.m_place, v.m_target);
            TESTS_ASSERT(readWord(code) == v.m_expected);
        }
        TESTS_ASSERT(FIXUP_VECTORS_COUNT == 7);

        // A reference which is not a 4 byte relative field is refused
        cBuffer code(4);
        SemanticLoweredBlock::LabelDependency absolute;
        absolute.m_kind = BinaryDependencies::DEP_ABSOLUTE;
        absolute.m_size = 4;
        TESTS_EXCEPTION(A64Lowering::patchFixup(code, absolute, 0x1000, 0x1008));
    }

    // The features and the module base are the defaults, and the setters keep them
    void testFeaturesAndModuleBase()
    {
        A64Lowering lowering;
        // The large system extension is on when the host reports it
        TESTS_ASSERT(lowering.getFeatures().has(ArmFeatures::FEAT_LSE) ==
                     cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS));
        TESTS_ASSERT(!lowering.getFeatures().has(ArmFeatures::FEAT_LRCPC));
        TESTS_ASSERT(!lowering.getFeatures().has(ArmFeatures::FEAT_FP16));
        TESTS_ASSERT(lowering.getModuleBaseSymbol() == cString("dismount_module_base"));
        TESTS_ASSERT(!lowering.isModuleRelative());

        ArmFeatureSet features;
        features.add(ArmFeatures::FEAT_LSE);
        lowering.setFeatures(features);
        lowering.setModuleBaseSymbol(cString("module_base"));
        lowering.setModuleRelative(true);
        TESTS_ASSERT(lowering.getFeatures().has(ArmFeatures::FEAT_LSE));
        TESTS_ASSERT(!lowering.getFeatures().has(ArmFeatures::FEAT_FP16));
        TESTS_ASSERT(lowering.getModuleBaseSymbol() == cString("module_base"));
        TESTS_ASSERT(lowering.isModuleRelative());
    }

    virtual void test()
    {
        testFactory();
        testCoreSupported();
        testRefusals();
        testEntryFpcr();
        testEntryFpcrAfp();
        testPatchFixup();
        testFeaturesAndModuleBase();
        printf("A64 lowering skeleton tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestA64Lowering g_globalTestA64Lowering;
