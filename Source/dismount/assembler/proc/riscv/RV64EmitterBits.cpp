/*
 * RV64EmitterBits.cpp
 *
 * Implementation file. The bit manipulation group of the typed RV64 emitter
 * (see RV64Emitter.h): the address computations of Zba (the shifted adds, the
 * .uw forms, add.uw and slli.uw), the basic bit manipulation of Zbb (the
 * inverted logic operations, the counts, the minimum and maximum, the
 * rotations, the sign and zero extensions, the byte reverse and orc.b), the
 * single bit operations of Zbs and the conditional zero of Zicond. Zbs and
 * Zicond are not natively verified (the test machine lacks these extensions).
 *
 * The encodings are from the RISC-V bit-manipulation specification (the Zba,
 * Zbb and Zbs chapters) and from the Zicond chapter (Integer Conditional
 * Operations). One formula per format: R-type for the register forms, I-type
 * for the immediate forms. The shift forms of Zba, Zbb and Zbs put a funct6
 * value in imm[11:6] and the shift amount in imm[5:0] (RV64), or a funct7
 * value in imm[11:5] and a 5 bit amount in imm[4:0] for the W forms. The
 * opcodes are OP (0x33), OP-32 (0x3B), OP-IMM (0x13) and OP-IMM-32 (0x1B).
 *
 * On RV64 zext.h is PACKW rd, rs, zero (OP-32, funct3 100, funct7 0000100),
 * and rev8 is the 64 bit byte reverse (the I-type funct12 0x6B8).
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

// The major opcodes (bits 6:0)
const uint32 kOpOp     = 0x33;
const uint32 kOpOp32   = 0x3B;
const uint32 kOpImm    = 0x13;
const uint32 kOpImm32  = 0x1B;

// The funct7 values of the register forms (before the fields are placed)
const uint32 kFunct7Zba     = 0x10;   // sh1add, sh2add, sh3add (and the .uw forms): 0010000
const uint32 kFunct7AddUw   = 0x04;   // add.uw and zext.h (packw): 0000100
const uint32 kFunct7Negate  = 0x20;   // andn, orn, xnor: 0100000
const uint32 kFunct7MinMax  = 0x05;   // min, minu, max, maxu: 0000101
const uint32 kFunct7Rotate  = 0x30;   // rol, ror, rolw, rorw: 0110000
const uint32 kFunct7Zbs     = 0x24;   // bclr, bext: 0100100
const uint32 kFunct7Binv    = 0x34;   // binv: 0110100
const uint32 kFunct7Bset    = 0x14;   // bset: 0010100
const uint32 kFunct7Zicond  = 0x07;   // czero.eqz, czero.nez: 0000111

// The imm[11:6] funct6 values of the shift-immediate forms, already shifted to bit 6 of the immediate
const uint32 kImmSlliUw = 0x02 << 6;  // slli.uw: 000010
const uint32 kImmRori   = 0x18 << 6;  // rori: 011000 (rori and roriw share 0x600 in imm[11:5])
const uint32 kImmBclr   = 0x12 << 6;  // bclri, bexti: 010010
const uint32 kImmBinv   = 0x1A << 6;  // binvi: 011010
const uint32 kImmBset   = 0x0A << 6;  // bseti: 001010

// The I-type immediates that are a whole funct12 (the unary operations of Zbb)
const uint32 kFunct12Clz    = 0x600;  // clz (clzw); ctz is 0x601 and cpop 0x602 (the CountOp order)
const uint32 kFunct12Sext8  = 0x604;  // sext.b
const uint32 kFunct12Sext16 = 0x605;  // sext.h
const uint32 kFunct12Rev8   = 0x6B8;  // rev8 on RV64
const uint32 kFunct12OrcB   = 0x287;  // orc.b

// R-type: funct7 rs2 rs1 funct3 rd opcode
uint32 rType(uint32 funct7, uint32 rs2, uint32 rs1, uint32 funct3, uint32 rd, uint32 opcode)
{
    return (funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

// I-type with a field already in its place: imm[11:0] rs1 funct3 rd opcode
uint32 iType(uint32 imm12, uint32 rs1, uint32 funct3, uint32 rd, uint32 opcode)
{
    return ((imm12 & 0xFFF) << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

} // namespace

void RV64Emitter::shiftAdd(uint n, bool uw, Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBA, uw ? XSTL_STRING("sh1add.uw, sh2add.uw, sh3add.uw: the Zba extension is not in the feature set")
                                               : XSTL_STRING("sh1add, sh2add, sh3add: the Zba extension is not in the feature set"));
    if (n < 1 || n > 3)
        XSTL_THROW(cException, XSTL_STRING("shiftAdd: the shift amount is not 1, 2 or 3"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    // SH1ADD funct3 010, SH2ADD 100, SH3ADD 110: funct3 is 2 * n
    const uint32 funct3 = 2 * n;
    putWord(rType(kFunct7Zba, (uint32)b, (uint32)a, funct3, (uint32)d, uw ? kOpOp32 : kOpOp));
}

void RV64Emitter::addUw(Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBA, XSTL_STRING("add.uw: the Zba extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    putWord(rType(kFunct7AddUw, (uint32)b, (uint32)a, 0, (uint32)d, kOpOp32));
}

void RV64Emitter::slliUw(Reg d, Reg a, uint shamt6)
{
    requireFeature(RiscvFeatures::FEAT_ZBA, XSTL_STRING("slli.uw: the Zba extension is not in the feature set"));
    if (shamt6 > 63)
        XSTL_THROW(cException, XSTL_STRING("slli.uw: the shift amount does not fit 6 bits"));
    checkReg(d);
    checkReg(a);
    putWord(iType(kImmSlliUw | shamt6, (uint32)a, 1, (uint32)d, kOpImm32));
}

void RV64Emitter::logicNeg(LogicNegOp op, Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("andn, orn, xnor: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    // ANDN funct3 111, ORN 110, XNOR 100
    const uint32 funct3 = op == LogicNegOp::ANDN ? 7 : (op == LogicNegOp::ORN ? 6 : 4);
    putWord(rType(kFunct7Negate, (uint32)b, (uint32)a, funct3, (uint32)d, kOpOp));
}

void RV64Emitter::count(CountOp op, bool w, Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("clz, ctz, cpop (and the W forms): the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    // The unary forms are OP-IMM with the whole funct12 as the immediate (CLZ 0x600, CTZ 0x601, CPOP 0x602, in the
    // order of the enum); the W forms are OP-IMM-32 with the same immediate
    putWord(iType(kFunct12Clz + (uint32)op, (uint32)s, 1, (uint32)d, w ? kOpImm32 : kOpImm));
}

void RV64Emitter::minMax(MinMaxOp op, Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("min, minu, max, maxu: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    // MIN funct3 100, MINU 101, MAX 110, MAXU 111: the enum order is the funct3 order from 4
    putWord(rType(kFunct7MinMax, (uint32)b, (uint32)a, 4 + (uint32)op, (uint32)d, kOpOp));
}

void RV64Emitter::rotate(bool left, bool w, Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("rol, ror, rolw, rorw: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    // ROL and ROLW funct3 001, ROR and RORW funct3 101
    putWord(rType(kFunct7Rotate, (uint32)b, (uint32)a, left ? 1 : 5, (uint32)d, w ? kOpOp32 : kOpOp));
}

void RV64Emitter::rotateImm(bool w, Reg d, Reg s, uint shamt)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("rori, roriw: the Zbb extension is not in the feature set"));
    // RORI: 6 bit amount in imm[5:0] under funct6 011000. RORIW: 5 bit amount under the same funct7 0110000
    const uint32 limit = w ? 31 : 63;
    if (shamt > limit)
        XSTL_THROW(cException, w ? XSTL_STRING("roriw: the shift amount does not fit 5 bits")
                                 : XSTL_STRING("rori: the shift amount does not fit 6 bits"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kImmRori | shamt, (uint32)s, 5, (uint32)d, w ? kOpImm32 : kOpImm));
}

void RV64Emitter::sextB(Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("sext.b: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kFunct12Sext8, (uint32)s, 1, (uint32)d, kOpImm));
}

void RV64Emitter::sextH(Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("sext.h: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kFunct12Sext16, (uint32)s, 1, (uint32)d, kOpImm));
}

void RV64Emitter::zextH(Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("zext.h: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    // RV64: PACKW d, s, zero (funct3 100, funct7 0000100, rs2 = x0)
    putWord(rType(kFunct7AddUw, 0, (uint32)s, 4, (uint32)d, kOpOp32));
}

void RV64Emitter::rev8(Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("rev8: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kFunct12Rev8, (uint32)s, 5, (uint32)d, kOpImm));
}

void RV64Emitter::orcB(Reg d, Reg s)
{
    requireFeature(RiscvFeatures::FEAT_ZBB, XSTL_STRING("orc.b: the Zbb extension is not in the feature set"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kFunct12OrcB, (uint32)s, 5, (uint32)d, kOpImm));
}

// ---- Zbs and Zicond: not natively verified (the test machine lacks these extensions) ----

void RV64Emitter::bclr(Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bclr: the Zbs extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    putWord(rType(kFunct7Zbs, (uint32)b, (uint32)a, 1, (uint32)d, kOpOp));
}

void RV64Emitter::bext(Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bext: the Zbs extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    putWord(rType(kFunct7Zbs, (uint32)b, (uint32)a, 5, (uint32)d, kOpOp));
}

void RV64Emitter::binv(Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("binv: the Zbs extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    putWord(rType(kFunct7Binv, (uint32)b, (uint32)a, 1, (uint32)d, kOpOp));
}

void RV64Emitter::bset(Reg d, Reg a, Reg b)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bset: the Zbs extension is not in the feature set"));
    checkReg(d);
    checkReg(a);
    checkReg(b);
    putWord(rType(kFunct7Bset, (uint32)b, (uint32)a, 1, (uint32)d, kOpOp));
}

void RV64Emitter::bclri(Reg d, Reg s, uint bit6)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bclri: the Zbs extension is not in the feature set"));
    if (bit6 > 63)
        XSTL_THROW(cException, XSTL_STRING("bclri: the bit index does not fit 6 bits"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kImmBclr | bit6, (uint32)s, 1, (uint32)d, kOpImm));
}

void RV64Emitter::bexti(Reg d, Reg s, uint bit6)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bexti: the Zbs extension is not in the feature set"));
    if (bit6 > 63)
        XSTL_THROW(cException, XSTL_STRING("bexti: the bit index does not fit 6 bits"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kImmBclr | bit6, (uint32)s, 5, (uint32)d, kOpImm));
}

void RV64Emitter::binvi(Reg d, Reg s, uint bit6)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("binvi: the Zbs extension is not in the feature set"));
    if (bit6 > 63)
        XSTL_THROW(cException, XSTL_STRING("binvi: the bit index does not fit 6 bits"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kImmBinv | bit6, (uint32)s, 1, (uint32)d, kOpImm));
}

void RV64Emitter::bseti(Reg d, Reg s, uint bit6)
{
    requireFeature(RiscvFeatures::FEAT_ZBS, XSTL_STRING("bseti: the Zbs extension is not in the feature set"));
    if (bit6 > 63)
        XSTL_THROW(cException, XSTL_STRING("bseti: the bit index does not fit 6 bits"));
    checkReg(d);
    checkReg(s);
    putWord(iType(kImmBset | bit6, (uint32)s, 1, (uint32)d, kOpImm));
}

void RV64Emitter::czeroEqz(Reg d, Reg value, Reg cond)
{
    requireFeature(RiscvFeatures::FEAT_ZICOND, XSTL_STRING("czero.eqz: the Zicond extension is not in the feature set"));
    checkReg(d);
    checkReg(value);
    checkReg(cond);
    // CZERO.EQZ funct3 101: rd = cond == 0 ? 0 : value
    putWord(rType(kFunct7Zicond, (uint32)cond, (uint32)value, 5, (uint32)d, kOpOp));
}

void RV64Emitter::czeroNez(Reg d, Reg value, Reg cond)
{
    requireFeature(RiscvFeatures::FEAT_ZICOND, XSTL_STRING("czero.nez: the Zicond extension is not in the feature set"));
    checkReg(d);
    checkReg(value);
    checkReg(cond);
    // CZERO.NEZ funct3 111: rd = cond != 0 ? 0 : value
    putWord(rType(kFunct7Zicond, (uint32)cond, (uint32)value, 7, (uint32)d, kOpOp));
}

} // namespace rv64
