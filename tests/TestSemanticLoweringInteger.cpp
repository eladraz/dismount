/*
 * TestSemanticLoweringInteger.cpp
 *
 * Native tests of the integer operations of the AMD64 lowering which
 * AMD64LoweringInteger.cpp covers. The entries (the operations, the widths, the
 * behaviours, the carries) and their inputs (the edge values and the random
 * values) are the synthetic integer table of LoweringCasesInteger.cpp, shared with
 * the A64 test (TestA64LoweringSynthetic.cpp). Each entry is one IR operation
 * lowered with AMD64Lowering, run natively on the host, and compared with the
 * SemanticInterpreter on the same guest registers: the destination, the next
 * address and the trap (kind and program counter) of the fault.
 *
 * A divide error on the host would kill the test: the lowering guards every
 * division. The IA-32 rows of adc and sbb and the A64 rows of adc, sbc and ngc
 * are lifted, legalized, lowered and run as well (below the table).
 *
 * The native runs need an executable mapping and an x86-64 Linux host; the
 * other hosts skip them.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#define LOWERING_INTEGER_NATIVE 1
#endif

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/AMD64Lowering.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "LoweringCasesInteger.h"
#include "LoweringCasesCarry.h"

// The helpers and the test object are local to this file
namespace {

// The guest registers of the table and the guest address of its blocks
using integercases::SRC0;
using integercases::SRC1;
using integercases::DEST;
using integercases::ROW_ADDRESS;
using integercases::IntegerCase;
using integercases::IntegerCaseTable;
using integercases::IntegerSample;

// The guest is the AMD64 description (only its registers are used)
static ArchitectureDescriptionPtr getGuest()
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

// The target of the legalizer: the AMD64 processor
static ArchitectureDescriptionPtr getTarget()
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

// The state of the tests: the guest registers at 0x400 + 8 * id, the program
// counter at 0x100 and the exit reason at 0x110, as the runtime lays them out
class IntegerTestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x400 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 8; }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The stack of the first pass binary, which the assembler of the tests wants
class IntegerTestStack : public StackInterface {
public:
    IntegerTestStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    RegisterAllocationTable m_registers;
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; }
};

// The memory of the interpreter: the blocks of the tests don't access it
class IntegerNoMemory : public SemanticMemory {
public:
    virtual bool read(uint64, uint8*, uint) { return false; }
    virtual bool write(uint64, const uint8*, uint) { return false; }
};

#ifdef LOWERING_INTEGER_NATIVE
// The guest registers of the A64 blocks: the state holds the register 'id' at
// 0x1000 + 8 * id (the flags are registers too). The temporaries are 16 bytes
class Arm64TestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x200 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The native function: the state in rdi, the memory bias in rsi
typedef void (*NativeFunction)(uint64* state, uint8* bias);

// The prologue and the epilogue of the native function (the exit label)
static const char* const gPrologue =
    "push rbx\npush rbp\npush r12\npush r13\npush r14\npush r15\n"
    "mov r15, rdi\nmov r14, rsi\n";
static const char* const gEpilogue =
    "pop r15\npop r14\npop r13\npop r12\npop rbp\npop rbx\nret\n";

// Assemble a text into bytes
static cBuffer assembleBytes(const char* text)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new IntegerTestStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    cStringerStreamPtr stream = assembler->getAssembler();
    *stream << cString(text);
    IA32AssemblerStream* assembly =
                dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
    TESTS_ASSERT(assembly != NULL);
    assembly->assemble();
    const cBuffer& data = binary->getCurrentBlockData();
    cBuffer code(data.getSize());
    for (uint i = 0; i < data.getSize(); i++)
        code[i] = data[i];
    return code;
}

// Write a 32 bit little endian value at 'offset'
static void patch32(cBuffer& code, uint offset, int32 value)
{
    for (uint b = 0; b < 4; b++)
        code[offset + b] = (uint8)((uint32)value >> (8 * b));
}

// Lower a block and link it into executable memory: the code is the
// prologue, the lowered block, a stub for each guest address it leaves to
// (the next program counter and the reason "not a trap") and the epilogue.
// Return the function, or NULL when the host won't map executable memory
static NativeFunction buildNative(const SemanticBlock& block,
                                  const SemanticRegisterMap& registerMap,
                                  void*& memory, uint& memorySize)
{
    AMD64Lowering lowering;
    AMD64Lowering::LoweredBlock lowered;
    lowering.lowerBlock(block, registerMap, lowered);

    const cBuffer prologue = assembleBytes(gPrologue);
    const cBuffer epilogue = assembleBytes(gEpilogue);

    // The stubs, one for each guest label the block refers to
    cList<cString> names;
    for (cList<AMD64Lowering::LabelDependency>::iterator d =
            lowered.m_dependencies.begin();
         d != lowered.m_dependencies.end(); d++)
    {
        bool isKnown = (*d).m_name == AMD64Lowering::getExitLabel();
        for (cList<cString>::iterator n = names.begin(); n != names.end(); n++)
            isKnown = isKnown || (*n == (*d).m_name);
        if (!isKnown)
            names.append((*d).m_name);
    }
    const uint codeOffset = prologue.getSize();
    uint offset = codeOffset + lowered.m_code.getSize();
    cList<uint> stubOffsets;
    cList<cBuffer> stubs;
    for (cList<cString>::iterator n = names.begin(); n != names.end(); n++)
    {
        // The name is B_<hex>: the next program counter, with the reason
        // 0x1000 (not a trap), then the jump to the epilogue
        cSArray<char> label = (*n).getASCIIstring();
        char text[200];
        snprintf(text, sizeof(text),
                 "mov rax, 0x%s\nmov qword [r15+0x100], rax\n"
                 "mov qword [r15+0x110], 0x1000\n", label.getBuffer() + 2);
        cBuffer stub = assembleBytes(text);
        stubOffsets.append(offset);
        stubs.append(stub);
        offset += stub.getSize() + 5;
    }
    const uint epilogueOffset = offset;

    const uint size = epilogueOffset + epilogue.getSize();
    cBuffer code(size);
    for (uint i = 0; i < codeOffset; i++)
        code[i] = prologue[i];
    for (uint i = 0; i < lowered.m_code.getSize(); i++)
        code[codeOffset + i] = lowered.m_code[i];
    cList<uint>::iterator so = stubOffsets.begin();
    for (cList<cBuffer>::iterator s = stubs.begin(); s != stubs.end(); s++, so++)
    {
        for (uint i = 0; i < (*s).getSize(); i++)
            code[*so + i] = (*s)[i];
        // jmp epilogue
        const uint jump = *so + (*s).getSize();
        code[jump] = 0xE9;
        patch32(code, jump + 1, (int32)(epilogueOffset - (jump + 5)));
    }
    for (uint i = 0; i < epilogue.getSize(); i++)
        code[epilogueOffset + i] = epilogue[i];

    // Resolve the references of the lowered code
    for (cList<AMD64Lowering::LabelDependency>::iterator d =
            lowered.m_dependencies.begin();
         d != lowered.m_dependencies.end(); d++)
    {
        uint target = epilogueOffset;
        if (!((*d).m_name == AMD64Lowering::getExitLabel()))
        {
            target = 0;
            cList<uint>::iterator so2 = stubOffsets.begin();
            for (cList<cString>::iterator n = names.begin(); n != names.end();
                 n++, so2++)
            {
                if (*n == (*d).m_name)
                    target = *so2;
            }
        }
        const uint field = codeOffset + (*d).m_offset;
        patch32(code, field, (int32)(target - (field + 4)));
    }

    memory = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
    {
        memory = NULL;
        return NULL;
    }
    memorySize = size;
    for (uint i = 0; i < size; i++)
        ((uint8*)memory)[i] = code[i];
    return reinterpret_cast<NativeFunction>(memory);
}
#endif

#ifdef LOWERING_INTEGER_NATIVE
// The state of the native A64 runs (the registers at 0x1000 + 8 * id)
static uint64 gArm64State[0x2000];
#endif
class TestObjectTestSemanticLoweringInteger : public cTestObject {
public:
    TestObjectTestSemanticLoweringInteger() : m_failures(0), m_cases(0),
                                              m_arm64Cases(0), m_skipped(0),
                                              m_table(NULL) {}

    virtual void test()
    {
        testRejections();
#ifdef LOWERING_INTEGER_NATIVE
        IntegerCaseTable table;
        m_table = &table;
        runTable();
        testArm64AddCarry();
        testIa32CarryRows();
#endif
        cout << "integer: " << m_cases << " cases native==interpreter";
        if (m_skipped != 0)
            cout << ", " << m_skipped << " skipped (no executable memory)";
        cout << endl;
#ifdef LOWERING_INTEGER_NATIVE
        cout << "integer arm64 carry: " << m_arm64Cases
             << " cases native==interpreter" << endl;
#endif
        TESTS_ASSERT(m_failures == 0);
#ifdef LOWERING_INTEGER_NATIVE
        // No vacuous pass: the native comparisons ran (or were skipped)
        TESTS_ASSERT(m_cases > 0 || m_skipped > 0);
#endif
        cout << "Semantic lowering integer tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The lowering refuses what it doesn't cover, naming the operation
    void testRejections()
    {
        const SemanticType wide = SemanticType::integer(128);
        const SemanticType narrow = SemanticType::integer(8);
        const SemanticOperand x1 = SemanticOperand::registerOperand(SRC0, wide);
        const SemanticOperand x2 = SemanticOperand::registerOperand(SRC1, wide);
        const SemanticOperand x3 = SemanticOperand::registerOperand(DEST, wide);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        block.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, ROW_ADDRESS), 4);
        block.append(SemanticInstruction(SemanticOperation::OP_DIVIDE_UNSIGNED,
                                         wide, x3, x1, x2));
        TESTS_EXCEPTION(lowerBlockOnly(block));

        // The high product of bytes isn't a native multiplication
        const SemanticOperand b1 = SemanticOperand::registerOperand(SRC0, narrow);
        const SemanticOperand b2 = SemanticOperand::registerOperand(SRC1, narrow);
        const SemanticOperand b3 = SemanticOperand::registerOperand(DEST, narrow);
        SemanticBlock bytes(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        bytes.beginGuestInstruction(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, ROW_ADDRESS), 4);
        bytes.append(SemanticInstruction(
                SemanticOperation::OP_MULTIPLY_HIGH_SIGNED_UNSIGNED,
                narrow, b3, b1, b2));
        TESTS_EXCEPTION(lowerBlockOnly(bytes));
    }

    // Lower a block with the AMD64 lowering (the rejections are thrown)
    static void lowerBlockOnly(const SemanticBlock& block)
    {
        IntegerTestRegisterMap registerMap;
        AMD64Lowering lowering;
        AMD64Lowering::LoweredBlock lowered;
        lowering.lowerBlock(block, registerMap, lowered);
    }

#ifdef LOWERING_INTEGER_NATIVE
    // Every entry of the shared table: its block is lowered for the AMD64
    // target and linked, and each of its samples runs natively and in the
    // interpreter from the same inputs
    void runTable()
    {
        for (uint e = 0; e < m_table->getCount(); e++)
        {
            const IntegerCase& entry = m_table->getCase(e);
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            IntegerCaseTable::buildBlock(entry, block);
            SemanticBlock legalized(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            IntegerCaseTable::buildBlock(entry, legalized);
            SemanticLegalizer legalizer(getGuest(), getTarget());
            legalizer.legalize(legalized);
            IntegerTestRegisterMap registerMap;
            void* memory = NULL;
            uint memorySize = 0;
            NativeFunction function = buildNative(legalized, registerMap,
                                                  memory, memorySize);
            if (function == NULL)
            {
                m_skipped++;
                continue;
            }
            for (uint s = 0; s < entry.m_sampleCount; s++)
                compareCase(entry, block, function, m_table->getSample(entry, s));
            munmap(memory, memorySize);
        }
    }

    // One sample: the native run and the interpreter (the oracle of the shared
    // table) from the same inputs. Return false on a difference
    bool compareCase(const IntegerCase& entry, const SemanticBlock& block,
                     NativeFunction function, const IntegerSample& sample)
    {
        loweringdiff::PreparedInput inputs[3];
        const uint count = IntegerCaseTable::getInputs(entry, sample, inputs);
        loweringdiff::PreparedOutcome expected;
        loweringdiff::interpretPrepared(getGuest(), block, inputs, count, DEST,
                                        entry.m_bits, expected);

        uint64 state[0x400];
        memset(state, 0, sizeof(state));
        for (uint i = 0; i < count; i++)
            state[(0x400 + inputs[i].m_guest * 8) / 8] = inputs[i].m_value;
        function(state, NULL);
        m_cases++;

        char name[160];
        IntegerCaseTable::describe(entry, name, sizeof(name));
        const uint64 pc = state[0x100 / 8];
        const uint64 exitReason = state[0x110 / 8];
        const bool isTrap = (exitReason & 0xFF) == AMD64Lowering::EXIT_TRAP;
        const uint64 faultKind = (exitReason >> AMD64Lowering::EXIT_TRAP_KIND_SHIFT) & 0xFF;
        if (expected.m_reason == SemanticInterpreter::EXIT_TRAP)
        {
            // A divide error: the same trap, the same guest instruction
            if (!isTrap || (faultKind != SemanticOperation::TRAP_FAULT) ||
                (expected.m_trapKind != SemanticOperation::TRAP_FAULT) ||
                (pc != ROW_ADDRESS) || (expected.m_next != ROW_ADDRESS))
            {
                reportCase(name, inputs, count, "the trap differs from the interpreter");
                return false;
            }
            return true;
        }
        if ((expected.m_reason != SemanticInterpreter::EXIT_FALL_THROUGH) || isTrap)
        {
            reportCase(name, inputs, count, "the exit differs from the interpreter");
            return false;
        }
        if (pc != expected.m_next)
        {
            reportCase(name, inputs, count, "the next address differs from the interpreter");
            return false;
        }
        const uint64 mask = IntegerCaseTable::widthMask(entry.m_bits);
        const uint64 actual = state[(0x400 + DEST * 8) / 8] & mask;
        if (expected.m_destination != actual)
        {
            cout << "  " << name << " native " << HEXQWORD(actual)
                 << " interpreter " << HEXQWORD(expected.m_destination) << endl;
            reportCase(name, inputs, count, "the result differs from the interpreter");
            return false;
        }
        return true;
    }

    void reportCase(const char* name, const loweringdiff::PreparedInput* inputs,
                    uint count, const char* message)
    {
        fprintf(stderr, "TestSemanticLoweringInteger: %s [%s]: %s (inputs", name,
                __FILE__, message);
        for (uint i = 0; i < count; i++)
            fprintf(stderr, " reg%u=0x%llx", inputs[i].m_guest,
                    (unsigned long long)inputs[i].m_value);
        fprintf(stderr, ")\n");
        m_failures++;
    }

    // The IA-32 rows of adc and sbb (8, 16 and 32 bits, with an immediate
    // operand and a register one), lifted, legalized for AMD64 (the IA-32 guest
    // gives the sub-registers and the flags), lowered and run natively. The
    // interpreter runs the lifted block: every register of the IA-32
    // description (the flags included) must be equal, masked to its width
    struct Ia32CarryRow {
        const char* m_hex;
        const char* m_text;
    };

    static const Ia32CarryRow* getIa32CarryRows(uint& count)
    {
        static const Ia32CarryRow rows[] = {
            { "11d8", "adc eax,ebx" },
            { "19d8", "sbb eax,ebx" },
            { "10d8", "adc al,bl" },
            { "6619d8", "sbb ax,bx" },
            { "83d001", "adc eax,1" },
            { "83da00", "sbb edx,0" }
        };
        count = sizeof(rows) / sizeof(rows[0]);
        return rows;
    }

    // The hex digit of a character, or -1
    static int carryHexDigit(char c)
    {
        if ((c >= '0') && (c <= '9')) return c - '0';
        if ((c >= 'a') && (c <= 'f')) return c - 'a' + 10;
        if ((c >= 'A') && (c <= 'F')) return c - 'A' + 10;
        return -1;
    }

    // The bytes of a row (two hex digits each), 0 when there are none or too many
    static uint parseCarryHex(const char* text, uint8* out, uint max)
    {
        uint count = 0;
        int high = -1;
        for (const char* p = text; *p; p++)
        {
            const int v = carryHexDigit(*p);
            if (v < 0)
                continue;
            if (high < 0)
            {
                high = v;
                continue;
            }
            if (count >= max)
                return 0;
            out[count++] = (uint8)((high << 4) | v);
            high = -1;
        }
        return (high < 0) ? count : 0;
    }

    // Lift the one instruction of a row at the block address (IA-32, flat)
    static bool liftIa32Row(const Ia32CarryRow& row, SemanticBlock& block)
    {
        uint8 bytes[8];
        const uint size = parseCarryHex(row.m_hex, bytes, sizeof(bytes));
        if (size == 0)
            return false;
        cBuffer buffer(bytes, size);
        cMemoryStream stream(buffer);
        StreamDisassemblerPtr disassembler =
            StreamDisassemblerFactory::disassemble(
                    OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                    BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                    ProcessorAddress(ProcessorAddress::PROCESSOR_32, ROW_ADDRESS));
        OpcodePtr opcode = disassembler->next();
        if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != size))
            return false;
        IA32SemanticLifter lifter(
                OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                IA32SemanticLifter::SEGMENTS_FLAT);
        if (!lifter.lift(opcode, block))
            return false;
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_32, ROW_ADDRESS + size));
        return true;
    }

    // The register value of a state: the bits above the register width are
    // random (the lowering must read only the width), the flags are one bit
    uint64 ia32RandomRegister(uint bits)
    {
        const uint64 value = m_table->nextRandom();
        return (bits >= 64) ? value : (bits == 1) ? (value & 1) : value;
    }

    // Lift, legalize, lower and run one row natively, against the interpreter
    // on the lifted block. 'pairs' sets the eax and ebx edge values; the other
    // registers and the random runs are random
    void runIa32CarryRow(const Ia32CarryRow& row)
    {
        ArchitectureDescriptionPtr guest(new IA32Architecture(
                                    OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        if (!liftIa32Row(row, lifted))
        {
            reportIa32(row, "the row does not decode or lift");
            return;
        }
        SemanticBlock legalized(lifted);
        NativeFunction function = NULL;
        void* memory = NULL;
        uint memorySize = 0;
        try
        {
            SemanticLegalizer legalizer(guest, getTarget());
            legalizer.legalize(legalized);
            IntegerTestRegisterMap registerMap;
            function = buildNative(legalized, registerMap, memory, memorySize);
        } catch (cException&)
        {
            reportIa32(row, "the legalizer or the lowering refuses the row");
            return;
        }
        if (function == NULL)
        {
            m_skipped++;
            return;
        }
        const uint registers = guest->getRegistersCount();
        if (registers > 0x300)
        {
            reportIa32(row, "the register file is too large for the state");
            munmap(memory, memorySize);
            return;
        }
        uint64 edges[32];
        uint edgeCount = 0;
        IntegerCaseTable::edgeValues(32, edges, edgeCount);
        const uint runs = 2 * edgeCount * edgeCount + 64;
        for (uint run = 0; run < runs; run++)
        {
            // The first runs are the edge pairs of eax and ebx with the carry
            // 0 and 1; then random registers
            uint64 values[0x300];
            for (uint id = 0; id < registers; id++)
                values[id] = ia32RandomRegister(guest->getRegister(id).m_bits);
            if (run < 2 * edgeCount * edgeCount)
            {
                const uint pair = run / 2;
                values[ia32dis::IA32_REG_EAX] = edges[pair / edgeCount];
                values[ia32dis::IA32_REG_EBX] = edges[pair % edgeCount];
                values[ia32dis::IA32_REG_CF] = run & 1;
            }
            if (!compareIa32Run(row, guest, lifted, function, registers, values))
                break;
        }
        munmap(memory, memorySize);
    }

    // The registers the row's state holds: the registers of their own (not the
    // aliases, which are bits of a parent, and not the program counter, which
    // the lowered code writes to the exit state)
    static bool isIa32StateRegister(const ArchitectureDescription& guest, uint id)
    {
        const ArchitectureRegister& reg = guest.getRegister(id);
        return (reg.m_parent == ArchitectureRegister::NO_PARENT) &&
               (reg.m_file != ArchitectureRegister::FILE_PROGRAM_COUNTER);
    }

    // One run natively and in the interpreter from the same register values.
    // Return false on a mismatch
    bool compareIa32Run(const Ia32CarryRow& row,
                        const ArchitectureDescriptionPtr& guest,
                        SemanticBlock& lifted, NativeFunction function,
                        uint registers, const uint64* values)
    {
        IntegerNoMemory memory;
        SemanticInterpreter interpreter(guest, memory);
        uint64 state[0x400];
        memset(state, 0, sizeof(state));
        // The registers with a parent (ax, al, ah...) are bits of their
        // parent: only the registers of their own are set
        for (uint id = 0; id < registers; id++)
        {
            if (!isIa32StateRegister(*guest, id))
                continue;
            interpreter.setRegister(id, SemanticValue(values[id]));
            state[(0x400 + id * 8) / 8] = values[id];
        }
        const SemanticInterpreter::ExitReason reason = interpreter.run(lifted);
        function(state, NULL);
        m_cases++;

        const uint64 pc = state[0x100 / 8];
        const uint64 exitReason = state[0x110 / 8];
        if ((reason != SemanticInterpreter::EXIT_FALL_THROUGH) ||
            ((exitReason & 0xFF) == AMD64Lowering::EXIT_TRAP) ||
            (pc != interpreter.getNextAddress()))
        {
            reportIa32(row, "the exit differs from the interpreter");
            return false;
        }
        for (uint id = 0; id < registers; id++)
        {
            if (!isIa32StateRegister(*guest, id))
                continue;
            const uint bits = guest->getRegister(id).m_bits;
            const uint64 mask = (bits >= 64) ? ~(uint64)0 :
                                (((uint64)1 << bits) - 1);
            const uint64 expected = interpreter.getRegister(id).getWord(0) & mask;
            const uint64 actual = state[(0x400 + id * 8) / 8] & mask;
            if (expected != actual)
            {
                fprintf(stderr, "  %s register %s native 0x%llx interpreter 0x%llx\n",
                        row.m_text, guest->getRegister(id).m_name,
                        (unsigned long long)actual, (unsigned long long)expected);
                reportIa32(row, "a register differs from the interpreter");
                return false;
            }
        }
        return true;
    }

    void reportIa32(const Ia32CarryRow& row, const char* message)
    {
        fprintf(stderr, "TestSemanticLoweringInteger: %s [%s]: %s\n",
                row.m_text, __FILE__, message);
        m_failures++;
    }

    void testIa32CarryRows()
    {
        uint count = 0;
        const Ia32CarryRow* rows = getIa32CarryRows(count);
        for (uint r = 0; r < count; r++)
            runIa32CarryRow(rows[r]);
    }

    // The A64 words of the carry rows and their cases (LoweringCasesCarry.h)
    typedef carrycases::CarryRow Arm64CarryRow;

    static const Arm64CarryRow* getArm64CarryRows(uint& count)
    {
        return carrycases::getRows(count);
    }

    // Lift a row, legalize it for AMD64, lower and link it, then run the
    // edge values of the two sources with the carry (and random flags)
    void testArm64AddCarry()
    {
        uint count = 0;
        const Arm64CarryRow* rows = getArm64CarryRows(count);
        for (uint r = 0; r < count; r++)
            runArm64Row(rows[r]);
    }

    void runArm64Row(const Arm64CarryRow& row)
    {
        ArchitectureDescriptionPtr arm(new Arm64Architecture(128, 128));
        ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
                                         arm);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        ArmOpcodePtr opcode = ArmStreamDisassembler::decode(
                ArmInstructionSet::ARM_A64, row.m_word, 4, ROW_ADDRESS,
                ArmFeatureSet::all());
        if (opcode.getPointer() == NULL)
        {
            reportArm64(row, "the word doesn't decode");
            return;
        }
        lifter.lift(OpcodePtr((Opcode*)opcode.getPointer(),
                              SMARTPTR_DESTRUCT_NONE), block);
        block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, ROW_ADDRESS + 4));
        bool isAddCarry = false;
        const cList<SemanticInstruction>& instructions = block.getInstructions();
        for (cList<SemanticInstruction>::iterator i = instructions.begin();
             i != instructions.end(); i++)
        {
            isAddCarry = isAddCarry ||
                ((*i).getOperation() == SemanticOperation::OP_ADD_CARRY);
        }
        if (!isAddCarry)
        {
            reportArm64(row, "the lifted block has no OP_ADD_CARRY");
            return;
        }

        // The legalized copy, lowered and linked. The interpreter runs the
        // lifted block as it is
        SemanticBlock legalized(block);
        try
        {
            SemanticLegalizer legalizer(arm, getTarget());
            legalizer.legalize(legalized);
        } catch (cException&)
        {
            reportArm64(row, "legalize() refused the row");
            return;
        }
        Arm64TestRegisterMap registerMap;
        void* memory = NULL;
        uint memorySize = 0;
        NativeFunction function = NULL;
        try
        {
            function = buildNative(legalized, registerMap, memory, memorySize);
        } catch (cException&)
        {
            reportArm64(row, "the lowering refused the legalized row");
            return;
        }
        if (function == NULL)
        {
            m_skipped++;
            return;
        }

        for (uint c = 0; c < carrycases::EDGE_CASES; c++)
        {
            uint64 x1 = 0;
            uint64 x2 = 0;
            uint carry = 0;
            carrycases::edgeCase(c, x1, x2, carry);
            compareArm64Case(row, arm, block, function, x1, x2, carry);
        }
        for (uint i = 0; i < carrycases::RANDOM_CASES; i++)
        {
            compareArm64Case(row, arm, block, function, m_table->nextRandom(),
                             m_table->nextRandom(), m_table->nextRandom() & 1);
        }
        munmap(memory, memorySize);
    }

    // One case of an A64 row: X0..X30 random except the sources x1 and x2, the
    // flags N, Z, V random and C the carry. Return false on a difference
    bool compareArm64Case(const Arm64CarryRow& row,
                          const ArchitectureDescriptionPtr& arm,
                          const SemanticBlock& block, NativeFunction function,
                          uint64 x1, uint64 x2, uint carry)
    {
        uint64 xs[31];
        for (uint i = 0; i < 31; i++)
            xs[i] = m_table->nextRandom();
        xs[1] = x1;
        xs[2] = x2;
        const uint64 random = m_table->nextRandom();
        const uint64 flags[4] = {
            random & 1,          // N
            (random >> 1) & 1,   // Z
            carry & 1,           // C
            (random >> 2) & 1    // V
        };
        const uint kinds[4] = {
            armdis::ARM64_REG_N, armdis::ARM64_REG_Z,
            armdis::ARM64_REG_C, armdis::ARM64_REG_V
        };

        IntegerNoMemory memory;
        SemanticInterpreter interpreter(arm, memory);
        for (uint i = 0; i < 31; i++)
            interpreter.setRegister(armdis::ARM64_REG_X0 + i, SemanticValue(xs[i]));
        for (uint f = 0; f < 4; f++)
            interpreter.setRegister(kinds[f], SemanticValue(flags[f]));
        const SemanticInterpreter::ExitReason reason = interpreter.run(block);

        uint64* state = gArm64State;
        memset(state, 0, sizeof(gArm64State));
        for (uint i = 0; i < 31; i++)
            state[(0x1000 + (armdis::ARM64_REG_X0 + i) * 8) / 8] = xs[i];
        for (uint f = 0; f < 4; f++)
            state[(0x1000 + kinds[f] * 8) / 8] = flags[f];
        function(state, NULL);
        m_arm64Cases++;

        if ((reason != SemanticInterpreter::EXIT_FALL_THROUGH) ||
            (state[0x110 / 8] != 0x1000))
        {
            reportArm64Case(row, x1, x2, carry, "the exit differs from the interpreter");
            return false;
        }
        for (uint i = 0; i < 31; i++)
        {
            const uint64 expected = interpreter.getRegister(
                                armdis::ARM64_REG_X0 + i).getWord(0);
            const uint64 actual = state[(0x1000 + (armdis::ARM64_REG_X0 + i) * 8) / 8];
            if (expected != actual)
            {
                reportArm64Case(row, x1, x2, carry, "a register differs from the interpreter");
                return false;
            }
        }
        for (uint f = 0; f < 4; f++)
        {
            const uint64 expected = interpreter.getRegister(kinds[f]).getWord(0) & 1;
            const uint64 actual = state[(0x1000 + kinds[f] * 8) / 8] & 1;
            if (expected != actual)
            {
                reportArm64Case(row, x1, x2, carry, "a flag differs from the interpreter");
                return false;
            }
        }
        return true;
    }

    void reportArm64(const Arm64CarryRow& row, const char* message)
    {
        fprintf(stderr, "TestSemanticLoweringInteger: %s [%s]: %s\n",
                row.m_name, __FILE__, message);
        m_failures++;
    }

    void reportArm64Case(const Arm64CarryRow& row, uint64 x1, uint64 x2,
                         uint carry, const char* message)
    {
        fprintf(stderr, "TestSemanticLoweringInteger: %s [%s]: %s "
                "(x1 0x%llx x2 0x%llx carry %u)\n", row.m_name, __FILE__,
                message, (unsigned long long)x1, (unsigned long long)x2,
                (unsigned)carry);
        m_failures++;
    }
#endif

    // The failures of the comparisons
    uint m_failures;
    // The comparisons made
    uint m_cases;
    // The comparisons of the A64 rows
    uint m_arm64Cases;
    // The blocks which couldn't run (no executable memory)
    uint m_skipped;
    // The synthetic table (built by test(); the rows after it draw from it)
    IntegerCaseTable* m_table;
};

} // namespace

// Instance test object
TestObjectTestSemanticLoweringInteger g_globalTestSemanticLoweringInteger;
