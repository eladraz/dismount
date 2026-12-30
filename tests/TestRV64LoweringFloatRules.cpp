/*
 * TestRV64LoweringFloatRules.cpp
 *
 * Tests of the NaN and zero rules group of the RV64 lowering
 * (RV64LoweringFloatRules.cpp):
 *
 *   - the coverage predicate over the operations and the types;
 *   - the exact words of the classification per width (one fclass of the
 *     operand, the integer result stored at its width) and of the minimum and
 *     the maximum of a RISC-V guest in the number form (the hardware fmin or
 *     fmax, no fixup);
 *   - the words of the other forms (the compare and select of the IA-32 form,
 *     the RISC-V and ARM NaN fixups) decode, and read the class of each operand;
 *   - the execution sweep: the minimum and maximum of the RISC-V guest under the
 *     three behaviors, and the classification, both widths, on 13 values (zeros,
 *     infinities, numbers, quiet and signaling NaNs with and without payload, a
 *     subnormal), every pair, run through the lift-back backend (both feature
 *     sets) and the native backend when the host is riscv64 Linux. Each run is
 *     compared bit for bit with the interpreter;
 *   - the refusals: the IA-32 NaN rule of the propagating and number forms, a
 *     half precision class, an integer class of the wrong width, mismatched
 *     widths, a half precision maximum.
 *
 * The ARM guest's NaN rules are checked by the words only for now: its scalar
 * floats are sub-registers which the legalizer splits with a float truncate.
 *
 * The expected words are written as text and assembled by RiscvAssemblerStream,
 * which is the oracle; the execution sweep's oracle is the interpreter.
 *
 * The temporaries of the blocks are at 0x300 + 16 * n and the state is s11
 * (x27), the memory base s10 (x26).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

namespace {

// The register map of the tests: the state s11 and the base s10, the guest
// registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n
class FloatRulesRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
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

// The word of one line of text, as RiscvAssemblerStream encodes it at 0x1000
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

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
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

// Decode one word with the stream disassembler (RV64, base features): false
// when the word is an invalid instruction
bool decodes(uint32 word)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, baseFeatures());
    bool valid = true;
    XSTL_TRY
    {
        OpcodePtr opcode = disassembler.next();
        TESTS_ASSERT(opcode->getOpcodeSize() == 4);
    }
    XSTL_CATCH(DisassemblerInvalidOpcodeException&)
    {
        valid = false;
    }
    return valid;
}

// The lowering of the float rules group (through lowerOperation, as the walk
// does), without the fall-through and the exits, which are the block group's
class FloatRulesBlock : public RV64BlockLowering {
public:
    FloatRulesBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
                    SemanticLoweredBlock& result) :
        RV64BlockLowering(block, map, result, baseFeatures(), false,
                          cString("dismount_module_base"))
    {
    }
    void operation(const SemanticInstruction& instruction)
    {
        lowerOperation(instruction);
    }
    void finish()
    {
        finishBlock();
    }
};

// Lower every instruction of the block in order and return the result
SemanticLoweredBlock lowerAll(const SemanticBlock& block)
{
    SemanticLoweredBlock result;
    const FloatRulesRegisterMap map;
    FloatRulesBlock lowering(block, map, result);
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        lowering.operation(*i);
    lowering.finish();
    return result;
}

// A block of one guest instruction at 0x1000 with the instructions appended
SemanticBlock newBlock(OpcodeSubsystems::DisassemblerType guest)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The float type of the width (32 or 64)
SemanticType floatOf(uint bits)
{
    return SemanticType::floating((bits == 64) ? SemanticType::FLOAT_DOUBLE :
                                                 SemanticType::FLOAT_SINGLE);
}

// The displacement from s11 of the slot of temporary n
int slotOf(uint temporary)
{
    return (int)(0x300 + 16 * temporary) - 2048;
}

// The message of the exception of a lowering, or empty when it is not refused
cString refusalOf(const SemanticBlock& block)
{
    cString message;
    XSTL_TRY
    {
        lowerAll(block);
    }
    XSTL_CATCH(cException& e)
    {
        message = cString(e.getMessage());
    }
    return message;
}

// The block of one min or max of two temporaries (0, 1) into temporary 2
SemanticBlock minMaxBlock(OpcodeSubsystems::DisassemblerType guest,
                          SemanticOperation::Operation operation, uint bits,
                          SemanticOperation::Behavior behavior)
{
    SemanticBlock block = newBlock(guest);
    SemanticInstruction instruction(operation, floatOf(bits),
        SemanticOperand::temporary(2, floatOf(bits)),
        SemanticOperand::temporary(0, floatOf(bits)),
        SemanticOperand::temporary(1, floatOf(bits)));
    instruction.setBehavior(behavior);
    block.append(instruction);
    return block;
}

// The guest values of the sweep, as bit images (the low 32 bits for f32): zeros,
// infinities, numbers, quiet and signaling NaNs with and without a payload, a
// subnormal. Thirteen values, so 169 pairs per operation
const uint SWEEP_COUNT = 13;
const uint64 SWEEP_F32[SWEEP_COUNT] = {
    0x00000000ULL, 0x80000000ULL, 0x3f800000ULL, 0xc0000000ULL, 0x40400000ULL,
    0x7f800000ULL, 0xff800000ULL, 0x7fc00000ULL, 0xffc00000ULL, 0x7fc12345ULL,
    0x7f800001ULL, 0xff800002ULL, 0x00000001ULL };
const uint64 SWEEP_F64[SWEEP_COUNT] = {
    0x0000000000000000ULL, 0x8000000000000000ULL, 0x3ff0000000000000ULL,
    0xc000000000000000ULL, 0x4008000000000000ULL, 0x7ff0000000000000ULL,
    0xfff0000000000000ULL, 0x7ff8000000000000ULL, 0xfff8000000000000ULL,
    0x7ff8000000012345ULL, 0x7ff0000000000001ULL, 0xfff0000000000002ULL,
    0x0000000000000001ULL };

// The state of the RISC-V guest: x registers at 8 * n, f registers at 0x2000 + 8 * n
class RiscvRulesMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= riscvdis::RISCV_REG_X0) && (guestRegister <= riscvdis::RISCV_REG_X31))
            return (guestRegister - riscvdis::RISCV_REG_X0) * 8;
        if ((guestRegister >= riscvdis::RISCV_REG_F0) && (guestRegister <= riscvdis::RISCV_REG_F31))
            return 0x2000 + (guestRegister - riscvdis::RISCV_REG_F0) * 8;
        return 0x3000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// A block of one guest instruction at 0x80001000, with the instruction appended
SemanticBlock ruleBlock(OpcodeSubsystems::DisassemblerType guest,
                        const SemanticInstruction& instruction)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x80001000ULL), 4);
    block.append(instruction);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x80001000ULL + 4));
    return block;
}

// Lower one block on the backend and run it on every input of the sweep (one
// input for the classification, every pair for the minimum and maximum). Every
// run is compared with the interpreter, bit for bit. Returns the number of runs
uint sweepBlock(loweringdiff::LoweringBackend& backend, OpcodeSubsystems::DisassemblerType guest,
                const ArchitectureDescriptionPtr& arch, const SemanticRegisterMap& map,
                const SemanticBlock& block, uint bits, uint destination, uint regA, uint regB,
                bool twoInputs)
{
    backend.setGuest(guest);
    SemanticLoweredBlock lowered;
    cString refusal;
    const bool lowering = loweringdiff::lowerPrepared(backend, arch, block, map, lowered, refusal);
    if (!lowering)
    {
        cSArray<char> text = refusal.getASCIIstring();
        printf("  refused: %s\n", text.getBuffer());
    }
    TESTS_ASSERT(lowering);
    const uint64* values = (bits == 64) ? SWEEP_F64 : SWEEP_F32;
    uint runs = 0;
    for (uint a = 0; a < SWEEP_COUNT; a++)
    {
        for (uint b = 0; b < (twoInputs ? SWEEP_COUNT : 1); b++)
        {
            loweringdiff::PreparedInput inputs[2];
            inputs[0].m_guest = regA;
            inputs[0].m_value = values[a];
            inputs[1].m_guest = regB;
            inputs[1].m_value = values[b];
            cString failure;
            const loweringdiff::PreparedStatus status = loweringdiff::runPreparedCase(backend,
                lowered, map, block, arch, inputs, twoInputs ? 2 : 1, destination, bits, failure);
            if (status != loweringdiff::PREPARED_PASSED)
            {
                cSArray<char> text = failure.getASCIIstring();
                printf("  bits %llu, input %llu, %llu: %s\n", (unsigned long long)bits,
                       (unsigned long long)a, (unsigned long long)b, text.getBuffer());
            }
            TESTS_ASSERT(status == loweringdiff::PREPARED_PASSED);
            runs++;
        }
    }
    return runs;
}

// The sweep on one backend: the minimum and the maximum of the RISC-V guest
// under the three behaviors (the IA-32 compare form, the propagating form and
// the number form), and the classification, both widths. Returns the number of
// runs
uint runSweep(loweringdiff::LoweringBackend& backend)
{
    uint runs = 0;
    const SemanticOperation::Operation ops[2] = {
        SemanticOperation::OP_FLOAT_MINIMUM, SemanticOperation::OP_FLOAT_MAXIMUM };
    const ArchitectureDescriptionPtr riscv(new RiscvArchitecture(
        RiscvInstructionSet::RISCV_RV64, 128, false));
    const RiscvRulesMap riscvMap;
    const SemanticOperation::Behavior behaviors[3] = {
        SemanticOperation::BEHAVIOR_MINMAX_SECOND,
        SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN,
        SemanticOperation::BEHAVIOR_MINMAX_NUMBER };
    const OpcodeSubsystems::DisassemblerType guest = OpcodeSubsystems::DISASSEMBLER_RISCV_64;
    for (uint bits = 32; bits <= 64; bits += 32)
    {
        const SemanticType type = floatOf(bits);
        const SemanticType integer = SemanticType::integer(bits);
        for (uint o = 0; o < 2; o++)
        {
            for (uint b = 0; b < 3; b++)
            {
                SemanticInstruction rule(ops[o], type,
                    SemanticOperand::registerOperand(riscvdis::RISCV_REG_F0 + 10, type),
                    SemanticOperand::registerOperand(riscvdis::RISCV_REG_F0 + 1, type),
                    SemanticOperand::registerOperand(riscvdis::RISCV_REG_F0 + 2, type));
                rule.setBehavior(behaviors[b]);
                const SemanticBlock block = ruleBlock(guest, rule);
                runs += sweepBlock(backend, guest, riscv, riscvMap, block, bits,
                    riscvdis::RISCV_REG_F0 + 10, riscvdis::RISCV_REG_F0 + 1,
                    riscvdis::RISCV_REG_F0 + 2, true);
            }
        }
        const SemanticInstruction classify(SemanticOperation::OP_FLOAT_CLASSIFY, integer,
            SemanticOperand::registerOperand(riscvdis::RISCV_REG_X0 + 10, integer),
            SemanticOperand::registerOperand(riscvdis::RISCV_REG_F0 + 1, type));
        runs += sweepBlock(backend, guest, riscv, riscvMap, ruleBlock(guest, classify), bits,
            riscvdis::RISCV_REG_X0 + 10, riscvdis::RISCV_REG_F0 + 1, 0, false);
    }
    return runs;
}

// Runs of the sweep on the lift-back backend (both feature sets, every host) and
// on the native backend (a riscv64 Linux host, both feature sets). The ARM guest
// is not run here: its scalar floats are sub-registers that the legalizer splits
// with a float truncate, which the RV64 lowering does not cover yet
void testExecution()
{
    // Per feature set and width: the minimum and the maximum, 3 behaviors, 169
    // pairs each (6 x 169), and the classification of 13 values
    const uint S2 = SWEEP_COUNT * SWEEP_COUNT;
    const uint expected = 2 * (6 * S2 + SWEEP_COUNT);
    RiscvFeatureSet hardware;
    hardware.add(RiscvFeatures::FEAT_ZBA);
    hardware.add(RiscvFeatures::FEAT_ZBB);
    const RiscvFeatureSet base = baseFeatures();

    loweringdiff::RV64LiftBackBackend liftBack;
    liftBack.setModuleRelative(false);
    liftBack.setFeatures(hardware);
    const uint liftHardware = runSweep(liftBack);
    TESTS_ASSERT(liftHardware == expected);
    liftBack.setFeatures(base);
    const uint liftBase = runSweep(liftBack);
    TESTS_ASSERT(liftBase == expected);
    printf("float rules rv64 lift-back: %llu run, 0 failed; "
           "rv64-base lift-back: %llu run, 0 failed\n",
           (unsigned long long)liftHardware, (unsigned long long)liftBase);

    loweringdiff::RV64NativeBackend native;
    native.setModuleRelative(false);
    cString whyNot;
    if (!native.available(whyNot))
    {
        cSArray<char> text = whyNot.getASCIIstring();
        printf("SKIP: float rules rv64 native: %s\n", text.getBuffer());
        return;
    }
    native.setFeatures(hardware);
    const uint nativeHardware = runSweep(native);
    TESTS_ASSERT(nativeHardware == expected);
    native.setFeatures(base);
    const uint nativeBase = runSweep(native);
    TESTS_ASSERT(nativeBase == expected);
    printf("float rules rv64 native: %llu run, 0 failed; "
           "rv64-base native: %llu run, 0 failed\n",
           (unsigned long long)nativeHardware, (unsigned long long)nativeBase);
}

class TestObjectTestRV64LoweringFloatRules : public cTestObject {
public:
    // The predicate of the group, over the operations and the types
    void testPredicate()
    {
        const SemanticOperation::Operation supported[] = {
            SemanticOperation::OP_FLOAT_MINIMUM, SemanticOperation::OP_FLOAT_MAXIMUM };
        uint claimed = 0;
        for (uint i = 0; i < sizeof(supported) / sizeof(supported[0]); i++)
        {
            TESTS_ASSERT(rv64lowering::isSupportedFloatRules(supported[i], floatOf(32)));
            TESTS_ASSERT(rv64lowering::isSupportedFloatRules(supported[i], floatOf(64)));
            claimed += 2;
        }
        TESTS_ASSERT(rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_CLASSIFY,
                                                         SemanticType::integer(32)));
        TESTS_ASSERT(rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_CLASSIFY,
                                                         SemanticType::integer(64)));
        claimed += 2;
        TESTS_ASSERT(claimed == 6);
        // Not claimed: a half precision float, an integer of another width, a
        // vector, an operation of another group
        TESTS_ASSERT(!rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_MINIMUM,
            SemanticType::floating(SemanticType::FLOAT_HALF)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_CLASSIFY,
                                                          SemanticType::integer(16)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_MAXIMUM,
            SemanticType::vector(floatOf(32), 4)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloatRules(SemanticOperation::OP_FLOAT_ADD, floatOf(64)));
    }

    // The class: flw or fld, one fclass of the operand, the integer stored at
    // its width (sw or sd)
    void testClassifyWords()
    {
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const char w = (bits == 64) ? 'd' : 'w';
            const char s = (bits == 64) ? 'd' : 's';
            const uint resultBits = bits;
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                SemanticType::integer(resultBits),
                SemanticOperand::temporary(2, SemanticType::integer(resultBits)),
                SemanticOperand::temporary(0, floatOf(bits)));
            block.append(instruction);
            char l0[64], l1[64], l2[64];
            snprintf(l0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
            snprintf(l1, 64, "fclass.%c t0, ft0", s);
            snprintf(l2, 64, "s%c t0, %d(s11)", w, slotOf(2));
            const char* lines[] = { l0, l1, l2 };
            TESTS_ASSERT(sameAsText(lowerAll(block), lines, 3));
        }
    }

    // A RISC-V guest: the minimum and the maximum are the hardware operation
    // alone (minimumNumber and maximumNumber are the RISC-V rule)
    void testRiscvNumberWords()
    {
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const char w = (bits == 64) ? 'd' : 'w';
            const char s = (bits == 64) ? 'd' : 's';
            const SemanticOperation::Operation ops[] = {
                SemanticOperation::OP_FLOAT_MINIMUM, SemanticOperation::OP_FLOAT_MAXIMUM };
            const char* names[] = { "fmin", "fmax" };
            for (uint o = 0; o < 2; o++)
            {
                const SemanticBlock block = minMaxBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64,
                    ops[o], bits, SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
                char l0[64], l1[64], l2[64], l3[64];
                snprintf(l0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
                snprintf(l1, 64, "fl%c ft1, %d(s11)", w, slotOf(1));
                snprintf(l2, 64, "%s.%c ft2, ft0, ft1", names[o], s);
                snprintf(l3, 64, "fs%c ft2, %d(s11)", w, slotOf(2));
                const char* lines[] = { l0, l1, l2, l3 };
                TESTS_ASSERT(sameAsText(lowerAll(block), lines, 4));
            }
        }
    }

    // The forms with a fixup or a select: the words decode, and the class of
    // each operand is read (fclass into t2 and t3), for a RISC-V and an ARM
    // guest with the propagating form, and the ARM number form
    void testFixupWords()
    {
        const OpcodeSubsystems::DisassemblerType guests[] = {
            OpcodeSubsystems::DISASSEMBLER_RISCV_64, OpcodeSubsystems::DISASSEMBLER_ARM_64_LE };
        const SemanticOperation::Behavior behaviors[] = {
            SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN,
            SemanticOperation::BEHAVIOR_MINMAX_NUMBER };
        uint checked = 0;
        for (uint g = 0; g < 2; g++)
        {
            for (uint b = 0; b < 2; b++)
            {
                const SemanticBlock block = minMaxBlock(guests[g],
                    SemanticOperation::OP_FLOAT_MINIMUM, 64, behaviors[b]);
                const SemanticLoweredBlock result = lowerAll(block);
                TESTS_ASSERT(result.m_code.getSize() >= 4 * 4);
                bool readFirst = false;
                bool readSecond = false;
                for (uint i = 0; i < result.m_code.getSize() / 4; i++)
                {
                    const uint32 word = wordAt(result.m_code, i);
                    TESTS_ASSERT(decodes(word));
                    readFirst = readFirst || (word == assemble("fclass.d t2, ft0"));
                    readSecond = readSecond || (word == assemble("fclass.d t3, ft1"));
                }
                // The RISC-V number form is the hardware operation alone
                if ((guests[g] == OpcodeSubsystems::DISASSEMBLER_RISCV_64) &&
                    (behaviors[b] == SemanticOperation::BEHAVIOR_MINMAX_NUMBER))
                {
                    TESTS_ASSERT(result.m_code.getSize() == 4 * 4);
                } else
                {
                    TESTS_ASSERT(readFirst);
                    TESTS_ASSERT(readSecond);
                }
                checked++;
            }
        }
        TESTS_ASSERT(checked == 4);
    }

    // The IA-32 rule: the minimum is one flt and a sign copy of the chosen
    // operand (the raw bits), decoding everywhere
    void testSecondWords()
    {
        const SemanticBlock minBlock = minMaxBlock(OpcodeSubsystems::DISASSEMBLER_AMD_64,
            SemanticOperation::OP_FLOAT_MINIMUM, 32, SemanticOperation::BEHAVIOR_MINMAX_SECOND);
        const SemanticLoweredBlock result = lowerAll(minBlock);
        char l0[64], l1[64];
        snprintf(l0, 64, "flw ft0, %d(s11)", slotOf(0));
        snprintf(l1, 64, "flw ft1, %d(s11)", slotOf(1));
        const char* head[] = { l0, l1, "flt.s t0, ft0, ft1" };
        TESTS_ASSERT(result.m_code.getSize() > 4 * 3);
        for (uint i = 0; i < 3; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assemble(head[i]));
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
            TESTS_ASSERT(decodes(wordAt(result.m_code, i)));

        // The maximum compares the other way round: flt of the second operand
        const SemanticBlock maxBlock = minMaxBlock(OpcodeSubsystems::DISASSEMBLER_AMD_64,
            SemanticOperation::OP_FLOAT_MAXIMUM, 64, SemanticOperation::BEHAVIOR_MINMAX_SECOND);
        const SemanticLoweredBlock maxResult = lowerAll(maxBlock);
        TESTS_ASSERT(wordAt(maxResult.m_code, 2) == assemble("flt.d t0, ft1, ft0"));
    }

    // The refusals: an IA-32 NaN rule for the propagating and number forms, a
    // half precision class, a class of another width, mixed widths, a half
    // precision maximum
    void testRefusals()
    {
        uint refused = 0;
        {
            const cString message = refusalOf(minMaxBlock(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                SemanticOperation::OP_FLOAT_MAXIMUM, 32,
                SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN));
            TESTS_ASSERT(message.find(cString("the NaN rule of this guest")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                SemanticType::integer(32),
                SemanticOperand::temporary(2, SemanticType::integer(32)),
                SemanticOperand::temporary(0, SemanticType::floating(SemanticType::FLOAT_HALF)));
            block.append(instruction);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the class of a float of this format is not implemented")) <
                         message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                SemanticType::integer(16),
                SemanticOperand::temporary(2, SemanticType::integer(16)),
                SemanticOperand::temporary(0, floatOf(32)));
            block.append(instruction);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MINIMUM, floatOf(32),
                SemanticOperand::temporary(2, floatOf(32)),
                SemanticOperand::temporary(0, floatOf(64)),
                SemanticOperand::temporary(1, floatOf(32)));
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
            block.append(instruction);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("a source is not of the width of the destination")) <
                         message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MAXIMUM,
                SemanticType::floating(SemanticType::FLOAT_HALF),
                SemanticOperand::temporary(2, SemanticType::floating(SemanticType::FLOAT_HALF)),
                SemanticOperand::temporary(0, SemanticType::floating(SemanticType::FLOAT_HALF)),
                SemanticOperand::temporary(1, SemanticType::floating(SemanticType::FLOAT_HALF)));
            block.append(instruction);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) < message.length());
            refused++;
        }
        TESTS_ASSERT(refused == 5);
    }

    virtual void test()
    {
        testPredicate();
        testClassifyWords();
        testRiscvNumberWords();
        testFixupWords();
        testSecondWords();
        testRefusals();
        testExecution();
        printf("RV64 lowering float rules tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringFloatRules g_globalTestRV64LoweringFloatRules;
