/*
 * TestA64LoweringFloatRules.cpp
 *
 * Tests of the NaN and zero rules group of the A64 lowering
 * (A64LoweringFloatRules.cpp): the coverage predicate swept over the operations
 * and the types, the exact words of the minimum and the maximum per behavior,
 * per guest (ARM, RISC-V, IA-32) and per operand kind (slot, constant), the exact
 * words of the classification per width, the refusals and a register scan of
 * every word. The expected words are written here as text and assembled by the
 * text assembler (ArmAssemblerStream), which is the oracle.
 *
 * The NaN and zero rules are checked against the interpreter's minimum and
 * maximum (SemanticFloat::minimumMaximum, with the environment of the guest) and
 * its classification (SemanticFloat::classify): a truth table written from the
 * RISC-V and ARM rules is compared with them. The emitted words of the NaN
 * fixup and of the classification are executed by the lift-back suites
 * (TestA64LoweringArm64, TestA64LoweringRiscv), which run them through the A64
 * lifter and the interpreter.
 *
 * The temporaries of the blocks are at 0x300 (the first), 0x310 (the second),
 * 0x320 (the third); the state is x28, the memory base x27.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticFloat.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

// The predicate of the group (A64LoweringFloatRules.cpp; the private header is
// not visible from the tests)
namespace a64lowering {
bool isSupportedFloatRules(SemanticOperation::Operation operation, const SemanticType& type);
}

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class FloatRulesRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The word the text assembler gives for one line at an address
uint32 assembled(const char* text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), cString(text), address, 0, word, size);
    return word;
}

// The word of the fall-through jump before its reference is resolved (a branch to its own address)
uint32 placeholderBranch(uint64 address)
{
    char text[40];
    snprintf(text, sizeof(text), "b 0x%llx", (unsigned long long)address);
    return assembled(text, address);
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// Start the guest instruction of a block of the guest (the fall-through is to 0x1004)
SemanticBlock newBlock(OpcodeSubsystems::DisassemblerType guest)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The text the stream disassembler prints for one word
cString disassemble(uint32 word, uint64 address)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, ArmFeatureSet::all());
    OpcodePtr opcode = disassembler.next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
    return formatted->string();
}

// True when the token (length chars at text) equals word
bool isToken(const char* text, uint length, const char* word)
{
    uint i = 0;
    for (; word[i] != 0; i++)
    {
        if ((i >= length) || (text[i] != word[i]))
            return false;
    }
    return i == length;
}

// Check one token of the disassembly: x9..x17, the state and the base, and v0..v7 and
// v16..v31 (the w, s, d, q, h and b names are the same registers)
void checkToken(const char* text, uint length, uint state, uint base,
                uint& registers, uint& disallowed)
{
    if (isToken(text, length, "sp") || isToken(text, length, "wsp") ||
        isToken(text, length, "lr") || isToken(text, length, "fp"))
    {
        registers++;
        disallowed++;
        return;
    }
    if ((length < 2) || (text[0] == 0))
        return;
    const char kind = text[0];
    if (kind != 'x' && kind != 'w' && kind != 'v' && kind != 'q' && kind != 'd' &&
        kind != 's' && kind != 'h' && kind != 'b')
        return;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return;
        number = number * 10 + (uint)(text[i] - '0');
    }
    registers++;
    bool allowed = false;
    if ((kind == 'x') || (kind == 'w'))
        allowed = ((number >= 9) && (number <= 17)) || (number == state) || (number == base);
    else
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    if (!allowed)
        disallowed++;
}

// The register tokens of the disassembly of one word. The zero register is an allowed name
void scanWord(uint32 word, uint64 address, uint state, uint base,
              uint& registers, uint& disallowed)
{
    const cString text = disassemble(word, address);
    const cSArray<char> ascii = text.getASCIIstring();
    const char* p = ascii.getBuffer();
    const char* token = p;
    uint length = 0;
    for (;; p++)
    {
        const char c = *p;
        const bool isWordChar = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
                                ((c >= '0') && (c <= '9')) || (c == '_');
        if (isWordChar)
        {
            length++;
            continue;
        }
        if (length != 0)
            checkToken(token, length, state, base, registers, disallowed);
        length = 0;
        token = p + 1;
        if (c == 0)
            break;
    }
}

// A scalar float of the format
SemanticType floatOf(SemanticType::FloatFormat format)
{
    return SemanticType::floating(format);
}

// The RISC-V and the ARM environments of the interpreter's minimum and maximum: the
// RISC-V default NaN (DN = 1) and the ARM rule (FPCR.DN = 0, the signaling NaN first,
// and a signaling NaN is the NaN of a minimum or maximum with a number)
SemanticFloat::Environment environmentOf(bool isRiscv)
{
    SemanticFloat::Environment env;
    env.m_isDefaultNanNegative = false;
    if (isRiscv)
    {
        env.m_nanRule = FloatEnvironment::NAN_DEFAULT;
        env.m_isMinMaxNanSignaling = false;
    } else
    {
        env.m_nanRule = FloatEnvironment::NAN_SIGNALING_FIRST;
        env.m_isMinMaxNanSignaling = true;
    }
    return env;
}

// One row of the truth table of the minimum and maximum: a, b and the result
struct MinMaxRow {
    bool m_isMaximum;
    uint32 m_a;
    uint32 m_b;
    uint32 m_expected;
};

// The single precision values: +0, -0, 1.0, -2.0, a quiet NaN (payload 1), a signaling
// NaN (payload 1), a negative quiet NaN and the canonical NaN
const uint32 POS_ZERO = 0x00000000;
const uint32 NEG_ZERO = 0x80000000;
const uint32 ONE = 0x3F800000;
const uint32 NEG_TWO = 0xC0000000;
const uint32 QNAN = 0x7FC00001;
const uint32 SNAN = 0x7F800001;
const uint32 NEG_QNAN = 0xFFC00000;
const uint32 CANONICAL = 0x7FC00000;
// The signaling NaN quieted (the ARM propagation of its payload)
const uint32 SNAN_QUIETED = 0x7FC00001;

// The RISC-V minimumNumber and maximumNumber (IEEE 754-2019): a single NaN gives the
// other operand, both NaN the canonical NaN, the zeros ordered -0 below +0
const MinMaxRow RISCV_ROWS[] = {
    { false, POS_ZERO, NEG_ZERO, NEG_ZERO },
    { false, NEG_ZERO, POS_ZERO, NEG_ZERO },
    { true,  POS_ZERO, NEG_ZERO, POS_ZERO },
    { true,  NEG_ZERO, POS_ZERO, POS_ZERO },
    { false, ONE, QNAN, ONE },
    { false, QNAN, ONE, ONE },
    { true,  ONE, QNAN, ONE },
    { true,  QNAN, ONE, ONE },
    { false, ONE, SNAN, ONE },
    { false, SNAN, ONE, ONE },
    { true,  ONE, SNAN, ONE },
    { true,  SNAN, ONE, ONE },
    { false, NEG_TWO, ONE, NEG_TWO },
    { true,  NEG_TWO, ONE, ONE },
    { false, QNAN, SNAN, CANONICAL },
    { false, SNAN, SNAN, CANONICAL },
    { true,  NEG_QNAN, NEG_QNAN, CANONICAL }
};

// The ARM FMINNM and FMAXNM (FPCR.DN = 0): a quiet NaN gives the number, a signaling
// NaN is quieted and gives the result
const MinMaxRow ARM_ROWS[] = {
    { false, ONE, QNAN, ONE },
    { false, QNAN, ONE, ONE },
    { false, ONE, SNAN, SNAN_QUIETED },
    { false, SNAN, ONE, SNAN_QUIETED },
    { true,  ONE, SNAN, SNAN_QUIETED },
    { false, NEG_ZERO, POS_ZERO, NEG_ZERO },
    { true,  NEG_ZERO, POS_ZERO, POS_ZERO }
};

// The classification of the RISC-V fclass: one row of the single precision values
struct ClassRow {
    uint64 m_value;
    uint m_bits;
};

const ClassRow CLASS_SINGLE_ROWS[] = {
    { 0xFF800000, 0x001 }, { 0xBF800000, 0x002 }, { 0x80000001, 0x004 }, { 0x80000000, 0x008 },
    { 0x00000000, 0x010 }, { 0x00000001, 0x020 }, { 0x3F800000, 0x040 }, { 0x7F800000, 0x080 },
    { 0x7F800001, 0x100 }, { 0x7FC00000, 0x200 }, { 0xFFC00000, 0x200 }
};

const ClassRow CLASS_DOUBLE_ROWS[] = {
    { 0xFFF0000000000000ULL, 0x001 }, { 0xBFF0000000000000ULL, 0x002 },
    { 0x8000000000000001ULL, 0x004 }, { 0x8000000000000000ULL, 0x008 },
    { 0x0000000000000000ULL, 0x010 }, { 0x0000000000000001ULL, 0x020 },
    { 0x3FF0000000000000ULL, 0x040 }, { 0x7FF0000000000000ULL, 0x080 },
    { 0x7FF0000000000001ULL, 0x100 }, { 0x7FF8000000000000ULL, 0x200 },
    { 0xFFF8000000000000ULL, 0x200 }
};

class TestObjectTestA64LoweringFloatRules : public cTestObject {
public:
    // Lower a block; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, FloatRulesRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block and check its words: the texts of the instructions, then the fall-through
    // jump to 0x1004 (the last word). Every word is scanned for the registers of the contract
    template <uint N>
    void checkBlock(const SemanticBlock& block, const char* const (&texts)[N])
    {
        A64Lowering lowering;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, FloatRulesRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (N + 1));
        for (uint i = 0; i < N; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(texts[i], 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, N) == placeholderBranch(4 * N));
        TESTS_ASSERT(result.m_dependencies.length() == 1);

        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(result.m_code, i), i * 4, 28, 27, registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
    }

    // One minimum or maximum: sources at 0x300 and 0x310, the destination at 0x320
    template <uint N>
    void checkMinMax(OpcodeSubsystems::DisassemblerType guest, SemanticOperation::Operation operation,
                     SemanticOperation::Behavior behavior, const SemanticType& type,
                     const char* const (&texts)[N])
    {
        SemanticBlock block = newBlock(guest);
        const SemanticOperand t0 = block.newTemporary(type);
        const SemanticOperand t1 = block.newTemporary(type);
        const SemanticOperand t2 = block.newTemporary(type);
        SemanticInstruction instruction(operation, type, t2, t0, t1);
        instruction.setBehavior(behavior);
        block.append(instruction);
        checkBlock(block, texts);
    }

    // The coverage of the group over the operations and the types. The minimum and the
    // maximum of the scalar singles and doubles; the classification of the 32 and 64 bit
    // integers (the source is a float of single or double precision, checked when lowered)
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(8), SemanticType::integer(32), SemanticType::integer(64),
            floatOf(SemanticType::FLOAT_HALF), floatOf(SemanticType::FLOAT_SINGLE),
            floatOf(SemanticType::FLOAT_DOUBLE), floatOf(SemanticType::FLOAT_EXTENDED),
            SemanticType::vector(floatOf(SemanticType::FLOAT_SINGLE), 4),
            SemanticType::vector(floatOf(SemanticType::FLOAT_DOUBLE), 2)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        // The lowered types of MINIMUM and MAXIMUM (floats 4 and 5) and of CLASSIFY (integers 1, 2)
        const bool minMaxTypes[TYPES] = { 0, 0, 0, 0, 1, 1, 0, 0, 0 };
        const bool classTypes[TYPES] = { 0, 1, 1, 0, 0, 0, 0, 0, 0 };

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint supported = 0;
        for (uint op = 0; op < SemanticOperation::OP_COUNT; op++)
        {
            const SemanticOperation::Operation operation = (SemanticOperation::Operation)op;
            for (uint t = 0; t < TYPES; t++)
            {
                bool expected = false;
                if ((operation == SemanticOperation::OP_FLOAT_MINIMUM) ||
                    (operation == SemanticOperation::OP_FLOAT_MAXIMUM))
                    expected = minMaxTypes[t];
                else if (operation == SemanticOperation::OP_FLOAT_CLASSIFY)
                    expected = classTypes[t];
                TESTS_ASSERT(a64lowering::isSupportedFloatRules(operation, types[t]) == expected);
                supported += expected ? 1 : 0;
                // The target claims what the group claims
                if (expected)
                    TESTS_ASSERT(target->isSupported(operation, types[t]));
            }
        }
        TESTS_ASSERT(supported == 2 * 2 + 2);
    }

    // The minimum and the maximum of the ARM guest: the FMIN and FMINNM of the same
    // widths, and the slot and the constant operands
    void testMinMaxArm()
    {
        const OpcodeSubsystems::DisassemblerType arm = OpcodeSubsystems::DISASSEMBLER_ARM_64_LE;
        const SemanticType single = floatOf(SemanticType::FLOAT_SINGLE);
        const SemanticType dbl = floatOf(SemanticType::FLOAT_DOUBLE);
        {   // the propagating minimum, 32 bits
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fmin s2, s0, s1", "str s2, [x28, #0x320]" };
            checkMinMax(arm, SemanticOperation::OP_FLOAT_MINIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN, single, texts);
        }
        {   // the propagating maximum, 64 bits
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fmax d2, d0, d1", "str d2, [x28, #0x320]" };
            checkMinMax(arm, SemanticOperation::OP_FLOAT_MAXIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN, dbl, texts);
        }
        {   // the number minimum, 64 bits: fminnm, no fixup (the ARM rule)
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fminnm d2, d0, d1", "str d2, [x28, #0x320]" };
            checkMinMax(arm, SemanticOperation::OP_FLOAT_MINIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_NUMBER, dbl, texts);
        }
        {   // the number maximum, 32 bits
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fmaxnm s2, s0, s1", "str s2, [x28, #0x320]" };
            checkMinMax(arm, SemanticOperation::OP_FLOAT_MAXIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_NUMBER, single, texts);
        }
        {   // a 64 bit constant (1.0) as the second operand: movz and fmov through x10
            SemanticBlock block = newBlock(arm);
            const SemanticOperand t0 = block.newTemporary(dbl);
            const SemanticOperand t1 = block.newTemporary(dbl);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MINIMUM, dbl, t1, t0,
                                            SemanticOperand::immediate((int64)0x3FF0000000000000ULL,
                                                                       dbl));
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
            block.append(instruction);
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "movz x10, #0x3ff0, lsl #48",
                                          "fmov d1, x10", "fminnm d2, d0, d1",
                                          "str d2, [x28, #0x310]" };
            checkBlock(block, texts);
        }
    }

    // The minimum and the maximum of the RISC-V guest: the number rule is the FMINNM with
    // the fixup of a single NaN (the signaling one is the hardware's default NaN)
    void testMinMaxRiscv()
    {
        const OpcodeSubsystems::DisassemblerType riscv = OpcodeSubsystems::DISASSEMBLER_RISCV_64;
        const SemanticType single = floatOf(SemanticType::FLOAT_SINGLE);
        const SemanticType dbl = floatOf(SemanticType::FLOAT_DOUBLE);
        {   // the number minimum, 32 bits: fminnm and the single NaN fixup
            const char* const texts[] = {
                "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]", "fminnm s2, s0, s1",
                "fcmp s0, s0", "cset w11, vs", "fcmp s1, s1", "cset w12, vs",
                "eor w13, w11, w12", "and w14, w13, w11", "and w15, w13, w12",
                "cmp w14, #0", "fcsel s2, s1, s2, ne", "cmp w15, #0", "fcsel s2, s0, s2, ne",
                "str s2, [x28, #0x320]" };
            checkMinMax(riscv, SemanticOperation::OP_FLOAT_MINIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_NUMBER, single, texts);
        }
        {   // the number maximum, 64 bits: fmaxnm and the fixup
            const char* const texts[] = {
                "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]", "fmaxnm d2, d0, d1",
                "fcmp d0, d0", "cset w11, vs", "fcmp d1, d1", "cset w12, vs",
                "eor w13, w11, w12", "and w14, w13, w11", "and w15, w13, w12",
                "cmp w14, #0", "fcsel d2, d1, d2, ne", "cmp w15, #0", "fcsel d2, d0, d2, ne",
                "str d2, [x28, #0x320]" };
            checkMinMax(riscv, SemanticOperation::OP_FLOAT_MAXIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_NUMBER, dbl, texts);
        }
        {   // the propagating minimum (fminm of Zfa): fmin, no fixup
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fmin d2, d0, d1", "str d2, [x28, #0x320]" };
            checkMinMax(riscv, SemanticOperation::OP_FLOAT_MINIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN, dbl, texts);
        }
    }

    // The IA-32 rule (the second operand unless the first is strictly the one wanted): a
    // compare and a select of the raw operands. Allowed for any guest (the behavior)
    void testMinMaxSecond()
    {
        const OpcodeSubsystems::DisassemblerType ia32 = OpcodeSubsystems::DISASSEMBLER_AMD_64;
        const SemanticType single = floatOf(SemanticType::FLOAT_SINGLE);
        const SemanticType dbl = floatOf(SemanticType::FLOAT_DOUBLE);
        {   // minimum: mi (less) selects the first
            const char* const texts[] = { "ldr s0, [x28, #0x300]", "ldr s1, [x28, #0x310]",
                                          "fcmp s0, s1", "fcsel s2, s0, s1, mi",
                                          "str s2, [x28, #0x320]" };
            checkMinMax(ia32, SemanticOperation::OP_FLOAT_MINIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_SECOND, single, texts);
        }
        {   // maximum: gt (greater) selects the first
            const char* const texts[] = { "ldr d0, [x28, #0x300]", "ldr d1, [x28, #0x310]",
                                          "fcmp d0, d1", "fcsel d2, d0, d1, gt",
                                          "str d2, [x28, #0x320]" };
            checkMinMax(ia32, SemanticOperation::OP_FLOAT_MAXIMUM,
                        SemanticOperation::BEHAVIOR_MINMAX_SECOND, dbl, texts);
        }
    }

    // The classification: the integer image is loaded into x9, the fields into x10 (exponent),
    // x11 (fraction) and x12 (sign); the mask is selected by the sign (csel of w14 and w15)
    // and the NaN mask is 0x100 + 0x100 * quiet bit. Word indices in the comments
    void testClassify()
    {
        {   // 32 bit source, 32 bit result. The branches are the absolute addresses of the words
            const char* const texts[] = {
                "ldr w9, [x28, #0x300]",
                "ubfx w10, w9, #23, #8",          // 1
                "ubfx w11, w9, #0, #23",
                "ubfx w12, w9, #31, #1",
                "cmp w10, #0xff",
                "b.ne 0x30",                      // 4: finite (index 12)
                "cbnz w11, 0x74",                 // 5: NaN (index 29)
                "movz w14, #0x1",
                "movz w15, #0x80",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",         // 9
                "b 0x80",                         // 10: done (index 32)
                "cbnz w10, 0x60",                 // 11: finite, normal (index 24)
                "cbnz w11, 0x4c",                 // 12: subnormal (index 19)
                "movz w14, #0x8",
                "movz w15, #0x10",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "movz w14, #0x4",                 // 19: subnormal
                "movz w15, #0x20",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "movz w14, #0x2",                 // 24: normal
                "movz w15, #0x40",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "ubfx w13, w11, #22, #1",         // 29: NaN, the quiet bit
                "lsl w13, w13, #8",
                "add w13, w13, #0x100",
                "str w13, [x28, #0x310]"          // 32: done
            };
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(32));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                                             SemanticType::integer(32), t1, t0));
            checkBlock(block, texts);
        }
        {   // 64 bit source, 64 bit result: the same words with x registers, the quiet bit is
            // bit 51, and the result is stored as 64 bits
            const char* const texts[] = {
                "ldr x9, [x28, #0x300]",
                "ubfx x10, x9, #52, #11",
                "ubfx x11, x9, #0, #52",
                "ubfx x12, x9, #63, #1",
                "cmp x10, #0x7ff",
                "b.ne 0x30",
                "cbnz x11, 0x74",
                "movz w14, #0x1",
                "movz w15, #0x80",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "cbnz x10, 0x60",
                "cbnz x11, 0x4c",
                "movz w14, #0x8",
                "movz w15, #0x10",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "movz w14, #0x4",
                "movz w15, #0x20",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "movz w14, #0x2",
                "movz w15, #0x40",
                "cmp w12, #0",
                "csel w13, w14, w15, ne",
                "b 0x80",
                "ubfx x13, x11, #51, #1",
                "lsl w13, w13, #8",
                "add w13, w13, #0x100",
                "str x13, [x28, #0x310]"
            };
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_DOUBLE));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(64));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                                             SemanticType::integer(64), t1, t0));
            checkBlock(block, texts);
        }
    }

    // The truth tables: the interpreter's minimum and maximum (SemanticFloat) with the
    // environment of the guest, and its classification, against the rows written from the
    // RISC-V and ARM rules above
    void testTruthTables()
    {
        const SemanticFloat::Environment riscv = environmentOf(true);
        const SemanticFloat::Environment arm = environmentOf(false);
        const uint riscvRows = sizeof(RISCV_ROWS) / sizeof(RISCV_ROWS[0]);
        for (uint i = 0; i < riscvRows; i++)
        {
            const MinMaxRow& row = RISCV_ROWS[i];
            uint32 flags = 0;
            const SemanticFloat::Bits result = SemanticFloat::minimumMaximum(
                    SemanticType::FLOAT_SINGLE, riscv, row.m_isMaximum,
                    SemanticOperation::BEHAVIOR_MINMAX_NUMBER,
                    SemanticFloat::Bits(row.m_a), SemanticFloat::Bits(row.m_b), flags);
            TESTS_ASSERT((uint32)result.m_low == row.m_expected);
            m_truthChecks++;
        }
        const uint armRows = sizeof(ARM_ROWS) / sizeof(ARM_ROWS[0]);
        for (uint i = 0; i < armRows; i++)
        {
            const MinMaxRow& row = ARM_ROWS[i];
            uint32 flags = 0;
            const SemanticFloat::Bits result = SemanticFloat::minimumMaximum(
                    SemanticType::FLOAT_SINGLE, arm, row.m_isMaximum,
                    SemanticOperation::BEHAVIOR_MINMAX_NUMBER,
                    SemanticFloat::Bits(row.m_a), SemanticFloat::Bits(row.m_b), flags);
            TESTS_ASSERT((uint32)result.m_low == row.m_expected);
            m_truthChecks++;
        }
        const uint singleRows = sizeof(CLASS_SINGLE_ROWS) / sizeof(CLASS_SINGLE_ROWS[0]);
        for (uint i = 0; i < singleRows; i++)
        {
            TESTS_ASSERT(SemanticFloat::classify(SemanticType::FLOAT_SINGLE,
                    SemanticFloat::Bits(CLASS_SINGLE_ROWS[i].m_value)) == CLASS_SINGLE_ROWS[i].m_bits);
            m_truthChecks++;
        }
        const uint doubleRows = sizeof(CLASS_DOUBLE_ROWS) / sizeof(CLASS_DOUBLE_ROWS[0]);
        for (uint i = 0; i < doubleRows; i++)
        {
            TESTS_ASSERT(SemanticFloat::classify(SemanticType::FLOAT_DOUBLE,
                    SemanticFloat::Bits(CLASS_DOUBLE_ROWS[i].m_value)) == CLASS_DOUBLE_ROWS[i].m_bits);
            m_truthChecks++;
        }
    }

    // The refusals: the types of the predicate, the guests whose NaN rule is not the
    // propagating or the number rule, the widths and the source float formats
    void testRefusals()
    {
        {   // a half precision minimum (not a lowered type)
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticType type = floatOf(SemanticType::FLOAT_HALF);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MINIMUM, type, t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) <
                         message.length());
        }
        {   // a classification of an integer of 16 bits (not a lowered result)
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_DOUBLE));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(16));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                                             SemanticType::integer(16), t1, t0));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) <
                         message.length());
        }
        {   // a classification of a half precision source (the predicate sees the result)
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_HALF));
            const SemanticOperand t1 = block.newTemporary(SemanticType::integer(64));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                                             SemanticType::integer(64), t1, t0));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the class of a float of this format is not implemented")) <
                         message.length());
        }
        {   // the propagating minimum of the IA-32 guest (its NaN rule is the second operand)
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            const SemanticType type = floatOf(SemanticType::FLOAT_SINGLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MINIMUM, type, t2, t0, t1);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MINMAX_PROPAGATE_NAN);
            block.append(instruction);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the NaN rule of this guest")) < message.length());
        }
        {   // the number maximum of the IA-32 guest
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            const SemanticType type = floatOf(SemanticType::FLOAT_DOUBLE);
            const SemanticOperand t0 = block.newTemporary(type);
            const SemanticOperand t1 = block.newTemporary(type);
            const SemanticOperand t2 = block.newTemporary(type);
            SemanticInstruction instruction(SemanticOperation::OP_FLOAT_MAXIMUM, type, t2, t0, t1);
            instruction.setBehavior(SemanticOperation::BEHAVIOR_MINMAX_NUMBER);
            block.append(instruction);
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the NaN rule of this guest")) < message.length());
        }
        {   // a destination of another width than the operation
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t1 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t2 = block.newTemporary(floatOf(SemanticType::FLOAT_DOUBLE));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MAXIMUM,
                                             floatOf(SemanticType::FLOAT_SINGLE), t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the destination is not of the width")) <
                         message.length());
        }
        {   // a source of another width than the operation
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const SemanticOperand t0 = block.newTemporary(floatOf(SemanticType::FLOAT_DOUBLE));
            const SemanticOperand t1 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            const SemanticOperand t2 = block.newTemporary(floatOf(SemanticType::FLOAT_SINGLE));
            block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_MINIMUM,
                                             floatOf(SemanticType::FLOAT_SINGLE), t2, t0, t1));
            bool thrown = false;
            const cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("a source is not of the width")) < message.length());
        }
    }

    // The scan ran on every word of the blocks above, and it is not vacuous
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords == 143);
        TESTS_ASSERT(m_seenRegisters > 0);
        TESTS_ASSERT(m_truthChecks == 17 + 7 + 11 + 11);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("fminnm s2, s0, s1", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 0);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("fmin d8, d0, d1", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 1);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("cset w11, vs", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 1);
        TESTS_ASSERT(disallowed == 0);
    }

    TestObjectTestA64LoweringFloatRules() : m_scannedWords(0), m_seenRegisters(0), m_truthChecks(0) {}

    virtual void test()
    {
        testCoverage();
        testMinMaxArm();
        testMinMaxRiscv();
        testMinMaxSecond();
        testClassify();
        testTruthTables();
        testRefusals();
        testRegisterScan();
        printf("A64 lowering float rules tests passed (%u words scanned, %u truth checks)\n",
               (unsigned)m_scannedWords, (unsigned)m_truthChecks);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, the register tokens seen, the truth checks
    uint m_scannedWords;
    uint m_seenRegisters;
    uint m_truthChecks;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringFloatRules g_globalTestA64LoweringFloatRules;
