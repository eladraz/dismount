/*
 * TestSemanticLegalizerTso.cpp
 *
 * Tests of the memory rule of the SemanticLegalizer: a total store order guest
 * (IA-32, AMD64) on a weak target (A64) gets its order from OP_FENCE
 * instructions. A load is followed by a fence which orders it before the later
 * loads and stores; a store is preceded by a fence which orders the earlier
 * stores before it (the earlier loads are ordered by the fence after them).
 * The atomic operations are ordered sequentially.
 *
 *   Part 1  A lifted IA-32 block (mov eax,[ebx]; add eax,ecx; mov [ebx],eax)
 *           legalized for the A64 target: one fence after the load and one
 *           before the store, nothing else. The same block legalized for the
 *           AMD64 target has no fence.
 *   Part 2  Hand-built blocks: two stores share one fence, two loads share
 *           one fence, a guest fence which orders the store already is not
 *           doubled, the atomic order, and a label with a branch (the guest
 *           instruction indices and the label operands are kept).
 *   Part 3  A weak guest (RISC-V) on the A64 target gets no fence.
 *   Part 3b A weak guest's sequential load (the IR of RISC-V lr.aqrl) gets a
 *           full fence before it, on the A64 target and on the AMD64 one.
 *   Part 4  Corpus sweep: the IA-32 corpus rows of semantics/corpus/baseline.asm
 *           and flags.asm are assembled, lifted and legalized for the A64 target.
 *           No row may be refused with the memory model message. The rows
 *           that legalize are counted, so the sweep can't pass vacuously.
 *   Part 5  The single threaded guest option. Off, the fences of Part 1 and the
 *           sequential atomic order stay. On, the same blocks get no fence, the
 *           atomic operation is relaxed and keeps its atomicity, a guest fence is
 *           kept, and a weak guest's sequential load keeps its full fence.
 *   Part 6  The A64 lowering of the option-on blocks: the words of the plain
 *           accesses are the default words without their barriers; an atomic
 *           add has no barrier, an exclusive loop without the acquire and release
 *           forms, or a single LSE instruction without its ordering suffix.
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
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLifter.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/Opcode.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The fences of the rule: a load is ordered before the later loads and stores
const uint8 FENCE_AFTER_LOAD = (uint8)(SemanticOperation::FENCE_BEFORE_LOADS |
                                       SemanticOperation::FENCE_AFTER_LOADS |
                                       SemanticOperation::FENCE_AFTER_STORES);
// A store is ordered after the earlier stores
const uint8 FENCE_BEFORE_STORE = (uint8)(SemanticOperation::FENCE_BEFORE_STORES |
                                         SemanticOperation::FENCE_AFTER_STORES);

// The address of the lifted IA-32 block
const uint64 IA32_ADDRESS = 0x401000;

// The IA-32 description, the guest of the rule
ArchitectureDescriptionPtr getIa32Guest()
{
    return ArchitectureDescriptionPtr(new IA32Architecture(
                                OpcodeSubsystems::DISASSEMBLER_INTEL_32));
}

// The A64 target of the rule (the description of the lowering)
ArchitectureDescriptionPtr getA64Target()
{
    A64Lowering lowering;
    return lowering.getTarget();
}

// The instruction 'index' of the list
const SemanticInstruction& instructionAt(const cList<SemanticInstruction>& list,
                                         uint index)
{
    cList<SemanticInstruction>::iterator i = list.begin();
    for (uint k = 0; k < index; k++)
        i++;
    return *i;
}

// The number of fences of 'access' in the list
uint countFences(const cList<SemanticInstruction>& list, uint8 access)
{
    uint count = 0;
    for (cList<SemanticInstruction>::iterator i = list.begin();
         i != list.end(); i++)
    {
        if (((*i).getOperation() == SemanticOperation::OP_FENCE) &&
            ((*i).getFenceAccess() == access))
            count++;
    }
    return count;
}

// The number of fences of the list
uint countAllFences(const cList<SemanticInstruction>& list)
{
    uint count = 0;
    for (cList<SemanticInstruction>::iterator i = list.begin();
         i != list.end(); i++)
    {
        if ((*i).getOperation() == SemanticOperation::OP_FENCE)
            count++;
    }
    return count;
}

// The number of instructions of 'operation' in the list
uint countOperation(const cList<SemanticInstruction>& list,
                    SemanticOperation::Operation operation)
{
    uint count = 0;
    for (cList<SemanticInstruction>::iterator i = list.begin();
         i != list.end(); i++)
    {
        if ((*i).getOperation() == operation)
            count++;
    }
    return count;
}

// Return true if the instruction is a fence of 'access'
bool isFence(const SemanticInstruction& instruction, uint8 access)
{
    return (instruction.getOperation() == SemanticOperation::OP_FENCE) &&
           (instruction.getFenceAccess() == access);
}

// A load of 'type' from 'address' into 'result', with the memory order
SemanticInstruction loadWith(const SemanticOperand& result,
                             const SemanticOperand& address,
                             const SemanticType& type,
                             SemanticOperation::MemoryOrder order)
{
    SemanticInstruction load(SemanticOperation::OP_LOAD, type, result, address);
    load.setAttributes(SemanticInstruction::ATTRIBUTE_MAY_FAULT);
    load.setMemoryOrder(order);
    return load;
}

// Lift the IA-32 instruction of 'bytes' (exactly 'size' bytes) at 'address'
bool liftIa32(const uint8* bytes, uint size, uint64 address,
              SemanticBlock& block)
{
    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                              IA32SemanticLifter::SEGMENTS_FLAT);
    cBuffer buffer(bytes, size);
    cMemoryStream stream(buffer);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_32, address));
    OpcodePtr opcode = disassembler->next();
    if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != size))
        return false;
    return lifter.lift(opcode, block);
}

// The IA-32 block of the tests: mov eax,[ebx]; add eax,ecx; mov [ebx],eax
bool liftLoadAddStore(SemanticBlock& block)
{
    static const uint8 movLoad[] = { 0x8B, 0x03 };
    static const uint8 add[] = { 0x01, 0xC8 };
    static const uint8 movStore[] = { 0x89, 0x03 };
    if (!liftIa32(movLoad, 2, IA32_ADDRESS, block) ||
        !liftIa32(add, 2, IA32_ADDRESS + 2, block) ||
        !liftIa32(movStore, 2, IA32_ADDRESS + 4, block))
        return false;
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + 6));
    return true;
}

// Assemble one IA-32 corpus line. Return false if it doesn't assemble
class TsoAsmStack : public StackInterface {
public:
    TsoAsmStack(FirstPassBinaryPtr& binary, uint size) :
        StackInterface(*binary, true, size) {}
    RegisterAllocationTable gNull;
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return gNull; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return gNull; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; }
};

bool assembleLine(const char* text, cBuffer& bytes)
{
    try
    {
        FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_INTEL_32, false));
        binary->createNewBlockWithoutChange(0,
                StackInterfacePtr(new TsoAsmStack(binary, 4)));
        binary->changeBasicBlock(0);
        AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(text);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
        const cBuffer& data = binary->getCurrentBlockData();
        if (data.getSize() == 0)
            return false;
        bytes = cBuffer(data.getSize());
        for (uint i = 0; i < data.getSize(); i++)
            bytes[i] = data[i];
        return true;
    } catch (cException&)
    {
        return false;
    }
}

// Open a corpus file: relative to this source file, or to the tests directory
FILE* openCorpusFile(const char* relative)
{
    char path[512];
    const char* file = __FILE__;
    // The separator of __FILE__ is a backslash with some compilers
    const char* slash = strrchr(file, '/');
    const char* backslash = strrchr(file, '\\');
    if ((backslash != NULL) && ((slash == NULL) || (backslash > slash)))
        slash = backslash;
    if (slash != NULL)
    {
        const size_t directory = (size_t)(slash - file) + 1;
        if (directory + strlen(relative) + 1 <= sizeof(path))
        {
            memcpy(path, file, directory);
            strcpy(path + directory, relative);
            FILE* f = fopen(path, "r");
            if (f != NULL)
                return f;
        }
    }
    static const char* const prefixes[] = { "tests/", "" };
    for (uint i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
    {
        if (strlen(prefixes[i]) + strlen(relative) + 1 > sizeof(path))
            continue;
        strcpy(path, prefixes[i]);
        strcat(path, relative);
        FILE* f = fopen(path, "r");
        if (f != NULL)
            return f;
    }
    return NULL;
}

// The instruction of a corpus line: the text before the comment, or false
bool corpusInstruction(const char* line, char* text, uint size)
{
    const char* p = line;
    while ((*p == ' ') || (*p == '\t'))
        p++;
    if ((*p == 0) || (*p == ';') || (*p == '\n') || (strncmp(p, "bits", 4) == 0))
        return false;
    uint length = 0;
    while ((p[length] != 0) && (p[length] != ';') && (p[length] != '\n') &&
           (length < size - 1))
    {
        text[length] = p[length];
        length++;
    }
    text[length] = 0;
    while ((length > 0) && (text[length - 1] == ' '))
        text[--length] = 0;
    return length > 0;
}

// Assemble, lift and legalize the rows of a corpus file for the A64 target.
// A row that legalizes counts in 'legal'; a row refused with the memory model
// message counts in 'memoryRefusals'
void sweepCorpus(const char* relative, uint& legal, uint& refused,
                 uint& memoryRefusals)
{
    FILE* f = openCorpusFile(relative);
    if (f == NULL)
    {
        refused++;
        return;
    }
    const ArchitectureDescriptionPtr guest = getIa32Guest();
    const ArchitectureDescriptionPtr target = getA64Target();
    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), f) != NULL)
    {
        char text[256];
        cBuffer bytes;
        if (!corpusInstruction(buffer, text, sizeof(text)) ||
            !assembleLine(text, bytes))
            continue;
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        if (!liftIa32(bytes.getBuffer(), bytes.getSize(), IA32_ADDRESS, block))
        {
            refused++;
            continue;
        }
        SemanticLegalizer legalizer(guest, target);
        XSTL_TRY
        {
            legalizer.legalize(block);
            legal++;
        }
        XSTL_CATCH(cException& e)
        {
            refused++;
            cString message(e.getMessage());
            cSArray<char> ascii = message.getASCIIstring();
            if (strstr(ascii.getBuffer(), "guest memory model") != NULL)
                memoryRefusals++;
        }
    }
    fclose(f);
}

// The register map of the lowering checks: state x28, base x27, temporaries at 0x300 + 16 * n
class SingleThreadRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The word the text assembler gives for one A64 line (the oracle of the barrier words)
uint32 assembledA64(const char* text)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), cString(text), 0, 0, word, size);
    return word;
}

// True for a data memory barrier, whatever its domain (the CRm field is not compared)
bool isBarrier(uint32 word)
{
    return (word & 0xFFFFF0FF) == (assembledA64("dmb ish") & 0xFFFFF0FF);
}

// The mnemonic of one A64 word: the first token of its disassembly
void mnemonicOf(uint32 word, char* token, uint size)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16),
                       (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0), false, ArmFeatureSet::all());
    OpcodePtr opcode = disassembler.next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
    cSArray<char> text = formatted->string().getASCIIstring();
    const char* p = text.getBuffer();
    uint length = 0;
    while ((p[length] != 0) && (p[length] != ' ') && (p[length] != '\t') &&
           (length + 1 < size))
        length++;
    memcpy(token, p, length);
    token[length] = 0;
}

// The word at index of a code buffer (little endian)
uint32 codeWord(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// The number of barriers in the code
uint barrierCount(const cBuffer& code)
{
    uint count = 0;
    for (uint i = 0; i < code.getSize() / 4; i++)
        if (isBarrier(codeWord(code, i)))
            count++;
    return count;
}

// True when one word of the code has the mnemonic
bool hasMnemonic(const cBuffer& code, const char* mnemonic)
{
    for (uint i = 0; i < code.getSize() / 4; i++)
    {
        char token[32];
        mnemonicOf(codeWord(code, i), token, sizeof(token));
        if (strcmp(token, mnemonic) == 0)
            return true;
    }
    return false;
}

// Lower a legalized block for the A64 target with the features: the code words
void lowerForA64(const SemanticBlock& block, const ArmFeatureSet& features, cBuffer& code)
{
    A64Lowering lowering;
    lowering.setFeatures(features);
    SemanticLoweredBlock result;
    lowering.lowerBlock(block, SingleThreadRegisterMap(), result);
    code = result.m_code;
}

// The index of the first instruction of 'operation' in the list (the length if none)
uint indexOfOperation(const cList<SemanticInstruction>& list,
                      SemanticOperation::Operation operation)
{
    uint index = 0;
    for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++, index++)
    {
        if ((*i).getOperation() == operation)
            return index;
    }
    return index;
}

// The block of one atomic add of 32 bits at the address 0x1000 (IA-32 guest)
SemanticBlock atomicAddBlock(SemanticOperation::MemoryOrder order)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
    const SemanticType word = SemanticType::integer(32);
    const SemanticOperand address = SemanticOperand::immediate(0x1000, word);
    const SemanticOperand value = SemanticOperand::immediate(7, word);
    const SemanticOperand t0 = block.newTemporary(word);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_32,
                                                 IA32_ADDRESS), 3);
    SemanticInstruction rmw(SemanticOperation::OP_ATOMIC_RMW, word, t0, address, value);
    rmw.setCombineOperation(SemanticOperation::OP_ADD);
    rmw.setMemoryOrder(order);
    block.append(rmw);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_32,
                                                 IA32_ADDRESS + 3));
    return block;
}

} // namespace

class TestObjectTestSemanticLegalizerTso : public cTestObject {
public:
    TestObjectTestSemanticLegalizerTso() : m_failures(0) {}

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        testLoadAddStore();
        testHandBuilt();
        testWeakGuest();
        testSequentialLoad();
        testWideCompareExchange();
        testCorpusSweep();
        testSingleThreadLegalize();
        testSingleThreadLowering();
        TESTS_ASSERT(m_failures == failuresBefore);
        cout << "SemanticLegalizer total store order tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // Part 1: the lifted IA-32 block, for the A64 target and for the AMD64 one
    void testLoadAddStore()
    {
        const uint failuresBefore = m_failures;
        const ArchitectureDescriptionPtr guest = getIa32Guest();
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        TESTS_ASSERT(liftLoadAddStore(block));
        SemanticBlock amd64(block);

        SemanticLegalizer legalizer(guest, getA64Target());
        legalizer.legalize(block);
        const cList<SemanticInstruction>& list = block.getInstructions();
        TESTS_ASSERT(countOperation(list, SemanticOperation::OP_LOAD) == 1);
        TESTS_ASSERT(countOperation(list, SemanticOperation::OP_STORE) == 1);
        TESTS_ASSERT(countAllFences(list) == 2);
        TESTS_ASSERT(countFences(list, FENCE_AFTER_LOAD) == 1);
        TESTS_ASSERT(countFences(list, FENCE_BEFORE_STORE) == 1);
        for (uint k = 0; k < list.length(); k++)
        {
            const SemanticInstruction& instruction = instructionAt(list, k);
            if (instruction.getOperation() == SemanticOperation::OP_LOAD)
                TESTS_ASSERT(isFence(instructionAt(list, k + 1), FENCE_AFTER_LOAD));
            if (instruction.getOperation() == SemanticOperation::OP_STORE)
                TESTS_ASSERT(isFence(instructionAt(list, k - 1), FENCE_BEFORE_STORE));
        }

        SemanticLegalizer amdLegalizer(guest, ArchitectureDescriptionPtr(
                                       new AMD64Architecture()));
        amdLegalizer.legalize(amd64);
        TESTS_ASSERT(countAllFences(amd64.getInstructions()) == 0);
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 6: the 128 bit compare-exchange of 'lock cmpxchg16b' is claimed by
    // the A64 target and is not split: it reaches the target as one operation
    void testWideCompareExchange()
    {
        const uint failuresBefore = m_failures;
        static const uint8 lockCmpxchg16b[] = { 0xF0, 0x48, 0x0F, 0xC7, 0x0F };
        cBuffer bytes(sizeof(lockCmpxchg16b));
        for (uint i = 0; i < sizeof(lockCmpxchg16b); i++)
            bytes[i] = lockCmpxchg16b[i];
        cMemoryStream stream(bytes);
        const ProcessorAddress address(ProcessorAddress::PROCESSOR_64, 0x400000);
        StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_AMD_64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true, address);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticLifterFactory::getLifter(OpcodeSubsystems::DISASSEMBLER_AMD_64)->lift(
                                disassembler->next(), block);
        block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                     0x400000 + sizeof(lockCmpxchg16b)));

        SemanticLegalizer legalizer(ArchitectureDescriptionPtr(new AMD64Architecture()),
                                    getA64Target());
        legalizer.legalize(block);
        const cList<SemanticInstruction>& list = block.getInstructions();
        uint exchanges = 0;
        for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++)
        {
            if ((*i).getOperation() == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE)
            {
                exchanges++;
                TESTS_ASSERT((*i).getType().getTotalBits() == 128);
            }
        }
        TESTS_ASSERT(exchanges == 1);
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 2: hand-built IA-32 blocks, the rules on the fences
    void testHandBuilt()
    {
        const uint failuresBefore = m_failures;
        const ArchitectureDescriptionPtr guest = getIa32Guest();
        const SemanticType word = SemanticType::integer(32);
        const SemanticOperand address = SemanticOperand::immediate(0x1000, word);
        const SemanticOperand value = SemanticOperand::immediate(7, word);
        SemanticLegalizer legalizer(guest, getA64Target());

        // Two stores: the second store's fence is the only one between them
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            block.beginGuestInstruction(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_32, IA32_ADDRESS), 2);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                         SemanticOperand(), address, value));
            block.beginGuestInstruction(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + 2), 2);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                         SemanticOperand(), address, value));
            legalizer.legalize(block);
            const cList<SemanticInstruction>& list = block.getInstructions();
            TESTS_ASSERT(list.length() == 4);
            TESTS_ASSERT(countFences(list, FENCE_BEFORE_STORE) == 2);
            TESTS_ASSERT(isFence(instructionAt(list, 0), FENCE_BEFORE_STORE));
            TESTS_ASSERT(isFence(instructionAt(list, 2), FENCE_BEFORE_STORE));
        }

        // Two loads: the first load's fence orders both, and the second
        // load's own fence follows it
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const SemanticOperand t0 = block.newTemporary(word);
            const SemanticOperand t1 = block.newTemporary(word);
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, word, t0,
                         address));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, word, t1,
                         address));
            legalizer.legalize(block);
            const cList<SemanticInstruction>& list = block.getInstructions();
            TESTS_ASSERT(list.length() == 4);
            TESTS_ASSERT(isFence(instructionAt(list, 1), FENCE_AFTER_LOAD));
            TESTS_ASSERT(isFence(instructionAt(list, 3), FENCE_AFTER_LOAD));
            TESTS_ASSERT(countAllFences(list) == 2);
        }

        // A guest fence which orders the store already is not doubled
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            SemanticInstruction mfence(SemanticOperation::OP_FENCE, SemanticType(),
                                       SemanticOperand());
            mfence.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
            mfence.setFenceAccess(SemanticOperation::FENCE_ALL);
            block.append(mfence);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                         SemanticOperand(), address, value));
            legalizer.legalize(block);
            const cList<SemanticInstruction>& list = block.getInstructions();
            TESTS_ASSERT(list.length() == 2);
            TESTS_ASSERT(countAllFences(list) == 1);
        }

        // An atomic operation is ordered sequentially, with a full fence before it
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const SemanticOperand t0 = block.newTemporary(word);
            SemanticInstruction rmw(SemanticOperation::OP_ATOMIC_RMW, word, t0,
                                    address, value);
            rmw.setCombineOperation(SemanticOperation::OP_ADD);
            rmw.setMemoryOrder(SemanticOperation::ORDER_ACQUIRE);
            block.append(rmw);
            legalizer.legalize(block);
            const cList<SemanticInstruction>& list = block.getInstructions();
            TESTS_ASSERT(list.length() == 2);
            TESTS_ASSERT(instructionAt(list, 0).getOperation() ==
                         SemanticOperation::OP_FENCE);
            TESTS_ASSERT(instructionAt(list, 0).getFenceAccess() ==
                         (uint)SemanticOperation::FENCE_ALL);
            TESTS_ASSERT(instructionAt(list, 1).getMemoryOrder() ==
                         SemanticOperation::ORDER_SEQUENTIAL);
        }

        // A label and a branch: the label operands are kept, and the guest
        // instructions begin at their indices after the fences
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const SemanticOperand t0 = block.newTemporary(word);
            const SemanticOperand label = block.newLabel();
            block.beginGuestInstruction(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_32, IA32_ADDRESS), 2);
            block.append(SemanticInstruction(SemanticOperation::OP_LABEL,
                         SemanticType(), SemanticOperand(), label));
            block.append(SemanticInstruction(SemanticOperation::OP_LOAD, word, t0,
                         address));
            block.beginGuestInstruction(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + 2), 2);
            block.append(SemanticInstruction(SemanticOperation::OP_BRANCH,
                         SemanticType(), SemanticOperand(), label));
            block.beginGuestInstruction(ProcessorAddress(
                        ProcessorAddress::PROCESSOR_32, IA32_ADDRESS + 4), 2);
            block.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                         SemanticOperand(), address, value));
            legalizer.legalize(block);
            const cList<SemanticInstruction>& list = block.getInstructions();
            // label, load, fence, branch, fence, store
            TESTS_ASSERT(list.length() == 6);
            TESTS_ASSERT(instructionAt(list, 0).getOperation() ==
                         SemanticOperation::OP_LABEL);
            TESTS_ASSERT(isFence(instructionAt(list, 2), FENCE_AFTER_LOAD));
            TESTS_ASSERT(instructionAt(list, 3).getOperation() ==
                         SemanticOperation::OP_BRANCH);
            TESTS_ASSERT(instructionAt(list, 3).getSource(0).getIndex() ==
                         label.getIndex());
            TESTS_ASSERT(isFence(instructionAt(list, 4), FENCE_BEFORE_STORE));
            const cList<SemanticBlock::GuestInstruction>& guests =
                                                block.getGuestInstructions();
            TESTS_ASSERT(guests.length() == 3);
            cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
            TESTS_ASSERT((*g).m_firstInstruction == 0);
            g++;
            TESTS_ASSERT((*g).m_firstInstruction == 3);
            g++;
            TESTS_ASSERT((*g).m_firstInstruction == 4);
            TESTS_ASSERT(block.getLabelsCount() == 1);
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 3: a weak guest (RISC-V) on the weak target gets no fence
    void testWeakGuest()
    {
        const uint failuresBefore = m_failures;
        const ArchitectureDescriptionPtr guest(new RiscvArchitecture(
                    RiscvInstructionSet::RISCV_RV64, 128, false));
        const SemanticType word = SemanticType::integer(64);
        const SemanticOperand address = SemanticOperand::immediate(0x1000, word);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        const SemanticOperand t0 = block.newTemporary(word);
        block.append(SemanticInstruction(SemanticOperation::OP_LOAD, word, t0,
                     address));
        block.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                     SemanticOperand(), address, t0));
        SemanticLegalizer legalizer(guest, getA64Target());
        legalizer.legalize(block);
        TESTS_ASSERT(countAllFences(block.getInstructions()) == 0);
        TESTS_ASSERT(block.getInstructions().length() == 2);
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 3b: the sequential load of a weak guest (the IR of RISC-V lr.aqrl) gets
    // a full fence before it, on the A64 target and on the AMD64 one. The relaxed
    // and the acquire loads of the same block get none
    void testSequentialLoad()
    {
        const uint failuresBefore = m_failures;
        checkSequentialLoad(getA64Target());
        checkSequentialLoad(ArchitectureDescriptionPtr(new AMD64Architecture()));
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    void checkSequentialLoad(const ArchitectureDescriptionPtr& target)
    {
        const ArchitectureDescriptionPtr guest(new RiscvArchitecture(
                    RiscvInstructionSet::RISCV_RV64, 128, false));
        const SemanticType word = SemanticType::integer(32);
        const SemanticOperand address = SemanticOperand::immediate(0x1000,
                                                    SemanticType::integer(64));
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        block.append(loadWith(block.newTemporary(word), address, word,
                              SemanticOperation::ORDER_RELAXED));
        block.append(loadWith(block.newTemporary(word), address, word,
                              SemanticOperation::ORDER_SEQUENTIAL));
        block.append(loadWith(block.newTemporary(word), address, word,
                              SemanticOperation::ORDER_ACQUIRE));
        SemanticLegalizer legalizer(guest, target);
        legalizer.legalize(block);
        const cList<SemanticInstruction>& list = block.getInstructions();
        TESTS_ASSERT(list.length() == 4);
        TESTS_ASSERT(countAllFences(list) == 1);
        TESTS_ASSERT(instructionAt(list, 0).getOperation() == SemanticOperation::OP_LOAD);
        TESTS_ASSERT(isFence(instructionAt(list, 1), SemanticOperation::FENCE_ALL));
        TESTS_ASSERT(instructionAt(list, 1).getMemoryOrder() ==
                     SemanticOperation::ORDER_SEQUENTIAL);
        TESTS_ASSERT(instructionAt(list, 2).getOperation() == SemanticOperation::OP_LOAD);
        TESTS_ASSERT(instructionAt(list, 2).getMemoryOrder() ==
                     SemanticOperation::ORDER_SEQUENTIAL);
        TESTS_ASSERT(instructionAt(list, 3).getMemoryOrder() ==
                     SemanticOperation::ORDER_ACQUIRE);
    }

    // Part 4: the IA-32 corpus rows legalize for the A64 target, and none of
    // them is refused with the memory model message
    void testCorpusSweep()
    {
        const uint failuresBefore = m_failures;
        uint legal = 0;
        uint refused = 0;
        uint memoryRefusals = 0;
        sweepCorpus("semantics/corpus/baseline.asm", legal, refused, memoryRefusals);
        sweepCorpus("semantics/corpus/flags.asm", legal, refused, memoryRefusals);
        char line[160];
        snprintf(line, sizeof(line),
                 "TSO corpus sweep: %u rows legalized, %u refused, %u memory refusals",
                 legal, refused, memoryRefusals);
        cout << line << endl;
        TESTS_ASSERT(legal > 0);
        TESTS_ASSERT(memoryRefusals == 0);
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 5: the single threaded guest option, off (the default) and on
    void testSingleThreadLegalize()
    {
        const uint failuresBefore = m_failures;
        const ArchitectureDescriptionPtr guest = getIa32Guest();
        const SemanticType word = SemanticType::integer(32);
        const SemanticOperand address = SemanticOperand::immediate(0x1000, word);
        const SemanticOperand value = SemanticOperand::immediate(7, word);
        SemanticLegalizer defaultLegalizer(guest, getA64Target());
        SemanticLegalizer singleLegalizer(guest, getA64Target());
        TESTS_ASSERT(!defaultLegalizer.isSingleThreadedGuest());
        singleLegalizer.setSingleThreadedGuest(true);
        TESTS_ASSERT(singleLegalizer.isSingleThreadedGuest());

        // The lifted block: off keeps the two fences, on keeps every instruction
        SemanticBlock off(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        TESTS_ASSERT(liftLoadAddStore(off));
        defaultLegalizer.legalize(off);
        TESTS_ASSERT(countAllFences(off.getInstructions()) == 2);
        SemanticBlock on(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        TESTS_ASSERT(liftLoadAddStore(on));
        singleLegalizer.legalize(on);
        const cList<SemanticInstruction>& list = on.getInstructions();
        TESTS_ASSERT(countAllFences(list) == 0);
        TESTS_ASSERT(list.length() + 2 == off.getInstructions().length());
        TESTS_ASSERT(countOperation(list, SemanticOperation::OP_LOAD) == 1);
        TESTS_ASSERT(countOperation(list, SemanticOperation::OP_STORE) == 1);
        const uint loadOn = indexOfOperation(list, SemanticOperation::OP_LOAD);
        const uint loadOff = indexOfOperation(off.getInstructions(),
                                              SemanticOperation::OP_LOAD);
        TESTS_ASSERT(loadOn < list.length());
        TESTS_ASSERT(loadOff < off.getInstructions().length());
        TESTS_ASSERT(instructionAt(list, loadOn).getMemoryOrder() ==
                     instructionAt(off.getInstructions(), loadOff).getMemoryOrder());

        // An atomic add: off keeps the full fence and the sequential order; on is relaxed
        SemanticBlock sequential = atomicAddBlock(SemanticOperation::ORDER_SEQUENTIAL);
        defaultLegalizer.legalize(sequential);
        TESTS_ASSERT(sequential.getInstructions().length() == 2);
        SemanticBlock relaxed = atomicAddBlock(SemanticOperation::ORDER_SEQUENTIAL);
        singleLegalizer.legalize(relaxed);
        const cList<SemanticInstruction>& rlist = relaxed.getInstructions();
        TESTS_ASSERT(rlist.length() == 1);
        TESTS_ASSERT(instructionAt(rlist, 0).getOperation() ==
                     SemanticOperation::OP_ATOMIC_RMW);
        TESTS_ASSERT(instructionAt(rlist, 0).getMemoryOrder() ==
                     SemanticOperation::ORDER_RELAXED);

        // A guest fence is kept as the guest wrote it, and the store after it gets none
        SemanticBlock guestFence(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        SemanticInstruction mfence(SemanticOperation::OP_FENCE, SemanticType(),
                                   SemanticOperand());
        mfence.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        mfence.setFenceAccess(SemanticOperation::FENCE_ALL);
        guestFence.append(mfence);
        guestFence.append(SemanticInstruction(SemanticOperation::OP_STORE, word,
                          SemanticOperand(), address, value));
        singleLegalizer.legalize(guestFence);
        const cList<SemanticInstruction>& flist = guestFence.getInstructions();
        TESTS_ASSERT(flist.length() == 2);
        TESTS_ASSERT(countAllFences(flist) == 1);
        TESTS_ASSERT(isFence(instructionAt(flist, 0), SemanticOperation::FENCE_ALL));

        // A weak guest's sequential load keeps its full fence with the option on
        const ArchitectureDescriptionPtr weakGuest(new RiscvArchitecture(
                    RiscvInstructionSet::RISCV_RV64, 128, false));
        const SemanticOperand address64 = SemanticOperand::immediate(0x1000,
                                                    SemanticType::integer(64));
        SemanticBlock weak(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        weak.append(loadWith(weak.newTemporary(word), address64, word,
                             SemanticOperation::ORDER_SEQUENTIAL));
        SemanticLegalizer weakLegalizer(weakGuest, getA64Target());
        weakLegalizer.setSingleThreadedGuest(true);
        weakLegalizer.legalize(weak);
        const cList<SemanticInstruction>& wlist = weak.getInstructions();
        TESTS_ASSERT(wlist.length() == 2);
        TESTS_ASSERT(isFence(instructionAt(wlist, 0), SemanticOperation::FENCE_ALL));
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 6: the A64 words of the option-on blocks, against the default words
    void testSingleThreadLowering()
    {
        const uint failuresBefore = m_failures;
        TESTS_ASSERT((assembledA64("dmb ish") & 0xFFFFF0FF) == 0xD50330BF);
        const ArchitectureDescriptionPtr guest = getIa32Guest();
        const ArmFeatureSet loops;
        ArmFeatureSet lse;
        lse.add(ArmFeatures::FEAT_LSE);
        SemanticLegalizer defaultLegalizer(guest, getA64Target());
        SemanticLegalizer singleLegalizer(guest, getA64Target());
        singleLegalizer.setSingleThreadedGuest(true);

        // The plain accesses: the default code has the two barriers of the fences (the
        // load's and the store's), the option-on code has none, and it is the default
        // code without them, word for word
        SemanticBlock off(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        TESTS_ASSERT(liftLoadAddStore(off));
        defaultLegalizer.legalize(off);
        SemanticBlock on(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        TESTS_ASSERT(liftLoadAddStore(on));
        singleLegalizer.legalize(on);
        cBuffer offCode;
        cBuffer onCode;
        lowerForA64(off, loops, offCode);
        lowerForA64(on, loops, onCode);
        TESTS_ASSERT(barrierCount(offCode) == 2);
        TESTS_ASSERT(barrierCount(onCode) == 0);
        const uint onWords = onCode.getSize() / 4;
        uint next = 0;
        for (uint i = 0; i < offCode.getSize() / 4; i++)
        {
            const uint32 word = codeWord(offCode, i);
            if (isBarrier(word))
                continue;
            TESTS_ASSERT(next < onWords);
            TESTS_ASSERT(codeWord(onCode, next) == word);
            next++;
        }
        TESTS_ASSERT(next == onWords);

        // The atomic add, option on, with the exclusive loops: no barrier, and the loads and
        // stores are the relaxed ones (ldxr and stxr, not ldaxr and stlxr)
        SemanticBlock loop = atomicAddBlock(SemanticOperation::ORDER_SEQUENTIAL);
        singleLegalizer.legalize(loop);
        cBuffer loopCode;
        lowerForA64(loop, loops, loopCode);
        TESTS_ASSERT(barrierCount(loopCode) == 0);
        TESTS_ASSERT(hasMnemonic(loopCode, "ldxr"));
        TESTS_ASSERT(hasMnemonic(loopCode, "stxr"));
        TESTS_ASSERT(!hasMnemonic(loopCode, "ldaxr"));
        TESTS_ASSERT(!hasMnemonic(loopCode, "stlxr"));

        // The same atomic with FEAT_LSE: one single instruction, relaxed, and no barrier
        SemanticBlock single = atomicAddBlock(SemanticOperation::ORDER_SEQUENTIAL);
        singleLegalizer.legalize(single);
        cBuffer singleCode;
        lowerForA64(single, lse, singleCode);
        TESTS_ASSERT(barrierCount(singleCode) == 0);
        TESTS_ASSERT(hasMnemonic(singleCode, "ldadd"));
        TESTS_ASSERT(!hasMnemonic(singleCode, "ldaddal"));

        // The default atomic is ordered: its full fence, and the acquire and release loops
        SemanticBlock ordered = atomicAddBlock(SemanticOperation::ORDER_SEQUENTIAL);
        defaultLegalizer.legalize(ordered);
        cBuffer orderedCode;
        lowerForA64(ordered, loops, orderedCode);
        TESTS_ASSERT(barrierCount(orderedCode) >= 2);
        TESTS_ASSERT(hasMnemonic(orderedCode, "ldaxr"));
        TESTS_ASSERT(hasMnemonic(orderedCode, "stlxr"));
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    uint m_failures;
};

// Instance test object
TestObjectTestSemanticLegalizerTso g_globalTestSemanticLegalizerTso;
