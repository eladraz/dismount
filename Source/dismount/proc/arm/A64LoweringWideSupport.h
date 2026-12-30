#ifndef __TBA_DISMOUNT_PROC_ARM_A64LOWERINGWIDESUPPORT_H
#define __TBA_DISMOUNT_PROC_ARM_A64LOWERINGWIDESUPPORT_H

/*
 * A64LoweringWideSupport.h
 *
 * The shared part of the 128 bit and vector groups of the A64 lowering: the
 * operands of one IR instruction (WideSource), the register roles and the
 * emitter (WideContext), and the slot, constant and lane helpers. The wide
 * group (A64LoweringWide.cpp) and the packed integer group
 * (A64LoweringPacked.cpp) use them; nothing here is installed.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64wide {

// True for an integer or a float (scalar or vector), not scalable: the values of the group
inline bool isValue(const SemanticType& type)
{
    return !type.isScalable() && ((type.getKind() == SemanticType::KIND_INTEGER) ||
                                  (type.getKind() == SemanticType::KIND_FLOAT));
}

// True for a float of 8, 16, 32 or 64 bits whose format is not single or double (the
// memory group's floats): the bits are moved as the integer of their size
inline bool isNarrowFloat(const SemanticType& type)
{
    if (!isValue(type) || (type.getKind() != SemanticType::KIND_FLOAT))
        return false;
    const uint bits = type.getTotalBits();
    if ((bits != 8) && (bits != 16) && (bits != 32) && (bits != 64))
        return false;
    const SemanticType::FloatFormat format = type.isVector() ?
                        type.getElementType().getFloatFormat() : type.getFloatFormat();
    return (format != SemanticType::FLOAT_SINGLE) && (format != SemanticType::FLOAT_DOUBLE);
}

// True for an integer vector of 8, 16, 32 or 64 bit lanes of 64 or 128 bits
inline bool isIntegerLanes(const SemanticType& type, bool allow64)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable())
        return false;
    const uint lane = type.getElementBits();
    const uint bits = type.getTotalBits();
    if ((bits != 64) && (bits != 128))
        return false;
    return (lane == 8) || (lane == 16) || (lane == 32) || (allow64 && (lane == 64));
}

// The register-free helpers: the emitter, the register roles and the operands
// of one IR instruction. The free functions below use only this
struct WideSource {
    SemanticType type;
    uint bits;
    bool isConstant;
    uint64 low;        // the constant, or the low qword of a 128 bit constant
    uint64 high;       // the high qword of a 128 bit constant
    uint offset;       // the slot offset (a value which is not a constant)
};

struct WideContext {
    a64::A64Emitter* emitter;
    a64::Reg state;
    a64::Reg base;
    bool ordered;      // the memory order is not relaxed
    bool useLdapr;     // ORDER_ACQUIRE_PROCESSOR_CONSISTENT with FEAT_LRCPC
    uint destOffset;   // the slot of the result
    SemanticOperation::Condition condition;  // the condition of OP_COMPARE
    uint32 attributes;                       // the attributes of the instruction (saturation)
    SemanticOperation::Behavior behavior;    // the behavior of OP_DOT_PRODUCT
    SemanticOperation::RoundingMode rounding;  // the rounding of the float operations
};

// The bits of a value (the low 'bits' of the constant)
inline uint64 truncateBits(uint64 value, uint bits)
{
    if (bits == 1)
        return value & 1;
    return (bits < 64) ? (value & (((uint64)1 << bits) - 1)) : value;
}

inline a64::Width widthOf(uint bits)
{
    return (bits == 64) ? a64::Width::X : a64::Width::W;
}

inline a64::MemSize sizeOf(uint bits)
{
    switch (bits)
    {
    case 1:
    case 8:  return a64::MemSize::SZ8;
    case 16: return a64::MemSize::SZ16;
    case 32: return a64::MemSize::SZ32;
    case 64: return a64::MemSize::SZ64;
    default: return a64::MemSize::SZ128;
    }
}

// An integer slot access of 'bits' (zero extended): the offset forms, or x17
inline void slotInt(const WideContext& c, a64::MemOp op, uint rt, uint offset, uint bits)
{
    if (c.emitter->ldst(op, sizeOf(bits), false, widthOf(bits), (a64::Reg)rt,
                        c.state, offset))
        return;
    c.emitter->moveImmediate(a64::Width::X, a64::X17, offset);
    c.emitter->ldstReg(op, sizeOf(bits), false, widthOf(bits), (a64::Reg)rt,
                       c.state, a64::X17);
}

// A SIMD and FP slot access of 'bits' (8 to 128)
inline void slotFp(const WideContext& c, a64::MemOp op, uint v, uint offset, uint bits)
{
    if (c.emitter->ldstFp(op, sizeOf(bits), v, c.state, offset))
        return;
    c.emitter->moveImmediate(a64::Width::X, a64::X17, offset);
    c.emitter->ldstFpReg(op, sizeOf(bits), v, c.state, a64::X17);
}

// rt = the low 'bits' of the operand (a slot, or a constant truncated to the width)
inline void loadInt(const WideContext& c, const WideSource& s, uint rt, uint bits)
{
    if (s.isConstant)
        c.emitter->moveImmediate(widthOf(bits), (a64::Reg)rt, truncateBits(s.low, bits));
    else
        slotInt(c, a64::MemOp::LOAD, rt, s.offset, bits);
}

// The 128 bit operand, or the low bits of a narrower one, in v (x9 and x10 are
// used for a constant; the other lanes of a narrow constant are not read)
inline void loadVector(const WideContext& c, const WideSource& s, uint v)
{
    if (!s.isConstant)
    {
        slotFp(c, a64::MemOp::LOAD, v, s.offset, s.bits);
        return;
    }
    if (s.bits != 128)
    {
        c.emitter->moveImmediate(a64::Width::X, a64::X9, truncateBits(s.low, s.bits));
        c.emitter->vInsGeneral(a64::VecArr::D2, v, 0, a64::X9);
        return;
    }
    if ((s.low == 0) && (s.high == 0))
    {
        c.emitter->vMovi(a64::VecArr::B16, v, 0);
        return;
    }
    if ((s.low == ~(uint64)0) && (s.high == ~(uint64)0))
    {
        c.emitter->vMovi(a64::VecArr::B16, v, 0xff);
        return;
    }
    c.emitter->moveImmediate(a64::Width::X, a64::X9, s.low);
    c.emitter->moveImmediate(a64::Width::X, a64::X10, s.high);
    c.emitter->vInsGeneral(a64::VecArr::D2, v, 0, a64::X9);
    c.emitter->vInsGeneral(a64::VecArr::D2, v, 1, a64::X10);
}

// The qword 'index' (0 or 1) of a 128 bit operand, into rt
inline void loadQword(const WideContext& c, const WideSource& s, uint index, uint rt)
{
    if (s.isConstant)
        c.emitter->moveImmediate(a64::Width::X, (a64::Reg)rt, index == 0 ? s.low : s.high);
    else
        slotInt(c, a64::MemOp::LOAD, rt, s.offset + 8 * index, 64);
}

// The arrangement of a vector of 'lane' bit lanes with 64 (D) or 128 (Q) bits
inline a64::VecArr arrangementOf(uint lane, uint bits)
{
    if (bits == 128)
        return (lane == 8) ? a64::VecArr::B16 : (lane == 16) ? a64::VecArr::H8 :
               (lane == 32) ? a64::VecArr::S4 : a64::VecArr::D2;
    return (lane == 8) ? a64::VecArr::B8 : (lane == 16) ? a64::VecArr::H4 :
           a64::VecArr::S2;
}


// The 128 bit lane helpers of the packed groups
// The lanes of a 128 bit vector of 'lane' bits as an arrangement
inline a64::VecArr laneArrangement(uint lane)
{
    return arrangementOf(lane, 128);
}

// rd = lane i of v (sign extended to 64 bits when isSigned and the lane is narrower
// than 64 bits; zero extended otherwise)
inline void readLane(const WideContext& c, uint lane, bool isSigned, uint v, uint i, uint rd)
{
    if (isSigned && (lane < 64))
        c.emitter->vSmov(laneArrangement(lane), a64::Width::X, (a64::Reg)rd, v, i);
    else
        c.emitter->vUmov(laneArrangement(lane), (a64::Reg)rd, v, i);
}

// Lane i of v0 = the low 'lane' bits of rn
inline void writeLane(const WideContext& c, uint lane, uint i, uint rn)
{
    c.emitter->vInsGeneral(laneArrangement(lane), 0, i, (a64::Reg)rn);
}

// The 128 bit result in v0 to the destination slot
inline void storeResult(const WideContext& c)
{
    slotFp(c, a64::MemOp::STORE, 0, c.destOffset, 128);
}

// The packed integer group (A64LoweringPackedLanes.cpp): the per lane operations
// (isLaneOperation() is true for them, emitLanes() writes them)
bool isLaneOperation(SemanticOperation::Operation operation);
const char* emitLanes(const WideContext& c, SemanticOperation::Operation operation,
                      const SemanticType& type, const WideSource* sources, uint count);

// The packed integer group (A64LoweringPacked.cpp): the 128 bit integer lanes of
// add, subtract, compare, select, shuffles, byte shifts, multiplies, shifts,
// saturation and absolute values. isSupportedPacked() is true for the forms
// emitPacked() writes; emitPacked() returns NULL when it wrote the instruction, or
// the reason it refuses (the caller throws it with the operation's name)
bool isSupportedPacked(SemanticOperation::Operation operation,
                       const SemanticType& type);
// The packed narrowing, sign mask and conversion (A64LoweringPackedConvert.cpp):
// isSupportedConvertPacked() by the result, isWidenedIntToFloat() by the instruction
// (the lanes of the integer source are narrower than the float result)
bool isSupportedConvertPacked(SemanticOperation::Operation operation,
                              const SemanticType& type);
bool isWidenedIntToFloat(const SemanticInstruction& instruction);
const char* emitConvertPacked(const WideContext& c, SemanticOperation::Operation operation,
                              const SemanticType& type, const WideSource* sources,
                              uint count);
const char* emitPacked(const WideContext& c, SemanticOperation::Operation operation,
                       const SemanticType& type, const WideSource* sources,
                       uint count);
// The SSSE3 forms (A64LoweringPackedSsse.cpp): the pairwise add and the rounding
// high multiply, and the shuffle by a vector of indexes (pshufb)
bool isSupportedSsse(SemanticOperation::Operation operation, const SemanticType& type);
const char* emitSsse(const WideContext& c, SemanticOperation::Operation operation,
                     const SemanticType& type, const WideSource* sources, uint count);
const char* emitVariableShuffle(const WideContext& c, const SemanticType& type,
                                const WideSource* sources);

// The packed float operations of the 128 bit vectors (A64LoweringFloatPacked.cpp): the
// square root, the minimum and maximum, and the float to dword conversion.
// isFloatPackedOperation() is the forms the group writes; isSupportedFloatPacked() is
// the target's claim (the 128 bit conversion is the vector group's claim);
// isFloatPackedInstruction() adds the IA-32 behaviour
bool isFloatPackedOperation(SemanticOperation::Operation operation,
                            const SemanticType& type);
bool isSupportedFloatPacked(SemanticOperation::Operation operation,
                            const SemanticType& type);
bool isFloatPackedInstruction(const SemanticInstruction& instruction);
const char* emitFloatPacked(const WideContext& c, SemanticOperation::Operation operation,
                            const SemanticType& type, const WideSource* sources,
                            uint count);

// The 128 bit integer divide and remainder (A64LoweringWideDivide.cpp): isWideDivide()
// is the forms it writes; emitWideDivide() writes them, or returns the reason it refuses
bool isWideDivide(SemanticOperation::Operation operation);
const char* emitWideDivide(const WideContext& c, SemanticOperation::Operation operation,
                           const WideSource* sources, a64::Label fault);

// The lane and logic operations of the 128 bit values (A64LoweringWideLanes.cpp): the
// extraction, insertion and broadcast of lanes, the vector logic, and the minimum and
// maximum of integer lanes. emitWideLanes() writes them, or returns the reason it refuses
const char* emitWideLanes(const WideContext& c, SemanticOperation::Operation operation,
                          const SemanticType& type, const WideSource* sources);

} // namespace a64wide

#endif // __TBA_DISMOUNT_PROC_ARM_A64LOWERINGWIDESUPPORT_H
