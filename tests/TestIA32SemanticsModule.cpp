/*
 * TestIA32SemanticsModule.cpp
 *
 * Tests of the position independent mode of the AMD64 lifter (see
 * AMD64Architecture::setModuleRelative and SemanticOperand::MODULE_RELATIVE):
 *   - the IR: the rip relative addresses, the return addresses, the branch
 *     targets and the next addresses are MODULE_RELATIVE constants with their
 *     offsets; the absolute addresses and the immediates stay plain; and the
 *     IR of the default mode is the one of the lifter without the mode;
 *   - a differential: every form is run in the interpreter as a module (the
 *     offsets, with the module base added to the constants of the IR) and as
 *     an absolute block at origin + base; both states must be equal;
 *   - the lowering of the module blocks by the AMD64 and the A64 lowerings.
 *
 * The code is assembled by the IA-32 assembler in 64 bit mode. A branch
 * target is written as $+N: the target is the origin of the instruction + N
 * (the assembler encodes the displacement from the end of the instruction).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/stringerStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/Opcode.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/semantics/Semantics.h"
#include "dismount/semantics/SemanticPrinter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblerInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/proc/ia32/AMD64Lowering.h"
#include "dismount/proc/arm/A64Lowering.h"

using namespace ia32dis;

namespace {

// The link address of the first instruction (a module offset), and the module
// base of the differential: the run time address of an offset is the base +
// the offset
const uint64 ORIGIN = 0x1000;
const uint64 MODULE_BASE = 0x20000;

// The memory of the runs: the absolute addresses [0, SIZE) and the module,
// which is at MODULE_BASE
const uint MEMORY_SIZE = 0x40000;
const uint64 STACK = MODULE_BASE + 0x8000;

// The name of the module base symbol of the lowering (the default)
const char* BASE_SYMBOL = "dismount_module_base";

// The guest memory of a run: a deterministic pattern
class ModuleMemory : public SemanticMemory {
public:
    ModuleMemory() : m_data(MEMORY_SIZE)
    {
        for (uint i = 0; i < MEMORY_SIZE; i++)
            m_data[i] = (uint8)(i * 7 + 3);
    }

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (address + size > MEMORY_SIZE)
            return false;
        for (uint i = 0; i < size; i++)
            buffer[i] = m_data[(uint)address + i];
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (address + size > MEMORY_SIZE)
            return false;
        for (uint i = 0; i < size; i++)
            m_data[(uint)address + i] = buffer[i];
        return true;
    }

    uint8 getByte(uint64 address) const
    {
        return m_data[(uint)address];
    }

    cBuffer m_data;
};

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

ProcessorAddress addr(uint64 address)
{
    return ProcessorAddress(ProcessorAddress::PROCESSOR_64, address);
}

// The stack of the first pass binary: the assembler wants one, the code
// doesn't use it
class AssemblerStack : public StackInterface {
public:
    AssemblerStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const
    {
        return m_registers;
    }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source)
    {
        return source;
    }

    RegisterAllocationTable m_registers;
};

// Assemble one instruction in 64 bit mode, at the origin 0
cBuffer assemble(const char* text)
{
    FirstPassBinaryPtr main(new FirstPassBinary(
                OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    main->createNewBlockWithoutChange(0,
        StackInterfacePtr(new AssemblerStack(main)));
    main->changeBasicBlock(0);
    {
        IA32AssemblerStream stream(*main, IA32eInstructionSet::AMD_64);
        stream << text << endl;
        stream.assemble();
    }
    return main->getCurrentBlockData();
}

// The architecture of the lifter: the AMD64 description, in the mode
ArchitectureDescriptionPtr makeArchitecture(bool isModuleRelative)
{
    AMD64Architecture* architecture = new AMD64Architecture();
    architecture->setModuleRelative(isModuleRelative);
    return ArchitectureDescriptionPtr(architecture);
}

SemanticLifterPtr makeLifter(const ArchitectureDescriptionPtr& architecture)
{
    return SemanticLifterPtr(new IA32SemanticLifter(
                OpcodeSubsystems::DISASSEMBLER_AMD_64,
                IA32SemanticLifter::SEGMENTS_DEFAULT, architecture));
}

// Lift the instructions of 'code', at 'origin', into 'block'. The fall through
// of the block is the address after the code. Return false if an instruction
// doesn't decode or lift
bool liftCode(const cBuffer& code, uint64 origin, const SemanticLifterPtr& lifter,
              SemanticBlock& block)
{
    cMemoryStream stream(code);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
        OpcodeSubsystems::DISASSEMBLER_AMD_64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true, addr(origin));
    uint size = 0;
    while (size < code.getSize())
    {
        OpcodePtr opcode = disassembler->next();
        if (opcode.getPointer() == NULL)
            return false;
        if (!lifter->lift(opcode, block))
            return false;
        size += opcode->getOpcodeSize();
    }
    block.setFallThroughAddress(addr(origin + code.getSize()));
    return size == code.getSize();
}

// Return true if a source or a destination of the block is the constant
// 'value' with the flag (an immediate or a guest address)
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

// Return true if an operand of the block is a MODULE_RELATIVE constant
bool hasModuleRelative(const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        for (uint n = 0; n < SemanticInstruction::MAX_SOURCES; n++)
            if ((*i).getSource(n).isModuleRelative())
                return true;
    return false;
}

// The run time form of a module block: every MODULE_RELATIVE constant is the
// module base plus its offset, and the fall through is the run time address
void relocate(SemanticBlock& block, uint64 base)
{
    cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        for (uint n = 0; n < SemanticInstruction::MAX_SOURCES; n++)
        {
            const SemanticOperand source = (*i).getSource(n);
            if (!source.isModuleRelative())
                continue;
            const uint64 address = (uint64)source.getValue() + base;
            if (source.getKind() == SemanticOperand::KIND_GUEST_ADDRESS)
                (*i).setSource(n, SemanticOperand::guestAddress(address,
                                                 source.getType()));
            else
                (*i).setSource(n, SemanticOperand::immediate((int64)address,
                                                 source.getType()));
        }
    }
    block.setFallThroughAddress(addr(block.getFallThroughAddress().getAddress() +
                                     base));
}

// The state of a run: the registers and the flags, the same for both runs
void setInitialState(SemanticInterpreter& interpreter, uint64 zf)
{
    interpreter.setRegister(AMD64_REG_RSP, SemanticValue(STACK));
    interpreter.setRegister(AMD64_REG_RAX, SemanticValue(0));
    interpreter.setRegister(AMD64_REG_RBX, SemanticValue(0x1122334455667788ULL));
    interpreter.setRegister(AMD64_REG_RCX, SemanticValue(5));
    interpreter.setRegister(IA32_REG_FS_BASE, SemanticValue(0x3000));
    interpreter.setRegister(IA32_REG_ZF, SemanticValue(zf));
}

// The forms of the differential: one instruction each. A branch is written
// as $+N, its target is the origin + N, the offset of the comment
struct Form {
    const char* m_name;
    const char* m_text;
};

const Form gForms[] = {
    {"lea", "lea rax, [rip+0x100]"},
    {"mov load", "mov rbx, [rip+0x2000]"},
    {"cmp imm", "cmp qword [rip+0x40], 5"},
    {"mov store imm", "mov dword [rip+8], 0x11223344"},
    {"call", "call $+0x50"},                 // to 0x1050
    {"jmp", "jmp near $+0x20"},                   // to 0x1020
    {"jne", "jne near $+0x10"},                   // to 0x1010
    {"mov absolute", "mov eax, [0x1800]"},
    {"mov imm64", "mov rax, 0x1234567890"},
    {"fs rip", "mov rax, fs:[rip+0x10]"},
    {"lea 32", "lea eax, [rip+0x100]"},
    {"push rip", "push qword [rip+0x10]"},
    {"jmp mem", "jmp qword [rip+0x10]"},
    {"call mem", "call qword [rip+0x10]"}
};
const uint FORMS_COUNT = sizeof(gForms) / sizeof(gForms[0]);

// The assembled bytes of a form
cBuffer formCode(uint index)
{
    return assemble(gForms[index].m_text);
}

// The register map of the AMD64 lowering: the guest registers in the state
// (r15), the memory window bias in r14
class ModuleAmd64RegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x1000 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x8000; }
    virtual uint getExitReasonOffset() const { return 0x8008; }
};

// The register map of the A64 lowering: the state in x28, the window bias in x27
class ModuleA64RegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x1000 + 8 * guestRegister;
    }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x4000 + 16 * temporary;
    }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The number of the dependencies of a lowered block with the name 'name'
template <class T>
uint countSymbol(const cList<T>& dependencies, const char* name)
{
    uint count = 0;
    for (typename cList<T>::iterator d = dependencies.begin();
         d != dependencies.end(); d++)
        if ((*d).m_name == cString(name))
            count++;
    return count;
}

} // namespace

class TestObjectTestIA32SemanticsModule : public cTestObject {
public:
    TestObjectTestIA32SemanticsModule() : m_compared(0), m_flagged(0) {}

    // The mode is off by default, and the mode is per architecture
    void testDefaults()
    {
        AMD64Architecture defaults;
        TESTS_ASSERT(!defaults.isModuleRelative());
        ArchitectureDescriptionPtr on = makeArchitecture(true);
        TESTS_ASSERT(on->getType() == OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(((AMD64Architecture*)on.getPointer())->isModuleRelative());
    }

    // The IR of the instructions: the flagged constants and the plain ones
    void testIr()
    {
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        SemanticLifterPtr picLifter = makeLifter(picArchitecture);
        SemanticLifterPtr absLifter = makeLifter(absArchitecture);

        // lea rax, [rip+0x100]: 7 bytes, the address is 0x1007 + 0x100
        SemanticBlock lea(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(0), ORIGIN, picLifter, lea));
        TESTS_ASSERT(hasConstant(lea, 0x1107, true));
        TESTS_ASSERT(!hasConstant(lea, 0x1107, false));

        // mov rbx, [rip+0x2000]: the load address is 0x1007 + 0x2000
        SemanticBlock load(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(1), ORIGIN, picLifter, load));
        TESTS_ASSERT(hasConstant(load, 0x3007, true));

        // cmp qword [rip+0x40], 5: the rip is the end of the instruction,
        // after the immediate (8 bytes); the 5 is a plain constant
        SemanticBlock cmp(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(2), ORIGIN, picLifter, cmp));
        TESTS_ASSERT(hasConstant(cmp, 0x1048, true));
        TESTS_ASSERT(hasConstant(cmp, 5, false));
        TESTS_ASSERT(!hasConstant(cmp, 5, true));

        // mov dword [rip+8], 0x11223344: 10 bytes, the rip after the immediate
        SemanticBlock store(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(3), ORIGIN, picLifter, store));
        TESTS_ASSERT(hasConstant(store, 0x1012, true));
        TESTS_ASSERT(hasConstant(store, 0x11223344, false));

        // call: the target 0x1050 and the return address 0x1005 are flagged
        SemanticBlock call(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(4), ORIGIN, picLifter, call));
        TESTS_ASSERT(hasConstant(call, 0x1050, true));
        TESTS_ASSERT(hasConstant(call, 0x1005, true));

        // jmp 0x1020, and jne 0x1010 with its fall through 0x1006
        SemanticBlock jmp(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(5), ORIGIN, picLifter, jmp));
        TESTS_ASSERT(hasConstant(jmp, 0x1020, true));
        SemanticBlock jne(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(6), ORIGIN, picLifter, jne));
        TESTS_ASSERT(hasConstant(jne, 0x1010, true));

        // mov eax, [0x1800] and movabs: absolute addresses, plain constants
        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(7), ORIGIN, picLifter, absolute));
        TESTS_ASSERT(hasConstant(absolute, 0x1800, false));
        TESTS_ASSERT(!hasModuleRelative(absolute));
        SemanticBlock movabs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(8), ORIGIN, picLifter, movabs));
        TESTS_ASSERT(hasConstant(movabs, 0x1234567890ULL, false));
        TESTS_ASSERT(!hasModuleRelative(movabs));

        // mov rax, fs:[rip+0x10]: the segment base is added to the flagged
        // offset, which keeps its flag
        SemanticBlock fs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(9), ORIGIN, picLifter, fs));
        TESTS_ASSERT(hasConstant(fs, 0x1018, true));

        // The default mode is absolute: no flag at all, and the IR is the
        // one of the lifter of the default description
        SemanticLifterPtr defaultLifter = SemanticLifterFactory::getLifter(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
        for (uint i = 0; i < FORMS_COUNT; i++)
        {
            SemanticBlock off(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            SemanticBlock def(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(formCode(i), ORIGIN, absLifter, off));
            TESTS_ASSERT(liftCode(formCode(i), ORIGIN, defaultLifter, def));
            TESTS_ASSERT(!hasModuleRelative(off));
            TESTS_ASSERT(printBlock(off, *absArchitecture) ==
                         printBlock(def, *defaultLifter->getArchitecture()));
        }
        printf("  IR checks: %u forms, the default mode is unchanged\n",
               FORMS_COUNT);
    }

    // Run the block of 'code' both ways: as the module (the flagged constants
    // get the base) and as the absolute block at the origin + the base. The
    // exits, the next addresses, the registers and the memory must be equal
    // Return false, and the first difference is printed
    bool differential(const char* name, const cBuffer& code, uint64 zf,
                      ModuleMemory& memoryA, ModuleMemory& memoryB,
                      SemanticInterpreter::ExitReason& exitOut,
                      uint64& nextOut)
    {
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticBlock abs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(code, ORIGIN, makeLifter(picArchitecture), pic));
        TESTS_ASSERT(liftCode(code, ORIGIN + MODULE_BASE,
                              makeLifter(absArchitecture), abs));
        m_flagged += hasModuleRelative(pic) ? 1 : 0;
        relocate(pic, MODULE_BASE);

        ArchitectureDescriptionPtr interpreterArchitecture =
            ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticInterpreter runA(interpreterArchitecture, memoryA);
        SemanticInterpreter runB(interpreterArchitecture, memoryB);
        setInitialState(runA, zf);
        setInitialState(runB, zf);
        SemanticInterpreter::ExitReason exitA = runA.run(pic);
        SemanticInterpreter::ExitReason exitB = runB.run(abs);

        bool same = (exitA == exitB) &&
                    (runA.getNextAddress() == runB.getNextAddress()) &&
                    (runA.getTrapKind() == runB.getTrapKind()) &&
                    (runA.getTrapNumber() == runB.getTrapNumber()) &&
                    (runA.getFaultAddress() == runB.getFaultAddress());
        for (uint r = 0; same && (r < AMD64_REGISTERS_COUNT); r++)
            same = runA.getRegister(r).getWord(0) == runB.getRegister(r).getWord(0);
        for (uint i = 0; same && (i < MEMORY_SIZE); i++)
            same = memoryA.getByte(i) == memoryB.getByte(i);
        if (!same)
            printf("FAILED differential %s zf=%u: exit %u/%u next %llx/%llx\n",
                   name, (uint)zf, (uint)exitA, (uint)exitB,
                   (unsigned long long)runA.getNextAddress(),
                   (unsigned long long)runB.getNextAddress());
        TESTS_ASSERT(same);
        m_compared++;
        exitOut = exitA;
        nextOut = runA.getNextAddress();
        return true;
    }

    // Every form, both ways, with the flag clear and set
    void testDifferential()
    {
        for (uint i = 0; i < FORMS_COUNT; i++)
        {
            for (uint zf = 0; zf < 2; zf++)
            {
                ModuleMemory memoryA;
                ModuleMemory memoryB;
                SemanticInterpreter::ExitReason exit;
                uint64 next = 0;
                differential(gForms[i].m_name, formCode(i), zf,
                             memoryA, memoryB, exit, next);
            }
        }
        TESTS_ASSERT(m_compared == 2 * FORMS_COUNT);
        // Every form has a module address except mov eax, [abs] and movabs
        TESTS_ASSERT(m_flagged == 2 * (FORMS_COUNT - 2));
        printf("  differential: %u runs, %u blocks with module constants\n",
               m_compared, m_flagged);
    }

    // The values of the runs of the module, as the module base shows them
    void testValues()
    {
        // lea rax, [rip+0x100]: rax is the run time address of 0x1107
        ModuleMemory memoryA;
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(0), ORIGIN, makeLifter(picArchitecture), pic));
        SemanticInterpreter interpreter(
                ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64), memoryA);
        setInitialState(interpreter, 0);
        // The module offsets are the values of the interpreter before relocate
        TESTS_ASSERT(interpreter.run(pic) == SemanticInterpreter::EXIT_FALL_THROUGH);
        TESTS_ASSERT(interpreter.getRegister(AMD64_REG_RAX).getWord(0) == 0x1107);

        // jmp 0x1020 leaves to the run time address of 0x1020
        SemanticBlock jmp(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(5), ORIGIN, makeLifter(picArchitecture), jmp));
        relocate(jmp, MODULE_BASE);
        TESTS_ASSERT(interpreter.run(jmp) == SemanticInterpreter::EXIT_BRANCH);
        TESTS_ASSERT(interpreter.getNextAddress() == MODULE_BASE + 0x1020);

        // jne 0x1010 is taken with the flag clear, and falls through with it set
        SemanticBlock jne(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(6), ORIGIN, makeLifter(picArchitecture), jne));
        relocate(jne, MODULE_BASE);
        setInitialState(interpreter, 0);
        interpreter.run(jne);
        TESTS_ASSERT(interpreter.getNextAddress() == MODULE_BASE + 0x1010);
        setInitialState(interpreter, 1);
        interpreter.run(jne);
        TESTS_ASSERT(interpreter.getNextAddress() == MODULE_BASE + 0x1006);

        // mov dword [rip+8], imm: the store is at the run time address of 0x1012
        SemanticBlock store(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(3), ORIGIN, makeLifter(picArchitecture), store));
        relocate(store, MODULE_BASE);
        setInitialState(interpreter, 0);
        TESTS_ASSERT(interpreter.run(store) == SemanticInterpreter::EXIT_FALL_THROUGH);
        TESTS_ASSERT(memoryA.getByte(MODULE_BASE + 0x1012) == 0x44);
        TESTS_ASSERT(memoryA.getByte(MODULE_BASE + 0x1013) == 0x33);
        TESTS_ASSERT(memoryA.getByte(MODULE_BASE + 0x1014) == 0x22);
        TESTS_ASSERT(memoryA.getByte(MODULE_BASE + 0x1015) == 0x11);

        // call 0x1050 pushes the run time address of 0x1005, and the pop of
        // the callee reads it back
        SemanticBlock call(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(4), ORIGIN, makeLifter(picArchitecture), call));
        relocate(call, MODULE_BASE);
        setInitialState(interpreter, 0);
        TESTS_ASSERT(interpreter.run(call) == SemanticInterpreter::EXIT_BRANCH);
        TESTS_ASSERT(interpreter.getNextAddress() == MODULE_BASE + 0x1050);
        TESTS_ASSERT(interpreter.getRegister(AMD64_REG_RSP).getWord(0) == STACK - 8);
        uint64 pushed = 0;
        for (uint i = 0; i < 8; i++)
            pushed |= (uint64)memoryA.getByte(STACK - 8 + i) << (8 * i);
        TESTS_ASSERT(pushed == MODULE_BASE + 0x1005);

        // the absolute address is not shifted: mov eax, [0x1800] reads 0x1800
        SemanticBlock absolute(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(formCode(7), ORIGIN, makeLifter(picArchitecture), absolute));
        setInitialState(interpreter, 0);
        interpreter.run(absolute);
        TESTS_ASSERT(interpreter.getRegister(AMD64_REG_RAX).getWord(0) ==
                     (uint64)memoryA.getByte(0x1800) +
                     ((uint64)memoryA.getByte(0x1801) << 8) +
                     ((uint64)memoryA.getByte(0x1802) << 16) +
                     ((uint64)memoryA.getByte(0x1803) << 24));
    }

    // call, then pop in the callee: the return address is the module address
    // of the instruction after the call, with the module base
    void testCallPop()
    {
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        // call $+0x20 at 0x1000 goes to 0x1020; pop rbx is at 0x1020
        cBuffer call = assemble("call $+0x20");
        cBuffer pop = assemble("pop rbx");
        SemanticBlock picCall(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticBlock picPop(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticBlock absCall(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticBlock absPop(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(call, ORIGIN, makeLifter(picArchitecture), picCall));
        TESTS_ASSERT(liftCode(pop, ORIGIN + 0x20, makeLifter(picArchitecture), picPop));
        TESTS_ASSERT(liftCode(call, ORIGIN + MODULE_BASE, makeLifter(absArchitecture), absCall));
        TESTS_ASSERT(liftCode(pop, ORIGIN + 0x20 + MODULE_BASE, makeLifter(absArchitecture), absPop));
        relocate(picCall, MODULE_BASE);

        ModuleMemory memoryA;
        ModuleMemory memoryB;
        ArchitectureDescriptionPtr interpreterArchitecture =
            ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticInterpreter runA(interpreterArchitecture, memoryA);
        SemanticInterpreter runB(interpreterArchitecture, memoryB);
        setInitialState(runA, 0);
        setInitialState(runB, 0);
        TESTS_ASSERT(runA.run(picCall) == SemanticInterpreter::EXIT_BRANCH);
        TESTS_ASSERT(runB.run(absCall) == SemanticInterpreter::EXIT_BRANCH);
        TESTS_ASSERT(runA.getNextAddress() == MODULE_BASE + 0x1020);
        TESTS_ASSERT(runA.getNextAddress() == runB.getNextAddress());
        // the callee: the return address is read back into rbx
        TESTS_ASSERT(runA.run(picPop) == SemanticInterpreter::EXIT_FALL_THROUGH);
        TESTS_ASSERT(runB.run(absPop) == SemanticInterpreter::EXIT_FALL_THROUGH);
        TESTS_ASSERT(runA.getRegister(AMD64_REG_RBX).getWord(0) == MODULE_BASE + 0x1005);
        TESTS_ASSERT(runA.getRegister(AMD64_REG_RBX).getWord(0) ==
                     runB.getRegister(AMD64_REG_RBX).getWord(0));
        TESTS_ASSERT(runA.getRegister(AMD64_REG_RSP).getWord(0) == STACK);
        printf("  call / pop: the return address is the module address + base\n");
    }

    // The lowering of the module blocks: the AMD64 lowering and the A64
    // lowering accept every form, and the flagged constants of the code read
    // the base symbol; the absolute code reads none
    void testLowering()
    {
        ArchitectureDescriptionPtr host = ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
        ArchitectureDescriptionPtr a64Host = ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        uint withSymbol = 0;
        for (uint i = 0; i < FORMS_COUNT; i++)
        {
            SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            SemanticBlock abs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(formCode(i), ORIGIN, makeLifter(picArchitecture), pic));
            TESTS_ASSERT(liftCode(formCode(i), ORIGIN, makeLifter(absArchitecture), abs));
            SemanticLegalizer picLegalizer(picArchitecture, host);
            picLegalizer.legalize(pic);
            SemanticLegalizer absLegalizer(absArchitecture, host);
            absLegalizer.legalize(abs);

            // The AMD64 lowering, module mode on
            ModuleAmd64RegisterMap amd64Map;
            AMD64Lowering amd64;
            amd64.setModuleRelative(true);
            AMD64Lowering::LoweredBlock lowered;
            amd64.lowerBlock(pic, amd64Map, lowered);
            TESTS_ASSERT(lowered.m_code.getSize() > 0);
            uint symbols = countSymbol(lowered.m_dependencies, BASE_SYMBOL);
            // A direct branch to a flagged target is a label of the block (the
            // code is laid out by the offsets): it reads no base. The other
            // flagged constants are values, which read the base
            const bool isDirectBranch = (i == 5) || (i == 6);
            TESTS_ASSERT((symbols > 0) ==
                         (hasModuleRelative(pic) && !isDirectBranch));
            withSymbol += (symbols > 0) ? 1 : 0;
            // The absolute block has no base symbol
            AMD64Lowering absoluteAmd64;
            AMD64Lowering::LoweredBlock absoluteLowered;
            absoluteAmd64.lowerBlock(abs, amd64Map, absoluteLowered);
            TESTS_ASSERT(countSymbol(absoluteLowered.m_dependencies, BASE_SYMBOL) == 0);

            // The A64 lowering of the same IR (the A64 host), module mode on
            SemanticBlock a64Pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(formCode(i), ORIGIN, makeLifter(picArchitecture), a64Pic));
            SemanticLegalizer a64Legalizer(picArchitecture, a64Host);
            a64Legalizer.legalize(a64Pic);
            ModuleA64RegisterMap a64Map;
            A64Lowering a64;
            a64.setModuleRelative(true);
            SemanticLoweredBlock a64Lowered;
            a64.lowerBlock(a64Pic, a64Map, a64Lowered);
            TESTS_ASSERT(a64Lowered.m_code.getSize() > 0);
        }
        printf("  lowering: %u forms lowered by both, %u with the base symbol\n",
               FORMS_COUNT, withSymbol);
    }

    virtual void test()
    {
        testDefaults();
        testIr();
        testDifferential();
        testValues();
        testCallPop();
        testLowering();
        printf("IA-32 module-relative tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The number of differential runs, and of blocks with module constants
    uint m_compared;
    uint m_flagged;
};

// Instance test object
TestObjectTestIA32SemanticsModule g_globalTestIA32SemanticsModule;
