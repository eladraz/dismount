/*
 * TestA64LoweringModule.cpp
 *
 * Tests of the module group of the A64 lowering (A64LoweringModule.cpp): the
 * module base (adrp and ldr of the symbol, with the two external references),
 * the module relative exits (a trap and a helper store the module base plus
 * the offset), a branch to a module relative constant, the position independent
 * forms, the symbol name rules of setModuleBaseSymbol(), the link of the two
 * references by A64Lowering::patchFixup() (page crossing, the 4 GiB range, an
 * unaligned slot), and a register scan of the words. The expected words are
 * assembled by the text assembler (ArmAssemblerStream).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/data/datastream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/BinaryDependencies.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The register map of the tests: state x28, base x27, the program counter at 0x400
// and the exit reason at 0x408; no guest register is in a target register
class ModuleRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The stack of the first pass binary: the lowering doesn't use it
class ModuleTestStack : public StackInterface {
public:
    ModuleTestStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source)
    {
        return source;
    }
    RegisterAllocationTable m_registers;
};

// The word the text assembler gives for one line at an address
uint32 assembled(const cString& text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), text, address, 0, word, size);
    return word;
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// The text of an adrp to an absolute target, from the instruction at address: the
// assembler takes the offset of the target from the instruction
cString adrpText(uint64 target, uint64 address)
{
    char text[80];
    snprintf(text, sizeof(text), "adrp x16, #%lld", (long long)(int64)(target - address));
    return cString(text);
}

// A copy of the code, which patchFixup() writes in place
cBuffer copyCode(const cBuffer& code)
{
    cBuffer copy(code.getSize());
    for (uint i = 0; i < code.getSize(); i++)
        copy[i] = code[i];
    return copy;
}

// Start a guest instruction of the block
void beginGuest(SemanticBlock& block, uint64 address, uint size)
{
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), size);
}

// The reference of the result with the name and the fixup kind, NULL when there is none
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

// True when the token is a register which the module code never names: x or w
// with a number outside x9, x10, x16, x17 and x28, or sp, xzr, lr, fp (and their w forms)
bool isForbiddenToken(const char* token, uint length, uint& registers)
{
    static const char* const NAMED[] = { "sp", "wsp", "xzr", "wzr", "lr", "fp" };
    for (uint n = 0; n < sizeof(NAMED) / sizeof(NAMED[0]); n++)
    {
        uint i = 0;
        while ((NAMED[n][i] != 0) && (i < length) && (token[i] == NAMED[n][i]))
            i++;
        if ((NAMED[n][i] == 0) && (i == length))
        {
            registers++;
            return true;
        }
    }
    if ((length < 2) || ((token[0] != 'x') && (token[0] != 'w')))
        return false;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((token[i] < '0') || (token[i] > '9'))
            return false;
        number = number * 10 + (uint)(token[i] - '0');
    }
    registers++;
    return !((number == 9) || (number == 10) || (number == 16) || (number == 17) ||
             (number == 28));
}

// Scan the disassembly of every word of the code: the register tokens must be the
// allowed ones, and the number of register tokens is returned
uint scanRegisters(const cBuffer& code, uint& forbidden)
{
    uint registers = 0;
    forbidden = 0;
    for (uint i = 0; i < code.getSize() / 4; i++)
    {
        const uint32 word = wordAt(code, i);
        uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
        cBuffer data(bytes, 4);
        cMemoryStream stream(data);
        ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, i * 4), false, ArmFeatureSet::all());
        OpcodePtr opcode = disassembler.next();
        DefaultOpcodeDataFormatter formatter(1);
        OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
        const cString text = formatted->string();
        const cSArray<char> ascii = text.getASCIIstring();
        const char* p = ascii.getBuffer();
        const char* token = p;
        uint length = 0;
        for (;; p++)
        {
            const char c = *p;
            const bool isWordChar = ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9'));
            if (isWordChar)
            {
                length++;
                continue;
            }
            if ((length != 0) && isForbiddenToken(token, length, registers))
                forbidden++;
            length = 0;
            token = p + 1;
            if (c == 0)
                break;
        }
    }
    return registers;
}

class TestObjectTestA64LoweringModule : public cTestObject {
public:
    // A trap at 0x4000 in a module relative block: pc is the module base plus
    // 0x4000, reason 4 | 2 << 8 | 0x80 << 16 (the words of the core trap, with the base)
    void lowerModuleTrap(SemanticLoweredBlock& result)
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x4000, 4);
        SemanticInstruction trap(SemanticOperation::OP_TRAP, t64, SemanticOperand(),
                                 SemanticOperand::immediate(0x80, t64));
        trap.setKind(SemanticOperation::TRAP_SYSTEM_CALL);
        block.append(trap);
        A64Lowering lowering;
        lowering.setModuleRelative(true);
        lowering.lowerBlock(block, ModuleRegisterMap(), result);
    }

    // The module base sequence, the pc, the exit: the words and the references
    void testTrapWords()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        TESTS_ASSERT(result.m_code.getSize() == 36);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled(cString("movz x9, #0x4000"), 0));
        // The slot: adrp x16 (the page), ldr x16 (the low 12 bits), both zero fields
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled(cString("adrp x16, #0x0"), 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled(cString("ldr x16, [x16]"), 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled(cString("add x9, x9, x16"), 12));
        TESTS_ASSERT(wordAt(result.m_code, 4) == assembled(cString("str x9, [x28, #0x400]"), 16));
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled(cString("movz x10, #0x204"), 20));
        TESTS_ASSERT(wordAt(result.m_code, 6) == assembled(cString("movk x10, #0x80, lsl #16"), 24));
        TESTS_ASSERT(wordAt(result.m_code, 7) == assembled(cString("str x10, [x28, #0x408]"), 28));
        TESTS_ASSERT(wordAt(result.m_code, 8) == assembled(cString("b 0x20"), 32));
        TESTS_ASSERT(result.m_dependencies.length() == 3);
    }

    // The two words of the base are external references of the symbol, 4 bytes apart
    void testExternals()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        const cString symbol("dismount_module_base");
        TESTS_ASSERT(countReferences(result, symbol) == 2);
        const SemanticLoweredBlock::LabelDependency* page =
                                    findReference(result, symbol, (uint)a64::FIXUP_ADRP21);
        const SemanticLoweredBlock::LabelDependency* low =
                                    findReference(result, symbol, (uint)a64::FIXUP_LDST64_LO12);
        TESTS_ASSERT(page != NULL && low != NULL);
        TESTS_ASSERT(page->m_offset == 4 && low->m_offset == 8);
        TESTS_ASSERT(page->m_size == 4 && low->m_size == 4);
        TESTS_ASSERT(page->m_kind == BinaryDependencies::DEP_RELATIVE);
        TESTS_ASSERT(low->m_kind == BinaryDependencies::DEP_RELATIVE);
        // The exit is the only other reference
        TESTS_ASSERT(findReference(result, SemanticLabel::getExitLabel(),
                                   (uint)a64::FIXUP_BRANCH26) != NULL);
    }

    // The link: the page of the slot in adrp, its low 12 bits in ldr (8 aligned)
    void testPatchPageCrossing()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        const cString symbol("dismount_module_base");
        const uint64 place = 0x10000FF8ULL;     // adrp at 0x10000FFC, ldr at 0x10001000
        const uint64 slot = 0x10001008ULL;      // the next page, low 12 bits 8
        cBuffer code = copyCode(result.m_code);
        A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_ADRP21),
                                place, slot);
        A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_LDST64_LO12),
                                place, slot);
        TESTS_ASSERT(wordAt(code, 1) == assembled(adrpText(slot, place + 4), place + 4));
        TESTS_ASSERT(wordAt(code, 2) == assembled(cString("ldr x16, [x16, #0x8]"), 0x10001000));
        // The other words are not changed
        TESTS_ASSERT(wordAt(code, 0) == wordAt(result.m_code, 0));
        TESTS_ASSERT(wordAt(code, 3) == wordAt(result.m_code, 3));
    }

    // A slot 3 GiB away is in the range of adrp (+-4 GiB), and the same for a slot below
    void testPatchInRange()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        const cString symbol("dismount_module_base");
        const uint64 place = 0x200000000ULL;
        const uint64 slot = place + (3ULL << 30) + 0x5008;
        cBuffer code = copyCode(result.m_code);
        A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_ADRP21),
                                place, slot);
        A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_LDST64_LO12),
                                place, slot);
        TESTS_ASSERT(wordAt(code, 1) == assembled(adrpText(slot, place + 4), place + 4));
        TESTS_ASSERT(wordAt(code, 2) == assembled(cString("ldr x16, [x16, #0x8]"), place + 8));
        // Below the code, in range too
        const uint64 below = place - (3ULL << 30) + 0x1000;
        cBuffer low = copyCode(result.m_code);
        A64Lowering::patchFixup(low, *findReference(result, symbol, (uint)a64::FIXUP_ADRP21),
                                place, below);
        TESTS_ASSERT(wordAt(low, 1) == assembled(adrpText(below, place + 4), place + 4));
    }

    // A slot more than 4 GiB away is refused by the page distance, and an unaligned
    // slot by the ldr (its target is 8 aligned)
    void testPatchRefusals()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        const cString symbol("dismount_module_base");
        const uint64 place = 0x200000000ULL;
        bool thrown = false;
        XSTL_TRY
        {
            cBuffer code = copyCode(result.m_code);
            A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_ADRP21),
                                    place, place + (5ULL << 30));
        }
        XSTL_CATCH(cException&)
        {
            thrown = true;
        }
        TESTS_ASSERT(thrown);

        thrown = false;
        XSTL_TRY
        {
            cBuffer code = copyCode(result.m_code);
            A64Lowering::patchFixup(code, *findReference(result, symbol, (uint)a64::FIXUP_LDST64_LO12),
                                    place, place + 0x5004);
        }
        XSTL_CATCH(cException&)
        {
            thrown = true;
        }
        TESTS_ASSERT(thrown);
    }

    // A helper at 0x5000 stores the module base plus its resume address 0x5004
    void testHelperWords()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x5000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_HELPER, t64, SemanticOperand(),
                                         SemanticOperand::immediate(7, t64)));
        A64Lowering lowering;
        lowering.setModuleRelative(true);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, ModuleRegisterMap(), result);
        TESTS_ASSERT(result.m_code.getSize() == 36);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled(cString("movz x9, #0x5004"), 0));
        TESTS_ASSERT(wordAt(result.m_code, 1) == assembled(cString("adrp x16, #0x0"), 4));
        TESTS_ASSERT(wordAt(result.m_code, 2) == assembled(cString("ldr x16, [x16]"), 8));
        TESTS_ASSERT(wordAt(result.m_code, 3) == assembled(cString("add x9, x9, x16"), 12));
        // reason 5 | 7 << 16 = 0x70005
        TESTS_ASSERT(wordAt(result.m_code, 5) == assembled(cString("movz x10, #0x5"), 20));
        TESTS_ASSERT(wordAt(result.m_code, 6) == assembled(cString("movk x10, #0x7, lsl #16"), 24));
        TESTS_ASSERT(countReferences(result, cString("dismount_module_base")) == 2);
    }

    // A branch to a module relative constant is a jump to the block of its offset, as in
    // the AMD64 lowering: one b, and no reference to the module base
    void testBranchToModuleConstant()
    {
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x1000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_BRANCH, t64, SemanticOperand(),
                        SemanticOperand::immediate(0x2000, t64, SemanticOperand::MODULE_RELATIVE)));
        A64Lowering lowering;
        lowering.setModuleRelative(true);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, ModuleRegisterMap(), result);
        TESTS_ASSERT(result.m_code.getSize() == 4);
        TESTS_ASSERT(wordAt(result.m_code, 0) == assembled(cString("b 0x0"), 0));
        TESTS_ASSERT(result.m_dependencies.length() == 1);
        TESTS_ASSERT(findReference(result, cString("B_2000"), (uint)a64::FIXUP_BRANCH26) != NULL);
    }

    // The symbol rules: no B_ or L_ prefix, not the exit label, not empty
    void testSymbolRules()
    {
        A64Lowering lowering;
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
        // Accepted: the names which only contain the prefixes
        const cString accepted[] = { cString("B1"), cString("L"), cString("x_B_1"),
                                     cString("slot_L_2") };
        for (uint i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++)
        {
            lowering.setModuleBaseSymbol(accepted[i]);
            TESTS_ASSERT(lowering.getModuleBaseSymbol() == accepted[i]);
        }
        // The symbol of the references follows the setting
        lowering.setModuleBaseSymbol(cString("slot_L_2"));
        lowering.setModuleRelative(true);
        const SemanticType t64 = SemanticType::integer(64);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        beginGuest(block, 0x4000, 4);
        block.append(SemanticInstruction(SemanticOperation::OP_HELPER, t64, SemanticOperand(),
                                         SemanticOperand::immediate(1, t64)));
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, ModuleRegisterMap(), result);
        TESTS_ASSERT(countReferences(result, cString("slot_L_2")) == 2);
    }

    // Every word of the module blocks uses only x9, x10, x16, x17 and x28
    void testRegisterScan()
    {
        SemanticLoweredBlock result;
        lowerModuleTrap(result);
        uint forbidden = 0;
        const uint registers = scanRegisters(result.m_code, forbidden);
        TESTS_ASSERT(forbidden == 0);
        // movz x9; adrp x16; ldr x16,[x16]; add x9,x9,x16; str x9,[x28]; movz x10;
        // movk x10; str x10,[x28]; b: 13 register operands, so the scan is not vacuous
        TESTS_ASSERT(registers == 13);
        m_scanned += registers;
    }

    virtual void test()
    {
        testTrapWords();
        testExternals();
        testPatchPageCrossing();
        testPatchInRange();
        testPatchRefusals();
        testHelperWords();
        testBranchToModuleConstant();
        testSymbolRules();
        testRegisterScan();
        printf("A64 lowering module tests passed (%u register operands scanned)\n", (unsigned)m_scanned);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

    TestObjectTestA64LoweringModule() : m_scanned(0) {}

private:
    uint m_scanned;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringModule g_globalTestA64LoweringModule;
