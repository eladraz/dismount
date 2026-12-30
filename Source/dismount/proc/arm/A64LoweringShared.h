/*
 * A64LoweringShared.h
 *
 * The private part shared by the files of the A64 lowering groups that are
 * split across several files (A64LoweringVectorLanes.cpp, A64LoweringShift.cpp,
 * A64LoweringConvertNearest.cpp, A64LoweringConvertInteger.cpp,
 * A64LoweringAtomicLoops.cpp, A64LoweringSaturate.cpp and their parents). Not
 * installed. The sign extension of the ALU group and the one of the integer
 * group differ (a boolean is extended from bit 0 by the ALU only), so they are
 * in separate namespaces.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_PROC_ARM_A64LOWERINGSHARED_H
#define __TBA_DISMOUNT_PROC_ARM_A64LOWERINGSHARED_H

#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64lowering {

// The register width of an integer of 'bits' bits
inline a64::Width registerWidth(uint bits)
{
    return (bits == 64) ? a64::Width::X : a64::Width::W;
}

uint floatVectorBits(const SemanticType& type, bool allow64 = false);

uint integerVectorBits(const SemanticType& type);

uint laneBitsOf(SemanticOperation::Operation operation, const SemanticType& type);

bool isConvertDestination(const SemanticType& type);

a64::VecArr arrangementOf(uint bits, uint total);

uint64 scaleBits(uint bits, uint count);

bool isFloatCondition(SemanticOperation::Condition condition);

void loadLaneBits(a64::A64Emitter& e, uint v, uint lanes, uint bits);

void emitLaneCompare(a64::A64Emitter& e, SemanticOperation::Condition condition,
                     a64::VecArr arr);

void packLanes(a64::A64Emitter& e, a64::VecArr arr, uint lanes, uint bits);

void emitVariableShift(a64::A64Emitter& emitter,
                       SemanticOperation::Operation operation, uint bits);

void emitConstantShift(a64::A64Emitter& emitter,
                       SemanticOperation::Operation operation, uint bits,
                       uint64 amount);

void emitVariableRotate(a64::A64Emitter& emitter, uint bits, bool isLeft);

void emitConstantRotate(a64::A64Emitter& emitter, uint bits, uint64 count,
                        bool isLeft);

void emitMultiplyHigh(a64::A64Emitter& emitter, uint bits, bool isSigned);

a64::FpType fpTypeOf(uint bits);

void emitNearestAwayIntegerToFloat(a64::A64Emitter& e, bool isSigned, uint bits);

void emitNearestAwayNarrowTail(a64::A64Emitter& e);

bool emitCarryChain(a64::A64Emitter& emitter, uint bits, bool isSubtract);

void emitMinMax(a64::A64Emitter& emitter, uint bits, bool isSigned, bool isMaximum);

void emitSaturate(a64::A64Emitter& emitter, uint bits, bool isAdd, bool isSigned);

} // namespace a64lowering

namespace a64lowering {
namespace alu {

void extendSigned(a64::A64Emitter& emitter, uint bits, a64::Reg reg);

} // namespace alu
} // namespace a64lowering

namespace a64lowering {
namespace integer {

void extendSigned(a64::A64Emitter& emitter, uint bits, a64::Reg reg);
void extendSigned64(a64::A64Emitter& emitter, uint bits, a64::Reg reg);

} // namespace integer
// The exclusive loops and the atomic instructions (A64LoweringAtomicLoops.cpp)

// The loop of an exchange: x11 = old value, memory = x10 (retried until the
// store succeeds)
void emitExchangeLoop(a64::A64Emitter& emitter, a64::MemSize size,
                      a64::Order order);

// The loop of a compare-exchange: x12 = old value; the store of x11 happens
// only when the old value equals x10 (compared at the width). A mismatch
// clears the monitor
void emitCompareExchangeLoop(a64::A64Emitter& emitter, a64::MemSize size,
                             a64::Width width, a64::Order order);

// The loop of ADD, SUBTRACT, AND, AND_NOT, OR and XOR: x11 = old <op> x10,
// x12 = old value
void emitAluLoop(a64::A64Emitter& emitter, SemanticOperation::Operation combine,
                 a64::MemSize size, a64::Width width, a64::Order order);

// The loop of the minimum and maximum: x11 = the old value when it is the
// smaller (larger) one, else x10. Narrow signed values are compared sign
// extended (x14, x15), the others at their width
void emitMinMaxLoop(a64::A64Emitter& emitter,
                    SemanticOperation::Operation combine, uint bits,
                    a64::MemSize size, a64::Width width, a64::Order order);

// The single instruction (LSE) of a combine operation, with the operand x10
// prepared: x11 = old value
void emitLseRmw(a64::A64Emitter& emitter, SemanticOperation::Operation combine,
                a64::Width width, a64::MemSize size, a64::Order order);

// The store-exclusive pair of the loops: status = store-exclusive(memory[x16], rt1:rt2)
void emitStoreExclusivePair(a64::A64Emitter& emitter, a64::Order order,
                            a64::Reg status, a64::Reg rt1, a64::Reg rt2);

// The 128 bit compare-exchange, with x10:x11 the expected value (the low and the
// high halves), x12:x13 the replacement and x16 the address. FEAT_LSE: caspal,
// which leaves the old value in x10:x11. Otherwise a load-exclusive pair loop
// (x14:x15 the old value, x9 the store status): a mismatch stores the old pair
// back with stlxp and retries until that store succeeds, because ldaxp alone is
// not single-copy atomic without LSE2. Both forms leave the old value in
// 'low' and 'high'
void emitCompareExchange128(a64::A64Emitter& emitter, bool isLse, a64::Order order,
                            a64::Reg& low, a64::Reg& high);

// The float to integer conversion (A64LoweringConvertInteger.cpp)

// The guest behaviour of a float to integer conversion
enum ConvertFlavour {
    FLAVOUR_INDEFINITE,        // IA-32: out of range and NaN give the indefinite
    FLAVOUR_SATURATE_ZERO,     // ARM: saturation, NaN gives zero
    FLAVOUR_SATURATE_MAXIMUM   // RISC-V: saturation, NaN gives the maximum
};

// The value 2^exponent (or -2^exponent) of a float of 'bits': the biased
// exponent and the zero fraction. The exponent is within the normal range
uint64 powerOfTwoBits(uint bits, int exponent, bool negative);

// The mask of the low 'width' bits
uint64 maskOf(uint width);

// The FRINT of a rounding mode (ROUND_DYNAMIC: the FPCR mode)
a64::FpOp1 frintOf(SemanticOperation::RoundingMode mode);

// The float to integer conversion of v0 (already rounded to an integral value,
// and multiplied by 2^fbits) into x9, for a result of 'width' bits. Clobbers
// x9..x12 and v1 (the bounds of the indefinite form)
void emitIntegerResult(a64::A64Emitter& e, uint bits, uint width, bool isSigned,
                       ConvertFlavour flavour);

} // namespace a64lowering

#endif // __TBA_DISMOUNT_PROC_ARM_A64LOWERINGSHARED_H
