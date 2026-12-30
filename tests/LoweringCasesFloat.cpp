/*
 * LoweringCasesFloat.cpp
 *
 * The synthetic floating point table, see LoweringCasesFloat.h. The table is
 * built in the order of its parts (float, convert, classify, round, fused) and,
 * inside a part, in the order of the entries of each loop of the table. Every
 * entry draws its random samples when it is added, so the generator is drawn in
 * the same order whatever backend runs the table.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmOpcode.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "LoweringCasesFloat.h"

using namespace riscvdis;

namespace floatcases {

namespace {

// The seed of the generator (xorshift64)
const uint64 SEED = 0x9E3779B97F4A7C15ULL;

// The mask of the low 'bits' bits of a value
uint64 maskOf(uint bits)
{
    return (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

// The edge inputs of each width: signed zeros, infinities, NaNs (quiet and
// signaling, both signs, payloads), denormals, the extremes and some ordinary
// values
const uint64 gEdges64[] = {
    0x0000000000000000ULL, 0x8000000000000000ULL, 0x3FF0000000000000ULL,
    0xBFF0000000000000ULL, 0x4000000000000000ULL, 0x4008000000000000ULL,
    0x3FE0000000000000ULL, 0x7FF0000000000000ULL, 0xFFF0000000000000ULL,
    0x7FF8000000000000ULL, 0xFFF8000000000000ULL, 0x7FF0000000000001ULL,
    0xFFF0000000000001ULL, 0x7FF800000000DEADULL, 0x0000000000000001ULL,
    0x8000000000000001ULL, 0x000FFFFFFFFFFFFFULL, 0x0010000000000000ULL,
    0x7FEFFFFFFFFFFFFFULL, 0x3FF0000000000001ULL, 0x7FE0000000000000ULL,
    0x0008000000000000ULL, 0x3CB0000000000000ULL, 0x4330000000000000ULL };
const uint64 gEdges32[] = {
    0x00000000ULL, 0x80000000ULL, 0x3F800000ULL, 0xBF800000ULL,
    0x40000000ULL, 0x40400000ULL, 0x3F000000ULL, 0x7F800000ULL,
    0xFF800000ULL, 0x7FC00000ULL, 0xFFC00000ULL, 0x7F800001ULL,
    0xFF800001ULL, 0x7FC0DEADULL, 0x00000001ULL, 0x80000001ULL,
    0x007FFFFFULL, 0x00800000ULL, 0x7F7FFFFFULL, 0x3F800001ULL,
    0x7E800000ULL, 0x00400000ULL, 0x34000000ULL, 0x4B000000ULL };

// The inputs of the round to an integral value: the halfway cases of every
// mode (x.5 and the largest value below one half, both signs), the values
// around 2^(p-1) where the fraction runs out, and some ordinary values. The
// infinities, the NaNs and the denormals are bit patterns (gRoundBits64/32)
const double gRoundDoubles[] = {
    0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 3.5, -3.5, 4.5, -4.5, 0.25,
    -0.75, 0.49999999999999994, -0.49999999999999994, 0.7, -0.7, 2.7, -2.7,
    1.0, -1.0, 4503599627370495.5, -4503599627370495.5, 4503599627370496.0,
    -4503599627370496.0, 9007199254740992.0, -9007199254740992.0,
    9223372036854775808.0, -9223372036854775808.0, 1e300, -1e300,
    1e-10, -1e-10, 2.2250738585072014e-308 };
const uint64 gRoundBits64[] = {
    0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 0x7FF8000000000000ULL,
    0xFFF8000000000000ULL, 0x7FF0000000000001ULL, 0x0000000000000001ULL,
    0x8000000000000001ULL, 0x0010000000000000ULL };
const float gRoundSingles[] = {
    0.0f, -0.0f, 0.5f, -0.5f, 1.5f, -1.5f, 2.5f, -2.5f, 0.49999997f,
    -0.49999997f, 0.7f, -2.7f, 1.0f, -1.0f, 8388607.5f, -8388607.5f,
    8388608.0f, -8388608.0f, 16777216.0f, -16777216.0f, 3.4028235e38f,
    -3.4028235e38f, 1e-10f, -1e-10f };
const uint64 gRoundBits32[] = {
    0x7F800000ULL, 0xFF800000ULL, 0x7FC00000ULL, 0xFFC00000ULL,
    0x7F800001ULL, 0x00000001ULL, 0x80000001ULL, 0x00800000ULL };

// The integers of the integer conversions: the rounding ties of 32 and 64
// bits (round to nearest even at 24, 53 and 64 significant bits), the signs,
// the extremes of each width and the ordinary values
const uint64 gIntegerEdges[] = {
    0x0000000000000000ULL, 0x0000000000000001ULL, 0x0000000000000002ULL,
    0x0000000000000003ULL, 0x000000000000007FULL, 0x0000000000000080ULL,
    0x00000000000000FFULL, 0x0000000000007FFFULL, 0x0000000000008000ULL,
    0x000000000000FFFFULL, 0x000000007FFFFFFFULL, 0x0000000080000000ULL,
    0x00000000FFFFFFFFULL, 0x0000000080000001ULL, 0x0000000001000001ULL,
    0x0000000001000003ULL, 0x0000000000FFFFFFULL, 0x000000007FFFFF80ULL,
    0x0000000100000001ULL, 0xFFFFFFFF80000000ULL, 0x0020000000000001ULL,
    0x0020000000000003ULL, 0x8000000000000000ULL, 0x8000000000000001ULL,
    0x7FFFFFFFFFFFFFFFULL, 0x7FFFFFFFFFFFFFFEULL, 0xFFFFFFFFFFFFFFFFULL,
    0xFFFFFFFFFFFFFFFEULL, 0x8000000000000400ULL, 0x8000000000000C00ULL,
    0x8000000000000800ULL, 0x7FFFFFFFFFFFFC00ULL, 0x7FFFFFFFFFFFF800ULL,
    0x123456789ABCDEF0ULL, 0xFEDCBA9876543211ULL, 0x3FFFFFFFFFFFFF01ULL };

// The float inputs of the float to integer conversions, as doubles: the
// bounds of 32 and 64 bit integers (2^31, 2^32, 2^63, 2^64 and their
// neighbours), the halves, the signs and the extremes
const double gDoubleEdges[] = {
    0.0, -0.0, 0.5, -0.5, 0.9999999999999999, -0.9999999999999999, 1.0, -1.0,
    1.5, -1.5, 2.5, -2.5, 2147483647.0, 2147483647.5, 2147483648.0,
    2147483648.5, -2147483648.0, -2147483648.5, -2147483649.0, 4294967295.0,
    4294967295.5, 4294967296.0, -4294967296.0, 9223372036854774784.0,
    9223372036854775808.0, 9223372036854777856.0, -9223372036854775808.0,
    -9223372036854777856.0, -9223372036854776832.0, 18446744073709549568.0,
    18446744073709551616.0, -18446744073709551616.0, 1e19, -1e19, 1e300,
    -1e300, 1.7976931348623157e308, -1.7976931348623157e308,
    2.2250738585072014e-308, 4.9e-324, -4.9e-324 };

// The float inputs of the f32 conversions: the bounds of the 32 and 64 bit
// integers in single precision, and the same extremes
const float gSingleEdges[] = {
    0.0f, -0.0f, 0.5f, -0.5f, 0.99999994f, 1.0f, -1.0f, 2147483520.0f,
    2147483648.0f, -2147483648.0f, -2147483904.0f, 4294967040.0f,
    4294967296.0f, 9223371487098961920.0f, 9223372036854775808.0f,
    -9223372036854775808.0f, -9223373136366403584.0f, 18446742974197923840.0f,
    18446744073709551616.0f, 1e30f, -1e30f, 3.4028235e38f, -3.4028235e38f,
    1.4e-45f, -1.4e-45f };

// The double inputs of the float to f32 conversions in every rounding mode,
// as bit patterns: the midpoints of two floats (both signs: nearest away
// takes the one farther from zero, nearest even the even one), the overflow
// midpoint 2^128 - 2^103, the subnormal midpoints 2^-150 and 3 * 2^-150, the
// edges of the float range, zeros, infinities and a NaN
const uint64 gNarrowEdges[] = {
    0x3FF0000010000000ULL, 0xBFF0000010000000ULL, 0x3FF0000030000000ULL,
    0x3FF0000008000000ULL, 0x4170000010000000ULL, 0xC170000010000000ULL,
    0x4170000030000000ULL, 0x3690000000000000ULL, 0xB690000000000000ULL,
    0x3690000000000001ULL, 0x3690000000000004ULL, 0x36A8000000000000ULL,
    0x36A0000000000000ULL, 0x47EFFFFFF0000000ULL, 0xC7EFFFFFF0000000ULL,
    0x47EFFFFFE0000000ULL, 0x47E0000000000000ULL, 0x3810000000000000ULL,
    0x3FF0000000000000ULL, 0x3FE0000000000000ULL, 0x0000000000000000ULL,
    0x8000000000000000ULL, 0x7FF0000000000000ULL, 0xFFF0000000000000ULL,
    0x7FF8000000000123ULL };

// The bit image of a double, or of a float (as a single) of 'bits'
uint64 patternOf(double value, uint bits)
{
    if (bits == 64)
    {
        union { double d; uint64 u; } image;
        image.d = value;
        return image.u;
    }
    union { float f; uint32 u; } image;
    image.f = (float)value;
    return (uint64)image.u;
}

} // namespace

// The arrays of the entries (the sizes of the parts; the tables of the test
// are the same whichever backend runs them)
const SemanticOperation::Behavior gConvertBehaviors[3] = {
    SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE,
    SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_ZERO,
    SemanticOperation::BEHAVIOR_CONVERT_SATURATE_NAN_MAXIMUM };
const uint CONVERT_BEHAVIORS_COUNT = sizeof(gConvertBehaviors) / sizeof(gConvertBehaviors[0]);

const SemanticOperation::Operation gArithmetic[7] = {
    SemanticOperation::OP_FLOAT_ADD,
    SemanticOperation::OP_FLOAT_SUBTRACT,
    SemanticOperation::OP_FLOAT_MULTIPLY,
    SemanticOperation::OP_FLOAT_DIVIDE,
    SemanticOperation::OP_FLOAT_SQUARE_ROOT,
    SemanticOperation::OP_FLOAT_NEGATE,
    SemanticOperation::OP_FLOAT_ABSOLUTE };
const uint ARITHMETIC_COUNT = sizeof(gArithmetic) / sizeof(gArithmetic[0]);

const SemanticOperation::Condition gFloatConditions[11] = {
    SemanticOperation::COND_FLOAT_ORDERED,
    SemanticOperation::COND_FLOAT_UNORDERED,
    SemanticOperation::COND_FLOAT_EQUAL,
    SemanticOperation::COND_FLOAT_NOT_EQUAL,
    SemanticOperation::COND_FLOAT_LESS,
    SemanticOperation::COND_FLOAT_LESS_EQUAL,
    SemanticOperation::COND_FLOAT_GREATER,
    SemanticOperation::COND_FLOAT_GREATER_EQUAL,
    SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL,
    SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS,
    SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL };
const uint CONDITIONS_COUNT = sizeof(gFloatConditions) / sizeof(gFloatConditions[0]);

const SemanticOperation::RoundingMode gRoundModes[6] = {
    SemanticOperation::ROUND_DYNAMIC,
    SemanticOperation::ROUND_NEAREST_EVEN,
    SemanticOperation::ROUND_NEAREST_AWAY,
    SemanticOperation::ROUND_TOWARD_NEGATIVE,
    SemanticOperation::ROUND_TOWARD_POSITIVE,
    SemanticOperation::ROUND_TOWARD_ZERO };
const uint ROUND_MODES_COUNT = sizeof(gRoundModes) / sizeof(gRoundModes[0]);

// The A64 word of the ucvtf entry: ucvtf d0, x9, #fbits (the integer to double conversion with 53 fraction bits)
// with 53 fraction bits, lifted at ARM64_PC
const uint32 ARM64_UCVTF_WORD = 0x9e432d20;
const uint64 ARM64_PC = 0x1000;

// ----------------------------------------------------------------------
// The blocks
// ----------------------------------------------------------------------

// The float type of a width
SemanticType floatType(uint bits)
{
    return SemanticType::floating((bits == 64) ? SemanticType::FLOAT_DOUBLE :
                                                 SemanticType::FLOAT_SINGLE);
}

// A floating point register of the guest
SemanticOperand floatRegister(uint index, uint bits)
{
    return SemanticOperand::registerOperand(RISCV_REG_F0 + index, floatType(bits));
}

// A floating point constant (1.5, of the width): the bits of the value
SemanticOperand floatConstant(uint bits)
{
    const int64 pattern = (bits == 64) ? (int64)0x3FF8000000000000ULL : 0x3FC00000;
    return SemanticOperand::immediate(pattern, floatType(bits));
}

// An integer register of the guest, of 'bits' (its low bits)
SemanticOperand integerRegister(uint index, uint bits)
{
    return SemanticOperand::registerOperand(RISCV_REG_X0 + index,
                                            SemanticType::integer(bits));
}

// The fixed point count operand (source 1), as the A64 lifter writes it
SemanticOperand fractionOperand(uint fraction)
{
    return SemanticOperand::immediate((int64)fraction, SemanticType::integer(32));
}

// The blocks. Each one reads f1 and f2 (the width of the block) and writes
// f10 (a float) and, for the compares, x10 (the boolean zero extended) and
// f11 (the select of the boolean)
SemanticBlock arithmeticBlock(SemanticOperation::Operation operation,
                              uint bits, uint form)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticType type = floatType(bits);
    const SemanticOperand a = floatRegister(F_IN_A, bits);
    const SemanticOperand b = floatRegister(F_IN_B, bits);
    const SemanticOperand c = floatConstant(bits);
    const SemanticOperand out = floatRegister(F_OUT, bits);
    const bool isBinary = (operation == SemanticOperation::OP_FLOAT_ADD) ||
                          (operation == SemanticOperation::OP_FLOAT_SUBTRACT) ||
                          (operation == SemanticOperation::OP_FLOAT_MULTIPLY) ||
                          (operation == SemanticOperation::OP_FLOAT_DIVIDE);
    if (!isBinary)
    {
        // (the unary forms: a register, a constant, a chain)
        if (form == 0)
            block.append(SemanticInstruction(operation, type, out, a));
        else if (form == 1)
            block.append(SemanticInstruction(operation, type, out, c));
        else
        {
            const SemanticOperand t = block.newTemporary(type);
            block.append(SemanticInstruction(operation, type, t, a));
            block.append(SemanticInstruction(operation, type, out, t));
        }
        return block;
    }
    if (form == 0)
        block.append(SemanticInstruction(operation, type, out, a, b));
    else if (form == 1)
    {
        // a chain through a temporary: the temporary is a slot of the state
        const SemanticOperand t = block.newTemporary(type);
        block.append(SemanticInstruction(operation, type, t, a, b));
        block.append(SemanticInstruction(operation, type, out, t, b));
    } else if (form == 2)
        block.append(SemanticInstruction(operation, type, out, c, b));
    else
        block.append(SemanticInstruction(operation, type, out, a, c));
    return block;
}

// d (x10) = the boolean of the compare, f11 = the select of 'a' or 'b' by it
SemanticBlock compareBlock(SemanticOperation::Condition condition,
                           SemanticOperation::Behavior behavior,
                           uint bits, uint form)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticType type = floatType(bits);
    const SemanticType boolean = SemanticType::integer(1);
    const SemanticType wide = SemanticType::integer(64);
    const SemanticOperand a = floatRegister(F_IN_A, bits);
    const SemanticOperand b = floatRegister(F_IN_B, bits);
    const SemanticOperand flag = block.newTemporary(boolean);
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, type, flag, a,
                                (form == 0) ? b : floatConstant(bits));
    compare.setCondition(condition);
    compare.setBehavior(behavior);
    block.append(compare);
    // x10 = the boolean, zero extended
    const SemanticOperand zero = block.newTemporary(wide);
    block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, wide, zero, flag));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, wide,
                 SemanticOperand::registerOperand(RISCV_REG_X0 + X_RESULT, wide), zero));
    // f11 = flag ? a : b
    block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type,
                 floatRegister(F_SELECT, bits), flag, a, b));
    return block;
}

// f11 = the select of a constant condition
SemanticBlock constantSelectBlock(bool isTrue, uint bits)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticType type = floatType(bits);
    block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type,
                 floatRegister(F_SELECT, bits),
                 SemanticOperand::immediate(isTrue ? 1 : 0, SemanticType::integer(1)),
                 floatRegister(F_IN_A, bits), floatRegister(F_IN_B, bits)));
    return block;
}

// The select of two values of 'type' (not a scalar f32/f64: a half precision
// float here) by a scalar compare of f1 and f2, into f11
SemanticBlock typedSelectBlock(const SemanticType& type)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticOperand flag = block.newTemporary(SemanticType::integer(1));
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, floatType(64), flag,
                                floatRegister(F_IN_A, 64), floatRegister(F_IN_B, 64));
    compare.setCondition(SemanticOperation::COND_FLOAT_LESS);
    block.append(compare);
    block.append(SemanticInstruction(SemanticOperation::OP_SELECT, type,
                 SemanticOperand::registerOperand(RISCV_REG_F0 + F_SELECT, type), flag,
                 SemanticOperand::registerOperand(RISCV_REG_F0 + F_IN_A, type),
                 SemanticOperand::registerOperand(RISCV_REG_F0 + F_IN_B, type)));
    return block;
}

// f10 = the integer of 'sourceBits' in x1, converted to a float of 'bits'
// with 'fraction' fixed point bits (0: none), rounded in 'mode' (dynamic: the
// environment's nearest even)
SemanticBlock integerToFloatBlock(bool isSigned, uint sourceBits, uint bits,
                                  uint fraction, SemanticOperation::RoundingMode mode)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticOperation::Operation operation = isSigned ?
                SemanticOperation::OP_SIGNED_TO_FLOAT :
                SemanticOperation::OP_UNSIGNED_TO_FLOAT;
    SemanticInstruction convert = (fraction == 0) ?
        SemanticInstruction(operation, floatType(bits),
                     floatRegister(F_OUT, bits), integerRegister(X_IN, sourceBits)) :
        SemanticInstruction(operation, floatType(bits),
                     floatRegister(F_OUT, bits), integerRegister(X_IN, sourceBits),
                     fractionOperand(fraction));
    convert.setRoundingMode(mode);
    block.append(convert);
    return block;
}

// x10 = the integer of 'bits' (32 or 64) converted from f1 of 'sourceBits'
// with 'behavior', in 'mode' (toward zero by default). A 32 bit result is zero
// extended. A block of another width is built to be refused by the lowering
SemanticBlock floatToIntegerBlock(bool isSigned, SemanticOperation::Behavior behavior,
                                  uint sourceBits, uint bits, uint fraction,
                                  SemanticOperation::RoundingMode mode)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticType result = SemanticType::integer(bits);
    const SemanticOperand wide = integerRegister(X_RESULT, 64);
    const SemanticOperand target = (bits == 64) ? wide : block.newTemporary(result);
    const SemanticOperation::Operation operation = isSigned ?
                SemanticOperation::OP_FLOAT_TO_SIGNED :
                SemanticOperation::OP_FLOAT_TO_UNSIGNED;
    SemanticInstruction convert = (fraction == 0) ?
        SemanticInstruction(operation, result, target, floatRegister(F_IN_A, sourceBits)) :
        SemanticInstruction(operation, result, target, floatRegister(F_IN_A, sourceBits),
                            fractionOperand(fraction));
    convert.setRoundingMode(mode);
    convert.setBehavior(behavior);
    block.append(convert);
    if (bits == 32)
        block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                     SemanticType::integer(64), wide, target));
    return block;
}

// x10 = the fclass mask of f1 of 'bits' (an integer of 32 bits, zero
// extended to 64 as the RISC-V fclass writes it)
SemanticBlock classifyBlock(uint bits)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticOperand mask = block.newTemporary(SemanticType::integer(32));
    block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CLASSIFY,
                 SemanticType::integer(32), mask, floatRegister(F_IN_A, bits)));
    block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                 SemanticType::integer(64), integerRegister(X_RESULT, 64), mask));
    return block;
}

// f10 = f1 converted from f(sourceBits) to f(bits)
SemanticBlock floatConvertBlock(uint sourceBits, uint bits)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_CONVERT,
                 floatType(bits), floatRegister(F_OUT, bits),
                 floatRegister(F_IN_A, sourceBits)));
    return block;
}

// f10 = f1 rounded to an integral value in 'mode' (OP_FLOAT_ROUND: the frint
// of A64, and the modes of the RISC-V float to integer conversions)
SemanticBlock floatRoundBlock(SemanticOperation::RoundingMode mode, uint bits)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    SemanticInstruction round(SemanticOperation::OP_FLOAT_ROUND,
                 floatType(bits), floatRegister(F_OUT, bits), floatRegister(F_IN_A, bits));
    round.setRoundingMode(mode);
    block.append(round);
    return block;
}

// The fused multiply-add block: d = a * b + c with one rounding, with the
// operands negated as the lifters of AArch64 and RISC-V negate them. Bit 0 of
// 'form' negates a (fnmadd, fnmsub: a = -a) and bit 1 negates c (fmsub,
// fnmsub); the product is a * b (the b operand is never negated)
SemanticBlock fusedBlock(uint form, uint bits, SemanticOperation::RoundingMode rounding)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    const SemanticType type = floatType(bits);
    SemanticOperand a = floatRegister(F_IN_A, bits);
    const SemanticOperand b = floatRegister(F_IN_B, bits);
    SemanticOperand c = floatRegister(F_IN_C, bits);
    const SemanticOperand out = floatRegister(F_OUT, bits);
    if ((form & 1) != 0)
    {
        const SemanticOperand t = block.newTemporary(type);
        block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_NEGATE, type, t, a));
        a = t;
    }
    if ((form & 2) != 0)
    {
        const SemanticOperand t = block.newTemporary(type);
        block.append(SemanticInstruction(SemanticOperation::OP_FLOAT_NEGATE, type, t, c));
        c = t;
    }
    SemanticInstruction fused(SemanticOperation::OP_FLOAT_MULTIPLY_ADD,
                              type, out, a, b, c);
    fused.setRoundingMode(rounding);
    block.append(fused);
    return block;
}

// Decode and lift an A64 word into 'block', with the guest 'architecture'
bool liftArm64Word(uint32 word, const ArchitectureDescriptionPtr& architecture,
                   SemanticBlock& block)
{
    ArmSemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE, architecture);
    ArmOpcodePtr decoded = ArmStreamDisassembler::decode(
            ArmInstructionSet::ARM_A64, word, 4, ARM64_PC, ArmFeatureSet::all());
    if (decoded.getPointer() == NULL)
        return false;
    OpcodePtr opcode((Opcode*)decoded.getPointer(), SMARTPTR_DESTRUCT_NONE);
    if (!lifter.lift(opcode, block))
        return false;
    block.setFallThroughAddress(ProcessorAddress(
                ProcessorAddress::PROCESSOR_64, ARM64_PC + 4));
    return true;
}

// ----------------------------------------------------------------------
// The table
// ----------------------------------------------------------------------

FloatCaseTable::FloatCaseTable() : m_random(SEED)
{
    addFloatPart();
    addConvertPart();
    addClassifyPart();
    addRoundPart();
    addFusedPart();
}

uint64 FloatCaseTable::nextRandom()
{
    m_random ^= m_random << 13;
    m_random ^= m_random >> 7;
    m_random ^= m_random << 17;
    return m_random;
}

// The pairs: every pair of the edge values, then RANDOM_TRIALS pairs of random
// values (a then b). The edge pair (i, j) is edges[i], edges[j]
void FloatCaseTable::addPairSamples(FloatCase& entry, const uint64* edges, uint edgeCount,
                                    uint64 mask)
{
    entry.m_firstSample = m_samples.getSize();
    for (uint t = 0; t < edgeCount * edgeCount; t++)
    {
        FloatSample sample;
        sample.m_values[0] = edges[t / edgeCount] & mask;
        sample.m_values[1] = edges[t % edgeCount] & mask;
        m_samples.append(sample);
    }
    for (uint r = 0; r < RANDOM_TRIALS; r++)
    {
        FloatSample sample;
        sample.m_values[0] = nextRandom() & mask;
        sample.m_values[1] = nextRandom() & mask;
        m_samples.append(sample);
    }
}

// The triples (the fused multiply-add): every triple of the edge values, the
// cancellation triple ((1 + 2^-52) * (1 - 2^-53) + (-1), whose fused product
// differs from the unfused one; its index is the first sample after the edge
// triples), then RANDOM_TRIALS triples of random values
void FloatCaseTable::addTripleSamples(FloatCase& entry, const uint64* edges, uint edgeCount,
                                      uint64 mask)
{
    entry.m_firstSample = m_samples.getSize();
    for (uint t = 0; t < edgeCount * edgeCount * edgeCount; t++)
    {
        FloatSample sample;
        sample.m_values[0] = edges[t / (edgeCount * edgeCount)] & mask;
        sample.m_values[1] = edges[(t / edgeCount) % edgeCount] & mask;
        sample.m_values[2] = edges[t % edgeCount] & mask;
        m_samples.append(sample);
    }
    // The cancellation triple (the values are the bit patterns of the width)
    static const uint64 cancel64[3] = { 0x3FF0000000000001ULL,
                    0x3FEFFFFFFFFFFFFFULL, 0xBFF0000000000000ULL };
    static const uint64 cancel32[3] = { 0x3F800001ULL, 0x3F7FFFFFULL,
                    0xBF800000ULL };
    const uint64* cancel = (entry.m_bits == 64) ? cancel64 : cancel32;
    FloatSample triple;
    triple.m_values[0] = cancel[0];
    triple.m_values[1] = cancel[1];
    triple.m_values[2] = cancel[2];
    entry.m_cancelSample = m_samples.getSize() - entry.m_firstSample;
    m_samples.append(triple);
    for (uint r = 0; r < RANDOM_TRIALS; r++)
    {
        FloatSample sample;
        sample.m_values[0] = nextRandom() & mask;
        sample.m_values[1] = nextRandom() & mask;
        sample.m_values[2] = nextRandom() & mask;
        m_samples.append(sample);
    }
}

// The single values of a conversion: the edge values (masked to the input width),
// then RANDOM_TRIALS random values (masked the same way)
void FloatCaseTable::addConvertSamples(FloatCase& entry, const uint64* edges,
                                       uint edgeCount, uint64 mask)
{
    entry.m_firstSample = m_samples.getSize();
    for (uint trial = 0; trial < edgeCount + RANDOM_TRIALS; trial++)
    {
        FloatSample sample;
        sample.m_values[0] = ((trial < edgeCount) ? edges[trial] : nextRandom()) & mask;
        m_samples.append(sample);
    }
}

// Set the samples of an entry from its scheme (in the order of the part), then add
// it to the table
void FloatCaseTable::addEntry(FloatCase& entry)
{
    entry.m_sampleCount = m_samples.getSize() - entry.m_firstSample;
    m_cases.append(entry);
}

// ----------------------------------------------------------------------
// Part float: the arithmetic, the compares and the selects, of f32 and f64 (and
// the half precision select), each with its pairs of inputs
// ----------------------------------------------------------------------
void FloatCaseTable::addFloatPart()
{
    for (uint w = 0; w < 2; w++)
    {
        const uint bits = (w == 0) ? 32 : 64;
        const uint64* edges = (bits == 64) ? gEdges64 : gEdges32;
        const uint edgeCount = (bits == 64) ?
                (uint)(sizeof(gEdges64) / sizeof(gEdges64[0])) :
                (uint)(sizeof(gEdges32) / sizeof(gEdges32[0]));
        const uint64 mask = maskOf(bits);
        // The arithmetic: four binary operations (four forms), three unary. The
        // negate and the absolute value only flip or clear the sign bit, so they
        // are exact; the results of the arithmetic are NaN by class
        for (uint o = 0; o < ARITHMETIC_COUNT; o++)
        {
            const uint forms = (o < 4) ? 4 : 3;
            const bool isSignOnly = (gArithmetic[o] == SemanticOperation::OP_FLOAT_NEGATE) ||
                                    (gArithmetic[o] == SemanticOperation::OP_FLOAT_ABSOLUTE);
            for (uint form = 0; form < forms; form++)
            {
                FloatCase entry;
                entry.m_part = PART_FLOAT;
                entry.m_kind = KIND_ARITHMETIC;
                entry.m_name = SemanticOperation::getName(gArithmetic[o]);
                entry.m_bits = bits;
                entry.m_form = form;
                entry.m_operation = gArithmetic[o];
                entry.m_inputCount = 2;
                entry.m_outputCount = 1;
                entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
                entry.m_outputs[0].m_bits = bits;
                entry.m_outputs[0].m_exact = isSignOnly;
                addPairSamples(entry, edges, edgeCount, mask);
                addEntry(entry);
            }
        }
        // The compares: every float condition, with a register and a constant
        // second operand; the booleans and the select of the boolean are exact
        for (uint k = 0; k < CONDITIONS_COUNT; k++)
        {
            for (uint form = 0; form < 2; form++)
            {
                FloatCase entry;
                entry.m_part = PART_FLOAT;
                entry.m_kind = KIND_COMPARE;
                entry.m_name = "compare";
                entry.m_bits = bits;
                entry.m_form = form;
                entry.m_condition = gFloatConditions[k];
                entry.m_behavior = SemanticOperation::BEHAVIOR_DEFAULT;
                entry.m_inputCount = 2;
                entry.m_outputCount = 2;
                entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_SELECT;
                entry.m_outputs[0].m_bits = bits;
                entry.m_outputs[0].m_exact = true;
                entry.m_outputs[1].m_guest = RISCV_REG_X0 + X_RESULT;
                entry.m_outputs[1].m_isInteger = true;
                entry.m_outputs[1].m_bits = 64;
                entry.m_outputs[1].m_exact = true;
                addPairSamples(entry, edges, edgeCount, mask);
                addEntry(entry);
            }
        }
        // The compares with a constant condition (ALWAYS and NEVER), then the
        // signaling and the quiet compare
        static const SemanticOperation::Condition always[] = {
            SemanticOperation::COND_ALWAYS, SemanticOperation::COND_NEVER };
        for (uint k = 0; k < 4; k++)
        {
            FloatCase entry;
            entry.m_part = PART_FLOAT;
            entry.m_kind = KIND_COMPARE;
            entry.m_bits = bits;
            entry.m_inputCount = 2;
            entry.m_outputCount = 2;
            entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_SELECT;
            entry.m_outputs[0].m_bits = bits;
            entry.m_outputs[0].m_exact = true;
            entry.m_outputs[1].m_guest = RISCV_REG_X0 + X_RESULT;
            entry.m_outputs[1].m_isInteger = true;
            entry.m_outputs[1].m_bits = 64;
            entry.m_outputs[1].m_exact = true;
            entry.m_behavior = SemanticOperation::BEHAVIOR_DEFAULT;
            if (k < 2)
            {
                entry.m_name = "compare constant";
                entry.m_form = 0;
                entry.m_condition = always[k];
            } else if (k == 2)
            {
                entry.m_name = "compare signaling";
                entry.m_form = 0;
                entry.m_condition = SemanticOperation::COND_FLOAT_EQUAL;
                entry.m_behavior = SemanticOperation::BEHAVIOR_COMPARE_SIGNALING;
            } else
            {
                entry.m_name = "compare quiet";
                entry.m_form = 0;
                entry.m_condition = SemanticOperation::COND_FLOAT_LESS;
                entry.m_behavior = SemanticOperation::BEHAVIOR_COMPARE_QUIET;
            }
            addPairSamples(entry, edges, edgeCount, mask);
            addEntry(entry);
        }
        // The select of a constant condition (true, false)
        for (uint k = 0; k < 2; k++)
        {
            FloatCase entry;
            entry.m_part = PART_FLOAT;
            entry.m_kind = KIND_SELECT_CONSTANT;
            entry.m_name = "select";
            entry.m_bits = bits;
            entry.m_form = k;
            entry.m_inputCount = 2;
            entry.m_outputCount = 1;
            entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_SELECT;
            entry.m_outputs[0].m_bits = bits;
            entry.m_outputs[0].m_exact = true;
            addPairSamples(entry, edges, edgeCount, mask);
            addEntry(entry);
        }
    }
    // The select of a half precision value (the generic bit copy): the 16 bits
    // are selected and the other bits of the slot are kept
    {
        FloatCase entry;
        entry.m_part = PART_FLOAT;
        entry.m_kind = KIND_SELECT_HALF;
        entry.m_name = "select half";
        entry.m_bits = 16;
        entry.m_inputCount = 2;
        entry.m_outputCount = 1;
        entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_SELECT;
        entry.m_outputs[0].m_bits = 16;
        entry.m_outputs[0].m_exact = true;
        addPairSamples(entry, gEdges32, (uint)(sizeof(gEdges32) / sizeof(gEdges32[0])),
                       maskOf(16));
        addEntry(entry);
    }
}

// ----------------------------------------------------------------------
// Part convert: the integer and float conversions (with their behaviors, their
// rounding modes and their fixed point counts), and the ucvtf of A64
// ----------------------------------------------------------------------
void FloatCaseTable::addConvertPart()
{
    static const uint widths[] = { 8, 16, 32, 64 };
    const uint integerCount = sizeof(gIntegerEdges) / sizeof(gIntegerEdges[0]);

    // The float inputs of the conversions to integers: the bounds of each width,
    // then the NaNs, the infinities, the zeros and the denormals of the format
    uint64 floats64[sizeof(gDoubleEdges) / sizeof(gDoubleEdges[0]) +
                    sizeof(gEdges64) / sizeof(gEdges64[0])];
    uint floats64Count = 0;
    for (uint i = 0; i < sizeof(gDoubleEdges) / sizeof(gDoubleEdges[0]); i++)
        floats64[floats64Count++] = patternOf(gDoubleEdges[i], 64);
    for (uint i = 0; i < sizeof(gEdges64) / sizeof(gEdges64[0]); i++)
        floats64[floats64Count++] = gEdges64[i];
    uint64 floats32[sizeof(gSingleEdges) / sizeof(gSingleEdges[0]) +
                    sizeof(gEdges32) / sizeof(gEdges32[0])];
    uint floats32Count = 0;
    for (uint i = 0; i < sizeof(gSingleEdges) / sizeof(gSingleEdges[0]); i++)
        floats32[floats32Count++] = patternOf(gSingleEdges[i], 32);
    for (uint i = 0; i < sizeof(gEdges32) / sizeof(gEdges32[0]); i++)
        floats32[floats32Count++] = gEdges32[i];

    // The integers to the floats: signed and unsigned, every width
    for (uint s = 0; s < 4; s++)
    {
        for (uint sign = 0; sign < 2; sign++)
        {
            for (uint w = 0; w < 2; w++)
            {
                const uint bits = (w == 0) ? 32 : 64;
                FloatCase entry;
                entry.m_part = PART_CONVERT;
                entry.m_kind = KIND_INTEGER_TO_FLOAT;
                entry.m_name = SemanticOperation::getName((sign == 0) ?
                        SemanticOperation::OP_SIGNED_TO_FLOAT :
                        SemanticOperation::OP_UNSIGNED_TO_FLOAT);
                entry.m_bits = bits;
                entry.m_isSigned = (sign == 0);
                entry.m_sourceBits = widths[s];
                entry.m_rounding = SemanticOperation::ROUND_DYNAMIC;
                entry.m_inputInteger = true;
                entry.m_inputBits = widths[s];
                entry.m_inputCount = 1;
                entry.m_outputCount = 1;
                entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
                entry.m_outputs[0].m_bits = bits;
                entry.m_outputs[0].m_exact = true;
                addConvertSamples(entry, gIntegerEdges, integerCount, maskOf(widths[s]));
                addEntry(entry);
            }
        }
    }
    // The floats to the integers, with each behavior
    for (uint f = 0; f < 2; f++)
    {
        const uint sourceBits = (f == 0) ? 32 : 64;
        const uint64* edges = (f == 0) ? floats32 : floats64;
        const uint edgeCount = (f == 0) ? floats32Count : floats64Count;
        for (uint sign = 0; sign < 2; sign++)
        {
            for (uint b = 0; b < CONVERT_BEHAVIORS_COUNT; b++)
            {
                for (uint w = 0; w < 2; w++)
                {
                    const uint bits = (w == 0) ? 32 : 64;
                    FloatCase entry;
                    entry.m_part = PART_CONVERT;
                    entry.m_kind = KIND_FLOAT_TO_INTEGER;
                    entry.m_name = SemanticOperation::getName((sign == 0) ?
                            SemanticOperation::OP_FLOAT_TO_SIGNED :
                            SemanticOperation::OP_FLOAT_TO_UNSIGNED);
                    entry.m_bits = bits;
                    entry.m_isSigned = (sign == 0);
                    entry.m_behavior = gConvertBehaviors[b];
                    entry.m_sourceBits = sourceBits;
                    entry.m_rounding = SemanticOperation::ROUND_TOWARD_ZERO;
                    entry.m_inputBits = sourceBits;
                    entry.m_inputCount = 1;
                    entry.m_outputCount = 1;
                    entry.m_outputs[0].m_guest = RISCV_REG_X0 + X_RESULT;
                    entry.m_outputs[0].m_isInteger = true;
                    entry.m_outputs[0].m_bits = 64;
                    entry.m_outputs[0].m_exact = true;
                    addConvertSamples(entry, edges, edgeCount, maskOf(sourceBits));
                    addEntry(entry);
                }
            }
        }
    }
    // The floats to the integers in the other rounding modes: the value is
    // rounded to an integral value, then truncated (toward zero is the
    // float to integer entry above)
    for (uint f = 0; f < 2; f++)
    {
        const uint sourceBits = (f == 0) ? 32 : 64;
        const uint64* edges = (f == 0) ? floats32 : floats64;
        const uint edgeCount = (f == 0) ? floats32Count : floats64Count;
        for (uint m = 0; m < ROUND_MODES_COUNT; m++)
        {
            if (gRoundModes[m] == SemanticOperation::ROUND_TOWARD_ZERO)
                continue;
            for (uint sign = 0; sign < 2; sign++)
            {
                for (uint b = 0; b < CONVERT_BEHAVIORS_COUNT; b++)
                {
                    for (uint w = 0; w < 2; w++)
                    {
                        const uint bits = (w == 0) ? 32 : 64;
                        FloatCase entry;
                        entry.m_part = PART_CONVERT;
                        entry.m_kind = KIND_FLOAT_TO_INTEGER;
                        entry.m_name = SemanticOperation::getName((sign == 0) ?
                                SemanticOperation::OP_FLOAT_TO_SIGNED :
                                SemanticOperation::OP_FLOAT_TO_UNSIGNED);
                        entry.m_bits = bits;
                        entry.m_isSigned = (sign == 0);
                        entry.m_behavior = gConvertBehaviors[b];
                        entry.m_sourceBits = sourceBits;
                        entry.m_rounding = gRoundModes[m];
                        entry.m_inputBits = sourceBits;
                        entry.m_inputCount = 1;
                        entry.m_outputCount = 1;
                        entry.m_outputs[0].m_guest = RISCV_REG_X0 + X_RESULT;
                        entry.m_outputs[0].m_isInteger = true;
                        entry.m_outputs[0].m_bits = 64;
                        entry.m_outputs[0].m_exact = true;
                        addConvertSamples(entry, edges, edgeCount, maskOf(sourceBits));
                        addEntry(entry);
                    }
                }
            }
        }
    }
    // The float conversions: the NaNs are compared by class (the sign and the
    // payload of the converted NaN are the documented deviation)
    for (uint f = 0; f < 2; f++)
    {
        const uint sourceBits = (f == 0) ? 32 : 64;
        const uint bits = (f == 0) ? 64 : 32;
        FloatCase entry;
        entry.m_part = PART_CONVERT;
        entry.m_kind = KIND_FLOAT_CONVERT;
        entry.m_name = SemanticOperation::getName(SemanticOperation::OP_FLOAT_CONVERT);
        entry.m_bits = bits;
        entry.m_sourceBits = sourceBits;
        entry.m_inputBits = sourceBits;
        entry.m_inputCount = 1;
        entry.m_outputCount = 1;
        entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
        entry.m_outputs[0].m_bits = bits;
        entry.m_outputs[0].m_exact = false;
        addConvertSamples(entry, (f == 0) ? floats32 : floats64,
                          (f == 0) ? floats32Count : floats64Count, maskOf(sourceBits));
        addEntry(entry);
    }
    // The float conversions to f32 in every rounding mode (the RISC-V fcvt.s.d
    // with rne, rtz, rdn, rup and rmm): the midpoints of both signs, the overflow
    // and subnormal midpoints, the specials
    for (uint m = 0; m < ROUND_MODES_COUNT; m++)
    {
        FloatCase entry;
        entry.m_part = PART_CONVERT;
        entry.m_kind = KIND_FLOAT_CONVERT_ROUNDED;
        entry.m_name = "float convert, rounded";
        entry.m_bits = 32;
        entry.m_sourceBits = 64;
        entry.m_rounding = gRoundModes[m];
        entry.m_inputBits = 64;
        entry.m_inputCount = 1;
        entry.m_outputCount = 1;
        entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
        entry.m_outputs[0].m_bits = 32;
        entry.m_outputs[0].m_exact = false;
        addConvertSamples(entry, gNarrowEdges,
                          (uint)(sizeof(gNarrowEdges) / sizeof(gNarrowEdges[0])),
                          maskOf(64));
        addEntry(entry);
    }
    // The integers to the floats in the directed rounding modes (the RISC-V
    // fcvt.{s,d}.{w,wu,l,lu} with rdn, rup, rtz and rmm): each mode, signed and
    // unsigned, every width, f32 and f64
    static const SemanticOperation::RoundingMode intModes[] = {
        SemanticOperation::ROUND_TOWARD_NEGATIVE,
        SemanticOperation::ROUND_TOWARD_POSITIVE,
        SemanticOperation::ROUND_TOWARD_ZERO,
        SemanticOperation::ROUND_NEAREST_EVEN,
        SemanticOperation::ROUND_NEAREST_AWAY };
    for (uint m = 0; m < 5; m++)
    {
        for (uint s = 0; s < 4; s++)
        {
            for (uint sign = 0; sign < 2; sign++)
            {
                for (uint w = 0; w < 2; w++)
                {
                    const uint bits = (w == 0) ? 32 : 64;
                    FloatCase entry;
                    entry.m_part = PART_CONVERT;
                    entry.m_kind = KIND_INTEGER_TO_FLOAT;
                    entry.m_name = "integer to float, rounded";
                    entry.m_bits = bits;
                    entry.m_isSigned = (sign == 0);
                    entry.m_sourceBits = widths[s];
                    entry.m_rounding = intModes[m];
                    entry.m_inputInteger = true;
                    entry.m_inputBits = widths[s];
                    entry.m_inputCount = 1;
                    entry.m_outputCount = 1;
                    entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
                    entry.m_outputs[0].m_bits = bits;
                    entry.m_outputs[0].m_exact = true;
                    addConvertSamples(entry, gIntegerEdges, integerCount,
                                      maskOf(widths[s]));
                    addEntry(entry);
                }
            }
        }
    }
    // The fixed point counts of 1, 32, 53 and 63 bits: the integers to the
    // floats, and the floats to the integers with each behavior
    static const uint fractions[] = { 1, 32, 53, 63 };
    for (uint k = 0; k < 4; k++)
    {
        const uint fraction = fractions[k];
        for (uint s = 0; s < 4; s++)
        {
            for (uint sign = 0; sign < 2; sign++)
            {
                for (uint w = 0; w < 2; w++)
                {
                    const uint bits = (w == 0) ? 32 : 64;
                    FloatCase entry;
                    entry.m_part = PART_CONVERT;
                    entry.m_kind = KIND_INTEGER_TO_FLOAT;
                    entry.m_name = "fixed integer to float";
                    entry.m_bits = bits;
                    entry.m_isSigned = (sign == 0);
                    entry.m_sourceBits = widths[s];
                    entry.m_fraction = fraction;
                    entry.m_rounding = SemanticOperation::ROUND_DYNAMIC;
                    entry.m_inputInteger = true;
                    entry.m_inputBits = widths[s];
                    entry.m_inputCount = 1;
                    entry.m_outputCount = 1;
                    entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
                    entry.m_outputs[0].m_bits = bits;
                    entry.m_outputs[0].m_exact = true;
                    addConvertSamples(entry, gIntegerEdges, integerCount,
                                      maskOf(widths[s]));
                    addEntry(entry);
                }
            }
        }
        for (uint f = 0; f < 2; f++)
        {
            const uint sourceBits = (f == 0) ? 32 : 64;
            const uint64* edges = (f == 0) ? floats32 : floats64;
            const uint edgeCount = (f == 0) ? floats32Count : floats64Count;
            for (uint sign = 0; sign < 2; sign++)
            {
                for (uint b = 0; b < CONVERT_BEHAVIORS_COUNT; b++)
                {
                    for (uint w = 0; w < 2; w++)
                    {
                        const uint bits = (w == 0) ? 32 : 64;
                        FloatCase entry;
                        entry.m_part = PART_CONVERT;
                        entry.m_kind = KIND_FLOAT_TO_INTEGER;
                        entry.m_name = "fixed float to integer";
                        entry.m_bits = bits;
                        entry.m_isSigned = (sign == 0);
                        entry.m_behavior = gConvertBehaviors[b];
                        entry.m_sourceBits = sourceBits;
                        entry.m_fraction = fraction;
                        entry.m_rounding = SemanticOperation::ROUND_TOWARD_ZERO;
                        entry.m_inputBits = sourceBits;
                        entry.m_inputCount = 1;
                        entry.m_outputCount = 1;
                        entry.m_outputs[0].m_guest = RISCV_REG_X0 + X_RESULT;
                        entry.m_outputs[0].m_isInteger = true;
                        entry.m_outputs[0].m_bits = 64;
                        entry.m_outputs[0].m_exact = true;
                        addConvertSamples(entry, edges, edgeCount, maskOf(sourceBits));
                        addEntry(entry);
                    }
                }
            }
        }
    }
    // The A64 word ucvtf d0, x9, #53: the A64 guest, its input is x9 (64 bits)
    {
        FloatCase entry;
        entry.m_part = PART_CONVERT;
        entry.m_kind = KIND_ARM64_UCVTF;
        entry.m_name = "ucvtf";
        entry.m_bits = 64;
        entry.m_inputBits = 64;
        entry.m_inputCount = 1;
        entry.m_outputCount = 1;
        entry.m_outputs[0].m_guest = armdis::ARM64_REG_D0;
        entry.m_outputs[0].m_bits = 64;
        entry.m_outputs[0].m_exact = true;
        addConvertSamples(entry, gIntegerEdges, integerCount, maskOf(64));
        addEntry(entry);
    }
}

// ----------------------------------------------------------------------
// Part classify: the fclass mask of f32 and f64. The edge inputs cover every
// class, and the random inputs add the normals
// ----------------------------------------------------------------------
void FloatCaseTable::addClassifyPart()
{
    for (uint w = 0; w < 2; w++)
    {
        const uint bits = (w == 0) ? 32 : 64;
        FloatCase entry;
        entry.m_part = PART_CLASSIFY;
        entry.m_kind = KIND_CLASSIFY;
        entry.m_name = "classify";
        entry.m_bits = bits;
        entry.m_inputBits = bits;
        entry.m_inputCount = 1;
        entry.m_outputCount = 1;
        entry.m_outputs[0].m_guest = RISCV_REG_X0 + X_RESULT;
        entry.m_outputs[0].m_isInteger = true;
        entry.m_outputs[0].m_bits = 64;
        entry.m_outputs[0].m_exact = true;
        const uint64* edges = (bits == 64) ? gEdges64 : gEdges32;
        const uint edgeCount = (bits == 64) ?
            (uint)(sizeof(gEdges64) / sizeof(gEdges64[0])) :
            (uint)(sizeof(gEdges32) / sizeof(gEdges32[0]));
        addConvertSamples(entry, edges, edgeCount, maskOf(bits));
        addEntry(entry);
    }
}

// ----------------------------------------------------------------------
// Part round: the round to an integral value in every rounding mode. The
// halfway cases are exact; a NaN compares by class
// ----------------------------------------------------------------------
void FloatCaseTable::addRoundPart()
{
    for (uint w = 0; w < 2; w++)
    {
        const uint bits = (w == 0) ? 32 : 64;
        uint64 edges[64];
        uint count = 0;
        if (bits == 64)
        {
            for (uint i = 0; i < sizeof(gRoundDoubles) / sizeof(gRoundDoubles[0]); i++)
                edges[count++] = patternOf(gRoundDoubles[i], 64);
            for (uint i = 0; i < sizeof(gRoundBits64) / sizeof(gRoundBits64[0]); i++)
                edges[count++] = gRoundBits64[i];
        } else
        {
            for (uint i = 0; i < sizeof(gRoundSingles) / sizeof(gRoundSingles[0]); i++)
                edges[count++] = patternOf(gRoundSingles[i], 32);
            for (uint i = 0; i < sizeof(gRoundBits32) / sizeof(gRoundBits32[0]); i++)
                edges[count++] = gRoundBits32[i];
        }
        for (uint m = 0; m < ROUND_MODES_COUNT; m++)
        {
            FloatCase entry;
            entry.m_part = PART_ROUND;
            entry.m_kind = KIND_ROUND;
            entry.m_name = "round";
            entry.m_bits = bits;
            entry.m_rounding = gRoundModes[m];
            entry.m_inputBits = bits;
            entry.m_inputCount = 1;
            entry.m_outputCount = 1;
            entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
            entry.m_outputs[0].m_bits = bits;
            entry.m_outputs[0].m_exact = false;
            addConvertSamples(entry, edges, count, maskOf(bits));
            addEntry(entry);
        }
    }
}

// ----------------------------------------------------------------------
// Part fused: the fused multiply-add in its four forms, every rounding mode: the
// edge triples, the cancellation triple and random inputs
// ----------------------------------------------------------------------
void FloatCaseTable::addFusedPart()
{
    static const SemanticOperation::RoundingMode modes[] = {
        SemanticOperation::ROUND_NEAREST_EVEN,
        SemanticOperation::ROUND_DYNAMIC,
        SemanticOperation::ROUND_TOWARD_NEGATIVE,
        SemanticOperation::ROUND_TOWARD_POSITIVE,
        SemanticOperation::ROUND_TOWARD_ZERO };
    for (uint w = 0; w < 2; w++)
    {
        const uint bits = (w == 0) ? 32 : 64;
        const uint64* edges = (bits == 64) ? gEdges64 : gEdges32;
        const uint edgeCount = (bits == 64) ?
            (uint)(sizeof(gEdges64) / sizeof(gEdges64[0])) :
            (uint)(sizeof(gEdges32) / sizeof(gEdges32[0]));
        for (uint mode = 0; mode < 5; mode++)
        {
            for (uint form = 0; form < 4; form++)
            {
                FloatCase entry;
                entry.m_part = PART_FUSED;
                entry.m_kind = KIND_FUSED;
                entry.m_name = "fused multiply-add";
                entry.m_bits = bits;
                entry.m_form = form;
                entry.m_rounding = modes[mode];
                entry.m_inputBits = bits;
                entry.m_inputCount = 3;
                entry.m_outputCount = 1;
                entry.m_outputs[0].m_guest = RISCV_REG_F0 + F_OUT;
                entry.m_outputs[0].m_bits = bits;
                entry.m_outputs[0].m_exact = true;
                addTripleSamples(entry, edges, edgeCount, maskOf(bits));
                addEntry(entry);
            }
        }
    }
}

// ----------------------------------------------------------------------
// The entries
// ----------------------------------------------------------------------

void FloatCaseTable::buildBlock(const FloatCase& entry, SemanticBlock& block)
{
    switch (entry.m_kind)
    {
    case KIND_ARITHMETIC:
        block = arithmeticBlock(entry.m_operation, entry.m_bits, entry.m_form);
        break;
    case KIND_COMPARE:
        block = compareBlock(entry.m_condition, entry.m_behavior, entry.m_bits,
                             entry.m_form);
        break;
    case KIND_SELECT_CONSTANT:
        block = constantSelectBlock(entry.m_form == 0, entry.m_bits);
        break;
    case KIND_SELECT_HALF:
        block = typedSelectBlock(SemanticType::floating(SemanticType::FLOAT_HALF));
        break;
    case KIND_INTEGER_TO_FLOAT:
        block = integerToFloatBlock(entry.m_isSigned, entry.m_sourceBits, entry.m_bits,
                                    entry.m_fraction, entry.m_rounding);
        break;
    case KIND_FLOAT_TO_INTEGER:
        block = floatToIntegerBlock(entry.m_isSigned, entry.m_behavior, entry.m_sourceBits,
                                    entry.m_bits, entry.m_fraction, entry.m_rounding);
        break;
    case KIND_FLOAT_CONVERT:
        block = floatConvertBlock(entry.m_sourceBits, entry.m_bits);
        break;
    case KIND_FLOAT_CONVERT_ROUNDED:
        {
            SemanticBlock built(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction convert(SemanticOperation::OP_FLOAT_CONVERT,
                        floatType(entry.m_bits), floatRegister(F_OUT, entry.m_bits),
                        floatRegister(F_IN_A, entry.m_sourceBits));
            convert.setRoundingMode(entry.m_rounding);
            built.append(convert);
            block = built;
        }
        break;
    case KIND_CLASSIFY:
        block = classifyBlock(entry.m_bits);
        break;
    case KIND_ROUND:
        block = floatRoundBlock(entry.m_rounding, entry.m_bits);
        break;
    case KIND_FUSED:
        block = fusedBlock(entry.m_form, entry.m_bits, entry.m_rounding);
        break;
    case KIND_ARM64_UCVTF:
        {
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
            const bool ok = liftArm64Word(ARM64_UCVTF_WORD, guestOf(entry), lifted);
            (void)ok;
            block = lifted;
        }
        break;
    }
}

ArchitectureDescriptionPtr FloatCaseTable::guestOf(const FloatCase& entry)
{
    if (entry.m_kind == KIND_ARM64_UCVTF)
        return ArchitectureDescriptionPtr(new Arm64Architecture(128, 128));
    return ArchitectureDescriptionPtr(new RiscvArchitecture(
                RiscvInstructionSet::RISCV_RV64, 128, false));
}

uint FloatCaseTable::getInputs(const FloatCase& entry, const FloatSample& sample,
                               loweringdiff::PreparedInput* inputs)
{
    if (entry.m_kind == KIND_ARM64_UCVTF)
    {
        inputs[0].m_guest = armdis::ARM64_REG_X0 + 9;
        inputs[0].m_value = sample.m_values[0];
        return 1;
    }
    if (entry.m_inputInteger)
    {
        inputs[0].m_guest = RISCV_REG_X0 + X_IN;
        inputs[0].m_value = sample.m_values[0];
        return 1;
    }
    for (uint i = 0; i < entry.m_inputCount; i++)
    {
        const uint registers[3] = { F_IN_A, F_IN_B, F_IN_C };
        inputs[i].m_guest = RISCV_REG_F0 + registers[i];
        inputs[i].m_value = sample.m_values[i];
    }
    return entry.m_inputCount;
}

} // namespace floatcases
