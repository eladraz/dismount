/*
 * RV64EmitterFloat.cpp
 *
 * Implementation file. The floating point group of the typed RV64 emitter (see
 * RV64Emitter.h): the loads and stores, the arithmetic with a rounding mode, the
 * square root, the sign injection (with the fmv, fneg and fabs aliases), the
 * minimum and maximum, the fused multiply-add family, the comparisons, the
 * classification, the conversions between floating point and integers, the
 * conversion between the two precisions and the moves of the bit pattern to and
 * from the integer registers. The encodings are from the RISC-V unprivileged
 * specification, the "F" and "D" extensions (Standard Extensions for
 * Floating-Point): the sections Single-Precision and Double-Precision
 * Load/Store, Floating-Point Computational Instructions, Floating-Point
 * Conversion and Move, and the opcode map of the base instruction set (LOAD-FP,
 * STORE-FP, OP-FP and the four fused opcodes MADD, MSUB, NMSUB, NMADD). One
 * formula per format: the R4 format puts rs3 in bits 31:27 and fmt in 26:25.
 *
 * The OP-FP funct7 field is funct5 << 2 | fmt, with fmt 00 for S and 01 for D.
 * The rounding mode is the funct3 field of the operations that have one; the
 * reserved values 5 and 6 are refused. FCVT.D.S has no rounding mode in its
 * meaning, so its funct3 is RNE (000).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

namespace rv64 {

namespace {

// The major opcodes (bits 6:0) of the floating point instructions
const uint32 kOpLoadFp  = 0x07;
const uint32 kOpStoreFp = 0x27;
const uint32 kOpFp      = 0x53;
const uint32 kOpMadd    = 0x43;
const uint32 kOpMsub    = 0x47;
const uint32 kOpNmsub   = 0x4B;
const uint32 kOpNmadd   = 0x4F;

// The funct7 values of OP-FP before the fmt bit is ORed in (funct5 << 2)
const uint32 kFunct7Add      = 0x00;   // FADD
const uint32 kFunct7Sub      = 0x04;   // FSUB
const uint32 kFunct7Mul      = 0x08;   // FMUL
const uint32 kFunct7Div      = 0x0C;   // FDIV
const uint32 kFunct7Sqrt     = 0x2C;   // FSQRT, rs2 = 0
const uint32 kFunct7Sgnj     = 0x10;   // FSGNJ, FSGNJN, FSGNJX: funct3 selects
const uint32 kFunct7MinMax   = 0x14;   // FMIN (funct3 0), FMAX (funct3 1)
const uint32 kFunct7CvtFp    = 0x20;   // FCVT.S.D (fmt 0, rs2 1) and FCVT.D.S (fmt 1, rs2 0)
const uint32 kFunct7Compare  = 0x50;   // FEQ (funct3 2), FLT (1), FLE (0)
const uint32 kFunct7Class    = 0x70;   // FCLASS (funct3 1) and FMV.X.W / FMV.X.D (funct3 0)
const uint32 kFunct7CvtToInt = 0x60;   // FCVT.W/WU/L/LU.fmt: rs2 selects the integer
const uint32 kFunct7CvtFromInt = 0x68; // FCVT.fmt.W/WU/L/LU: rs2 selects the integer
const uint32 kFunct7MvFromInt  = 0x78; // FMV.W.X (fmt 0) and FMV.D.X (fmt 1)

// The fmt field: S is 00, D is 01
uint32 fmtField(FpFormat fmt)
{
    switch (fmt)
    {
    case FMT_S:
        return 0;
    case FMT_D:
        return 1;
    }
    XSTL_THROW(cException, XSTL_STRING("the floating point format is not S or D"));
}

// The rm field: the six defined values are their own encodings, 5 and 6 are reserved
uint32 roundingField(Rounding rm)
{
    switch (rm)
    {
    case RNE:
    case RTZ:
    case RDN:
    case RUP:
    case RMM:
    case DYN:
        return (uint32)rm;
    }
    XSTL_THROW(cException, XSTL_STRING("the rounding mode is not one of RNE RTZ RDN RUP RMM DYN"));
}

// The rs2 field of the FCVT forms between a float and an integer: W 0, WU 1, L 2, LU 3
uint32 intKindField(IntKind kind)
{
    switch (kind)
    {
    case IntKind::W:
        return 0;
    case IntKind::WU:
        return 1;
    case IntKind::L:
        return 2;
    case IntKind::LU:
        return 3;
    }
    XSTL_THROW(cException, XSTL_STRING("the integer kind is not W, WU, L or LU"));
}

// R-type: funct7 rs2 rs1 funct3 rd opcode
uint32 rType(uint32 funct7, uint32 rs2, uint32 rs1, uint32 funct3, uint32 rd, uint32 opcode)
{
    return (funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

// I-type: imm[11:0] rs1 funct3 rd opcode (the immediate is a 12 bit two's complement value)
uint32 iType(int64 imm, uint32 rs1, uint32 funct3, uint32 rd, uint32 opcode)
{
    return (((uint32)imm & 0xFFF) << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

// S-type: imm[11:5] rs2 rs1 funct3 imm[4:0] opcode
uint32 sType(int64 imm, uint32 rs2, uint32 rs1, uint32 funct3, uint32 opcode)
{
    const uint32 u = (uint32)imm & 0xFFF;
    return ((u >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | ((u & 0x1F) << 7) | opcode;
}

// R4-type: rs3 fmt rs2 rs1 rm rd opcode
uint32 r4Type(uint32 rs3, uint32 fmt, uint32 rs2, uint32 rs1, uint32 rm, uint32 rd, uint32 opcode)
{
    return (rs3 << 27) | (fmt << 25) | (rs2 << 20) | (rs1 << 15) | (rm << 12) | (rd << 7) | opcode;
}

} // namespace

void RV64Emitter::fload(FpFormat fmt, FReg d, Reg base, int64 imm12)
{
    checkFReg(d);
    checkReg(base);
    if (!fitsImm12(imm12))
        XSTL_THROW(cException, XSTL_STRING("fload: the offset does not fit 12 bits"));
    // FLW (funct3 010) and FLD (011): funct3 is 2 + fmt
    emit(iType(imm12, (uint32)base, 2 + fmtField(fmt), (uint32)d, kOpLoadFp));
}

void RV64Emitter::fstore(FpFormat fmt, FReg src, Reg base, int64 imm12)
{
    checkFReg(src);
    checkReg(base);
    if (!fitsImm12(imm12))
        XSTL_THROW(cException, XSTL_STRING("fstore: the offset does not fit 12 bits"));
    // FSW (funct3 010) and FSD (011)
    emit(sType(imm12, (uint32)src, (uint32)base, 2 + fmtField(fmt), kOpStoreFp));
}

void RV64Emitter::fop(FpOp2 op, FpFormat fmt, FReg d, FReg a, FReg b, Rounding rm)
{
    checkFReg(d);
    checkFReg(a);
    checkFReg(b);
    uint32 funct7 = kFunct7Div;
    switch (op)
    {
    case FpOp2::FADD:
        funct7 = kFunct7Add;
        break;
    case FpOp2::FSUB:
        funct7 = kFunct7Sub;
        break;
    case FpOp2::FMUL:
        funct7 = kFunct7Mul;
        break;
    case FpOp2::FDIV:
        break;
    }
    emit(rType(funct7 | fmtField(fmt), (uint32)b, (uint32)a, roundingField(rm), (uint32)d, kOpFp));
}

void RV64Emitter::fsqrt(FpFormat fmt, FReg d, FReg a, Rounding rm)
{
    checkFReg(d);
    checkFReg(a);
    emit(rType(kFunct7Sqrt | fmtField(fmt), 0, (uint32)a, roundingField(rm), (uint32)d, kOpFp));
}

void RV64Emitter::fsgnj(SgnjOp op, FpFormat fmt, FReg d, FReg a, FReg b)
{
    checkFReg(d);
    checkFReg(a);
    checkFReg(b);
    // FSGNJ 000, FSGNJN 001 (fneg with a == b), FSGNJX 010 (fabs with a == b); fmv is FSGNJ with a == b
    uint32 funct3 = 0;
    switch (op)
    {
    case SgnjOp::J:
        funct3 = 0;
        break;
    case SgnjOp::JN:
        funct3 = 1;
        break;
    case SgnjOp::JX:
        funct3 = 2;
        break;
    }
    emit(rType(kFunct7Sgnj | fmtField(fmt), (uint32)b, (uint32)a, funct3, (uint32)d, kOpFp));
}

void RV64Emitter::fminMax(bool isMax, FpFormat fmt, FReg d, FReg a, FReg b)
{
    checkFReg(d);
    checkFReg(a);
    checkFReg(b);
    // FMIN funct3 000, FMAX funct3 001. The rounding mode is not a field of these
    emit(rType(kFunct7MinMax | fmtField(fmt), (uint32)b, (uint32)a, isMax ? 1 : 0, (uint32)d, kOpFp));
}

void RV64Emitter::fma(FmaOp op, FpFormat fmt, FReg d, FReg a, FReg b, FReg c, Rounding rm)
{
    checkFReg(d);
    checkFReg(a);
    checkFReg(b);
    checkFReg(c);
    // FMADD a*b+c, FMSUB a*b-c, FNMSUB -(a*b)+c, FNMADD -(a*b)-c; c is rs3
    uint32 opcode = kOpMadd;
    switch (op)
    {
    case FmaOp::FMADD:
        opcode = kOpMadd;
        break;
    case FmaOp::FMSUB:
        opcode = kOpMsub;
        break;
    case FmaOp::FNMSUB:
        opcode = kOpNmsub;
        break;
    case FmaOp::FNMADD:
        opcode = kOpNmadd;
        break;
    }
    emit(r4Type((uint32)c, fmtField(fmt), (uint32)b, (uint32)a, roundingField(rm), (uint32)d, opcode));
}

void RV64Emitter::fcmp(FCmpOp op, FpFormat fmt, Reg d, FReg a, FReg b)
{
    checkFReg(a);
    checkFReg(b);
    checkReg(d);
    // FLE funct3 000, FLT 001, FEQ 010
    uint32 funct3 = 0;
    switch (op)
    {
    case FCmpOp::FEQ:
        funct3 = 2;
        break;
    case FCmpOp::FLT:
        funct3 = 1;
        break;
    case FCmpOp::FLE:
        funct3 = 0;
        break;
    }
    emit(rType(kFunct7Compare | fmtField(fmt), (uint32)b, (uint32)a, funct3, (uint32)d, kOpFp));
}

void RV64Emitter::fclass(FpFormat fmt, Reg d, FReg a)
{
    checkFReg(a);
    checkReg(d);
    emit(rType(kFunct7Class | fmtField(fmt), 0, (uint32)a, 1, (uint32)d, kOpFp));
}

void RV64Emitter::fcvtToInt(FpFormat fmt, IntKind kind, Reg d, FReg a, Rounding rm)
{
    checkFReg(a);
    checkReg(d);
    emit(rType(kFunct7CvtToInt | fmtField(fmt), intKindField(kind), (uint32)a, roundingField(rm), (uint32)d, kOpFp));
}

void RV64Emitter::fcvtFromInt(FpFormat fmt, IntKind kind, FReg d, Reg a, Rounding rm)
{
    checkFReg(d);
    checkReg(a);
    emit(rType(kFunct7CvtFromInt | fmtField(fmt), intKindField(kind), (uint32)a, roundingField(rm), (uint32)d, kOpFp));
}

void RV64Emitter::fcvtSD(FReg d, FReg a, Rounding rm)
{
    checkFReg(d);
    checkFReg(a);
    // FCVT.S.D: destination S (fmt 0), source D in rs2 = 1
    emit(rType(kFunct7CvtFp, 1, (uint32)a, roundingField(rm), (uint32)d, kOpFp));
}

void RV64Emitter::fcvtDS(FReg d, FReg a)
{
    checkFReg(d);
    checkFReg(a);
    // FCVT.D.S: destination D (fmt 1), source S in rs2 = 0. The rounding field is RNE, which the conversion ignores
    emit(rType(kFunct7CvtFp | 1, 0, (uint32)a, 0, (uint32)d, kOpFp));
}

void RV64Emitter::fmvToInt(FpFormat fmt, Reg d, FReg a)
{
    checkFReg(a);
    checkReg(d);
    // FMV.X.W (fmt 0) and FMV.X.D (fmt 1): funct3 000, rs2 0
    emit(rType(kFunct7Class | fmtField(fmt), 0, (uint32)a, 0, (uint32)d, kOpFp));
}

void RV64Emitter::fmvFromInt(FpFormat fmt, FReg d, Reg a)
{
    checkFReg(d);
    checkReg(a);
    // FMV.W.X (fmt 0) and FMV.D.X (fmt 1): funct3 000, rs2 0
    emit(rType(kFunct7MvFromInt | fmtField(fmt), 0, (uint32)a, 0, (uint32)d, kOpFp));
}

} // namespace rv64
