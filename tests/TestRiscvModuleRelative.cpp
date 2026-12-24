/*
 * TestRiscvModuleRelative.cpp
 *
 * Tests of the position independent mode of the RISC-V lifter (see
 * RiscvArchitecture::setModuleRelative and SemanticOperand::MODULE_RELATIVE):
 * the flag of auipc, of the links of jal and jalr and of the branch targets;
 * the folds of auipc + addi (lla), of
 * auipc + ld and of auipc + jalr (call); the rules of
 * SemanticOperand::foldConstants; the value form of a flagged constant in the
 * AMD64 lowering (the base slot), the refusal of an operation without that
 * form; and the unchanged IR of the absolute mode.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/stringerStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/Semantics.h"
#include "dismount/semantics/SemanticPrinter.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/AMD64Lowering.h"

using namespace riscvdis;

namespace {

// The link address of the first instruction of every test (a module offset)
const uint64 ORIGIN = 0x1000;

// The encodings (RV64), with their assembly
const uint32 AUIPC_A0_2 = 0x00002517;     // auipc a0, 0x2
const uint32 ADDI_A0_A0_16 = 0x01050513;  // addi a0, a0, 16
const uint32 ADDI_A0_A0_2 = 0x00250513;   // addi a0, a0, 2
const uint32 LUI_A0_1 = 0x00001537;       // lui a0, 0x1
const uint32 LD_A1_8_A0 = 0x00853583;     // ld a1, 8(a0)
const uint32 ANDI_A0_A0_M16 = 0xFF057513; // andi a0, a0, -16
const uint32 MUL_A1_A0_A2 = 0x02c505b3;    // mul a1, a0, a2
const uint32 AUIPC_RA_1 = 0x00001097;     // auipc ra, 0x1
const uint32 JALR_RA_32_RA = 0x020080e7;  // jalr ra, 32(ra)
const uint32 JAL_RA_16 = 0x010000ef;      // jal ra, 16
const uint32 JAL_ZERO_16 = 0x0100006f;    // jal zero, 16
const uint32 ADD_A0_A1_A2 = 0x00c58533;   // add a0, a1, a2

// The text of the IR, for the comparisons
class BlockCapture : public cStringerStream {
public:
    BlockCapture() : cStringerStream(false) {}
    virtual void outputString(const cString& string) { m_text += string; }
    cString m_text;
};

cString printBlock(const SemanticBlock& block,
                   const ArchitectureDescription& architecture)
{
    BlockCapture output;
    SemanticPrinter::print(block, architecture, output);
    output.flush();
    return output.m_text;
}

// Return the instruction which does not own the opcode
OpcodePtr asOpcode(const RiscvOpcodePtr& opcode)
{
    return OpcodePtr((Opcode*)opcode.getPointer(), SMARTPTR_DESTRUCT_NONE);
}

// Lift the words, the first at ORIGIN, into 'block'. The architecture is
// returned for the printer and the legalizer. Return false if a word doesn't
// decode or lift
bool liftWords(const uint32* words, uint count, bool isModuleRelative,
               SemanticBlock& block, ArchitectureDescriptionPtr& architecture)
{
    RiscvArchitecture* riscv = new RiscvArchitecture(
                                RiscvInstructionSet::RISCV_RV64);
    riscv->setModuleRelative(isModuleRelative);
    architecture = ArchitectureDescriptionPtr(riscv);
    RiscvSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                               architecture);
    for (uint i = 0; i < count; i++)
    {
        RiscvOpcodePtr opcode = RiscvStreamDisassembler::decode(
                RiscvInstructionSet::RISCV_RV64, words[i], 4,
                ORIGIN + 4 * i, RiscvFeatureSet::all());
        if (opcode.getPointer() == NULL)
            return false;
        if (!lifter.lift(asOpcode(opcode), block))
            return false;
    }
    return true;
}

// The number of instructions of an operation
uint countOperation(const SemanticBlock& block, SemanticOperation::Operation op)
{
    uint count = 0;
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        if ((*i).getOperation() == op)
            count++;
    return count;
}

// Return true if an instruction of the block has a MODULE_RELATIVE operand
bool hasModuleRelative(const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if ((*i).getDestination().isModuleRelative())
            return true;
        for (uint n = 0; n < SemanticInstruction::MAX_SOURCES; n++)
            if ((*i).getSource(n).isModuleRelative())
                return true;
    }
    return false;
}

// Return true if a source of the block is the constant 'value' with the flag
bool hasConstant(const SemanticBlock& block, uint64 value, bool isRelative)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        for (uint n = 0; n < SemanticInstruction::MAX_SOURCES; n++)
        {
            const SemanticOperand& source = (*i).getSource(n);
            if (((source.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
                 (source.getKind() == SemanticOperand::KIND_GUEST_ADDRESS)) &&
                ((uint64)source.getValue() == value) &&
                (source.isModuleRelative() == isRelative))
                return true;
        }
    }
    return false;
}

// Return the last instruction of an operation (the block has one)
SemanticInstruction lastOperation(const SemanticBlock& block,
                                  SemanticOperation::Operation op)
{
    SemanticInstruction found(SemanticOperation::OP_NOP, SemanticType(),
                              SemanticOperand());
    bool isFound = false;
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if ((*i).getOperation() == op)
        {
            found = *i;
            isFound = true;
        }
    }
    TESTS_ASSERT(isFound);
    return found;
}

// The state of the lowering: the registers of the guest in the state block
class ModuleStateMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x200 + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The fold of two operands, with the 64 bit type unless 'type' is given
bool fold(SemanticOperation::Operation op, const SemanticType& type,
          const SemanticOperand& a, const SemanticOperand& b,
          SemanticOperand& result)
{
    return SemanticOperand::foldConstants(op, type, a, b, result);
}

// Return true if 'operand' is the constant 'value' (an immediate or a guest
// address) with the flag
bool isConstant(const SemanticOperand& operand, uint64 value, bool isRelative)
{
    return ((operand.getKind() == SemanticOperand::KIND_IMMEDIATE) ||
            (operand.getKind() == SemanticOperand::KIND_GUEST_ADDRESS)) &&
           ((uint64)operand.getValue() == value) &&
           (operand.isModuleRelative() == isRelative);
}

} // namespace

class TestObjectTestRiscvModuleRelative : public cTestObject {
public:
    TestObjectTestRiscvModuleRelative() {}

    // lla: auipc + addi is one constant, flagged
    void testLla()
    {
        const uint32 words[] = { AUIPC_A0_2, ADDI_A0_A0_16 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr picArchitecture;
        TESTS_ASSERT(liftWords(words, 2, true, pic, picArchitecture));
        TESTS_ASSERT(countOperation(pic, SemanticOperation::OP_ADD) == 0);
        // a0 = 0x3000@rel; a0 = 0x3010@rel
        TESTS_ASSERT(hasConstant(pic, 0x3000, true));
        TESTS_ASSERT(hasConstant(pic, 0x3010, true));

        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr absArchitecture;
        TESTS_ASSERT(liftWords(words, 2, false, absolute, absArchitecture));
        TESTS_ASSERT(countOperation(absolute, SemanticOperation::OP_ADD) == 2);
        TESTS_ASSERT(!hasModuleRelative(absolute));
    }

    // ld through auipc: the address is the constant of the load
    void testLoad()
    {
        const uint32 words[] = { AUIPC_A0_2, LD_A1_8_A0 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr architecture;
        TESTS_ASSERT(liftWords(words, 2, true, pic, architecture));
        TESTS_ASSERT(countOperation(pic, SemanticOperation::OP_ADD) == 0);
        SemanticInstruction load = lastOperation(pic, SemanticOperation::OP_LOAD);
        TESTS_ASSERT(isConstant(load.getSource(0), 0x3008, true));

        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        TESTS_ASSERT(liftWords(words, 2, false, absolute, architecture));
        TESTS_ASSERT(!hasModuleRelative(absolute));
    }

    // auipc + jalr: the call target is the flagged constant with bit 0
    // cleared, the link is the flagged next address
    void testCall()
    {
        const uint32 words[] = { AUIPC_RA_1, JALR_RA_32_RA };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr architecture;
        TESTS_ASSERT(liftWords(words, 2, true, pic, architecture));
        TESTS_ASSERT(countOperation(pic, SemanticOperation::OP_ADD) == 0);
        TESTS_ASSERT(hasConstant(pic, 0x1008, true));  // ra = pc + 8
        SemanticInstruction call = lastOperation(pic, SemanticOperation::OP_CALL);
        TESTS_ASSERT(isConstant(call.getSource(0), 0x2020, true));

        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        TESTS_ASSERT(liftWords(words, 2, false, absolute, architecture));
        TESTS_ASSERT(!hasModuleRelative(absolute));
        TESTS_ASSERT(countOperation(absolute, SemanticOperation::OP_CALL) == 1);
    }

    // jal: the link value and the call target are flagged
    void testJalLink()
    {
        const uint32 words[] = { JAL_RA_16 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr architecture;
        TESTS_ASSERT(liftWords(words, 1, true, pic, architecture));
        TESTS_ASSERT(hasConstant(pic, 0x1004, true));  // ra = pc + 4
        SemanticInstruction call = lastOperation(pic, SemanticOperation::OP_CALL);
        TESTS_ASSERT(isConstant(call.getSource(0), 0x1010, true));

        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        TESTS_ASSERT(liftWords(words, 1, false, absolute, architecture));
        TESTS_ASSERT(!hasModuleRelative(absolute));
    }

    // A plain jump: its target is flagged
    void testJump()
    {
        const uint32 words[] = { JAL_ZERO_16 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr architecture;
        TESTS_ASSERT(liftWords(words, 1, true, pic, architecture));
        SemanticInstruction branch = lastOperation(pic,
                                        SemanticOperation::OP_BRANCH);
        TESTS_ASSERT(isConstant(branch.getSource(0), 0x1010, true));
    }

    // A write which is not a constant forgets the flagged value: the add
    // after it is not folded
    void testWriteForgets()
    {
        const uint32 words[] = { AUIPC_A0_2, ADD_A0_A1_A2, ADDI_A0_A0_16 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr architecture;
        TESTS_ASSERT(liftWords(words, 3, true, pic, architecture));
        TESTS_ASSERT(countOperation(pic, SemanticOperation::OP_ADD) == 2);
        SemanticInstruction last = lastOperation(pic, SemanticOperation::OP_ADD);
        TESTS_ASSERT(last.getSource(0).getKind() ==
                     SemanticOperand::KIND_REGISTER);
    }

    // The absolute mode is unchanged: lui + addi has no flags and the IR
    // text is the same as without the mode
    void testAbsoluteUnchanged()
    {
        const uint32 words[] = { LUI_A0_1, ADDI_A0_A0_2 };
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr picArchitecture;
        TESTS_ASSERT(liftWords(words, 2, true, pic, picArchitecture));
        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr absArchitecture;
        TESTS_ASSERT(liftWords(words, 2, false, absolute, absArchitecture));
        TESTS_ASSERT(!hasModuleRelative(pic));
        TESTS_ASSERT(printBlock(pic, *picArchitecture) ==
                     printBlock(absolute, *absArchitecture));

        // The default architecture is absolute
        RiscvArchitecture defaults(RiscvInstructionSet::RISCV_RV64);
        TESTS_ASSERT(!defaults.isModuleRelative());
    }

    // The folding rules of SemanticOperand::foldConstants
    void testFoldRules()
    {
        const SemanticType t64 = SemanticType::integer(64);
        const SemanticType t32 = SemanticType::integer(32);
        const SemanticOperand rel = SemanticOperand::immediate(0x1000, t64,
                                        SemanticOperand::MODULE_RELATIVE);
        const SemanticOperand relAddress = SemanticOperand::guestAddress(
                0x1000, t64, SemanticOperand::MODULE_RELATIVE);
        const SemanticOperand relOther = SemanticOperand::immediate(0x800, t64,
                                        SemanticOperand::MODULE_RELATIVE);
        const SemanticOperand abs = SemanticOperand::immediate(0x10, t64);
        SemanticOperand result;

        // rel + abs = rel, abs + rel = rel
        TESTS_ASSERT(fold(SemanticOperation::OP_ADD, t64, rel, abs, result));
        TESTS_ASSERT(isConstant(result, 0x1010, true));
        TESTS_ASSERT(fold(SemanticOperation::OP_ADD, t64, abs, rel, result));
        TESTS_ASSERT(isConstant(result, 0x1010, true));
        TESTS_ASSERT(fold(SemanticOperation::OP_ADD, t64, relAddress, abs,
                          result));
        TESTS_ASSERT(isConstant(result, 0x1010, true));
        // rel - abs = rel
        TESTS_ASSERT(fold(SemanticOperation::OP_SUBTRACT, t64, rel, abs,
                          result));
        TESTS_ASSERT(isConstant(result, 0xFF0, true));
        // rel - rel = abs
        TESTS_ASSERT(fold(SemanticOperation::OP_SUBTRACT, t64, rel, relOther,
                          result));
        TESTS_ASSERT(isConstant(result, 0x800, false));

        // Not folded: abs - rel, rel + rel, and the other operations
        TESTS_ASSERT(!fold(SemanticOperation::OP_SUBTRACT, t64, abs, rel,
                           result));
        TESTS_ASSERT(!fold(SemanticOperation::OP_ADD, t64, rel, relOther,
                           result));
        TESTS_ASSERT(!fold(SemanticOperation::OP_AND, t64, rel,
                           SemanticOperand::immediate(-2, t64), result));
        TESTS_ASSERT(!fold(SemanticOperation::OP_MULTIPLY, t64, rel, abs,
                           result));
        TESTS_ASSERT(!fold(SemanticOperation::OP_SHIFT_LEFT, t64, rel, abs,
                           result));
        // Two absolute constants are the caller's business
        TESTS_ASSERT(!fold(SemanticOperation::OP_ADD, t64, abs, abs, result));
        // A temporary is not a constant
        TESTS_ASSERT(!fold(SemanticOperation::OP_ADD, t64, rel,
                           SemanticOperand::temporary(0, t64), result));
        // The operands must have the type of the operation
        TESTS_ASSERT(!fold(SemanticOperation::OP_ADD, t32, rel, abs, result));

        // A 32 bit operation wraps and keeps the flag
        const SemanticOperand rel32 = SemanticOperand::immediate(
                (int64)0xFFFFFFF0LL, t32, SemanticOperand::MODULE_RELATIVE);
        const SemanticOperand abs32 = SemanticOperand::immediate(0x20, t32);
        TESTS_ASSERT(fold(SemanticOperation::OP_ADD, t32, rel32, abs32,
                          result));
        TESTS_ASSERT(isConstant(result, 0x10, true));

        // The flag is part of the identity of an operand
        TESTS_ASSERT(SemanticOperand::immediate(5, t64) !=
                     SemanticOperand::immediate(5, t64,
                                                SemanticOperand::MODULE_RELATIVE));
        TESTS_ASSERT(!SemanticOperand::temporary(0, t64).isModuleRelative());
    }

    // The AMD64 lowering of a flagged constant: the lla value is lowered in the
    // value form, which reads the module base through one rip relative
    // dependency on the base slot; an AND of a flagged constant has no such
    // form and is refused by name; the absolute form lowers as before
    void testLoweringForms()
    {
        const uint32 words[] = { AUIPC_A0_2, ADDI_A0_A0_16 };
        ArchitectureDescriptionPtr host(
                    ArchitectureDescriptionFactory::getArchitecture(
                            OpcodeSubsystems::DISASSEMBLER_AMD_64));
        ModuleStateMap map;

        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr picArchitecture;
        TESTS_ASSERT(liftWords(words, 2, true, pic, picArchitecture));
        SemanticLegalizer picLegalizer(picArchitecture, host);
        picLegalizer.expandSubRegisters(pic);
        AMD64Lowering lowering;
        TESTS_ASSERT(lowering.getModuleBaseSymbol() == cString("dismount_module_base"));
        AMD64Lowering::LoweredBlock lowered;
        lowering.lowerBlock(pic, map, lowered);
        TESTS_ASSERT(lowered.m_code.getSize() > 0);
        uint slots = 0;
        for (cList<AMD64Lowering::LabelDependency>::iterator d =
                lowered.m_dependencies.begin(); d != lowered.m_dependencies.end(); d++)
        {
            if ((*d).m_name != cString("dismount_module_base"))
                continue;
            slots++;
            TESTS_ASSERT((*d).m_size == 4);
            TESTS_ASSERT((*d).m_kind == BinaryDependencies::DEP_RELATIVE);
            TESTS_ASSERT((*d).m_offset + 4 <= lowered.m_code.getSize());
        }
        // The auipc writes its value, then the addi writes the folded value:
        // each flagged move reads the base slot once
        TESTS_ASSERT(slots >= 1);

        // The absolute form of the same words has no base slot
        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr absArchitecture;
        TESTS_ASSERT(liftWords(words, 2, false, absolute, absArchitecture));
        SemanticLegalizer absLegalizer(absArchitecture, host);
        absLegalizer.expandSubRegisters(absolute);
        AMD64Lowering absoluteLowering;
        AMD64Lowering::LoweredBlock absoluteLowered;
        absoluteLowering.lowerBlock(absolute, map, absoluteLowered);
        TESTS_ASSERT(absoluteLowered.m_code.getSize() > 0);
        // (its only dependency is the fall-through label, no base slot)
        for (cList<AMD64Lowering::LabelDependency>::iterator d =
                absoluteLowered.m_dependencies.begin();
             d != absoluteLowered.m_dependencies.end(); d++)
            TESTS_ASSERT((*d).m_name != cString("dismount_module_base"));

        // An AND of a flagged constant is lowered in the value form: the base
        // is read into the scratch register before the operation
        const uint32 andWords[] = { AUIPC_A0_2, ANDI_A0_A0_M16 };
        SemanticBlock anded(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr andedArchitecture;
        TESTS_ASSERT(liftWords(andWords, 2, true, anded, andedArchitecture));
        SemanticLegalizer andedLegalizer(andedArchitecture, host);
        andedLegalizer.expandSubRegisters(anded);
        AMD64Lowering andedLowering;
        AMD64Lowering::LoweredBlock andedLowered;
        andedLowering.lowerBlock(anded, map, andedLowered);
        TESTS_ASSERT(andedLowered.m_code.getSize() > 0);
        uint andedSlots = 0;
        for (cList<AMD64Lowering::LabelDependency>::iterator d =
                andedLowered.m_dependencies.begin(); d != andedLowered.m_dependencies.end(); d++)
        {
            if ((*d).m_name == cString("dismount_module_base"))
                andedSlots++;
        }
        TESTS_ASSERT(andedSlots >= 1);

        // A MUL of a flagged constant has no position independent form: it is
        // refused, and the refusal names it
        const uint32 mulWords[] = { AUIPC_A0_2, MUL_A1_A0_A2 };
        SemanticBlock masked(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        ArchitectureDescriptionPtr maskedArchitecture;
        TESTS_ASSERT(liftWords(mulWords, 2, true, masked, maskedArchitecture));
        SemanticLegalizer maskedLegalizer(maskedArchitecture, host);
        maskedLegalizer.expandSubRegisters(masked);
        bool refused = false;
        bool named = false;
        try
        {
            AMD64Lowering maskedLowering;
            AMD64Lowering::LoweredBlock maskedLowered;
            maskedLowering.lowerBlock(masked, map, maskedLowered);
        } catch (cException& exception)
        {
            refused = true;
            cSArray<char> message = cString(exception.getMessage()).getASCIIstring();
            named = (strstr(message.getBuffer(), "MODULE_RELATIVE") != NULL);
        }
        TESTS_ASSERT(refused);
        TESTS_ASSERT(named);
    }

    virtual void test()
    {
        testLla();
        testLoad();
        testCall();
        testJalLink();
        testJump();
        testWriteForgets();
        testAbsoluteUnchanged();
        testFoldRules();
        testLoweringForms();
        printf("RISC-V module-relative tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRiscvModuleRelative g_globalTestRiscvModuleRelative;
