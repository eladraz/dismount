/*
 * TestRV64LoweringModule.cpp
 *
 * Tests of the module group of the RV64 lowering (RV64LoweringModule.cpp):
 *
 *   - the module base: auipc + ld of the module base slot, at the exact words,
 *     with one 8 byte reference (FIXUP_PCREL_LD) to the symbol;
 *   - a MODULE_RELATIVE operand (a move of the offset plus the base, through t5
 *     and t6), at the exact words;
 *   - the module relative trap exit (the base plus the offset is stored as the
 *     program counter), at the exact words, and its two references;
 *   - the patch of the pair by RV64Lowering::patchFixup at the edges of the
 *     +-2 GiB range: the edges are written, the distance beyond them is refused;
 *   - the symbol rules of setModuleBaseSymbol(), and the refusal of an operation
 *     without a position independent form.
 *
 * The words are compared with RiscvAssemblerStream, which assembles the text of
 * each instruction as LLVM writes it (the same oracle as the other RV64 groups).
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
#include "dismount/assembler/BinaryDependencies.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The module base slot of the tests, and the register map: state s11 (x27), base
// s10 (x26), the program counter at 0x400 and the exit reason at 0x408. The
// temporary n is at 0x300 + 16n, so temporary 0 is at -1280 and 1 at -1264 from s11
const char* const kBaseSymbol = "dismount_module_base";

class ModuleRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x100 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 27;
    }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x300 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const
    {
        return (uint)riscvdis::RISCV_REG_X0 + 26;
    }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 base features of the tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The word of an instruction, as RiscvAssemblerStream encodes its LLVM text
uint32 assemble(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines, uint count)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i]))
            return false;
    }
    return true;
}

// The block lowering of the tests: module relative, the module base symbol as
// the default. lowerFirst() lowers the only instruction through the group's
// entry point; lowerAll() walks the whole block (the refusals of the walk)
class ModuleBlock : public RV64BlockLowering {
public:
    ModuleBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
                SemanticLoweredBlock& result) :
        RV64BlockLowering(block, map, result, baseFeatures(), true, cString(kBaseSymbol))
    {
    }

    void lowerFirst(const SemanticBlock& block)
    {
        lowerOperation(*block.getInstructions().begin());
        finishBlock();
    }

    void lowerAll()
    {
        lower();
        finishBlock();
    }
};

// Append an instruction at guest 0x1000 (the lowering reports the address of a
// refusal and the exit of a trap). The block owns the temporaries it refers to
void append(SemanticBlock& block, const SemanticInstruction& instruction)
{
    block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    block.append(instruction);
}

// A module relative 64 bit constant: the offset of the module base
SemanticOperand moduleConstant(uint64 offset)
{
    return SemanticOperand::immediate(offset, SemanticType::integer(64),
                                      SemanticOperand::MODULE_RELATIVE);
}

// The move of a module relative constant into temporary 0 (the slot at -1280)
SemanticLoweredBlock lowerMove(uint64 offset)
{
    const SemanticType i64 = SemanticType::integer(64);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticOperand dst = block.newTemporary(i64);
    append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i64, dst,
                                      moduleConstant(offset)));
    SemanticLoweredBlock result;
    const ModuleRegisterMap map;
    ModuleBlock lowering(block, map, result);
    lowering.lowerFirst(block);
    return result;
}

// The dependency of the result with the name and the fixup kind, or NULL
const SemanticLoweredBlock::LabelDependency* findReference(const SemanticLoweredBlock& result,
                                                           const cString& name, uint fixup)
{
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = result.m_dependencies.begin();
         d != result.m_dependencies.end(); d++)
    {
        if (((*d).m_name == name) && ((*d).m_fixup == fixup))
            return &(*d);
    }
    return NULL;
}

// The number of references of the result with the name
uint countReferences(const SemanticLoweredBlock& result, const cString& name)
{
    uint count = 0;
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = result.m_dependencies.begin();
         d != result.m_dependencies.end(); d++)
    {
        if ((*d).m_name == name)
            count++;
    }
    return count;
}

// True when patchFixup throws for the distance of the pair (the place is 4 GiB,
// so the target is never negative)
bool patchRefused(const SemanticLoweredBlock& result, int64 distance)
{
    const SemanticLoweredBlock::LabelDependency* dep =
                    findReference(result, cString(kBaseSymbol), rv64::FIXUP_PCREL_LD);
    TESTS_ASSERT(dep != NULL);
    cBuffer code = result.m_code;
    const uint64 place = (uint64)1 << 32;
    bool thrown = false;
    XSTL_TRY
    {
        RV64Lowering::patchFixup(code, *dep, place, place + distance);
    }
    XSTL_CATCH(cException&)
    {
        thrown = true;
    }
    return thrown;
}

class TestObjectTestRV64LoweringModule : public cTestObject {
public:
    // The module base: auipc t5, 0 and ld t5, 0(t5), one reference of 8 bytes
    void testModuleBase()
    {
        const char* lines[] = { "auipc t5, 0", "ld t5, 0(t5)", "addi a1, t5, 16",
                                "sd a1, -1280(s11)" };
        SemanticLoweredBlock result = lowerMove(0x10);
        TESTS_ASSERT(sameAsText(result, lines, 4));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        const SemanticLoweredBlock::LabelDependency* dep =
                    findReference(result, cString(kBaseSymbol), rv64::FIXUP_PCREL_LD);
        TESTS_ASSERT(dep != NULL);
        TESTS_ASSERT(dep->m_offset == 0);
        TESTS_ASSERT(dep->m_size == 8);
    }

    // An offset which doesn't fit the 12 bit immediate: the base and the offset
    // are added in a1 through t6. The first two words are the module base
    void testLargeOffset()
    {
        SemanticLoweredBlock result = lowerMove(0x12345);
        const uint count = result.m_code.getSize() / 4;
        TESTS_ASSERT(count >= 5);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assemble("auipc t5, 0"));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assemble("ld t5, 0(t5)"));
        TESTS_ASSERT(wordAt(result.m_code, count - 2) == assemble("add a1, t5, t6"));
        TESTS_ASSERT(wordAt(result.m_code, count - 1) == assemble("sd a1, -1280(s11)"));
        TESTS_ASSERT(countReferences(result, cString(kBaseSymbol)) == 1);
    }

    // A trap in a module block stores the base plus the pc: lui a2 (the pc
    // 0x1000), the base in t5, the sum in a2, the pc and the reason stored, then
    // the far jump to the exit label. Two references: the base and the exit
    void testTrapExit()
    {
        const SemanticType i64 = SemanticType::integer(64);
        const char* lines[] = { "lui a2, 1", "auipc t5, 0", "ld t5, 0(t5)",
                                "add a2, a2, t5", "sd a2, -1024(s11)",
                                "addi a1, zero, 4", "sd a1, -1016(s11)",
                                "auipc t6, 0", "jalr zero, 0(t6)" };
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        append(block, SemanticInstruction(SemanticOperation::OP_TRAP, i64, SemanticOperand(),
                                          SemanticOperand::immediate(0, i64)));
        SemanticLoweredBlock result;
        const ModuleRegisterMap map;
        ModuleBlock lowering(block, map, result);
        lowering.lowerFirst(block);
        TESTS_ASSERT(sameAsText(result, lines, 9));
        TESTS_ASSERT(countReferences(result, cString(kBaseSymbol)) == 1);
        TESTS_ASSERT(findReference(result, SemanticLabel::getExitLabel(),
                                   rv64::FIXUP_PCREL_JALR) != NULL);
    }

    // The two patches at the edges of the +-2 GiB range: the words are the hi20
    // and lo12 of the distance, and the distances beyond the edges are refused
    void testPatchRange()
    {
        SemanticLoweredBlock result = lowerMove(0x10);
        const SemanticLoweredBlock::LabelDependency* dep =
                    findReference(result, cString(kBaseSymbol), rv64::FIXUP_PCREL_LD);
        TESTS_ASSERT(dep != NULL);
        const uint64 place = (uint64)1 << 32;

        // The largest distance: hi20 = 0x7FFFF, lo12 = 0x7FF
        {
            cBuffer code = result.m_code;
            RV64Lowering::patchFixup(code, *dep, place, place + 0x7FFFF7FFu);
            TESTS_ASSERT(wordAt(code, 0) == assemble("auipc t5, 524287"));
            TESTS_ASSERT(wordAt(code, 1) == assemble("ld t5, 2047(t5)"));
        }
        // The smallest distance: hi20 = -0x80000 (encoded 0x80000), lo12 = -2048
        {
            cBuffer code = result.m_code;
            RV64Lowering::patchFixup(code, *dep, place, place - 0x80000800);
            TESTS_ASSERT(wordAt(code, 0) == assemble("auipc t5, 524288"));
            TESTS_ASSERT(wordAt(code, 1) == assemble("ld t5, -2048(t5)"));
        }
        // One beyond each edge is refused
        TESTS_ASSERT(patchRefused(result, (int64)0x7FFFF800));
        TESTS_ASSERT(patchRefused(result, -((int64)0x80000800) - 1));
        TESTS_ASSERT(patchRefused(result, (int64)1 << 32));
        // A distance of 2 GiB or more, the case of a module base in another image
        TESTS_ASSERT(patchRefused(result, -((int64)1 << 33)));
    }

    // The symbol rules: no B_ or L_ prefix, not the exit label, not empty; the
    // names which only contain the prefixes are accepted
    void testSymbolRules()
    {
        RV64Lowering lowering;
        const cString refused[] = { cString("B_1000"), cString("L_1"), cString(""),
                                    SemanticLabel::getExitLabel() };
        for (uint i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
        {
            bool thrown = false;
            XSTL_TRY
            {
                lowering.setModuleBaseSymbol(refused[i]);
            }
            XSTL_CATCH(cException&)
            {
                thrown = true;
            }
            TESTS_ASSERT(thrown);
        }
        const cString accepted[] = { cString("B1"), cString("L"), cString("x_B_1"),
                                     cString("slot_L_2") };
        for (uint i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++)
        {
            lowering.setModuleBaseSymbol(accepted[i]);
            TESTS_ASSERT(lowering.getModuleBaseSymbol() == accepted[i]);
        }
        // The reference uses the symbol of the setting
        lowering.setModuleBaseSymbol(cString("slot_L_2"));
        lowering.setModuleRelative(true);
        const SemanticType i64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand dst = block.newTemporary(i64);
        append(block, SemanticInstruction(SemanticOperation::OP_MOVE, i64, dst,
                                          moduleConstant(0x10)));
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, ModuleRegisterMap(), result);
        TESTS_ASSERT(countReferences(result, cString("slot_L_2")) == 1);
    }

    // An operation without a position independent form refuses a module relative
    // source (checked by the walk, before the group); a move has one
    void testRefusedWithoutForm()
    {
        const SemanticType i64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticOperand dst = block.newTemporary(i64);
        append(block, SemanticInstruction(SemanticOperation::OP_MULTIPLY, i64, dst,
                                          moduleConstant(0x10)));
        SemanticLoweredBlock result;
        const ModuleRegisterMap map;
        ModuleBlock lowering(block, map, result);
        bool thrown = false;
        cString text;
        XSTL_TRY
        {
            lowering.lowerAll();
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            text = cString(e.getMessage());
        }
        TESTS_ASSERT(thrown);
        TESTS_ASSERT(text.find(cString("MODULE_RELATIVE constant operand")) < text.length());
    }

    // The module group has no operation of its own
    void testCoverage()
    {
        const SemanticType i64 = SemanticType::integer(64);
        TESTS_ASSERT(!rv64lowering::isSupportedModule(SemanticOperation::OP_MOVE, i64));
        TESTS_ASSERT(!rv64lowering::isSupportedModule(SemanticOperation::OP_TRAP, i64));
    }

    virtual void test()
    {
        testModuleBase();
        testLargeOffset();
        testTrapExit();
        testPatchRange();
        testSymbolRules();
        testRefusedWithoutForm();
        testCoverage();
        printf("RV64 lowering module tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringModule g_globalTestRV64LoweringModule;
