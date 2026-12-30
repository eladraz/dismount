/*
 * A64EmitterSimdMove.cpp
 *
 * Implementation file. The Advanced SIMD moves of the typed AArch64 emitter
 * (see A64Emitter.h): the element and general inserts, the element and general
 * duplicates, UMOV and SMOV, MOVI and EXT. The encodings are from the Arm ARM
 * (DDI 0487), chapter C7. Each method ORs its fields into one base word; Q
 * (bit 30) is the 128 bit form of the arrangement.
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "A64EmitterSupport.h"

namespace a64 {

namespace {

// DUP (element): 0 Q 0 01110000 imm5 0 0000 1 Rn Rd; DUP (general): ... 0 0001 1 Rn Rd
const uint32 kDupElement  = 0x0E000400;
const uint32 kDupGeneral  = 0x0E000C00;
// INS (general): 0 1 0 01110000 imm5 0 0011 1 Rn Rd; INS (element): 0 1 1 01110000 imm5 0 imm4 1 Rn Rd
const uint32 kInsGeneral  = 0x4E001C00;
const uint32 kInsElement  = 0x6E000400;
// UMOV: 0 Q 0 01110000 imm5 0 0111 1 Rn Rd; SMOV: ... 0 0101 1 Rn Rd
const uint32 kUmov        = 0x0E003C00;
const uint32 kSmov        = 0x0E002C00;
// EXT: 0 Q 1 01110 00 0 Rm 0 imm4 0 Rn Rd
const uint32 kExt         = 0x2E000000;
// Modified immediate: 0 Q op 0111100000 abc cmode 0 1 defgh Rd
const uint32 kModImm      = 0x0F000400;

// imm5 of the element forms: the lowest set bit is the size, the index sits above it
uint32 imm5Of(uint size, uint index)
{
    return ((uint32)index << (size + 1)) | (1u << size);
}

// An element index is below the elements of a 128 bit register
void requireLane(uint size, uint index, const character* message)
{
    requireNot(index >= (16u >> size), message);
}

} // anonymous namespace

// ---- Moves and lanes ----

void A64Emitter::vInsGeneral(VecArr lane, uint d, uint index, Reg rn)
{
    const uint size = laneSize(lane);
    requireLane(size, index, XSTL_STRING("vInsGeneral: the lane index is out of range"));
    checkReg(rn);
    requireVecs(d);
    putWord(kInsGeneral | (imm5Of(size, index) << 16) | ((uint32)rn << 5) | (uint32)d);
}

void A64Emitter::vInsElement(VecArr lane, uint d, uint dIndex, uint n, uint nIndex)
{
    const uint size = laneSize(lane);
    requireLane(size, dIndex, XSTL_STRING("vInsElement: the destination lane index is out of range"));
    requireLane(size, nIndex, XSTL_STRING("vInsElement: the source lane index is out of range"));
    requireVecs(d, n);
    putWord(kInsElement | (imm5Of(size, dIndex) << 16) | ((uint32)nIndex << (size + 11)) | ((uint32)n << 5) | (uint32)d);
}

// The D lane is the 64 bit form (Q 1, into Xd); B, H and S go into Wd
void A64Emitter::vUmov(VecArr lane, Reg rd, uint n, uint index)
{
    const uint size = laneSize(lane);
    requireLane(size, index, XSTL_STRING("vUmov: the lane index is out of range"));
    checkReg(rd);
    requireVecs(n);
    putWord(kUmov | qBit(size == 3) | (imm5Of(size, index) << 16) | ((uint32)n << 5) | (uint32)rd);
}

// B and H lanes into Wd or Xd; S lanes into Xd only; D lanes do not exist
void A64Emitter::vSmov(VecArr lane, Width width, Reg rd, uint n, uint index)
{
    const uint size = laneSize(lane);
    requireNot(size == 3, XSTL_STRING("vSmov: a D lane has no signed move"));
    requireNot(size == 2 && width == Width::W, XSTL_STRING("vSmov: an S lane is moved into Xd only"));
    requireLane(size, index, XSTL_STRING("vSmov: the lane index is out of range"));
    checkReg(rd);
    requireVecs(n);
    putWord(kSmov | qBit(width == Width::X) | (imm5Of(size, index) << 16) | ((uint32)n << 5) | (uint32)rd);
}

// The D1 arrangement has no Q 0 form of DUP
void A64Emitter::vDupGeneral(VecArr arr, uint d, Reg rn)
{
    requireNot(arr == VecArr::D1, XSTL_STRING("vDupGeneral: the D1 arrangement is undefined"));
    checkReg(rn);
    requireVecs(d);
    putWord(kDupGeneral | qBit(isQuad(arr)) | (imm5Of(laneSize(arr), 0) << 16) | ((uint32)rn << 5) | (uint32)d);
}

// The source lane is taken from a 128 bit register
void A64Emitter::vDupElement(VecArr arr, uint d, uint n, uint index)
{
    const uint size = laneSize(arr);
    requireNot(arr == VecArr::D1, XSTL_STRING("vDupElement: the D1 arrangement is undefined"));
    requireLane(size, index, XSTL_STRING("vDupElement: the lane index is out of range"));
    requireVecs(d, n);
    putWord(kDupElement | qBit(isQuad(arr)) | (imm5Of(size, index) << 16) | ((uint32)n << 5) | (uint32)d);
}

// ---- MOVI: op and cmode pick the element form; imm8 is abcdefgh ----

void A64Emitter::vMovi(VecArr arr, uint d, uint8 imm8, uint shift, bool msl)
{
    uint32 op = 0, cmode = 0xE;
    switch (arr)
    {
    case VecArr::B8:
    case VecArr::B16:
        requireNot(shift != 0 || msl, XSTL_STRING("vMovi: the B form takes no shift"));
        break;
    case VecArr::D1:
    case VecArr::D2:
        // Each bit of imm8 selects one byte of the 64 bit element (all ones or all zeros)
        requireNot(shift != 0 || msl, XSTL_STRING("vMovi: the D form takes no shift"));
        op = 1;
        break;
    case VecArr::H4:
    case VecArr::H8:
        requireNot(msl || (shift != 0 && shift != 8), XSTL_STRING("vMovi: the H form takes a shift of 0 or 8"));
        cmode = 0x8 | (shift != 0 ? 2u : 0u);
        break;
    default:
        if (msl)
        {
            requireNot(shift != 8 && shift != 16, XSTL_STRING("vMovi: the MSL form takes a shift of 8 or 16"));
            cmode = 0xC | (shift == 16 ? 1u : 0u);
        }
        else
        {
            requireNot(shift > 24 || (shift & 7) != 0, XSTL_STRING("vMovi: the S form takes a shift of 0, 8, 16 or 24"));
            cmode = (shift >> 3) << 1;
        }
        break;
    }
    requireVecs(d);
    const uint32 value = imm8;
    putWord(kModImm | qBit(isQuad(arr)) | (op << 29) | ((value >> 5) << 16) | (cmode << 12) | ((value & 0x1F) << 5) | (uint32)d);
}

// The byte index is below 16 (q) or 8
void A64Emitter::vExt(bool q, uint d, uint n, uint m, uint index)
{
    requireNot(index >= (q ? 16u : 8u), XSTL_STRING("vExt: the byte index is out of range"));
    requireVecs(d, n, m);
    putWord(kExt | qBit(q) | ((uint32)m << 16) | ((uint32)index << 11) | ((uint32)n << 5) | (uint32)d);
}

} // namespace a64
