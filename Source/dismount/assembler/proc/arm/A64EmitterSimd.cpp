/*
 * A64EmitterSimd.cpp
 *
 * Implementation file. The Advanced SIMD subset of the typed AArch64 emitter
 * (see A64Emitter.h): logic and bit select, moves and lanes, MOVI, EXT,
 * integer arithmetic and compares, floating point vectors and conversions,
 * and the across lanes reductions. The encodings are from the Arm ARM (DDI
 * 0487), chapter C7. Each method ORs its fields into one base word; Q (bit 30)
 * is the 128 bit form of the arrangement.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "A64EmitterSupport.h"

namespace a64 {

namespace {

// Three same: 0 Q U 01110 size 1 Rm opcode(15:11) 1 Rn Rd (for FP, size is {a, sz})
const uint32 kThreeSame   = 0x0E200400;
// Two-register miscellaneous: 0 Q U 01110 size 10000 opcode(16:12) 10 Rn Rd
const uint32 kTwoRegMisc  = 0x0E200800;
// Across lanes: 0 Q U 01110 size 11000 opcode(16:12) 10 Rn Rd
const uint32 kAcrossLanes = 0x0E300800;

// The FP arrangements S2 (64 bit), S4 and D2 (128 bit); sets q and sz (the double bit)
void fpArrangement(VecArr arr, bool& q, uint32& sz, const character* message)
{
    requireNot(arr != VecArr::S2 && arr != VecArr::S4 && arr != VecArr::D2, message);
    q = arr != VecArr::S2;
    sz = arr == VecArr::D2 ? 1 : 0;
}

uint32 threeSame(uint32 u, uint32 size, uint32 opcode, bool q, uint d, uint n, uint m)
{
    return kThreeSame | (u << 29) | (size << 22) | (opcode << 11) | qBit(q) | ((uint32)m << 16) | ((uint32)n << 5) | (uint32)d;
}

// base is kTwoRegMisc or kAcrossLanes
uint32 twoRegMisc(uint32 base, uint32 u, uint32 size, uint32 opcode, bool q, uint d, uint n)
{
    return base | (u << 29) | (size << 22) | (opcode << 12) | qBit(q) | ((uint32)n << 5) | (uint32)d;
}

} // anonymous namespace

// ---- Logic and bit select: U and size pick the operation ----

void A64Emitter::vLogic(LogicOp op, bool q, uint d, uint n, uint m)
{
    uint32 u = 0, size = 0;
    switch (op)
    {
    case LogicOp::AND: break;
    case LogicOp::BIC: size = 1; break;
    case LogicOp::ORR: size = 2; break;
    case LogicOp::ORN: size = 3; break;
    case LogicOp::EOR: u = 1; break;
    default: XSTL_THROW(cException, XSTL_STRING("vLogic: only AND, BIC, ORR, ORN and EOR are vector operations"));
    }
    requireVecs(d, n, m);
    putWord(threeSame(u, size, 0x03, q, d, n, m));
}

// NOT is MVN: two-register miscellaneous, U 1, size 00, opcode 00101
void A64Emitter::vNot(bool q, uint d, uint n)
{
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, 1, 0, 0x05, q, d, n));
}

// BSL (size 01), BIT (size 10), BIF (size 11), all with U 1
void A64Emitter::vBitSelect(VSelectOp op, bool q, uint d, uint n, uint m)
{
    const uint32 size = op == VSelectOp::BSL ? 1 : op == VSelectOp::BIT ? 2 : 3;
    requireVecs(d, n, m);
    putWord(threeSame(1, size, 0x03, q, d, n, m));
}

// ---- Integer arithmetic and compares (D1 has no form; min and max have no D form) ----

void A64Emitter::vAdd(VecArr arr, uint d, uint n, uint m)
{
    requireNot(arr == VecArr::D1, XSTL_STRING("vAdd: the D1 arrangement is undefined"));
    requireVecs(d, n, m);
    putWord(threeSame(0, laneSize(arr), 0x10, isQuad(arr), d, n, m));
}

void A64Emitter::vSub(VecArr arr, uint d, uint n, uint m)
{
    requireNot(arr == VecArr::D1, XSTL_STRING("vSub: the D1 arrangement is undefined"));
    requireVecs(d, n, m);
    putWord(threeSame(1, laneSize(arr), 0x10, isQuad(arr), d, n, m));
}

void A64Emitter::vNeg(VecArr arr, uint d, uint n)
{
    requireNot(arr == VecArr::D1, XSTL_STRING("vNeg: the D1 arrangement is undefined"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, 1, laneSize(arr), 0x0B, isQuad(arr), d, n));
}

void A64Emitter::vMinMax(VMinMaxOp op, VecArr arr, uint d, uint n, uint m)
{
    uint32 u = op == VMinMaxOp::UMIN || op == VMinMaxOp::UMAX ? 1u : 0u;
    const uint32 opcode = op == VMinMaxOp::SMIN || op == VMinMaxOp::UMIN ? 0x0D : 0x0C;
    requireNot(arr == VecArr::D1 || arr == VecArr::D2, XSTL_STRING("vMinMax: the D arrangements are undefined"));
    requireVecs(d, n, m);
    putWord(threeSame(u, laneSize(arr), opcode, isQuad(arr), d, n, m));
}

void A64Emitter::vCompare(VCmpOp op, VecArr arr, uint d, uint n, uint m)
{
    uint32 u = 0, opcode = 0x06;
    switch (op)
    {
    case VCmpOp::CMEQ: u = 1; opcode = 0x11; break;
    case VCmpOp::CMGE: opcode = 0x07; break;
    case VCmpOp::CMGT: break;
    case VCmpOp::CMHI: u = 1; break;
    case VCmpOp::CMHS: u = 1; opcode = 0x07; break;
    default: opcode = 0x11; break;   // CMTST
    }
    requireNot(arr == VecArr::D1, XSTL_STRING("vCompare: the D1 arrangement is undefined"));
    requireVecs(d, n, m);
    putWord(threeSame(u, laneSize(arr), opcode, isQuad(arr), d, n, m));
}

// Compares with zero are two-register miscellaneous forms
void A64Emitter::vCompareZero(VCmpZeroOp op, VecArr arr, uint d, uint n)
{
    uint32 u = 0, opcode = 0x08;
    switch (op)
    {
    case VCmpZeroOp::CMEQ: opcode = 0x09; break;
    case VCmpZeroOp::CMGE: u = 1; break;
    case VCmpZeroOp::CMGT: break;
    case VCmpZeroOp::CMLE: u = 1; opcode = 0x09; break;
    default: opcode = 0x0A; break;   // CMLT
    }
    requireNot(arr == VecArr::D1, XSTL_STRING("vCompareZero: the D1 arrangement is undefined"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, u, laneSize(arr), opcode, isQuad(arr), d, n));
}

// ---- Floating point vectors: size is {a, sz}; the arrangements are S2, S4 and D2 ----

void A64Emitter::vFp(FpOp2 op, VecArr arr, uint d, uint n, uint m)
{
    uint32 u = 0, a = 0, opcode = 0;
    switch (op)
    {
    case FpOp2::FADD: opcode = 0x1A; break;
    case FpOp2::FSUB: a = 1; opcode = 0x1A; break;
    case FpOp2::FMUL: u = 1; opcode = 0x1B; break;
    case FpOp2::FDIV: u = 1; opcode = 0x1F; break;
    case FpOp2::FMAX: opcode = 0x1E; break;
    case FpOp2::FMIN: a = 1; opcode = 0x1E; break;
    case FpOp2::FMAXNM: opcode = 0x18; break;
    case FpOp2::FMINNM: a = 1; opcode = 0x18; break;
    default: XSTL_THROW(cException, XSTL_STRING("vFp: FNMUL is a scalar operation only"));
    }
    bool q = false;
    uint32 sz = 0;
    fpArrangement(arr, q, sz, XSTL_STRING("vFp: the arrangement is not S2, S4 or D2"));
    requireVecs(d, n, m);
    putWord(threeSame(u, (a << 1) | sz, opcode, q, d, n, m));
}

void A64Emitter::vFpCompare(VFpCmpOp op, VecArr arr, uint d, uint n, uint m)
{
    uint32 u = 1, a = 0, opcode = 0x1D;
    switch (op)
    {
    case VFpCmpOp::FCMEQ: u = 0; opcode = 0x1C; break;
    case VFpCmpOp::FCMGE: opcode = 0x1C; break;
    case VFpCmpOp::FCMGT: a = 1; opcode = 0x1C; break;
    case VFpCmpOp::FACGE: break;
    default: a = 1; break;   // FACGT
    }
    bool q = false;
    uint32 sz = 0;
    fpArrangement(arr, q, sz, XSTL_STRING("vFpCompare: the arrangement is not S2, S4 or D2"));
    requireVecs(d, n, m);
    putWord(threeSame(u, (a << 1) | sz, opcode, q, d, n, m));
}

// FABS, FNEG, FSQRT and FRINT* (two-register miscellaneous); FMOV has no vector form
void A64Emitter::vFpUnary(FpOp1 op, VecArr arr, uint d, uint n)
{
    uint32 u = 0, a = 0, opcode = 0x18;
    switch (op)
    {
    case FpOp1::FABS: a = 1; opcode = 0x0F; break;
    case FpOp1::FNEG: u = 1; a = 1; opcode = 0x0F; break;
    case FpOp1::FSQRT: u = 1; a = 1; opcode = 0x1F; break;
    case FpOp1::FRINTN: break;
    case FpOp1::FRINTP: a = 1; break;
    case FpOp1::FRINTM: opcode = 0x19; break;
    case FpOp1::FRINTZ: a = 1; opcode = 0x19; break;
    case FpOp1::FRINTA: u = 1; break;
    case FpOp1::FRINTX: u = 1; opcode = 0x19; break;
    case FpOp1::FRINTI: u = 1; a = 1; opcode = 0x19; break;
    default: XSTL_THROW(cException, XSTL_STRING("vFpUnary: FMOV has no vector form"));
    }
    bool q = false;
    uint32 sz = 0;
    fpArrangement(arr, q, sz, XSTL_STRING("vFpUnary: the arrangement is not S2, S4 or D2"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, u, (a << 1) | sz, opcode, q, d, n));
}

// SCVTF (U 0) and UCVTF (U 1)
void A64Emitter::vIntToFp(bool isSigned, VecArr arr, uint d, uint n)
{
    bool q = false;
    uint32 sz = 0;
    fpArrangement(arr, q, sz, XSTL_STRING("vIntToFp: the arrangement is not S2, S4 or D2"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, isSigned ? 0u : 1u, sz, 0x1D, q, d, n));
}

// {a, opcode} picks the rounding: N 0/1A, A 0/1C, P 1/1A, M 0/1B, Z 1/1B; U 0 signed, U 1 unsigned
void A64Emitter::vFpToInt(RoundKind round, bool isSigned, VecArr arr, uint d, uint n)
{
    uint32 a = 0, opcode = 0x1A;
    switch (round)
    {
    case RoundKind::N: break;
    case RoundKind::A: opcode = 0x1C; break;
    case RoundKind::P: a = 1; break;
    case RoundKind::M: opcode = 0x1B; break;
    default: a = 1; opcode = 0x1B; break;   // Z
    }
    bool q = false;
    uint32 sz = 0;
    fpArrangement(arr, q, sz, XSTL_STRING("vFpToInt: the arrangement is not S2, S4 or D2"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, isSigned ? 0u : 1u, (a << 1) | sz, opcode, q, d, n));
}

// upper is FCVTL2: dst S4 reads H4 (or H8), dst D2 reads S2 (or S4)
void A64Emitter::vFcvtl(bool upper, VecArr dst, uint d, uint n)
{
    requireNot(dst != VecArr::S4 && dst != VecArr::D2, XSTL_STRING("vFcvtl: the destination is not S4 or D2"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, 0, dst == VecArr::D2 ? 1u : 0u, 0x17, upper, d, n));
}

// upper is FCVTN2: src S4 writes H4 (or H8), src D2 writes S2 (or S4)
void A64Emitter::vFcvtn(bool upper, VecArr src, uint d, uint n)
{
    requireNot(src != VecArr::S4 && src != VecArr::D2, XSTL_STRING("vFcvtn: the source is not S4 or D2"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, 0, src == VecArr::D2 ? 1u : 0u, 0x16, upper, d, n));
}

// ---- Bytes and reductions ----

void A64Emitter::vCnt(VecArr arr, uint d, uint n)
{
    requireNot(arr != VecArr::B8 && arr != VecArr::B16, XSTL_STRING("vCnt: only the B8 and B16 arrangements exist"));
    requireVecs(d, n);
    putWord(twoRegMisc(kTwoRegMisc, 0, 0, 0x05, isQuad(arr), d, n));
}

// ADDV to the scalar of d: B8, B16, H4, H8, S4
void A64Emitter::vAddv(VecArr arr, uint d, uint n)
{
    requireNot(arr == VecArr::S2 || arr == VecArr::D1 || arr == VecArr::D2, XSTL_STRING("vAddv: the S2 and D arrangements are undefined"));
    requireVecs(d, n);
    putWord(twoRegMisc(kAcrossLanes, 0, laneSize(arr), 0x1B, isQuad(arr), d, n));
}

// UADDLV to the scalar of d: B8, B16 to H; H4, H8 to S; S4 to D
void A64Emitter::vUaddlv(VecArr arr, uint d, uint n)
{
    requireNot(arr == VecArr::S2 || arr == VecArr::D1 || arr == VecArr::D2, XSTL_STRING("vUaddlv: the S2 and D arrangements are undefined"));
    requireVecs(d, n);
    putWord(twoRegMisc(kAcrossLanes, 1, laneSize(arr), 0x03, isQuad(arr), d, n));
}

} // namespace a64
