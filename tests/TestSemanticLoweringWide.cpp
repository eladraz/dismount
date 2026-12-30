/*
 * TestSemanticLoweringWide.cpp
 *
 * Tests of the lowering of the wide values (AMD64LoweringWide.cpp): the 128
 * bit values (16 byte slots), the bit moves of 1 to 64 bits and the bit
 * casts. The synthetic blocks are the shared table of LoweringCasesWide.h
 * (backend free). On x86-64 Linux each block is:
 *   - lowered for AMD64 on every host (it must lower);
 *   - run natively and compared with the SemanticInterpreter on the trials of
 *     the table: the guest registers x0-x31, the 128 bit vector registers
 *     v0-v31, the guest memory and the next address. The state outside the
 *     compared registers and the block's temporaries is filled with a canary,
 *     which must still be there afterwards (a stray write beyond a slot is
 *     caught). Every case must compare every trial (no vacuous pass).
 * Elsewhere the blocks are lowered only (the same counts are printed).
 * The lowering must refuse the operations it doesn't implement (the negative
 * cases of Part 3), each for its reason: a 128 bit constant, a vector zero
 * extension, an EXTRACT of 128 bits past bit 0, an INSERT which is not a whole
 * byte into 128 bits, the logic of a constant, a broadcast of 128 bit lanes.
 *
 * The harness is copied from TestSemanticLowering.cpp (Part 2d), whose
 * helpers are private to that file.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#define WIDE_TEST_NATIVE 1
#endif
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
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
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/AMD64Lowering.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "LoweringCasesWide.h"

using namespace riscvdis;

// The helpers of this file are local to it (no clash with the other test
// files, e.g. NativeTestMemory of TestSemanticLowering.cpp)
namespace {

typedef SemanticOperation Op;

// The blocks of the table (LoweringCasesWide.h) are built with these builders
using namespace widecases;

// The guest of the tests: RV64 with 128 bit vector registers (VLEN = 128)
static ArchitectureDescriptionPtr getGuest()
{
    return guestArchitecture();
}

// The guest state of the tests (see WideRegisterMap)
static const uint STATE_WORDS = 0x400;           // 8 KiB of state
static const uint64 CANARY = 0xC0A1C0A1C0A1C0A1ULL;
static const uint TEMP_BASE = 0x200;             // temporaries, 16 bytes each
static const uint VECTOR_BASE = 0x1800;          // v0-v31, 16 bytes each

// The guest state of the tests: x0-x31 at 0 (8 bytes each), the program
// counter at 0x100, the exit reason at 0x110, the temporaries from 0x200 (16
// bytes each), the other registers at 0x1000 + 8 * id, the vector registers
// v0-v31 at 0x1800 (16 bytes each)
class WideRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_V0) && (guestRegister <= RISCV_REG_V31))
            return VECTOR_BASE + (guestRegister - RISCV_REG_V0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return TEMP_BASE + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The stack of the first pass binary, which the lowering doesn't use
class WideLoweringStack : public StackInterface {
public:
    WideLoweringStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    RegisterAllocationTable m_registers;
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; }
};

// The guest memory of the cases (see widecases::GUEST_BASE): for the
// interpreter and (through the bias in r14) for the lowered code
static const uint64 NATIVE_GUEST_BASE = GUEST_BASE;
enum { NATIVE_MEMORY_SIZE = MEMORY_SIZE };

// Lower a block for AMD64 into a binary (no stubs): the lowering must accept
// the block, or throw
static void lowerOnly(const SemanticBlock& block)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(
                        OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new WideLoweringStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                        binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
    WideRegisterMap registerMap;
    lowering->lower(block, registerMap, *assembler);
}

// The chain of an A64 guest instruction: decoded, lifted, legalized for AMD64
// (SemanticLegalizer) and lowered (lowering only, on every host). Return false,
// naming the stage, when a stage refuses the instruction
static bool lowerA64Chain(const char* name, uint32 encoding)
{
    using namespace armdis;
    ArchitectureDescriptionPtr guest(new Arm64Architecture(128, 128));
    ArchitectureDescriptionPtr target(ArchitectureDescriptionFactory::getArchitecture(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64));
    ArmOpcodePtr decoded = ArmStreamDisassembler::decode(ArmInstructionSet::ARM_A64,
                    encoding, 4, 0x1000, ArmFeatureSet::all());
    if (decoded.getPointer() == NULL)
    {
        fprintf(stderr, "TestSemanticLoweringWide: %s: not decoded\n", name);
        return false;
    }
    OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    const char* stage = "lift";
    try
    {
        ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, guest);
        lifter.lift(opcode, block);
        block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, 0x1004));
        stage = "legalize";
        SemanticLegalizer legalizer(guest, target);
        legalizer.legalize(block);
        stage = "lower";
        lowerOnly(block);
    } catch (cException& exception)
    {
        cSArray<char> text = cString(exception.getMessage()).getASCIIstring();
        fprintf(stderr, "TestSemanticLoweringWide: %s: %s: %s\n", name, stage,
                text.getBuffer());
        return false;
    }
    return true;
}

#ifdef WIDE_TEST_NATIVE
// ----------------------------------------------------------------------
// The native comparisons
// ----------------------------------------------------------------------

class NativeTestMemory : public SemanticMemory {
public:
    NativeTestMemory() { memset(m_bytes, 0, sizeof(m_bytes)); }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address < NATIVE_GUEST_BASE) ||
            (address + size > NATIVE_GUEST_BASE + NATIVE_MEMORY_SIZE))
            return false;
        memcpy(buffer, &m_bytes[address - NATIVE_GUEST_BASE], size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address < NATIVE_GUEST_BASE) ||
            (address + size > NATIVE_GUEST_BASE + NATIVE_MEMORY_SIZE))
            return false;
        memcpy(&m_bytes[address - NATIVE_GUEST_BASE], buffer, size);
        return true;
    }
    uint8 m_bytes[NATIVE_MEMORY_SIZE];
};

typedef void (*NativeFunction)(void* state, void* memoryBias);

// Lower a block with the entry and exit stubs of the runtime around it,
// resolve the labels, and return the code
static bool buildNative(const SemanticBlock& block, cBuffer& code)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(
                        OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new WideLoweringStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                        binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    const char* const entry =
        "push rbx\npush rbp\npush r12\npush r13\npush r14\npush r15\n"
        "mov r15, rdi\nmov r14, rsi\n";
    {
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(entry);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
    }

    SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
    WideRegisterMap registerMap;
    lowering->lower(block, registerMap, *assembler);

    // A stub for each label the block refers to, then the exit
    cList<cString> names;
    cList<uint> positions;
    const BinaryDependencies::DependencyObjectList& list =
                                binary->getCurrentDependecies().getList();
    cList<cString> wanted;
    for (BinaryDependencies::DependencyObjectList::iterator i = list.begin();
         i != list.end(); i++)
    {
        bool isKnown = false;
        for (cList<cString>::iterator w = wanted.begin(); w != wanted.end(); w++)
            isKnown = isKnown || (*w == (*i).m_name);
        if (!isKnown && !((*i).m_name == AMD64Lowering::getExitLabel()))
            wanted.append((*i).m_name);
    }
    for (cList<cString>::iterator w = wanted.begin(); w != wanted.end(); w++)
    {
        names.append(*w);
        positions.append(binary->getCurrentBlockData().getSize());
        cSArray<char> label = (*w).getASCIIstring();
        // (the name is B_<hex>)
        char text[300];
        snprintf(text, sizeof(text),
                 "mov rax, 0x%s\nmov qword [r15+0x100], rax\n"
                 "mov qword [r15+0x110], 0x1000\njmp __reforge_exit\n",
                 label.getBuffer() + 2);
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(text);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
    }
    names.append(AMD64Lowering::getExitLabel());
    positions.append(binary->getCurrentBlockData().getSize());
    {
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString("pop r15\npop r14\npop r13\npop r12\npop rbp\npop rbx\nret\n");
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
    }

    // Resolve the relative 32 bit dependencies
    const cBuffer& data = binary->getCurrentBlockData();
    code = cBuffer(data.getSize());
    for (uint i = 0; i < data.getSize(); i++)
        code[i] = data[i];
    for (BinaryDependencies::DependencyObjectList::iterator i = list.begin();
         i != list.end(); i++)
    {
        bool isFound = false;
        cList<uint>::iterator p = positions.begin();
        for (cList<cString>::iterator n = names.begin(); n != names.end(); n++, p++)
        {
            if (!(*n == (*i).m_name))
                continue;
            const int32 relative = (int32)((*p) - ((*i).m_position + 4));
            for (uint b = 0; b < 4; b++)
                code[(*i).m_position + b] = (uint8)(relative >> (8 * b));
            isFound = true;
        }
        if (!isFound)
            return false;
    }
    return true;
}
#endif

class TestObjectTestSemanticLoweringWide : public cTestObject {
public:
    TestObjectTestSemanticLoweringWide() :
        m_failures(0), m_cases(0), m_comparisons(0), m_skipped(0) {}

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        const WideCaseTable table;
        runPositiveCases(table);
        runNegativeCases();
        runLegalizedCases();
        cout << "wide: " << m_cases << " synthetic cases native==interpreter, "
             << m_comparisons << " comparisons";
        if (m_skipped != 0)
            cout << ", " << m_skipped << " skipped (no executable memory)";
        cout << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
#ifdef WIDE_TEST_NATIVE
        // No vacuous pass: every case compared every trial
        TESTS_ASSERT(m_skipped != 0 || m_comparisons == m_cases * TRIALS);
        TESTS_ASSERT(m_cases >= 200 || m_skipped != 0);
#endif
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // Part 1: the synthetic blocks of the table. Each one must lower, and runs
    // natively on x86-64 Linux
    void runPositiveCases(const WideCaseTable& table)
    {
        const cList<WideCase>& cases = table.getCases();
        for (cList<WideCase>::iterator c = cases.begin(); c != cases.end(); c++)
            runCase(*c, table);
    }

    // Part 3: the operations the lowering refuses (lowering only, on every host)
    void runNegativeCases()
    {
        const SemanticType wide = integerType(128);
        // The vector zero extensions: the interpreter extends the lanes
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand v = newTemp(block, SemanticType::vector(integerType(32), 2));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(32), 2), v, guestX(2, 64)));
            const SemanticOperand w = newTemp(block, SemanticType::vector(integerType(64), 2));
            block.append(SemanticInstruction(Op::OP_ZERO_EXTEND,
                         SemanticType::vector(integerType(64), 2), w, v));
            refused("ZERO_EXTEND v2i32 to v2i64", block, "the zero extension of vectors");
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand v = newTemp(block, SemanticType::vector(integerType(16), 4));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(16), 4), v, guestX(2, 64)));
            const SemanticOperand w = newTemp(block, SemanticType::vector(integerType(32), 4));
            block.append(SemanticInstruction(Op::OP_ZERO_EXTEND,
                         SemanticType::vector(integerType(32), 4), w, v));
            refused("ZERO_EXTEND v4i16 to v4i32", block, "the zero extension of vectors");
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand v = newTemp(block, SemanticType::vector(integerType(8), 8));
            block.append(SemanticInstruction(Op::OP_BITCAST,
                         SemanticType::vector(integerType(8), 8), v, guestX(2, 64)));
            const SemanticOperand w = newTemp(block, SemanticType::vector(integerType(16), 8));
            block.append(SemanticInstruction(Op::OP_ZERO_EXTEND,
                         SemanticType::vector(integerType(16), 8), w, v));
            refused("ZERO_EXTEND v8i8 to v8i16", block, "the zero extension of vectors");
        }
        // EXTRACT past bit 0 of a 128 bit value: not implemented
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = concatX(block, 1, 2);
            const SemanticOperand part = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_EXTRACT, wide, part, value,
                         SemanticOperand::immediate(8, integerType(64))));
            refused("EXTRACT of 128 bits at bit 8", block,
                    "an extraction of 128 bits at a position other than 0");
        }
        // INSERT of 8 bits at bit 4 of 128 bits: not a whole byte
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand value = concatX(block, 1, 2);
            const SemanticOperand out = newTemp(block, wide);
            block.append(SemanticInstruction(Op::OP_INSERT, wide, out, value,
                         guestX(3, 8), SemanticOperand::immediate(4, integerType(64))));
            refused("INSERT of 8 bits at bit 4 of 128 bits", block,
                    "whole bytes only");
        }
        // A broadcast of 128 bit lanes: not implemented
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand a = concatX(block, 1, 2);
            const SemanticOperand out = newTemp(block,
                    SemanticType::vector(integerType(128), 1));
            block.append(SemanticInstruction(Op::OP_BROADCAST,
                         SemanticType::vector(integerType(128), 1), out, a));
            refused("BROADCAST of 128 bit lanes", block,
                    "the broadcast of these lanes");
        }
    }

    // The guest instructions which the legalizer and the lowering must take:
    // the logic of the 16 byte and the 8 byte vectors, the element insert
    // and the element move (the A64 lifter emits INSERT of a constant zero for
    // them). The lane-wise arithmetic is not in this list (it is not lowered here)
    void runLegalizedCases()
    {
        struct Encoding {
            const char* name;
            uint32 encoding;
        };
        static const Encoding encodings[] = {
            { "and v0.16b, v1.16b, v2.16b", 0x4E221C20 },
            { "orr v0.16b, v1.16b, v2.16b", 0x4EA21C20 },
            { "eor v0.16b, v1.16b, v2.16b", 0x6E221C20 },
            { "bic v0.16b, v1.16b, v2.16b", 0x4E621C20 },
            { "orn v0.16b, v1.16b, v2.16b", 0x4EE21C20 },
            { "and v0.8b, v1.8b, v2.8b", 0x0E221C20 },
            { "dup v0.2d, x1", 0x4E080C20 },
            { "mov d0, v1.d[1]", 0x5E180420 } };
        for (uint i = 0; i < sizeof(encodings) / sizeof(encodings[0]); i++)
        {
            // (lowered only: not counted as the native cases)
            if (!lowerA64Chain(encodings[i].name, encodings[i].encoding))
                m_failures++;
        }
    }

    // The lowering of a block must refuse it (throw) for the 'reason' (a
    // text of the message). A refusal for another reason is a failure: the
    // block must reach the operation, not stop at another one
    void refused(const char* name, SemanticBlock& block, const char* reason)
    {
        // (the blocks have no guest instruction: the fall-through address is
        // set as in runCase())
        block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, 0x80001004ULL));
        bool isRefused = false;
        bool isForReason = false;
        cSArray<char> text;
        try
        {
            lowerOnly(block);
        } catch (cException& exception)
        {
            isRefused = true;
            text = cString(exception.getMessage()).getASCIIstring();
            isForReason = (strstr(text.getBuffer(), reason) != NULL);
        }
        if (!isRefused)
        {
            fprintf(stderr, "TestSemanticLoweringWide: %s is lowered, it must be refused\n", name);
            m_failures++;
        } else if (!isForReason)
        {
            fprintf(stderr, "TestSemanticLoweringWide: %s is refused for another reason: %s\n",
                    name, text.getBuffer());
            m_failures++;
        }
    }

    // Lower a case, then run it natively against the interpreter
    void runCase(const WideCase& entry, const WideCaseTable& table)
    {
        lowerOnly(entry.m_block);
        m_cases++;
#ifdef WIDE_TEST_NATIVE
        compareNative(entry, table);
#else
        (void)table;
#endif
    }
#ifdef WIDE_TEST_NATIVE
    void compareNative(const WideCase& entry, const WideCaseTable& table)
    {
        cSArray<char> nameText = entry.m_name.getASCIIstring();
        const char* name = nameText.getBuffer();
        // (the interpreter runs a copy: the block is kept for the other trials)
        SemanticBlock block = entry.m_block;
        cBuffer code;
        if (!buildNative(block, code))
        {
            fprintf(stderr, "TestSemanticLoweringWide: %s: the lowering is not assembled\n", name);
            m_failures++;
            return;
        }
        void* memory = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (memory == MAP_FAILED)
        {
            // (a host which doesn't allow executable memory: nothing to run)
            m_skipped++;
            m_cases--;
            return;
        }
        for (uint i = 0; i < code.getSize(); i++)
            ((uint8*)memory)[i] = code[i];
        NativeFunction function = reinterpret_cast<NativeFunction>(memory);
        const uint temps = block.getTemporariesCount();
        static NativeTestMemory interpreted;
        static NativeTestMemory native;
        bool isOk = true;
        uint compared = 0;
        for (uint trial = 0; isOk && (trial < TRIALS); trial++)
        {
            // The state: the canary, then the inputs of the registers and the memory
            WideSample sample;
            table.makeSample(entry, trial, sample);
            static uint64 state[STATE_WORDS];
            for (uint i = 0; i < STATE_WORDS; i++)
                state[i] = CANARY;
            state[0] = 0;
            for (uint i = 1; i < 32; i++)
                state[i] = sample.m_x[i];
            for (uint v = 0; v < 32; v++)
            {
                state[(VECTOR_BASE + v * 16) / 8] = sample.m_vector[v][0];
                state[(VECTOR_BASE + v * 16) / 8 + 1] = sample.m_vector[v][1];
            }
            WideCaseTable::fillMemory(sample, interpreted.m_bytes, NATIVE_MEMORY_SIZE);
            memcpy(native.m_bytes, interpreted.m_bytes, NATIVE_MEMORY_SIZE);
            SemanticInterpreter interpreter(getGuest(), interpreted);
            for (uint i = 1; i < 32; i++)
                interpreter.setRegister(RISCV_REG_X0 + i, SemanticValue(state[i]));
            for (uint v = 0; v < 32; v++)
            {
                SemanticValue value;
                value.setWord(0, state[(VECTOR_BASE + v * 16) / 8]);
                value.setWord(1, state[(VECTOR_BASE + v * 16) / 8 + 1]);
                interpreter.setRegister(RISCV_REG_V0 + v, value);
            }
            const SemanticInterpreter::ExitReason reason = interpreter.run(block);
            if ((reason == SemanticInterpreter::EXIT_MEMORY_FAULT) ||
                (reason == SemanticInterpreter::EXIT_UNDEFINED))
            {
                // (the random state faults in the guest: nothing to compare)
                continue;
            }
            function(state, native.m_bytes - NATIVE_GUEST_BASE);
            compared++;

            for (uint i = 0; i < 32; i++)
            {
                if (state[i] != interpreter.getRegister(RISCV_REG_X0 + i).getWord(0))
                {
                    fprintf(stderr, "TestSemanticLoweringWide: %s: x%u differs: "
                            "native %llx interpreter %llx\n", name, (unsigned)i,
                            (unsigned long long)state[i],
                            (unsigned long long)interpreter.getRegister(
                                RISCV_REG_X0 + i).getWord(0));
                    isOk = false;
                }
            }
            for (uint v = 0; v < 32; v++)
            {
                const uint64 lo = state[(VECTOR_BASE + v * 16) / 8];
                const uint64 hi = state[(VECTOR_BASE + v * 16) / 8 + 1];
                const SemanticValue expected = interpreter.getRegister(RISCV_REG_V0 + v);
                if ((lo != expected.getWord(0)) || (hi != expected.getWord(1)))
                {
                    fprintf(stderr, "TestSemanticLoweringWide: %s: v%u differs\n",
                            name, (unsigned)v);
                    isOk = false;
                }
            }
            if (memcmp(interpreted.m_bytes, native.m_bytes, NATIVE_MEMORY_SIZE) != 0)
            {
                fprintf(stderr, "TestSemanticLoweringWide: %s: the memory differs\n", name);
                isOk = false;
            }
            if (state[0x100 / 8] != interpreter.getNextAddress())
            {
                fprintf(stderr, "TestSemanticLoweringWide: %s: the next address differs\n", name);
                isOk = false;
            }
            // The canary: a stray write outside the slots of the block is
            // a failure. The writable words are the registers (compared
            // above), the program counter and exit slots, and the temporaries:
            // a temporary of 16 bytes or less has its high qword kept
            for (uint w = 0; w < STATE_WORDS; w++)
            {
                const uint offset = w * 8;
                if ((offset < 0x100) || (offset == 0x100) || (offset == 0x110))
                    continue;
                if ((offset >= VECTOR_BASE) && (offset < VECTOR_BASE + 32 * 16))
                    continue;
                bool mustBeCanary = true;
                if ((offset >= TEMP_BASE) && (offset < TEMP_BASE + 16 * temps))
                {
                    const uint index = (offset - TEMP_BASE) / 16;
                    const bool isHigh = ((offset - TEMP_BASE) % 16) == 8;
                    mustBeCanary = isHigh && (entry.m_temporaryWidths[index] != 0) &&
                                   (entry.m_temporaryWidths[index] <= 64);
                }
                if (mustBeCanary && (state[w] != CANARY))
                {
                    fprintf(stderr, "TestSemanticLoweringWide: %s: a stray write at "
                            "state offset 0x%x\n", name, (unsigned)offset);
                    isOk = false;
                }
            }
        }
        munmap(memory, 0x10000);
        if (compared != TRIALS)
        {
            // (no fault is expected from the operands of the cases)
            fprintf(stderr, "TestSemanticLoweringWide: %s: %u of %u trials compared\n",
                    name, (unsigned)compared, (unsigned)TRIALS);
            isOk = false;
        }
        m_comparisons += compared;
        if (!isOk)
            m_failures++;
    }
#endif

    // The failures of the cases
    uint m_failures;
    // The cases lowered (and run natively when the host allows it)
    uint m_cases;
    // The trials compared with the interpreter
    uint m_comparisons;
    // The cases which couldn't run (no executable memory)
    uint m_skipped;
};

} // namespace

// Instance test object
TestObjectTestSemanticLoweringWide g_globalTestSemanticLoweringWide;
