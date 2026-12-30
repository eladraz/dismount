/*
 * TestSemanticLoweringFloat.cpp
 *
 * Tests of the lowering of the scalar floating point operations onto AMD64
 * (AMD64LoweringFloat.cpp). The guest is RISC-V RV64: its floating point
 * registers f0-f31 are the inputs and outputs of the synthetic blocks.
 *
 *   Part F1  the legalizer accepts the operations, the lowering assembles
 *            them, and the operations it refuses are refused (fused
 *            multiply-add, minimum, non default behaviors, round to odd).
 *   Part F2  (x86-64 Linux hosts) the synthetic table of LoweringCasesFloat.h
 *            (five parts: float, convert, classify, round, fused) is lowered,
 *            assembled and run natively on the same samples as the
 *            SemanticInterpreter. The samples are the edge inputs (the signed
 *            zeros, the infinities, quiet and signaling NaNs with both signs
 *            and payloads, the denormals and the extremes of f32 and f64) and
 *            random inputs. The results are compared bit for bit, except
 *            that two NaNs compare equal (sign and payload are the documented
 *            deviation of AMD64LoweringFloat.cpp).
 *
 * The harness is a copy of the one of TestSemanticLowering.cpp (its helpers
 * are not exported), kept in an anonymous namespace. The table and its blocks
 * are backend free (LoweringCasesFloat.h); this file runs them on AMD64 and
 * checks the fused results against C's fma().
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#define LOWERING_FLOAT_NATIVE 1
#endif
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <fenv.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/smartptr.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/data/datastream.h"
#include "xStl/data/hash.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLegalizer.h"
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
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "LoweringCasesFloat.h"

using namespace riscvdis;
using namespace floatcases;

namespace {

// ----------------------------------------------------------------------
// The harness
// ----------------------------------------------------------------------

// The guest: RV64 with its floating point registers
ArchitectureDescriptionPtr getGuest()
{
    return ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
}

// The target: the AMD64 processor
ArchitectureDescriptionPtr getTarget()
{
    return ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

// The guest state of the tests. The integer registers are at 0 (x10 is at
// 0x50), the program counter at 0x100 and the exit reason at 0x110 (as in
// TestSemanticLowering.cpp), the floating point registers f0-f31 at 0x2000,
// the temporaries (16 bytes each) at 0x400
class FloatRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= RISCV_REG_X0) && (guestRegister <= RISCV_REG_X31))
            return (guestRegister - RISCV_REG_X0) * 8;
        if ((guestRegister >= RISCV_REG_F0) && (guestRegister <= RISCV_REG_F31))
            return 0x2000 + (guestRegister - RISCV_REG_F0) * 8;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x400 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The stack of the first pass binary, which the lowering doesn't use
class FloatLoweringStack : public StackInterface {
public:
    FloatLoweringStack(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4) {}
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return m_registers; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return m_registers; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source)
    {
        return source;
    }
private:
    RegisterAllocationTable m_registers;
};

// The guest address of the blocks
const uint64 BLOCK_ADDRESS = 0x80001000ULL;

// Lower a block into a new first pass binary. The block falls through to
// BLOCK_ADDRESS + 4 (the lowering needs the address after the block)
FirstPassBinaryPtr lowerBlock(SemanticBlock& block)
{
    block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, BLOCK_ADDRESS + 4));
    FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new FloatLoweringStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64);
    FloatRegisterMap registerMap;
    lowering->lower(block, registerMap, *assembler);
    return binary;
}


// The memory of the guest: the blocks don't access it
class FloatTestMemory : public SemanticMemory {
public:
    virtual bool read(uint64, uint8*, uint) { return false; }
    virtual bool write(uint64, const uint8*, uint) { return false; }
};

// Return true if a bit pattern of 'bits' is a NaN (class only, the payload
// and the sign are not compared)
bool isNanBits(uint64 value, uint bits)
{
    if (bits == 64)
        return (((value >> 52) & 0x7FF) == 0x7FF) &&
               ((value & (((uint64)1 << 52) - 1)) != 0);
    return (((value >> 23) & 0xFF) == 0xFF) && ((value & 0x7FFFFF) != 0);
}

// The mask of the low 'bits' bits of a value
uint64 bitsMask(uint bits)
{
    return (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

// Return true if the two float results agree on the low 'bits' bits. With
// 'exact' the bits must be equal; otherwise two NaNs agree whatever their
// sign and payload (the x86 default NaN of the arithmetic)
bool sameFloat(uint64 native, uint64 interpreted, uint bits, bool exact)
{
    const uint64 mask = bitsMask(bits);
    native &= mask;
    interpreted &= mask;
    if (!exact && isNanBits(native, bits) && isNanBits(interpreted, bits))
        return true;
    return native == interpreted;
}

// The state of the A64 guest of the native test: x0-x30 at 8 bytes, the
// vector registers z0-z31 at 16 bytes from 0x2000 (d0 is the low half of z0)
class Arm64FixedRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= armdis::ARM64_REG_X0) &&
            (guestRegister <= armdis::ARM64_REG_X30))
            return (guestRegister - armdis::ARM64_REG_X0) * 8;
        if ((guestRegister >= armdis::ARM64_REG_Z0) &&
            (guestRegister <= armdis::ARM64_REG_Z31))
            return 0x2000 + (guestRegister - armdis::ARM64_REG_Z0) * 16;
        if ((guestRegister >= armdis::ARM64_REG_D0) &&
            (guestRegister <= armdis::ARM64_REG_D31))
            return 0x2000 + (guestRegister - armdis::ARM64_REG_D0) * 16;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x400 + temporary * 16; }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

#ifdef LOWERING_FLOAT_NATIVE
// ----------------------------------------------------------------------
// The native run: the lowered block between an entry and an exit stub
// ----------------------------------------------------------------------

typedef void (*NativeFunction)(void* state, void* memoryBias);

// The state index of a floating point register, and of x10 and the pc
const uint FLOAT_STATE_INDEX = 0x2000 / 8;
const uint X10_STATE_INDEX = 0x50 / 8;
const uint PC_STATE_INDEX = 0x100 / 8;

// Assemble a text into the binary of the assembler, false on an error
bool assembleText(AssemblerInterfacePtr& assembler, const char* text)
{
    cStringerStreamPtr stream = assembler->getAssembler();
    *stream << cString(text);
    IA32AssemblerStream* assembly =
                dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
    if (assembly == NULL)
        return false;
    XSTL_TRY
    {
        assembly->assemble();
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    return true;
}

// Lower a block with the entry and exit stubs around it, resolve the labels
// (a B_ label stores its address as the next program counter and exits), and
// return the code
bool buildNative(const SemanticBlock& block, const SemanticRegisterMap& registerMap,
                 cBuffer& code)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(
                        OpcodeSubsystems::DISASSEMBLER_AMD_64, false));
    binary->createNewBlockWithoutChange(0,
            StackInterfacePtr(new FloatLoweringStack(binary)));
    binary->changeBasicBlock(0);
    AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                        binary, OpcodeSubsystems::DISASSEMBLER_AMD_64);
    if (!assembleText(assembler,
        "push rbx\npush rbp\npush r12\npush r13\npush r14\npush r15\n"
        "mov r15, rdi\nmov r14, rsi\n"))
        return false;

    SemanticLoweringPtr lowering = SemanticLoweringFactory::getLowering(
                                OpcodeSubsystems::DISASSEMBLER_AMD_64);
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
        if (!assembleText(assembler, text))
            return false;
    }
    names.append(AMD64Lowering::getExitLabel());
    positions.append(binary->getCurrentBlockData().getSize());
    if (!assembleText(assembler,
        "pop r15\npop r14\npop r13\npop r12\npop rbp\npop rbx\nret\n"))
        return false;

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

// The outputs a block writes, and how they are compared
struct FloatOutputs {
    // f10 is written (the float result)
    bool m_result;
    // f11 is written (the select of the boolean)
    bool m_select;
    // x10 is written (the boolean, zero extended)
    bool m_boolean;
    // f10 and f11 are determined bit for bit (no NaN class rule)
    bool m_exact;
};

// The value of every state slot before a run. It is not zero, so a slot which
// the code doesn't write fully is seen: the upper bytes of a float and of a
// boolean (one byte) keep this pattern
const uint64 STATE_FILL = 0xA5A5A5A5A5A5A5A5ULL;

// Compare one float output of the native code and the interpreter. Add one
// to the differences when they disagree, or when the code wrote the bits
// above 'bits' of the output slot
uint compareFloatOutput(const char* name, uint bits, uint index,
                        uint64 nativeValue, uint64 interpretedValue,
                        bool exact, uint64 a, uint64 b)
{
    uint differences = 0;
    if (bits < 64 && ((nativeValue & ~bitsMask(bits)) !=
                      (STATE_FILL & ~bitsMask(bits))))
    {
        fprintf(stderr, "TestSemanticLoweringFloat: %s (%llu bits): f%llu: the "
                "upper bits of the slot were written: %016llx\n", name,
                (unsigned long long)bits, (unsigned long long)index,
                (unsigned long long)nativeValue);
        differences++;
    }
    if (!sameFloat(nativeValue, interpretedValue, bits, exact))
    {
        fprintf(stderr, "TestSemanticLoweringFloat: %s (%llu bits): f%llu native "
                "%016llx interpreter %016llx for inputs %016llx %016llx\n",
                name, (unsigned long long)bits, (unsigned long long)index,
                (unsigned long long)nativeValue,
                (unsigned long long)interpretedValue,
                (unsigned long long)a, (unsigned long long)b);
        differences++;
    }
    return differences;
}

// The reference of the fused product-add: C's fma() (one rounding, the
// round to nearest even) on the bit images, with the sign of a and c negated
// as the form says. The result is returned as bits
uint64 fusedReference(uint64 a, uint64 b, uint64 c, uint bits, uint form,
                      SemanticOperation::RoundingMode rounding)
{
    // The host rounding of fma() (restored at the end of the reference)
    int hostMode = FE_TONEAREST;
    switch (rounding)
    {
    case SemanticOperation::ROUND_TOWARD_NEGATIVE: hostMode = FE_DOWNWARD; break;
    case SemanticOperation::ROUND_TOWARD_POSITIVE: hostMode = FE_UPWARD; break;
    case SemanticOperation::ROUND_TOWARD_ZERO: hostMode = FE_TOWARDZERO; break;
    default: break;
    }
    const int savedMode = fegetround();
    fesetround(hostMode);
    uint64 result = 0;
    if ((form & 1) != 0)
        a ^= bitsMask(bits) & ~(bitsMask(bits) >> 1);
    if ((form & 2) != 0)
        c ^= bitsMask(bits) & ~(bitsMask(bits) >> 1);
    if (bits == 64)
    {
        double x, y, z, r;
        memcpy(&x, &a, 8);
        memcpy(&y, &b, 8);
        memcpy(&z, &c, 8);
        r = fma(x, y, z);
        memcpy(&result, &r, 8);
        fesetround(savedMode);
        return result;
    }
    float x, y, z, r;
    const uint32 a32 = (uint32)a, b32 = (uint32)b, c32 = (uint32)c;
    memcpy(&x, &a32, 4);
    memcpy(&y, &b32, 4);
    memcpy(&z, &c32, 4);
    r = fmaf(x, y, z);
    uint32 result32;
    memcpy(&result32, &r, 4);
    fesetround(savedMode);
    return result32;
}

// The outputs of an entry are compared with the interpreter after each sample.
// The check of the cancellation triple (its fused product differs from the
// unfused one) is host arithmetic, and runs on the triple of the table
uint cancellationCheck(const FloatCase& entry, uint64 a, uint64 b, uint64 c)
{
    // The unfused product rounds: the triple tests the single rounding
    volatile double x = 0, y = 0, z = 0;
    volatile float fx = 0, fy = 0, fz = 0;
    bool unfusedDiffers;
    if (entry.m_bits == 64)
    {
        memcpy((void*)&x, &a, 8);
        memcpy((void*)&y, &b, 8);
        memcpy((void*)&z, &c, 8);
        // The product is stored first: the compiler may not contract the
        // multiply and the add into one fused operation
        volatile double product = x * y;
        const double unfused = product + z;
        uint64 bitsOfUnfused;
        memcpy(&bitsOfUnfused, &unfused, 8);
        unfusedDiffers = (bitsOfUnfused != fusedReference(a, b, c, 64, 0, entry.m_rounding));
    } else
    {
        const uint32 a32 = (uint32)a, b32 = (uint32)b, c32 = (uint32)c;
        memcpy((void*)&fx, &a32, 4);
        memcpy((void*)&fy, &b32, 4);
        memcpy((void*)&fz, &c32, 4);
        volatile float product = fx * fy;
        const float unfused = product + fz;
        uint32 bitsOfUnfused;
        memcpy(&bitsOfUnfused, &unfused, 4);
        unfusedDiffers = (bitsOfUnfused != (uint32)fusedReference(a, b, c, 32, 0, entry.m_rounding));
    }
    if (!unfusedDiffers && (entry.m_form == 0) &&
        (entry.m_rounding == SemanticOperation::ROUND_NEAREST_EVEN))
    {
        fprintf(stderr, "TestSemanticLoweringFloat: %s (%llu bits): the "
                "cancellation triple does not separate fused and unfused\n",
                entry.m_name, (unsigned long long)entry.m_bits);
        return 1;
    }
    return 0;
}

// Run one entry natively and in the SemanticInterpreter on each of its samples
// (the table's edge then random inputs), and compare the outputs. The native
// code is the legalized block; the oracle is the legalized block too, except
// the A64 entry (its oracle is the lifted block, as the interpreter runs it).
// Add the comparisons to 'cases' and return the number of differences
uint runEntry(const FloatCaseTable& table, const FloatCase& entry, uint& cases)
{
    const ArchitectureDescriptionPtr guest = FloatCaseTable::guestOf(entry);
    const bool isArm = (entry.m_kind == KIND_ARM64_UCVTF);
    const Arm64FixedRegisterMap armMap;
    const FloatRegisterMap floatMap;
    const SemanticRegisterMap& registerMap = isArm ?
            (const SemanticRegisterMap&)armMap : (const SemanticRegisterMap&)floatMap;
    SemanticBlock oracle(isArm ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
                                 OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    FloatCaseTable::buildBlock(entry, oracle);
    SemanticBlock block(oracle);
    SemanticLegalizer legalizer(guest, getTarget());
    legalizer.legalize(block);
    // (the A64 entry keeps the fall through of its lifted word)
    if (!isArm)
    {
        block.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_64, BLOCK_ADDRESS + 4));
        oracle = block;
    }
    const char* name = entry.m_name;
    cBuffer code;
    if (!buildNative(block, registerMap, code))
    {
        fprintf(stderr, "TestSemanticLoweringFloat: %s: the native code is "
                "not assembled\n", name);
        return 1;
    }
    void* memory = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
        return 0;     // (a host without executable memory: nothing to run)
    for (uint i = 0; i < code.getSize(); i++)
        ((uint8*)memory)[i] = code[i];
    NativeFunction function = reinterpret_cast<NativeFunction>(memory);

    uint differences = 0;
    for (uint s = 0; (s < entry.m_sampleCount) && (differences == 0); s++)
    {
        const FloatSample& sample = table.getSample(entry, s);
        loweringdiff::PreparedInput inputs[3];
        const uint count = FloatCaseTable::getInputs(entry, sample, inputs);
        const uint64 a = sample.m_values[0];
        const uint64 b = sample.m_values[1];
        if ((entry.m_cancelSample == s) && cancellationCheck(entry, a, b, sample.m_values[2]))
        {
            differences++;
            break;
        }

        // The native state: every slot is dirty, then the inputs, then the code runs
        static uint64 state[0x800];
        for (uint i = 0; i < 0x800; i++)
            state[i] = STATE_FILL;
        for (uint i = 0; i < count; i++)
            state[registerMap.getStateOffset(inputs[i].m_guest) / 8] = inputs[i].m_value;
        function(state, NULL);

        // The interpreter on the same inputs
        FloatTestMemory guestMemory;
        SemanticInterpreter interpreter(guest, guestMemory);
        for (uint i = 0; i < count; i++)
            interpreter.setRegister(inputs[i].m_guest, SemanticValue(inputs[i].m_value));
        if (interpreter.run(oracle) != SemanticInterpreter::EXIT_FALL_THROUGH)
        {
            fprintf(stderr, "TestSemanticLoweringFloat: %s: the interpreter "
                    "does not run the block\n", name);
            differences++;
            break;
        }
        cases++;

        for (uint o = 0; o < entry.m_outputCount; o++)
        {
            const FloatOutput& output = entry.m_outputs[o];
            const uint index = registerMap.getStateOffset(output.m_guest) / 8;
            const uint64 nativeValue = state[index];
            const uint64 interpretedValue = interpreter.getRegister(output.m_guest).getWord(0);
            if (output.m_isInteger)
            {
                if (nativeValue != interpretedValue)
                {
                    fprintf(stderr, "TestSemanticLoweringFloat: %s: x10 native "
                            "%016llx interpreter %016llx for input %016llx\n", name,
                            (unsigned long long)nativeValue,
                            (unsigned long long)interpretedValue,
                            (unsigned long long)a);
                    differences++;
                }
            } else
            {
                differences += compareFloatOutput(name, output.m_bits, index,
                        nativeValue, interpretedValue, output.m_exact, a, b);
            }
        }
        // C's fma() for a fused entry, for a result which is not a NaN
        if (entry.m_kind == KIND_FUSED)
        {
            const uint64 c = sample.m_values[2];
            const uint64 mask = bitsMask(entry.m_bits);
            const uint64 reference = fusedReference(a, b, c, entry.m_bits, entry.m_form,
                                                    entry.m_rounding) & mask;
            const uint64 nativeResult = state[FLOAT_STATE_INDEX + F_OUT];
            if (!isNanBits(reference, entry.m_bits) && (nativeResult & mask) != reference)
            {
                fprintf(stderr, "TestSemanticLoweringFloat: %s (%llu bits): native "
                        "%016llx fma() %016llx for %016llx %016llx %016llx\n", name,
                        (unsigned long long)entry.m_bits, (unsigned long long)nativeResult,
                        (unsigned long long)reference, (unsigned long long)a,
                        (unsigned long long)b, (unsigned long long)c);
                differences++;
            }
        }
        if (state[registerMap.getProgramCounterOffset() / 8] != interpreter.getNextAddress())
        {
            fprintf(stderr, "TestSemanticLoweringFloat: %s: the next address "
                    "differs\n", name);
            differences++;
        }
    }
    munmap(memory, 0x10000);
    return differences;
}

#endif

} // namespace

// ----------------------------------------------------------------------
// The test object
// ----------------------------------------------------------------------

class TestObjectTestSemanticLoweringFloat : public cTestObject {
public:
    TestObjectTestSemanticLoweringFloat() : m_failures(0), m_cases(0),
                                            m_convertCases(0),
                                            m_classifyCases(0),
                                            m_roundCases(0),
                                            m_fusedCases(0) {}

    virtual void test()
    {
        testFloatLowering();
#ifdef LOWERING_FLOAT_NATIVE
        // The table of the five parts, built in the order of the parts (the
        // generator is drawn in that order). Each part is run and printed on
        // its own
        FloatCaseTable table;
        m_failures += runPart(table, PART_FLOAT, m_cases);
        TESTS_ASSERT(m_failures == 0);
        cout << "float: " << m_cases << " cases native==interpreter" << endl;
        m_failures += runPart(table, PART_CONVERT, m_convertCases);
        TESTS_ASSERT(m_failures == 0);
        cout << "convert: " << m_convertCases << " cases native==interpreter" << endl;
        m_failures += runPart(table, PART_CLASSIFY, m_classifyCases);
        TESTS_ASSERT(m_failures == 0);
        cout << "classify: " << m_classifyCases << " cases native==interpreter" << endl;
        m_failures += runPart(table, PART_ROUND, m_roundCases);
        TESTS_ASSERT(m_failures == 0);
        cout << "round: " << m_roundCases << " cases native==interpreter" << endl;
        m_failures += runPart(table, PART_FUSED, m_fusedCases);
        TESTS_ASSERT(m_failures == 0);
        cout << "fused: " << m_fusedCases << " cases native==interpreter==fma()" << endl;
#else
        cout << "float: native comparisons skipped (not an x86-64 Linux host)" << endl;
        cout << "convert: native comparisons skipped (not an x86-64 Linux host)" << endl;
        cout << "classify: native comparisons skipped (not an x86-64 Linux host)" << endl;
        cout << "round: native comparisons skipped (not an x86-64 Linux host)" << endl;
#endif
        TESTS_ASSERT(m_failures == 0);
        cout << "Semantic lowering float tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
#ifdef LOWERING_FLOAT_NATIVE
    // Run every entry of one part; the cases run are added to 'cases'
    uint runPart(const FloatCaseTable& table, Part part, uint& cases)
    {
        uint differences = 0;
        for (uint e = 0; e < table.getCount(); e++)
        {
            if (table.getCase(e).m_part == part)
                differences += runEntry(table, table.getCase(e), cases);
        }
        return differences;
    }
#endif

    // ------------------------------------------------------------------
    void testFloatLowering()
    {
        ArchitectureDescriptionPtr guest = getGuest();
        SemanticLegalizer legalizer(guest, getTarget());
        uint blocks = 0;
        for (uint w = 0; w < 2; w++)
        {
            const uint bits = (w == 0) ? 32 : 64;
            for (uint o = 0; o < ARITHMETIC_COUNT; o++)
            {
                const uint forms = (o < 4) ? 4 : 3;
                for (uint form = 0; form < forms; form++)
                {
                    SemanticBlock block = arithmeticBlock(gArithmetic[o], bits, form);
                    legalizer.legalize(block);
                    FirstPassBinaryPtr binary = lowerBlock(block);
                    TESTS_ASSERT(binary->getCurrentBlockData().getSize() > 0);
                    blocks++;
                }
            }
            for (uint k = 0; k < CONDITIONS_COUNT; k++)
            {
                for (uint form = 0; form < 2; form++)
                {
                    SemanticBlock block = compareBlock(gFloatConditions[k],
                                    SemanticOperation::BEHAVIOR_DEFAULT, bits, form);
                    legalizer.legalize(block);
                    lowerBlock(block);
                    blocks++;
                }
            }
            {
                SemanticBlock block = compareBlock(SemanticOperation::COND_ALWAYS,
                                    SemanticOperation::BEHAVIOR_DEFAULT, bits, 0);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
            {
                SemanticBlock block = compareBlock(SemanticOperation::COND_NEVER,
                                    SemanticOperation::BEHAVIOR_DEFAULT, bits, 0);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
            {
                SemanticBlock block = constantSelectBlock(true, bits);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
        }

        // A select of a half precision value is lowered as its bits; a
        // vector select is refused (its condition is one bit per lane)
        {
            SemanticBlock block = typedSelectBlock(SemanticType::floating(SemanticType::FLOAT_HALF));
            SemanticLegalizer legalizer(getGuest(), getTarget());
            legalizer.legalize(block);
            lowerBlock(block);
            blocks++;
        }
        {
            SemanticBlock block = typedSelectBlock(
                    SemanticType::vector(floatType(32), 2));
            TESTS_EXCEPTION(lowerBlock(block));
        }

        // Fused multiply-add (section 8): the legalizer accepts it, the
        // lowering assembles it (VEX vfmadd231sd/ss), and a static directed
        // rounding is refused
        for (uint w = 0; w < 2; w++)
        {
            const uint bits = (w == 0) ? 32 : 64;
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType type = floatType(bits);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MULTIPLY_ADD,
                         type, floatRegister(F_OUT, bits), floatRegister(F_IN_A, bits),
                         floatRegister(F_IN_B, bits), floatRegister(F_IN_C, bits)));
            SemanticLegalizer fusedLegalizer(getGuest(), getTarget());
            fusedLegalizer.legalize(block);
            lowerBlock(block);
            blocks++;
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType type = floatType(64);
            SemanticInstruction fused(SemanticOperation::OP_FLOAT_MULTIPLY_ADD,
                         type, floatRegister(F_OUT, 64), floatRegister(F_IN_A, 64),
                         floatRegister(F_IN_B, 64), floatRegister(F_IN_C, 64));
            fused.setRoundingMode(SemanticOperation::ROUND_NEAREST_AWAY);
            block.append(fused);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        // The minimum is not lowered yet
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType type = floatType(64);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MINIMUM,
                         type, floatRegister(F_OUT, 64), floatRegister(F_IN_A, 64),
                         floatRegister(F_IN_B, 64)));
            TESTS_EXCEPTION(lowerBlock(block));
        }
        // The behaviors and the rounding which are not lowered
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType type = floatType(64);
            SemanticInstruction multiply(SemanticOperation::OP_FLOAT_MULTIPLY, type,
                         floatRegister(F_OUT, 64), floatRegister(F_IN_A, 64),
                         floatRegister(F_IN_B, 64));
            multiply.setBehavior(SemanticOperation::BEHAVIOR_MULTIPLY_EXTENDED);
            block.append(multiply);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticType type = floatType(64);
            SemanticInstruction add(SemanticOperation::OP_FLOAT_ADD, type,
                         floatRegister(F_OUT, 64), floatRegister(F_IN_A, 64),
                         floatRegister(F_IN_B, 64));
            add.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            block.append(add);
            TESTS_EXCEPTION(lowerBlock(block));
        }

        // Part F3, the conversions: every integer width (signed and
        // unsigned) to both floats; every float to the 32 and 64 bit integers
        // with the three behaviors; the float conversions
        {
            static const uint sourceWidths[] = { 8, 16, 32, 64 };
            for (uint s = 0; s < 4; s++)
            {
                for (uint sign = 0; sign < 2; sign++)
                {
                    for (uint w = 0; w < 2; w++)
                    {
                        SemanticLegalizer legalizer(getGuest(), getTarget());
                        SemanticBlock block = integerToFloatBlock(sign == 0,
                                        sourceWidths[s], (w == 0) ? 32 : 64);
                        legalizer.legalize(block);
                        lowerBlock(block);
                        blocks++;
                    }
                }
            }
            for (uint sign = 0; sign < 2; sign++)
            {
                for (uint b = 0; b < CONVERT_BEHAVIORS_COUNT; b++)
                {
                    for (uint f = 0; f < 2; f++)
                    {
                        for (uint w = 0; w < 2; w++)
                        {
                            SemanticLegalizer legalizer(getGuest(), getTarget());
                            SemanticBlock block = floatToIntegerBlock(sign == 0,
                                gConvertBehaviors[b], (f == 0) ? 32 : 64,
                                (w == 0) ? 32 : 64);
                            legalizer.legalize(block);
                            lowerBlock(block);
                            blocks++;
                        }
                    }
                }
            }
            for (uint f = 0; f < 2; f++)
            {
                SemanticLegalizer legalizer(getGuest(), getTarget());
                SemanticBlock block = floatConvertBlock((f == 0) ? 32 : 64,
                                                        (f == 0) ? 64 : 32);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
        }
        // The integer to float conversion in nearest away (a tie sequence;
        // the native rounds below compare it), refused with a fixed point count
        {
            SemanticBlock block = integerToFloatBlock(true, 64, 64, 0,
                        SemanticOperation::ROUND_NEAREST_AWAY);
            SemanticLegalizer legalizer(getGuest(), getTarget());
            legalizer.legalize(block);
            lowerBlock(block);
            blocks++;
        }
        {
            SemanticBlock block = integerToFloatBlock(false, 32, 32, 3,
                        SemanticOperation::ROUND_NEAREST_AWAY);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        // The conversions which are refused: round to odd, a behavior of
        // another operation, a result of 8 or 16 bits, a fixed point count of
        // more than 64 bits, the float round with a behavior of the integer
        // round (frint32z), and a float conversion between the same width
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction convert(SemanticOperation::OP_FLOAT_TO_SIGNED,
                        SemanticType::integer(64), integerRegister(X_RESULT, 64),
                        floatRegister(F_IN_A, 64));
            convert.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(convert);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction convert(SemanticOperation::OP_FLOAT_TO_UNSIGNED,
                        SemanticType::integer(64), integerRegister(X_RESULT, 64),
                        floatRegister(F_IN_A, 64));
            convert.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(convert);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction convert(SemanticOperation::OP_FLOAT_TO_SIGNED,
                        SemanticType::integer(64), integerRegister(X_RESULT, 64),
                        floatRegister(F_IN_A, 64));
            convert.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            convert.setBehavior(SemanticOperation::BEHAVIOR_COMPARE_QUIET);
            block.append(convert);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block = floatToIntegerBlock(true,
                        SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE, 64, 8);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction convert(SemanticOperation::OP_SIGNED_TO_FLOAT,
                        floatType(64), floatRegister(F_OUT, 64),
                        integerRegister(X_IN, 64),
                        SemanticOperand::immediate(65, SemanticType::integer(64)));
            block.append(convert);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction round(SemanticOperation::OP_FLOAT_ROUND,
                         floatType(64), floatRegister(F_OUT, 64),
                         floatRegister(F_IN_A, 64));
            round.setBehavior(SemanticOperation::BEHAVIOR_ROUND_INTEGER_32);
            block.append(round);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction round(SemanticOperation::OP_FLOAT_ROUND,
                         floatType(64), floatRegister(F_OUT, 64),
                         floatRegister(F_IN_A, 64));
            round.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(round);
            TESTS_EXCEPTION(lowerBlock(block));
        }
        {
            SemanticBlock block = floatConvertBlock(64, 64);
            TESTS_EXCEPTION(lowerBlock(block));
        }

        // Part F3, the fixed point counts (the interpreter's exponent shift
        // and the product with 2^count before the truncation)
        {
            static const uint fractions[] = { 1, 32, 53, 63 };
            for (uint k = 0; k < 4; k++)
            {
                for (uint sign = 0; sign < 2; sign++)
                {
                    SemanticLegalizer legalizer(getGuest(), getTarget());
                    SemanticBlock block = integerToFloatBlock(sign == 0, 64, 64, fractions[k]);
                    legalizer.legalize(block);
                    lowerBlock(block);
                    blocks++;
                }
                for (uint b = 0; b < CONVERT_BEHAVIORS_COUNT; b++)
                {
                    SemanticLegalizer legalizer(getGuest(), getTarget());
                    SemanticBlock block = floatToIntegerBlock(true, gConvertBehaviors[b],
                                                              32, 32, fractions[k]);
                    legalizer.legalize(block);
                    lowerBlock(block);
                    blocks++;
                }
            }
        }
        // The A64 word ucvtf d0, x9, #53 is lifted and legalized (its lowering
        // runs in the native part)
        {
            ArchitectureDescriptionPtr guest(new Arm64Architecture(128, 128));
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            TESTS_ASSERT(liftArm64Word(ARM64_UCVTF_WORD, guest, block));
            SemanticLegalizer legalizer(guest, getTarget());
            legalizer.legalize(block);
            blocks++;
        }

        // The round to an integral value in every mode, and the float to
        // integer conversions in the modes other than toward zero (Part F5
        // runs them natively)
        for (uint w = 0; w < 2; w++)
        {
            for (uint m = 0; m < ROUND_MODES_COUNT; m++)
            {
                SemanticLegalizer legalizer(getGuest(), getTarget());
                SemanticBlock block = floatRoundBlock(gRoundModes[m], (w == 0) ? 32 : 64);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
        }
        for (uint m = 0; m < ROUND_MODES_COUNT; m++)
        {
            if (gRoundModes[m] == SemanticOperation::ROUND_TOWARD_ZERO)
                continue;
            for (uint f = 0; f < 2; f++)
            {
                SemanticLegalizer legalizer(getGuest(), getTarget());
                SemanticBlock block = floatToIntegerBlock(true,
                    SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM,
                    (f == 0) ? 32 : 64, 64, 0, gRoundModes[m]);
                legalizer.legalize(block);
                lowerBlock(block);
                blocks++;
            }
        }

        // The classify of f32 and f64 (Part F4 runs it natively)
        for (uint w = 0; w < 2; w++)
        {
            SemanticBlock block = classifyBlock((w == 0) ? 32 : 64);
            FirstPassBinaryPtr binary = lowerBlock(block);
            TESTS_ASSERT(binary->getCurrentBlockData().getSize() > 0);
            blocks++;
        }

        cout << "float lowering: " << blocks << " blocks legalized and lowered" << endl;
    }


    // The failures of the comparisons
    uint m_failures;
    // The comparisons made natively against the interpreter (Part float)
    uint m_cases;
    // The comparisons of the conversions made natively (Part convert)
    uint m_convertCases;
    // The comparisons of the classify made natively (Part classify)
    uint m_classifyCases;
    // The comparisons of the round to an integral value (Part round)
    uint m_roundCases;
    // The fused multiply-adds made natively (Part fused)
    uint m_fusedCases;
};

// Instance test object
TestObjectTestSemanticLoweringFloat g_globalTestSemanticLoweringFloat;
