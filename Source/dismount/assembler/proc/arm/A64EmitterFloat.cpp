/*
 * A64EmitterFloat.cpp
 *
 * Implementation file. The scalar floating point group of the typed AArch64
 * emitter (see A64Emitter.h): the arithmetic, unary, fused, compare, conditional
 * compare and select forms, the moves to and from general registers and the top
 * half of a vector, the FMOV immediate with its 8 bit encoder, the precision
 * conversion, the conversions between floating point and integers (the integer
 * and fixed-point forms) and FCVTXN. The encodings are from the Arm ARM (DDI
 * 0487), chapter C7, the classes Floating-point data-processing (1, 2 and 3
 * source), Floating-point compare, Floating-point conditional compare and select,
 * Floating-point immediate, Floating-point <-> fixed-point conversions,
 * Floating-point <-> integer conversions (which also hold FMOV general) and the
 * Advanced SIMD scalar two-register miscellaneous class (FCVTXN). One formula
 * per method: the bases below are the fixed bits of each class and each method
 * ORs in its fields.
 *
 * The ftype field is S 00, D 01 and H 11 (FpType). FMOV immediate expands imm8
 * with VFPExpandImm (the 64 bit form) for the encoder.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "xStl/os/os.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

namespace {

// The fixed bits of the classes (C7): bit 21 is 1 in every class of scalar FP except the fixed-point conversions
const uint32 kFpDp1       = 0x1E204000;   // 1 source: 0 0 0 11110 ftype 1 opcode 10000 Rn Rd
const uint32 kFpDp2       = 0x1E200800;   // 2 source: 0 0 0 11110 ftype 1 Rm opcode 10 Rn Rd
const uint32 kFpDp3       = 0x1F000000;   // 3 source: 0 0 0 11111 ftype o1 Rm o0 Ra Rn Rd
const uint32 kFpCompare   = 0x1E202000;   // compare: 0 0 0 11110 ftype 1 Rm 001000 Rn opc
const uint32 kFpCondCmp   = 0x1E200400;   // conditional compare: ... Rm cond 01 Rn op nzcv
const uint32 kFpCondSel   = 0x1E200C00;   // conditional select: ... Rm cond 11 Rn Rd
const uint32 kFpImmediate = 0x1E201000;   // immediate: 0 0 0 11110 ftype 1 imm8 100 00000 Rd
const uint32 kFpFixed     = 0x1E000000;   // fixed-point conversion: bit 21 is 0, scale at 15:10
const uint32 kFpIntConv   = 0x1E200000;   // integer conversion and FMOV general: bit 21 is 1, scale 000000

// The 1 source opcodes (bits 20:15): FMOV 0, FABS 1, FNEG 2, FSQRT 3, FRINTN 8, FRINTP 9, FRINTM 10, FRINTZ 11,
// FRINTA 12, FRINTX 14, FRINTI 15. FCVT (precision) is 0001 in 20:17, the destination type in 16:15
const uint32 kOpFmov  = 0;
const uint32 kOpFabs  = 1;
const uint32 kOpFneg  = 2;
const uint32 kOpFsqrt = 3;

// FMOV general (C7 integer conversion class, rmode 00): opcode 110 is to a general register, 111 from one
const uint32 kFmovToGp   = 6;
const uint32 kFmovFromGp = 7;
// FMOV top half (rmode 01, ftype 10): opcode 110 is Xd <- Vn.D[1], 111 is Vd.D[1] <- Xn
const uint32 kFmovTopBase  = 0x9EA80000;  // sf 1, ftype 10, rmode 01
// Integer conversions (rmode in 20:19, opcode in 18:16): SCVTF 010, UCVTF 011; FCVT* signed 000 and unsigned 001,
// A (nearest, ties away) is rmode 00 with opcode bit 2 set
const uint32 kScvtf = 2;
const uint32 kUcvtf = 3;
// FCVTXN (Advanced SIMD scalar two-register miscellaneous, D to S, round to odd): 0111 1110 0110 0001 0110 10 Rn Rd
const uint32 kFcvtxn = 0x7E616800;

// The FP register numbers are plain numbers: 0..31
bool isFpReg(uint v)
{
    return v <= 31;
}

// The ftype field of a type: S 00, D 01, H 11
uint32 ftypeOf(FpType type)
{
    return (uint32)type;
}

// The sf bit of a general register width
uint32 sfOf(Width width)
{
    return width == Width::X ? 1u : 0u;
}

// The register size in bits of a width
uint sizeOf(Width width)
{
    return width == Width::X ? 64u : 32u;
}

// The destination field of FCVT (precision), bits 16:15: S 00, D 01, H 11
uint32 precisionField(FpType type)
{
    switch (type)
    {
    case FpType::S32: return 0;
    case FpType::D64: return 1;
    case FpType::H16: return 3;
    }
    return 0;
}

// VFPExpandImm for the double form (Arm ARM, Floating-point immediate): sign = imm8<7>, the exponent is
// NOT(imm8<6>) : Replicate(imm8<6>, 8) : imm8<5:4> (11 bits), the fraction is imm8<3:0> : 48 zeros. Returns the bits
uint64 expandFpImm8(uint8 imm8)
{
    const uint64 b = (imm8 >> 6) & 1;
    const uint64 exponent = ((b ^ 1) << 10) | ((uint64)(b ? 0xFFu : 0u) << 2) | ((imm8 >> 4) & 3);
    const uint64 fraction = (uint64)(imm8 & 0xF) << 48;
    return ((uint64)(imm8 >> 7) << 63) | (exponent << 52) | fraction;
}

} // namespace

// ---- Arithmetic, unary and fused (C7 Floating-point data-processing) ----

void A64Emitter::fpArith(FpOp2 op, FpType type, uint d, uint n, uint m)
{
    if (!isFpReg(d) || !isFpReg(n) || !isFpReg(m))
        fail(XSTL_STRING("fpArith: the SIMD&FP register is above 31"));
    uint32 opcode = 0;
    switch (op)
    {
    case FpOp2::FMUL:   opcode = 0; break;
    case FpOp2::FDIV:   opcode = 1; break;
    case FpOp2::FADD:   opcode = 2; break;
    case FpOp2::FSUB:   opcode = 3; break;
    case FpOp2::FMAX:   opcode = 4; break;
    case FpOp2::FMIN:   opcode = 5; break;
    case FpOp2::FMAXNM: opcode = 6; break;
    case FpOp2::FMINNM: opcode = 7; break;
    case FpOp2::FNMUL:  opcode = 8; break;
    }
    putWord(kFpDp2 | (ftypeOf(type) << 22) | ((uint32)m << 16) | (opcode << 12) | ((uint32)n << 5) | (uint32)d);
}

void A64Emitter::fpUnary(FpOp1 op, FpType type, uint d, uint n)
{
    if (!isFpReg(d) || !isFpReg(n))
        fail(XSTL_STRING("fpUnary: the SIMD&FP register is above 31"));
    uint32 opcode = 0;
    switch (op)
    {
    case FpOp1::FMOV:   opcode = kOpFmov; break;
    case FpOp1::FABS:   opcode = kOpFabs; break;
    case FpOp1::FNEG:   opcode = kOpFneg; break;
    case FpOp1::FSQRT:  opcode = kOpFsqrt; break;
    case FpOp1::FRINTN: opcode = 8; break;
    case FpOp1::FRINTP: opcode = 9; break;
    case FpOp1::FRINTM: opcode = 10; break;
    case FpOp1::FRINTZ: opcode = 11; break;
    case FpOp1::FRINTA: opcode = 12; break;
    case FpOp1::FRINTX: opcode = 14; break;
    case FpOp1::FRINTI: opcode = 15; break;
    }
    putWord(kFpDp1 | (ftypeOf(type) << 22) | (opcode << 15) | ((uint32)n << 5) | (uint32)d);
}

void A64Emitter::fpFused(FpOp3 op, FpType type, uint d, uint n, uint m, uint a)
{
    if (!isFpReg(d) || !isFpReg(n) || !isFpReg(m) || !isFpReg(a))
        fail(XSTL_STRING("fpFused: the SIMD&FP register is above 31"));
    // o1 negates the product (FNMADD, FNMSUB); o0 subtracts (FMSUB, FNMSUB)
    uint32 o1 = 0;
    uint32 o0 = 0;
    switch (op)
    {
    case FpOp3::FMADD:  o1 = 0; o0 = 0; break;
    case FpOp3::FMSUB:  o1 = 0; o0 = 1; break;
    case FpOp3::FNMADD: o1 = 1; o0 = 0; break;
    case FpOp3::FNMSUB: o1 = 1; o0 = 1; break;
    }
    putWord(kFpDp3 | (ftypeOf(type) << 22) | (o1 << 21) | ((uint32)m << 16) | (o0 << 15) | ((uint32)a << 10)
            | ((uint32)n << 5) | (uint32)d);
}

// ---- Compare, conditional compare and select (C7 Floating-point compare, conditional) ----

void A64Emitter::fcmp(FpType type, uint n, uint m, bool signaling)
{
    if (!isFpReg(n) || !isFpReg(m))
        fail(XSTL_STRING("fcmp: the SIMD&FP register is above 31"));
    putWord(kFpCompare | (ftypeOf(type) << 22) | ((uint32)m << 16) | ((uint32)n << 5) | (signaling ? 0x10u : 0u));
}

void A64Emitter::fcmpZero(FpType type, uint n, bool signaling)
{
    if (!isFpReg(n))
        fail(XSTL_STRING("fcmpZero: the SIMD&FP register is above 31"));
    // The zero form has Rm 0 and the bit 3 set (opc)
    putWord(kFpCompare | 0x8u | (ftypeOf(type) << 22) | ((uint32)n << 5) | (signaling ? 0x10u : 0u));
}

void A64Emitter::fccmp(FpType type, uint n, uint m, uint nzcv, Cond cond, bool signaling)
{
    if (!isFpReg(n) || !isFpReg(m))
        fail(XSTL_STRING("fccmp: the SIMD&FP register is above 31"));
    if (nzcv > 15)
        fail(XSTL_STRING("fccmp: nzcv is above 15"));
    putWord(kFpCondCmp | (ftypeOf(type) << 22) | ((uint32)m << 16) | ((uint32)cond << 12) | ((uint32)n << 5)
            | (signaling ? 0x10u : 0u) | nzcv);
}

void A64Emitter::fcsel(FpType type, uint d, uint n, uint m, Cond cond)
{
    if (!isFpReg(d) || !isFpReg(n) || !isFpReg(m))
        fail(XSTL_STRING("fcsel: the SIMD&FP register is above 31"));
    putWord(kFpCondSel | (ftypeOf(type) << 22) | ((uint32)m << 16) | ((uint32)cond << 12) | ((uint32)n << 5)
            | (uint32)d);
}

// ---- Moves (C7 FMOV general, FMOV top half, FMOV immediate) ----

void A64Emitter::fmovToGp(Width width, FpType type, Reg rd, uint n)
{
    const bool valid = (width == Width::W && (type == FpType::S32 || type == FpType::H16))
        || (width == Width::X && (type == FpType::D64 || type == FpType::H16));
    if (!valid)
        fail(XSTL_STRING("fmovToGp: W takes S or H, X takes D or H"));
    checkReg(rd);
    if (!isFpReg(n))
        fail(XSTL_STRING("fmovToGp: the SIMD&FP register is above 31"));
    putWord(kFpIntConv | (sfOf(width) << 31) | (ftypeOf(type) << 22) | (kFmovToGp << 16) | ((uint32)n << 5)
            | (uint32)rd);
}

void A64Emitter::fmovFromGp(Width width, FpType type, uint d, Reg rn)
{
    const bool valid = (width == Width::W && (type == FpType::S32 || type == FpType::H16))
        || (width == Width::X && (type == FpType::D64 || type == FpType::H16));
    if (!valid)
        fail(XSTL_STRING("fmovFromGp: W takes S or H, X takes D or H"));
    checkReg(rn);
    if (!isFpReg(d))
        fail(XSTL_STRING("fmovFromGp: the SIMD&FP register is above 31"));
    putWord(kFpIntConv | (sfOf(width) << 31) | (ftypeOf(type) << 22) | (kFmovFromGp << 16) | ((uint32)rn << 5)
            | (uint32)d);
}

void A64Emitter::fmovTop(Reg xr, uint v, bool toVector)
{
    checkReg(xr);
    if (!isFpReg(v))
        fail(XSTL_STRING("fmovTop: the SIMD&FP register is above 31"));
    if (toVector)
        putWord(kFmovTopBase | (kFmovFromGp << 16) | ((uint32)xr << 5) | (uint32)v);     // FMOV Vd.D[1], Xn
    else
        putWord(kFmovTopBase | (kFmovToGp << 16) | (v << 5) | (uint32)xr);               // FMOV Xd, Vn.D[1]
}

void A64Emitter::fmovImm(FpType type, uint d, uint8 imm8)
{
    if (!isFpReg(d))
        fail(XSTL_STRING("fmovImm: the SIMD&FP register is above 31"));
    putWord(kFpImmediate | (ftypeOf(type) << 22) | ((uint32)imm8 << 13) | (uint32)d);
}

bool A64Emitter::canEncodeFpImm(double value)
{
    uint8 imm8 = 0;
    return encodeFpImm8(value, imm8);
}

bool A64Emitter::encodeFpImm8(double value, uint8& imm8)
{
    // The bit pattern of the value: only the 256 expansions can equal it, so no arithmetic on the double is needed
    uint64 bits = 0;
    cOS::memcpy(&bits, &value, sizeof(bits));
    for (uint i = 0; i < 256; i++)
    {
        if (expandFpImm8((uint8)i) == bits)
        {
            imm8 = (uint8)i;
            return true;
        }
    }
    return false;
}

// ---- Conversions (C7 Floating-point <-> fixed-point, integer, precision, FCVTXN) ----

void A64Emitter::fcvtPrecision(FpType to, FpType from, uint d, uint n)
{
    if (to == from)
        fail(XSTL_STRING("fcvtPrecision: the source and the destination have the same type"));
    if (!isFpReg(d) || !isFpReg(n))
        fail(XSTL_STRING("fcvtPrecision: the SIMD&FP register is above 31"));
    // opcode 0001 in 20:17 (FCVT), then the destination type in 16:15: the opcode field is 0100 | type
    putWord(kFpDp1 | (ftypeOf(from) << 22) | ((0x4u | precisionField(to)) << 15) | ((uint32)n << 5) | (uint32)d);
}

void A64Emitter::fcvtToInt(RoundKind round, bool isSigned, Width width, FpType type, Reg rd, uint n, uint fbits)
{
    checkReg(rd);
    if (!isFpReg(n))
        fail(XSTL_STRING("fcvtToInt: the SIMD&FP register is above 31"));
    // rmode: N 00, A 00 (opcode bit 2), P 01, M 10, Z 11. opcode: signed 000, unsigned 001, A adds 100
    uint32 rmode = 0;
    switch (round)
    {
    case RoundKind::N: rmode = 0; break;
    case RoundKind::A: rmode = 0; break;
    case RoundKind::P: rmode = 1; break;
    case RoundKind::M: rmode = 2; break;
    case RoundKind::Z: rmode = 3; break;
    }
    const uint32 opcode = (isSigned ? 0u : 1u) | (round == RoundKind::A ? 4u : 0u);
    const uint32 common = (sfOf(width) << 31) | (ftypeOf(type) << 22) | (rmode << 19) | (opcode << 16);
    if (fbits == 0)
    {
        putWord(kFpIntConv | common | ((uint32)n << 5) | (uint32)rd);
        return;
    }
    if (round != RoundKind::Z)
        fail(XSTL_STRING("fcvtToInt: the fixed-point form is FCVTZS and FCVTZU only"));
    if (fbits > sizeOf(width))
        fail(XSTL_STRING("fcvtToInt: fbits is above the register size"));
    putWord(kFpFixed | common | ((64u - fbits) << 10) | ((uint32)n << 5) | (uint32)rd);
}

void A64Emitter::intToFp(bool isSigned, Width width, FpType type, uint d, Reg rn, uint fbits)
{
    checkReg(rn);
    if (!isFpReg(d))
        fail(XSTL_STRING("intToFp: the SIMD&FP register is above 31"));
    const uint32 opcode = isSigned ? kScvtf : kUcvtf;
    const uint32 common = (sfOf(width) << 31) | (ftypeOf(type) << 22) | (opcode << 16);
    if (fbits == 0)
    {
        putWord(kFpIntConv | common | ((uint32)rn << 5) | (uint32)d);
        return;
    }
    if (fbits > sizeOf(width))
        fail(XSTL_STRING("intToFp: fbits is above the register size"));
    putWord(kFpFixed | common | ((64u - fbits) << 10) | ((uint32)rn << 5) | (uint32)d);
}

void A64Emitter::fcvtxn(uint d, uint n)
{
    if (!isFpReg(d) || !isFpReg(n))
        fail(XSTL_STRING("fcvtxn: the SIMD&FP register is above 31"));
    putWord(kFcvtxn | ((uint32)n << 5) | (uint32)d);
}

} // namespace a64
