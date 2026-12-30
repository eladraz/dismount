#include "dismount/dismount.h"
/*
 * IA32SemanticTableVex.cpp
 *
 * The semantics of the VEX encoded fused multiply-add (FMA3, the map 0F 38 of
 * opcodeTableVex.cpp): vfmadd, vfmsub, vfnmadd and vfnmsub in the orders 132,
 * 213 and 231, in single and double precision, packed (xmm) and scalar.
 *
 * The operands are 0 = the destination (also the first source), 1 = the
 * VEX.vvvv source and 2 = the r/m source. A fused multiply-add of an order is
 * d = a * b + c with one rounding (OP_FLOAT_MULTIPLY_ADD), where
 *   order 132: a = dest, b = rm,  c = vvvv    (dest = dest * rm + vvvv)
 *   order 213: a = vvvv, b = dest, c = rm     (dest = vvvv * dest + rm)
 *   order 231: a = vvvv, b = rm,   c = dest   (dest = vvvv * rm + dest)
 * and the negated forms negate a (fnmadd: -(a * b) + c), c (fmsub: a * b - c)
 * or both (fnmsub: -(a * b) - c). A negation is a sign flip, so it is exact.
 *
 * The scalar forms write the low element and keep the upper elements of the
 * destination (VEX.LIG). The packed forms are one OP_FLOAT_MULTIPLY_ADD per
 * element, the IR has no vector fused operation. The rounding is the MXCSR
 * one, and the exception flags are set as the other float arithmetic.
 *
 * A 256 bit packed form (VEX.L = 1) is not modelled: the state has no ymm
 * upper halves. It is lifted to OP_UNDEFINED, a refusal by the lowerings
 * (the lifter does not know the length of the state it is written to).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/OpcodeClassification.h"
#include "dismount/proc/ia32/opcodeTable.h"
#include "dismount/proc/ia32/IA32Opcode.h"
#include "dismount/proc/ia32/IA32OperandDecoder.h"
#include "dismount/proc/ia32/IA32Semantics.h"

using namespace ia32dis;

typedef SemanticOperation Op;
typedef OpcodeClassification Cl;
typedef IA32LiftContext Context;
typedef SemanticType Type;

namespace {

// The operand indexes of the multiplicand a, the multiplicand b and the
// addend c, for the order 132, 213 or 231 (see the header)
template <uint ORDER> struct FusedOperands;
template <> struct FusedOperands<132> { static const uint A = 0, B = 2, C = 1; };
template <> struct FusedOperands<213> { static const uint A = 1, B = 0, C = 2; };
template <> struct FusedOperands<231> { static const uint A = 1, B = 2, C = 0; };

// The integer of 'bits' bits
SemanticType integerType(uint bits)
{
    return SemanticType::integer(bits);
}

// A vector of integers of 'elementBits' filling 128 bits
SemanticType integerVector(uint elementBits)
{
    return SemanticType(SemanticType::KIND_INTEGER, elementBits, 128 / elementBits);
}

// A float of 32 (single) or 64 (double) bits
SemanticType floatScalar(uint bits)
{
    return SemanticType::floating((bits == 32) ? SemanticType::FLOAT_SINGLE :
                                                 SemanticType::FLOAT_DOUBLE);
}

// A vector of floats of 'elementBits' filling 128 bits
SemanticType floatVector(uint elementBits)
{
    return SemanticType(SemanticType::KIND_FLOAT, elementBits, 128 / elementBits,
                        (elementBits == 32) ? SemanticType::FLOAT_SINGLE :
                                              SemanticType::FLOAT_DOUBLE);
}

// Return 'value' as a value of 'type' (the same size, the same bits)
SemanticOperand cast(Context& c, const SemanticOperand& value,
                     const SemanticType& type)
{
    if (value.getType() == type)
        return value;
    CHECK(value.getType().getTotalBits() == type.getTotalBits());
    return c.emit(Op::OP_BITCAST, type, value);
}

// Return the low 'bits' bits of operand 'index' (a register, or a memory
// operand of 'bits' bits) as a float of that size
SemanticOperand readScalarFloat(Context& c, uint index, uint bits)
{
    SemanticOperand value = c.read(index);
    if (value.getType().getTotalBits() != bits)
        value = c.emit((value.getType().getTotalBits() > bits) ? Op::OP_TRUNCATE :
                       Op::OP_ZERO_EXTEND, integerType(bits), value);
    return cast(c, value, floatScalar(bits));
}

// Return the element 'lane' of the float vector 'vector' as a float
SemanticOperand laneOf(Context& c, const SemanticOperand& vector, uint lane,
                       uint bits)
{
    SemanticOperand integer = c.emit(Op::OP_EXTRACT, integerType(bits),
                                     cast(c, vector, integerVector(bits)),
                                     c.getImmediate(lane, integerType(32)));
    return cast(c, integer, floatScalar(bits));
}

// Return the negation of the scalar float 'value' when 'negate' is set. x86 does
// not negate a NaN operand: the sign of a NaN is kept, so the sign flip is
// selected away for a NaN (an unordered compare, no exception flag)
SemanticOperand maybeNegate(Context& c, bool negate, const SemanticOperand& value)
{
    if (!negate)
        return value;
    const SemanticType type = value.getType();
    const SemanticType integer = integerType(type.getTotalBits());
    SemanticOperand negated = c.emit(Op::OP_FLOAT_NEGATE, type, value);
    SemanticOperand isNan = c.newTemporary(SemanticType::mask(type.getLanes()));
    SemanticInstruction compare(Op::OP_COMPARE, type, isNan, value, value);
    compare.setCondition(Op::COND_FLOAT_UNORDERED);
    c.emit(compare);
    SemanticOperand selected = c.emit(Op::OP_SELECT, integer, isNan,
                                      cast(c, value, integer),
                                      cast(c, negated, integer));
    return cast(c, selected, type);
}

// d = a * b + c with one rounding: the rounding of MXCSR and its exception flags
SemanticOperand emitFused(Context& c, const SemanticType& type,
                          const SemanticOperand& a, const SemanticOperand& b,
                          const SemanticOperand& addend)
{
    SemanticOperand result = c.newTemporary(type);
    SemanticInstruction instruction(Op::OP_FLOAT_MULTIPLY_ADD, type, result,
                                    a, b, addend);
    instruction.setRoundingMode(Op::ROUND_DYNAMIC);
    instruction.setAttributes(SemanticInstruction::ATTRIBUTE_FLOAT_EXCEPTIONS);
    c.emit(instruction);
    return result;
}

// The scalar form: the low element of the destination, the others are kept
template <uint ORDER, bool NEGATE_PRODUCT, bool NEGATE_ADDEND, uint BITS>
void liftFusedScalar(Context& c)
{
    typedef FusedOperands<ORDER> Index;
    const SemanticType type = floatScalar(BITS);
    SemanticOperand a = maybeNegate(c, NEGATE_PRODUCT,
                                    readScalarFloat(c, Index::A, BITS));
    SemanticOperand b = readScalarFloat(c, Index::B, BITS);
    SemanticOperand addend = maybeNegate(c, NEGATE_ADDEND,
                                         readScalarFloat(c, Index::C, BITS));
    SemanticOperand result = emitFused(c, type, a, b, addend);
    SemanticOperand merged = c.emit(Op::OP_INSERT, integerType(128), c.read(0),
                                    cast(c, result, integerType(BITS)),
                                    c.getImmediate(0, integerType(32)));
    c.write(0, merged);
}

// The packed form: one fused operation per element. A 256 bit form has no
// state to write (see the header): it is an undefined instruction
template <uint ORDER, bool NEGATE_PRODUCT, bool NEGATE_ADDEND, uint BITS>
void liftFusedPacked(Context& c)
{
    if (c.getInstruction().getVex().m_isLong)
    {
        c.emit(SemanticInstruction(Op::OP_UNDEFINED, SemanticType(),
                                   SemanticOperand()));
        return;
    }
    typedef FusedOperands<ORDER> Index;
    const SemanticType vector = floatVector(BITS);
    const SemanticType scalar = floatScalar(BITS);
    // The memory operands are not aligned by the VEX encoding
    SemanticOperand a = cast(c, c.read(Index::A), vector);
    SemanticOperand b = cast(c, c.read(Index::B), vector);
    SemanticOperand addend = cast(c, c.read(Index::C), vector);
    SemanticOperand result = c.getImmediate(0, integerVector(BITS));
    for (uint lane = 0; lane < 128 / BITS; lane++)
    {
        SemanticOperand element = emitFused(c, scalar,
                    maybeNegate(c, NEGATE_PRODUCT, laneOf(c, a, lane, BITS)),
                    laneOf(c, b, lane, BITS),
                    maybeNegate(c, NEGATE_ADDEND, laneOf(c, addend, lane, BITS)));
        result = c.emit(Op::OP_INSERT, integerVector(BITS), result,
                        cast(c, element, integerType(BITS)),
                        c.getImmediate(lane, integerType(32)));
    }
    c.write(0, cast(c, result, integerType(128)));
}

// The classification of the entries: the category and the units, as the
// packed and the scalar float instructions
const uint8 CAT_FLOAT       = Cl::CATEGORY_FLOAT;
const uint8 CAT_VFLOAT      = Cl::CATEGORY_VECTOR_FLOAT;
const uint32 U_VFLOAT       = Cl::UNIT_VECTOR_FLOAT;
const uint32 U_FADD_MUL     = Cl::UNIT_FLOAT_ADD | Cl::UNIT_FLOAT_MULTIPLY;
const uint32 U_LOAD         = Cl::UNIT_LOAD;
const uint32 P_READ         = Cl::PROPERTY_READS_MEMORY;
const uint32 P_FAULT        = Cl::PROPERTY_MAY_FAULT;

// The data of an entry (see IA32SemanticTableSimd.cpp)
#define DATA_SINGLE         Type::KIND_FLOAT, Type::FLOAT_SINGLE, 32, 0
#define DATA_DOUBLE         Type::KIND_FLOAT, Type::FLOAT_DOUBLE, 64, 0
#define DATA_SCALAR_SINGLE  Type::KIND_FLOAT, Type::FLOAT_SINGLE, 32, 1
#define DATA_SCALAR_DOUBLE  Type::KIND_FLOAT, Type::FLOAT_DOUBLE, 64, 1

// A fused multiply-add: the packed forms fill the vector, the scalar forms
// are the low element
#define FUSED(name, lift, category, data) \
    { IA32SemanticEntry::ANY_OPERANDS_COUNT, \
      { name, NULL, 0, category, \
        ((category == CAT_VFLOAT) ? U_VFLOAT : 0) | U_FADD_MUL | U_LOAD, \
        P_READ | P_FAULT, 0, 0, 0 }, \
      lift, data }

} // namespace

namespace ia32dis {

const IA32SemanticEntry gIa32VexSemanticTable[] = {
    FUSED("vfmadd132ps", (liftFusedPacked<132, false, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmadd132pd", (liftFusedPacked<132, false, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmadd132ss", (liftFusedScalar<132, false, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmadd132sd", (liftFusedScalar<132, false, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfmadd213ps", (liftFusedPacked<213, false, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmadd213pd", (liftFusedPacked<213, false, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmadd213ss", (liftFusedScalar<213, false, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmadd213sd", (liftFusedScalar<213, false, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfmadd231ps", (liftFusedPacked<231, false, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmadd231pd", (liftFusedPacked<231, false, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmadd231ss", (liftFusedScalar<231, false, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmadd231sd", (liftFusedScalar<231, false, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),

    FUSED("vfmsub132ps", (liftFusedPacked<132, false, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmsub132pd", (liftFusedPacked<132, false, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmsub132ss", (liftFusedScalar<132, false, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmsub132sd", (liftFusedScalar<132, false, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfmsub213ps", (liftFusedPacked<213, false, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmsub213pd", (liftFusedPacked<213, false, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmsub213ss", (liftFusedScalar<213, false, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmsub213sd", (liftFusedScalar<213, false, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfmsub231ps", (liftFusedPacked<231, false, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfmsub231pd", (liftFusedPacked<231, false, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfmsub231ss", (liftFusedScalar<231, false, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfmsub231sd", (liftFusedScalar<231, false, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),

    FUSED("vfnmadd132ps", (liftFusedPacked<132, true, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmadd132pd", (liftFusedPacked<132, true, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmadd132ss", (liftFusedScalar<132, true, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmadd132sd", (liftFusedScalar<132, true, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfnmadd213ps", (liftFusedPacked<213, true, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmadd213pd", (liftFusedPacked<213, true, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmadd213ss", (liftFusedScalar<213, true, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmadd213sd", (liftFusedScalar<213, true, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfnmadd231ps", (liftFusedPacked<231, true, false, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmadd231pd", (liftFusedPacked<231, true, false, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmadd231ss", (liftFusedScalar<231, true, false, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmadd231sd", (liftFusedScalar<231, true, false, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),

    FUSED("vfnmsub132ps", (liftFusedPacked<132, true, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmsub132pd", (liftFusedPacked<132, true, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmsub132ss", (liftFusedScalar<132, true, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmsub132sd", (liftFusedScalar<132, true, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfnmsub213ps", (liftFusedPacked<213, true, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmsub213pd", (liftFusedPacked<213, true, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmsub213ss", (liftFusedScalar<213, true, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmsub213sd", (liftFusedScalar<213, true, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),
    FUSED("vfnmsub231ps", (liftFusedPacked<231, true, true, 32>), CAT_VFLOAT, DATA_SINGLE),
    FUSED("vfnmsub231pd", (liftFusedPacked<231, true, true, 64>), CAT_VFLOAT, DATA_DOUBLE),
    FUSED("vfnmsub231ss", (liftFusedScalar<231, true, true, 32>), CAT_FLOAT, DATA_SCALAR_SINGLE),
    FUSED("vfnmsub231sd", (liftFusedScalar<231, true, true, 64>), CAT_FLOAT, DATA_SCALAR_DOUBLE),

    // End marker
    { 0, { NULL, NULL, 0, 0, 0, 0, 0, 0, 0 }, NULL, 0, 0, 0, 0 }
};

} // namespace ia32dis
