/*
 * A64EmitterSupport.h
 *
 * The private part of the A64 emitter groups that are written in several
 * files (A64EmitterBits.cpp, A64EmitterBitfield.cpp, A64EmitterSimd.cpp,
 * A64EmitterSimdMove.cpp): the operand checks and the word helpers that more
 * than one of them uses. Not installed: the public interface is A64Emitter.h.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTERSUPPORT_H
#define __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTERSUPPORT_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

// The size of the register in bits
inline uint regBits(Width width)
{
    return width == Width::X ? 64 : 32;
}

// Throw message when value is not below limit
inline void requireBelow(uint value, uint limit, const character* message)
{
    if (value >= limit)
        XSTL_THROW(cException, message);
}

// The sf bit of a width
inline uint32 sfBit(Width width)
{
    return (uint32)width << 31;
}

// Throws message when the condition holds
inline void requireNot(bool bad, const character* message)
{
    if (bad)
        XSTL_THROW(cException, message);
}

// Vector register numbers are below 32
inline void requireVecs(uint d, uint n = 0, uint m = 0)
{
    requireNot(d > 31 || n > 31 || m > 31, XSTL_STRING("simd: a vector register is above 31"));
}

// The arrangements that fill 128 bits (B16, H8, S4, D2) set Q
inline bool isQuad(VecArr arr)
{
    return arr == VecArr::B16 || arr == VecArr::H8 || arr == VecArr::S4 || arr == VecArr::D2;
}

inline uint32 qBit(bool q)
{
    return q ? 0x40000000u : 0;
}

// The element size as log2 of the bytes: 0 B, 1 H, 2 S, 3 D
inline uint laneSize(VecArr arr)
{
    switch (arr)
    {
    case VecArr::B8:
    case VecArr::B16: return 0;
    case VecArr::H4:
    case VecArr::H8: return 1;
    case VecArr::S2:
    case VecArr::S4: return 2;
    default: return 3;
    }
}

} // namespace a64

#endif // __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTERSUPPORT_H
