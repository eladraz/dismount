/*
 * A64EmitterBits.cpp
 *
 * Implementation file. The bitfield, conditional select and compare, add with
 * carry, multiply and divide, and the one source data processing instructions
 * of the typed AArch64 emitter (see A64Emitter.h). The encodings are from the
 * Arm ARM (DDI 0487), chapter C6, one formula per method: the bases below are
 * the instruction words with every field zero, and each method ORs in its
 * fields.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

namespace {

// Bitfield (C6, Bitfield): sf opc 100110 N immr imms Rn Rd. opc is 00 SBFM, 01 BFM, 10 UBFM; N equals sf
const uint32 kSbfm       = 0x13000000;
const uint32 kBfm        = 0x33000000;
const uint32 kUbfm       = 0x53000000;
// Extract (C6, Extract): sf 00 100111 N 0 Rm imms Rn Rd
const uint32 kExtr       = 0x13800000;
// Data-processing (2 source) (C6): sf 0 0 11010110 Rm opcode Rn Rd. LSLV..RORV and the divides
const uint32 kDp2        = 0x1AC00000;
const uint32 kUdivOpc    = 2;     // opcode 000010
const uint32 kSdivOpc    = 3;     // opcode 000011
const uint32 kShiftOpc   = 8;     // opcode 001000 (LSLV), then LSRV, ASRV, RORV
// Conditional select (C6): sf op 0 11010100 Rm cond 0 op2 Rn Rd. op 1 is CSINV/CSNEG; op2 1 is CSINC/CSNEG
const uint32 kCondSel    = 0x1A800000;
// Conditional compare (C6): sf op 1 11010010 imm5 or Rm, cond, 1 or 0 at bit 11 (immediate or register), Rn 0 nzcv
const uint32 kCondCmpCcmn = 0x3A400000;
const uint32 kCondCmpCcmp = 0x40000000;   // op
const uint32 kCondCmpImm  = 0x800;        // bit 11
// Add with carry (C6): sf op S 11010000 Rm 000000 Rn Rd. op 1 is SBC, S 1 sets the flags
const uint32 kAdc        = 0x1A000000;
const uint32 kAdcs       = 0x3A000000;
const uint32 kSbc        = 0x5A000000;
const uint32 kSbcs       = 0x7A000000;
// Data-processing (3 source) (C6): sf op54 11011 op31 Rm o0 Ra Rn Rd
const uint32 kMadd       = 0x1B000000;
const uint32 kMsubBit    = 0x8000;       // o0
const uint32 kSmaddl     = 0x9B200000;   // op31 001, sf 1
const uint32 kUmaddl     = 0x9BA00000;   // op31 101, sf 1
const uint32 kSmulh      = 0x9B407C00;   // op31 010, Ra 31
const uint32 kUmulh      = 0x9BC07C00;   // op31 110, Ra 31
// Data-processing (1 source) (C6): sf 1 0 11010110 00000 opcode Rn Rd
const uint32 kDp1        = 0x5AC00000;
const uint32 kRbitOpc    = 0;
const uint32 kRev16Opc   = 1;
const uint32 kRev32Opc   = 2;     // REV (W) and REV32 (X)
const uint32 kRev64Opc   = 3;     // REV (X)
const uint32 kClzOpc     = 4;
const uint32 kClsOpc     = 5;

// The size of the register in bits
uint regBits(Width width)
{
    return width == Width::X ? 64 : 32;
}

// Throw message when value is not below limit
void requireBelow(uint value, uint limit, const character* message)
{
    if (value >= limit)
        XSTL_THROW(cException, message);
}

// Throw message when the field lsb + bits does not fit in size (bits is at least 1)
void requireField(uint lsb, uint bits, uint size, const character* message)
{
    if (bits == 0 || lsb > size || bits > size - lsb)
        XSTL_THROW(cException, message);
}

// The sf bit of a width
uint32 sfBit(Width width)
{
    return (uint32)width << 31;
}

// A bitfield instruction word: the base opc, N equal to sf, immr, imms
uint32 bitfieldWord(uint32 base, Width width, Reg rd, Reg rn, uint immr, uint imms)
{
    return sfBit(width) | base | (sfBit(width) >> 9) | ((uint32)immr << 16) | ((uint32)imms << 10) |
           ((uint32)rn << 5) | (uint32)rd;
}

// A conditional select word: op selects CSINV and CSNEG, op2 selects CSINC and CSNEG
uint32 condSelectWord(Width width, uint32 op, uint32 op2, Reg rd, Reg rn, Reg rm, Cond cond)
{
    return sfBit(width) | kCondSel | (op << 30) | ((uint32)rm << 16) | ((uint32)cond << 12) |
           (op2 << 10) | ((uint32)rn << 5) | (uint32)rd;
}

// The inverse of a condition (the low bit of the cond field); AL is not inverted
Cond invertCond(Cond cond)
{
    return (Cond)((uint32)cond ^ 1);
}

// A conditional compare word: isCcmp selects CCMP over CCMN, isImm selects the 5 bit immediate over Rm
uint32 condCompareWord(Width width, bool isCcmp, bool isImm, uint32 field, Reg rn, uint nzcv, Cond cond)
{
    return sfBit(width) | kCondCmpCcmn | (isCcmp ? kCondCmpCcmp : 0) | (isImm ? kCondCmpImm : 0) |
           (field << 16) | ((uint32)cond << 12) | ((uint32)rn << 5) | nzcv;
}

// A data-processing (2 source) word with the opcode of the instruction
uint32 dp2Word(Width width, uint32 opcode, Reg rd, Reg rn, Reg rm)
{
    return sfBit(width) | kDp2 | ((uint32)rm << 16) | (opcode << 10) | ((uint32)rn << 5) | (uint32)rd;
}

// A data-processing (1 source) word with the opcode of the instruction
uint32 dp1Word(Width width, uint32 opcode, Reg rd, Reg rn)
{
    return sfBit(width) | kDp1 | (opcode << 10) | ((uint32)rn << 5) | (uint32)rd;
}

} // anonymous namespace

// ---- Bitfield (C6.2 Bitfield): immr and imms are below the register size ----

void A64Emitter::sbfm(Width width, Reg rd, Reg rn, uint immr, uint imms)
{
    checkReg(rd);
    checkReg(rn);
    requireBelow(immr, regBits(width), XSTL_STRING("sbfm: immr is not below the register size"));
    requireBelow(imms, regBits(width), XSTL_STRING("sbfm: imms is not below the register size"));
    putWord(bitfieldWord(kSbfm, width, rd, rn, immr, imms));
}

void A64Emitter::bfm(Width width, Reg rd, Reg rn, uint immr, uint imms)
{
    checkReg(rd);
    checkReg(rn);
    requireBelow(immr, regBits(width), XSTL_STRING("bfm: immr is not below the register size"));
    requireBelow(imms, regBits(width), XSTL_STRING("bfm: imms is not below the register size"));
    putWord(bitfieldWord(kBfm, width, rd, rn, immr, imms));
}

void A64Emitter::ubfm(Width width, Reg rd, Reg rn, uint immr, uint imms)
{
    checkReg(rd);
    checkReg(rn);
    requireBelow(immr, regBits(width), XSTL_STRING("ubfm: immr is not below the register size"));
    requireBelow(imms, regBits(width), XSTL_STRING("ubfm: imms is not below the register size"));
    putWord(bitfieldWord(kUbfm, width, rd, rn, immr, imms));
}

// LSL #shift is UBFM with immr = -shift mod size and imms = size - 1 - shift
void A64Emitter::lslImm(Width width, Reg rd, Reg rn, uint shift)
{
    const uint size = regBits(width);
    checkReg(rd);
    checkReg(rn);
    requireBelow(shift, size, XSTL_STRING("lslImm: shift is not below the register size"));
    putWord(bitfieldWord(kUbfm, width, rd, rn, (size - shift) % size, size - 1 - shift));
}

// LSR #shift is UBFM with imms = size - 1
void A64Emitter::lsrImm(Width width, Reg rd, Reg rn, uint shift)
{
    checkReg(rd);
    checkReg(rn);
    requireBelow(shift, regBits(width), XSTL_STRING("lsrImm: shift is not below the register size"));
    putWord(bitfieldWord(kUbfm, width, rd, rn, shift, regBits(width) - 1));
}

// ASR #shift is SBFM with imms = size - 1
void A64Emitter::asrImm(Width width, Reg rd, Reg rn, uint shift)
{
    checkReg(rd);
    checkReg(rn);
    requireBelow(shift, regBits(width), XSTL_STRING("asrImm: shift is not below the register size"));
    putWord(bitfieldWord(kSbfm, width, rd, rn, shift, regBits(width) - 1));
}

// UBFX and SBFX extract bits lsb..lsb+bits-1: immr = lsb, imms = lsb + bits - 1
void A64Emitter::ubfx(Width width, Reg rd, Reg rn, uint lsb, uint bits)
{
    checkReg(rd);
    checkReg(rn);
    requireField(lsb, bits, regBits(width), XSTL_STRING("ubfx: the field does not fit in the register"));
    putWord(bitfieldWord(kUbfm, width, rd, rn, lsb, lsb + bits - 1));
}

void A64Emitter::sbfx(Width width, Reg rd, Reg rn, uint lsb, uint bits)
{
    checkReg(rd);
    checkReg(rn);
    requireField(lsb, bits, regBits(width), XSTL_STRING("sbfx: the field does not fit in the register"));
    putWord(bitfieldWord(kSbfm, width, rd, rn, lsb, lsb + bits - 1));
}

// BFXIL copies the bits lsb..lsb+bits-1 to the bottom of rd: BFM with immr = lsb, imms = lsb + bits - 1
void A64Emitter::bfxil(Width width, Reg rd, Reg rn, uint lsb, uint bits)
{
    checkReg(rd);
    checkReg(rn);
    requireField(lsb, bits, regBits(width), XSTL_STRING("bfxil: the field does not fit in the register"));
    putWord(bitfieldWord(kBfm, width, rd, rn, lsb, lsb + bits - 1));
}

// BFI inserts the bottom bits of rn at lsb: BFM with immr = -lsb mod size, imms = bits - 1
void A64Emitter::bfi(Width width, Reg rd, Reg rn, uint lsb, uint bits)
{
    const uint size = regBits(width);
    checkReg(rd);
    checkReg(rn);
    requireField(lsb, bits, size, XSTL_STRING("bfi: the field does not fit in the register"));
    putWord(bitfieldWord(kBfm, width, rd, rn, (size - lsb) % size, bits - 1));
}

// The sign and zero extensions are the bitfield moves 0..7, 0..15 and 0..31 (SXTW is X only)
void A64Emitter::sxtb(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(bitfieldWord(kSbfm, width, rd, rn, 0, 7));
}

void A64Emitter::sxth(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(bitfieldWord(kSbfm, width, rd, rn, 0, 15));
}

void A64Emitter::sxtw(Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(bitfieldWord(kSbfm, Width::X, rd, rn, 0, 31));
}

void A64Emitter::uxtb(Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(bitfieldWord(kUbfm, Width::W, rd, rn, 0, 7));
}

void A64Emitter::uxth(Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(bitfieldWord(kUbfm, Width::W, rd, rn, 0, 15));
}

// ---- Extract and variable shifts (C6.2) ----

// EXTR: the register of rn:rm from bit lsb, lsb below the register size
void A64Emitter::extr(Width width, Reg rd, Reg rn, Reg rm, uint lsb)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    requireBelow(lsb, regBits(width), XSTL_STRING("extr: lsb is not below the register size"));
    putWord(sfBit(width) | kExtr | (sfBit(width) >> 9) | ((uint32)rm << 16) | ((uint32)lsb << 10) |
            ((uint32)rn << 5) | (uint32)rd);
}

// LSLV, LSRV, ASRV, RORV: the opcode is 8 plus the shift type
void A64Emitter::shiftVar(Shift shift, Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(dp2Word(width, kShiftOpc + (uint32)shift, rd, rn, rm));
}

// ---- Conditional select and compare (C6.2) ----

void A64Emitter::csel(Width width, Reg rd, Reg rn, Reg rm, Cond cond)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(condSelectWord(width, 0, 0, rd, rn, rm, cond));
}

void A64Emitter::csinc(Width width, Reg rd, Reg rn, Reg rm, Cond cond)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(condSelectWord(width, 0, 1, rd, rn, rm, cond));
}

void A64Emitter::csinv(Width width, Reg rd, Reg rn, Reg rm, Cond cond)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(condSelectWord(width, 1, 0, rd, rn, rm, cond));
}

void A64Emitter::csneg(Width width, Reg rd, Reg rn, Reg rm, Cond cond)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(condSelectWord(width, 1, 1, rd, rn, rm, cond));
}

// CSET is CSINC Rd, ZR, ZR with the inverted condition; AL has no inverse
void A64Emitter::cset(Width width, Reg rd, Cond cond)
{
    checkReg(rd);
    if (cond == Cond::AL)
        XSTL_THROW(cException, XSTL_STRING("cset: the condition AL has no inverse"));
    putWord(condSelectWord(width, 0, 1, rd, ZR, ZR, invertCond(cond)));
}

// CSETM is CSINV Rd, ZR, ZR with the inverted condition; AL has no inverse
void A64Emitter::csetm(Width width, Reg rd, Cond cond)
{
    checkReg(rd);
    if (cond == Cond::AL)
        XSTL_THROW(cException, XSTL_STRING("csetm: the condition AL has no inverse"));
    putWord(condSelectWord(width, 1, 0, rd, ZR, ZR, invertCond(cond)));
}

void A64Emitter::ccmpImm(Width width, Reg rn, uint imm5, uint nzcv, Cond cond)
{
    checkReg(rn);
    requireBelow(imm5, 32, XSTL_STRING("ccmpImm: imm5 is above 31"));
    requireBelow(nzcv, 16, XSTL_STRING("ccmpImm: nzcv is above 15"));
    putWord(condCompareWord(width, true, true, imm5, rn, nzcv, cond));
}

void A64Emitter::ccmpReg(Width width, Reg rn, Reg rm, uint nzcv, Cond cond)
{
    checkReg(rn);
    checkReg(rm);
    requireBelow(nzcv, 16, XSTL_STRING("ccmpReg: nzcv is above 15"));
    putWord(condCompareWord(width, true, false, rm, rn, nzcv, cond));
}

void A64Emitter::ccmnImm(Width width, Reg rn, uint imm5, uint nzcv, Cond cond)
{
    checkReg(rn);
    requireBelow(imm5, 32, XSTL_STRING("ccmnImm: imm5 is above 31"));
    requireBelow(nzcv, 16, XSTL_STRING("ccmnImm: nzcv is above 15"));
    putWord(condCompareWord(width, false, true, imm5, rn, nzcv, cond));
}

void A64Emitter::ccmnReg(Width width, Reg rn, Reg rm, uint nzcv, Cond cond)
{
    checkReg(rn);
    checkReg(rm);
    requireBelow(nzcv, 16, XSTL_STRING("ccmnReg: nzcv is above 15"));
    putWord(condCompareWord(width, false, false, rm, rn, nzcv, cond));
}

// ---- Add with carry (C6.2) ----

void A64Emitter::adc(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(sfBit(width) | kAdc | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::adcs(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(sfBit(width) | kAdcs | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::sbc(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(sfBit(width) | kSbc | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::sbcs(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(sfBit(width) | kSbcs | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

// ---- Multiply and divide (C6.2) ----

void A64Emitter::madd(Width width, Reg rd, Reg rn, Reg rm, Reg ra)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkReg(ra);
    putWord(sfBit(width) | kMadd | ((uint32)rm << 16) | ((uint32)ra << 10) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::msub(Width width, Reg rd, Reg rn, Reg rm, Reg ra)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkReg(ra);
    putWord(sfBit(width) | kMadd | kMsubBit | ((uint32)rm << 16) | ((uint32)ra << 10) | ((uint32)rn << 5) |
            (uint32)rd);
}

// SMADDL and UMADDL: rd and ra are X registers, rn and rm are the W register numbers
void A64Emitter::smaddl(Reg rd, Reg rn, Reg rm, Reg ra)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkReg(ra);
    putWord(kSmaddl | ((uint32)rm << 16) | ((uint32)ra << 10) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::umaddl(Reg rd, Reg rn, Reg rm, Reg ra)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkReg(ra);
    putWord(kUmaddl | ((uint32)rm << 16) | ((uint32)ra << 10) | ((uint32)rn << 5) | (uint32)rd);
}

// SMULH and UMULH have no accumulator: the Ra field is 31
void A64Emitter::smulh(Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(kSmulh | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::umulh(Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(kUmulh | ((uint32)rm << 16) | ((uint32)rn << 5) | (uint32)rd);
}

void A64Emitter::sdiv(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(dp2Word(width, kSdivOpc, rd, rn, rm));
}

void A64Emitter::udiv(Width width, Reg rd, Reg rn, Reg rm)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    putWord(dp2Word(width, kUdivOpc, rd, rn, rm));
}

// ---- Bit and byte reversal, count (C6.2 Data-processing (1 source)) ----

void A64Emitter::rbit(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(width, kRbitOpc, rd, rn));
}

void A64Emitter::rev16(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(width, kRev16Opc, rd, rn));
}

// REV is the 32 bit reversal for W and the 64 bit reversal for X
void A64Emitter::rev(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(width, width == Width::X ? kRev64Opc : kRev32Opc, rd, rn));
}

// REV32 reverses the words of an X register (the W form is REV)
void A64Emitter::rev32(Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(Width::X, kRev32Opc, rd, rn));
}

void A64Emitter::clz(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(width, kClzOpc, rd, rn));
}

void A64Emitter::cls(Width width, Reg rd, Reg rn)
{
    checkReg(rd);
    checkReg(rn);
    putWord(dp1Word(width, kClsOpc, rd, rn));
}

} // namespace a64
