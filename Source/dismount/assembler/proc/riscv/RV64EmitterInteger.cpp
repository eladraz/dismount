/*
 * RV64EmitterInteger.cpp
 *
 * The integer group of the typed RV64 emitter (see RV64Emitter.h): the register-immediate, register-register and
 * W forms, the loads and stores, and the pseudo instructions of the specification. The formats are those of the RISC-V
 * unprivileged specification: R, I and S (chapter "RV32I Base Integer Instruction Set"), the shift forms of "RV64I
 * Base Integer Instruction Set", the M, Zba and Zbb encodings of their chapters, and the pseudoinstructions of
 * "RV32/64G Instruction Set Listings". One word is written per instruction. The constants are in
 * RV64EmitterConstants.cpp.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

namespace rv64 {

namespace {

const uint32 kOpcodeLoad   = 0x03;
const uint32 kOpcodeImm    = 0x13;
const uint32 kOpcodeStore  = 0x23;
const uint32 kOpcodeOp     = 0x33;
const uint32 kOpcodeOpImmW = 0x1b;
const uint32 kOpcodeOpW    = 0x3b;

// funct3 and funct7 of RegOp and of RegOpW, by the enum order
const uint32 kRegOpF3[]  = { 0, 0, 1, 2, 3, 4, 5, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7 };
const uint32 kRegOpF7[]  = { 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00,
                             0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01 };
const uint32 kRegOpWF3[] = { 0, 0, 1, 5, 5, 0, 4, 5, 6, 7 };
const uint32 kRegOpWF7[] = { 0x00, 0x20, 0x00, 0x00, 0x20, 0x01, 0x01, 0x01, 0x01, 0x01 };

// R-type: funct7, rs2, rs1, funct3, rd, opcode
uint32 encodeR(uint32 f7, uint32 rs2, uint32 rs1, uint32 f3, uint32 rd, uint32 opcode)
{
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opcode;
}

// I-type: the 12 bit field of imm (the caller checks the range), rs1, funct3, rd, opcode
uint32 encodeI(int64 imm, uint32 rs1, uint32 f3, uint32 rd, uint32 opcode)
{
    return (((uint32)imm & 0xfff) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opcode;
}

// S-type: imm[11:5] in bits 31..25, rs2, rs1, funct3, imm[4:0] in bits 11..7, opcode
uint32 encodeS(int64 imm, uint32 rs2, uint32 rs1, uint32 f3, uint32 opcode)
{
    const uint32 field = (uint32)imm & 0xfff;
    return ((field >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | ((field & 0x1f) << 7) | opcode;
}

// Shift forms: bits 31..26 are hi6 (0x00 SLLI and SRLI, 0x10 SRAI, 0x18 RORI, 0x02 SLLI.UW), bits 25..20 the shamt
uint32 encodeShift(uint32 hi6, uint32 shamt, uint32 rs1, uint32 f3, uint32 rd, uint32 opcode)
{
    return (hi6 << 26) | (shamt << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opcode;
}

} // namespace

// ---- Register-immediate, register-register and W forms ----

void RV64Emitter::opImm(ImmOp op, Reg d, Reg s, int64 imm12)
{
    checkReg(d); checkReg(s);
    if (!fitsImm12(imm12))
        fail(XSTL_STRING("opImm: the immediate is not a 12 bit signed value"));
    putWord(encodeI(imm12, (uint32)s, (uint32)op, (uint32)d, kOpcodeImm));
}

void RV64Emitter::shiftImm(ShiftOp op, Reg d, Reg s, uint shamt6)
{
    checkReg(d); checkReg(s);
    if (shamt6 > 63)
        fail(XSTL_STRING("shiftImm: the shift amount is above 63"));
    switch (op)
    {
    case ShiftOp::SLLI: putWord(encodeShift(0x00, shamt6, (uint32)s, 1, (uint32)d, kOpcodeImm)); break;
    case ShiftOp::SRLI: putWord(encodeShift(0x00, shamt6, (uint32)s, 5, (uint32)d, kOpcodeImm)); break;
    case ShiftOp::SRAI: putWord(encodeShift(0x10, shamt6, (uint32)s, 5, (uint32)d, kOpcodeImm)); break;
    default: fail(XSTL_STRING("shiftImm: unknown operation"));
    }
}

void RV64Emitter::opImmW(ImmOpW op, Reg d, Reg s, int64 imm)
{
    checkReg(d); checkReg(s);
    if (op == ImmOpW::ADDIW)
    {
        if (!fitsImm12(imm))
            fail(XSTL_STRING("opImmW: the ADDIW immediate is not a 12 bit signed value"));
        putWord(encodeI(imm, (uint32)s, 0, (uint32)d, kOpcodeOpImmW));
        return;
    }
    if (imm < 0 || imm > 31)
        fail(XSTL_STRING("opImmW: the shift amount is not 0..31"));
    const uint32 f3 = (op == ImmOpW::SLLIW) ? 1 : 5;
    const uint32 f7 = (op == ImmOpW::SRAIW) ? 0x20 : 0x00;
    putWord(encodeR(f7, (uint32)imm, (uint32)s, f3, (uint32)d, kOpcodeOpImmW));
}

void RV64Emitter::op(RegOp op, Reg d, Reg a, Reg b)
{
    checkReg(d); checkReg(a); checkReg(b);
    const uint index = (uint)op;
    putWord(encodeR(kRegOpF7[index], (uint32)b, (uint32)a, kRegOpF3[index], (uint32)d, kOpcodeOp));
}

void RV64Emitter::opW(RegOpW op, Reg d, Reg a, Reg b)
{
    checkReg(d); checkReg(a); checkReg(b);
    const uint index = (uint)op;
    putWord(encodeR(kRegOpWF7[index], (uint32)b, (uint32)a, kRegOpWF3[index], (uint32)d, kOpcodeOpW));
}

// ---- Loads and stores ----

void RV64Emitter::load(Width width, bool isUnsigned, Reg d, Reg base, int64 imm12)
{
    checkReg(d); checkReg(base);
    if (!fitsImm12(imm12))
        fail(XSTL_STRING("load: the offset is not a 12 bit signed value"));
    if (width == WD && isUnsigned)
        fail(XSTL_STRING("load: there is no unsigned doubleword load"));
    putWord(encodeI(imm12, (uint32)base, (uint32)width | (isUnsigned ? 4u : 0u), (uint32)d, kOpcodeLoad));
}

void RV64Emitter::store(Width width, Reg s, Reg base, int64 imm12)
{
    checkReg(s); checkReg(base);
    if (!fitsImm12(imm12))
        fail(XSTL_STRING("store: the offset is not a 12 bit signed value"));
    putWord(encodeS(imm12, (uint32)s, (uint32)base, (uint32)width, kOpcodeStore));
}

// ---- Pseudo instructions ----

void RV64Emitter::mv(Reg d, Reg s)
{
    opImm(ImmOp::ADDI, d, s, 0);
}

void RV64Emitter::notOp(Reg d, Reg s)
{
    opImm(ImmOp::XORI, d, s, -1);
}

void RV64Emitter::neg(Reg d, Reg s)
{
    op(RegOp::SUB, d, ZERO, s);
}

void RV64Emitter::seqz(Reg d, Reg s)
{
    opImm(ImmOp::SLTIU, d, s, 1);
}

void RV64Emitter::snez(Reg d, Reg s)
{
    op(RegOp::SLTU, d, ZERO, s);
}

void RV64Emitter::sextW(Reg d, Reg s)
{
    opImmW(ImmOpW::ADDIW, d, s, 0);
}

void RV64Emitter::zextW(Reg d, Reg s)
{
    if (hasFeature(RiscvFeatures::FEAT_ZBA))
    {
        checkReg(d); checkReg(s);
        putWord(encodeR(0x04, 0, (uint32)s, 0, (uint32)d, kOpcodeOpW));   // add.uw d, s, zero
        return;
    }
    shiftImm(ShiftOp::SLLI, d, s, 32);
    shiftImm(ShiftOp::SRLI, d, d, 32);
}

} // namespace rv64
