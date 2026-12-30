/*
 * TestA64LoweringPic.cpp
 *
 * The position independent (module relative) x86-64 blocks through the A64
 * lowering. The forms of TestIA32SemanticsModule are lifted by the AMD64 lifter
 * in module mode (the offsets, with MODULE_RELATIVE constants), legalized and
 * lowered for the A64 target with the module mode on, and run on two backends:
 *   - "a64 native": the lowered code runs on the arm64 host (Linux and Apple).
 *     Elsewhere the backend is unavailable and prints its SKIP reason;
 *   - "a64 lift-back": the words are decoded and lifted by the A64 lifter and
 *     interpreted (every host). It is never counted as a native run.
 * The oracle is the interpreter on the absolute block, lifted at the origin plus
 * the module base. Each run is at a non-zero module base: the run time address of
 * an offset is the base plus the offset, and the module base symbol of the
 * lowering holds it. The exit, the next address, the general registers, the
 * flags and the memory window must be equal.
 *
 * The addr32 form (a rip relative operand with the address size prefix) reads
 * (base + offset) mod 2^32: the lifter truncates the module relative address.
 *
 * The counts are pinned: every form lowers, every run passes, and the exits
 * the interpreter takes are the expected ones (the backend must pass them all).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/Opcode.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/semantics/Semantics.h"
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
#include "LoweringDifferential.h"

using namespace ia32dis;

namespace {

// The link address of the first instruction (a module offset), the module base of
// the runs, and the base of the addr32 row (above 4 GiB, so the truncation shows)
const uint64 ORIGIN = 0x1000;
const uint64 MODULE_BASE = 0x20000;
const uint64 ADDR32_MODULE_BASE = 0x100020000ULL;

// The memory of the runs: the absolute addresses [0, MEMORY_SIZE) of the oracle,
// and the window of the lowered code (based at 0 too). The stack and the fs base
// are inside it
const uint MEMORY_SIZE = 0x40000;
const uint64 STACK = 0x28000;
const uint64 FS_BASE = 0x3000;

// The name of the module base symbol of the lowering (the default)
const char* BASE_SYMBOL = "dismount_module_base";

// The pinned counts (the forms, the runs and their exits, the module constants)
const uint FORMS_COUNT = 14;
const uint FLAGGED_FORMS = 12;      // every form but mov eax, [abs], movabs
const uint SYMBOL_FORMS = 10;       // the flagged forms but the direct jmp and jne
const uint RUNS_PER_BACKEND = 2 * FORMS_COUNT;
const uint FALL_THROUGH_RUNS = 19;  // the oracle falls through (jne with the flag set too)
const uint BRANCH_RUNS = 9;         // the oracle branches (call, jmp, jne, jmp mem, call mem)

// The guest memory: a deterministic pattern, the same in the oracle and the window
uint8 gWindow[MEMORY_SIZE];
uint8 gOracle[MEMORY_SIZE];

// The pattern differs between addresses that differ only above bit 16 (the
// known defect below must see its wrong address)
uint8 patternAt(uint index)
{
    return (uint8)(index * 7 + 3 + (index >> 16) * 29 + (index >> 8) * 5);
}

void fillPattern(uint8* memory)
{
    for (uint i = 0; i < MEMORY_SIZE; i++)
        memory[i] = patternAt(i);
}

// The oracle's memory: the absolute addresses of the pattern
class PatternMemory : public SemanticMemory {
public:
    PatternMemory(uint8* bytes) : m_bytes(bytes) {}

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address >= MEMORY_SIZE) || (size > MEMORY_SIZE - address))
            return false;
        for (uint i = 0; i < size; i++)
            buffer[i] = m_bytes[(uint)address + i];
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address >= MEMORY_SIZE) || (size > MEMORY_SIZE - address))
            return false;
        for (uint i = 0; i < size; i++)
            m_bytes[(uint)address + i] = buffer[i];
        return true;
    }

private:
    uint8* m_bytes;
};

// The register map of the A64 target: the state is x28, the memory base x27, the
// guest registers and the flags at 0x1000 + 8 * id, the temporaries at 0x4000
class PicA64Layout : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x1000 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x4000 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The register inputs of a run: the 16 general registers (RSP is the stack), the
// fs base and the zero flag. The other flags are clear
struct PicInput {
    uint m_id;
    uint64 m_value;
};

uint64 gprValue(uint index)
{
    return 0x9E3779B97F4A7C15ULL * (uint64)(index + 1);
}

// The inputs of a run with the zero flag zf
void makeInputs(uint64 zf, PicInput* inputs)
{
    uint count = 0;
    for (uint i = 0; i < 16; i++)
    {
        inputs[count].m_id = AMD64_REG_RAX + i;
        inputs[count].m_value = (i == 4) ? STACK : gprValue(i);     // rsp is number 4
        count++;
    }
    inputs[count].m_id = IA32_REG_FS_BASE;
    inputs[count].m_value = FS_BASE;
    count++;
    inputs[count].m_id = IA32_REG_ZF;
    inputs[count].m_value = zf;
    count++;
}

const uint INPUT_COUNT = 18;

// The flags compared after a run (defined by cmp; the others are unchanged)
const uint FLAG_IDS[] = { IA32_REG_CF, IA32_REG_PF, IA32_REG_AF, IA32_REG_ZF,
                          IA32_REG_SF, IA32_REG_OF };
const uint FLAG_COUNT = sizeof(FLAG_IDS) / sizeof(FLAG_IDS[0]);

// The state buffer of the native runs, 16 byte aligned
uint8 gStateRaw[loweringdiff::STATE_BUFFER_SIZE + 16];

uint8* alignedState()
{
    return reinterpret_cast<uint8*>((((uintptr_t)gStateRaw) + 15) & ~(uintptr_t)15);
}

void putWord(uint8* state, uint offset, uint64 value)
{
    for (uint i = 0; i < 8; i++)
        state[offset + i] = (uint8)(value >> (8 * i));
}

uint64 getWord(const uint8* state, uint offset)
{
    uint64 value = 0;
    for (uint i = 0; i < 8; i++)
        value |= (uint64)state[offset + i] << (8 * i);
    return value;
}

// One form of the differential. The addr32 form is hand encoded (the assembler
// has no address size prefix): mov rax, [eip+0x2000]
struct PicForm {
    const char* m_name;
    const char* m_text;
};

const PicForm gForms[] = {
    {"lea", "lea rax, [rip+0x100]"},
    {"mov load", "mov rbx, [rip+0x2000]"},
    {"cmp imm", "cmp qword [rip+0x40], 5"},
    {"mov store imm", "mov dword [rip+8], 0x11223344"},
    {"call", "call $+0x50"},                 // to 0x1050
    {"jmp", "jmp near $+0x20"},              // to 0x1020
    {"jne", "jne near $+0x10"},              // to 0x1010
    {"mov absolute", "mov eax, [0x1800]"},
    {"mov imm64", "mov rax, 0x1234567890"},
    {"fs rip", "mov rax, fs:[rip+0x10]"},
    {"lea 32", "lea eax, [rip+0x100]"},
    {"push rip", "push qword [rip+0x10]"},
    {"jmp mem", "jmp qword [rip+0x10]"},
    {"call mem", "call qword [rip+0x10]"}
};

// The assembler stack of the first pass binary: the code doesn't use it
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

// The code of the addr32 probe, hand encoded (the assembler has no address size prefix)
cBuffer addr32Code()
{
    const uint8 bytes[] = { 0x67, 0x48, 0x8B, 0x05, 0x00, 0x20, 0x00, 0x00 };
    cBuffer code(sizeof(bytes));
    for (uint i = 0; i < sizeof(bytes); i++)
        code[i] = bytes[i];
    return code;
}

// The code of a form: the assembled text
cBuffer formCode(const PicForm& form)
{
    return assemble(form.m_text);
}

ProcessorAddress addr(uint64 address)
{
    return ProcessorAddress(ProcessorAddress::PROCESSOR_64, address);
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

// Lift the instructions of 'code', at 'origin', into 'block' (the fall through is
// the address after the code). Return false if an instruction doesn't decode or lift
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

// True when an operand of the block is a MODULE_RELATIVE constant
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

// The number of the dependencies of a lowered block with the name 'name'
uint countSymbol(const cList<SemanticLoweredBlock::LabelDependency>& dependencies,
                 const char* name)
{
    uint count = 0;
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = dependencies.begin();
         d != dependencies.end(); d++)
        if ((*d).m_name == cString(name))
            count++;
    return count;
}

// The inputs of a run, for the interpreter
void setInterpreterState(SemanticInterpreter& interpreter, uint64 zf)
{
    PicInput inputs[INPUT_COUNT];
    makeInputs(zf, inputs);
    for (uint i = 0; i < INPUT_COUNT; i++)
        interpreter.setRegister(inputs[i].m_id, SemanticValue(inputs[i].m_value));
}

// The inputs of a run, for the state of the lowered code
void setNativeState(uint8* state, const SemanticRegisterMap& map, uint64 zf)
{
    for (uint i = 0; i < loweringdiff::STATE_CLEAR_SIZE; i++)
        state[i] = 0;
    PicInput inputs[INPUT_COUNT];
    makeInputs(zf, inputs);
    for (uint i = 0; i < INPUT_COUNT; i++)
        putWord(state, map.getStateOffset(inputs[i].m_id), inputs[i].m_value);
}

// The exit of a run against the interpreter's: a fall through is a label exit to
// the next address; a branch is a label (a direct branch is folded), a branch or
// a call to the next address
bool exitMatches(const loweringdiff::RunResult& native,
                 SemanticInterpreter::ExitReason reason, uint64 next)
{
    if (reason == SemanticInterpreter::EXIT_FALL_THROUGH)
        return (native.m_kind == loweringdiff::RUN_LABEL) && (native.m_address == next);
    if (reason == SemanticInterpreter::EXIT_BRANCH)
        return ((native.m_kind == loweringdiff::RUN_LABEL) ||
                (native.m_kind == loweringdiff::RUN_BRANCH) ||
                (native.m_kind == loweringdiff::RUN_CALL)) &&
               (native.m_address == next);
    return false;
}

} // namespace

class TestObjectTestA64LoweringPic : public cTestObject {
public:
    TestObjectTestA64LoweringPic() : m_flagged(0) {}

    // The IR: the forms lift in module mode, with the flagged constants. The addr32
    // probe has the flagged constant too, and truncates it (see probeAddr32)
    void testIr()
    {
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        for (uint i = 0; i < FORMS_COUNT; i++)
        {
            SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(formCode(gForms[i]), ORIGIN, makeLifter(picArchitecture), pic));
            if (hasModuleRelative(pic))
                m_flagged++;
        }
        TESTS_ASSERT(m_flagged == FLAGGED_FORMS);
        SemanticBlock probe(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(addr32Code(), ORIGIN, makeLifter(picArchitecture), probe));
        TESTS_ASSERT(hasModuleRelative(probe));
    }

    // The addr32 rip relative load of module code: the address is the run time address
    // (the module base added) cut to 32 bits, as the absolute block of the oracle has it
    void probeAddr32(loweringdiff::LoweringBackend& backend, const char* label)
    {
        backend.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        backend.setModuleRelative(true);
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        ArchitectureDescriptionPtr interpreterArchitecture =
            ArchitectureDescriptionFactory::getArchitecture(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        PicA64Layout layout;
        SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(addr32Code(), ORIGIN, makeLifter(picArchitecture), pic));
        SemanticLoweredBlock lowered;
        cString refusal;
        TESTS_ASSERT(loweringdiff::lowerPrepared(backend, picArchitecture, pic, layout,
                                                 lowered, refusal));
        SemanticBlock abs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        TESTS_ASSERT(liftCode(addr32Code(), ORIGIN + ADDR32_MODULE_BASE,
                              makeLifter(absArchitecture), abs));

        fillPattern(gWindow);
        uint8* state = alignedState();
        setNativeState(state, layout, 0);
        loweringdiff::RowMemory memory(gWindow, MEMORY_SIZE, 0, ADDR32_MODULE_BASE);
        const loweringdiff::RunResult native = backend.run(lowered, state, memory);

        fillPattern(gOracle);
        PatternMemory oracleMemory(gOracle);
        SemanticInterpreter interpreter(interpreterArchitecture, oracleMemory);
        setInterpreterState(interpreter, 0);
        const SemanticInterpreter::ExitReason reason = interpreter.run(abs);

        TESTS_ASSERT(native.m_ran && (native.m_error == NULL));
        TESTS_ASSERT(exitMatches(native, reason, interpreter.getNextAddress()));
        const uint64 nativeValue = getWord(state, layout.getStateOffset(AMD64_REG_RAX));
        const uint64 oracleValue = interpreter.getRegister(AMD64_REG_RAX).getWord(0);
        TESTS_ASSERT(nativeValue == oracleValue);
    }

    // Lower the forms for the backend, run each at zf 0 and 1, and compare with the
    // interpreter. Return false when the backend has no code to run (the reason is printed)
    bool runBackend(loweringdiff::LoweringBackend& backend, const char* label, uint& passed)
    {
        cString whyNot;
        if (!backend.available(whyNot))
        {
            cSArray<char> text = whyNot.getASCIIstring();
            printf("%s: %s\n", label, text.getBuffer());
            return false;
        }
        backend.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        backend.setModuleRelative(true);
        ArchitectureDescriptionPtr picArchitecture = makeArchitecture(true);
        ArchitectureDescriptionPtr absArchitecture = makeArchitecture(false);
        ArchitectureDescriptionPtr interpreterArchitecture =
            ArchitectureDescriptionFactory::getArchitecture(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        PicA64Layout layout;
        uint lowerings = 0;
        uint symbolForms = 0;
        uint fallThrough = 0;
        uint branches = 0;
        passed = 0;
        for (uint i = 0; i < FORMS_COUNT; i++)
        {
            const PicForm& form = gForms[i];
            const uint64 base = MODULE_BASE;
            const cBuffer code = formCode(form);

            // The module block, legalized and lowered for the backend
            SemanticBlock pic(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(code, ORIGIN, makeLifter(picArchitecture), pic));
            SemanticLoweredBlock lowered;
            cString refusal;
            const bool isLowered = loweringdiff::lowerPrepared(backend, picArchitecture, pic,
                                                               layout, lowered, refusal);
            if (!isLowered)
            {
                cSArray<char> text = refusal.getASCIIstring();
                printf("FAILED %s %s: the lowering refuses: %s\n", label, form.m_name,
                       text.getBuffer());
            }
            TESTS_ASSERT(isLowered);
            lowerings++;
            // The flagged constants that are values read the base symbol; a direct
            // branch to a flagged target is a label of the block
            const bool isDirectBranch = (i == 5) || (i == 6);
            const uint symbols = countSymbol(lowered.m_dependencies, BASE_SYMBOL);
            TESTS_ASSERT((symbols > 0) == (hasModuleRelative(pic) && !isDirectBranch));
            symbolForms += (symbols > 0) ? 1 : 0;

            // The oracle: the absolute block at the origin plus the base
            SemanticBlock abs(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            TESTS_ASSERT(liftCode(code, ORIGIN + base, makeLifter(absArchitecture), abs));

            for (uint zf = 0; zf < 2; zf++)
            {
                // The native (or lift-back) run at the module base
                fillPattern(gWindow);
                uint8* state = alignedState();
                setNativeState(state, layout, zf);
                loweringdiff::RowMemory memory(gWindow, MEMORY_SIZE, 0, base);
                const loweringdiff::RunResult native = backend.run(lowered, state, memory);

                // The oracle: the interpreter on the absolute block
                fillPattern(gOracle);
                PatternMemory oracleMemory(gOracle);
                SemanticInterpreter interpreter(interpreterArchitecture, oracleMemory);
                setInterpreterState(interpreter, zf);
                const SemanticInterpreter::ExitReason reason = interpreter.run(abs);
                const uint64 next = interpreter.getNextAddress();

                bool same = native.m_ran && (native.m_error == NULL) &&
                            exitMatches(native, reason, next);
                for (uint r = 0; same && (r < 16); r++)
                    same = getWord(state, layout.getStateOffset(AMD64_REG_RAX + r)) ==
                           interpreter.getRegister(AMD64_REG_RAX + r).getWord(0);
                for (uint f = 0; same && (f < FLAG_COUNT); f++)
                    same = (getWord(state, layout.getStateOffset(FLAG_IDS[f])) & 1) ==
                           (interpreter.getRegister(FLAG_IDS[f]).getWord(0) & 1);
                for (uint m = 0; same && (m < MEMORY_SIZE); m++)
                    same = gWindow[m] == gOracle[m];
                if (!same)
                {
                    printf("FAILED %s %s zf=%u base=0x%llx: the exit (kind %d, address 0x%llx) "
                           "or the state differs from the interpreter (reason %d, next 0x%llx)\n",
                           label, form.m_name, (unsigned)zf, (unsigned long long)base,
                           (int)native.m_kind, (unsigned long long)native.m_address,
                           (int)reason, (unsigned long long)next);
                }
                TESTS_ASSERT(same);
                passed++;
                if (reason == SemanticInterpreter::EXIT_FALL_THROUGH)
                    fallThrough++;
                else if (reason == SemanticInterpreter::EXIT_BRANCH)
                    branches++;
            }
        }
        TESTS_ASSERT(lowerings == FORMS_COUNT);
        TESTS_ASSERT(passed == RUNS_PER_BACKEND);
        TESTS_ASSERT(fallThrough == FALL_THROUGH_RUNS);
        TESTS_ASSERT(branches == BRANCH_RUNS);
        TESTS_ASSERT(symbolForms == SYMBOL_FORMS);
        printf("%s: %u runs passed (%u fall through, %u branches), %u forms with the base symbol\n",
               label, (unsigned)passed, (unsigned)fallThrough, (unsigned)branches,
               (unsigned)symbolForms);
        return true;
    }

    virtual void test()
    {
        testIr();
        uint passed = 0;
        loweringdiff::A64NativeBackend nativeBackend;
        if (runBackend(nativeBackend, "pic a64 native", passed))
            probeAddr32(nativeBackend, "pic a64 native");
        loweringdiff::A64LiftBackBackend liftBackBackend;
        uint liftBackPassed = 0;
        TESTS_ASSERT(runBackend(liftBackBackend, "pic a64 lift-back", liftBackPassed));
        TESTS_ASSERT(liftBackPassed == RUNS_PER_BACKEND);
        probeAddr32(liftBackBackend, "pic a64 lift-back");
        printf("A64 lowering position independent tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    uint m_flagged;
};

// Instance test object
TestObjectTestA64LoweringPic g_globalTestA64LoweringPic;
