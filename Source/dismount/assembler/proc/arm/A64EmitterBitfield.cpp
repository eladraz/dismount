/*
 * A64EmitterBitfield.cpp
 *
 * Implementation file. The bitfield moves (SBFM, BFM and UBFM and their
 * aliases: LSL, LSR and ASR by immediate, UBFX, SBFX, BFXIL, BFI and the
 * extends) of the typed AArch64 emitter (see A64Emitter.h). The encodings are
 * from the Arm ARM (DDI 0487), chapter C6.2 Bitfield, one formula per method:
 * the bitfield base words are below, and each method ORs in its fields.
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

// Bitfield (C6, Bitfield): sf opc 100110 N immr imms Rn Rd. opc is 00 SBFM, 01 BFM, 10 UBFM; N equals sf
const uint32 kSbfm       = 0x13000000;
const uint32 kBfm        = 0x33000000;
const uint32 kUbfm       = 0x53000000;

// Throw message when the field lsb + bits does not fit in size (bits is at least 1)
void requireField(uint lsb, uint bits, uint size, const character* message)
{
    if (bits == 0 || lsb > size || bits > size - lsb)
        XSTL_THROW(cException, message);
}

// A bitfield instruction word: the base opc, N equal to sf, immr, imms
uint32 bitfieldWord(uint32 base, Width width, Reg rd, Reg rn, uint immr, uint imms)
{
    return sfBit(width) | base | (sfBit(width) >> 9) | ((uint32)immr << 16) | ((uint32)imms << 10) |
           ((uint32)rn << 5) | (uint32)rd;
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

} // namespace a64
