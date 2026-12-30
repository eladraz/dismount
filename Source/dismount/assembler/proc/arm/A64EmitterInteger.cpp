/*
 * A64EmitterInteger.cpp
 *
 * Implementation file. The integer arithmetic, logic and immediate moves of
 * the typed AArch64 emitter (see A64Emitter.h): ADD and SUB (immediate,
 * shifted and extended register, with the flag setting forms and the CMP, CMN
 * and NEG aliases), the logical shifted and immediate forms with the MOV alias,
 * the logical immediate (bitmask) encoder, MOVZ, MOVN, MOVK and moveImmediate.
 * The encodings are from the Arm ARM (DDI 0487), chapter C6, one formula per
 * method (the base constant and the named fields).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

namespace {

// The base words (every field zero). sf is bit 31, the op/S bits are 30/29, the shift field 23..22
const uint32 kAddImm      = 0x11000000;   // ADD (immediate); SUB sets op (bit 30), ADDS/SUBS set S (bit 29)
const uint32 kSubImm      = 0x51000000;
const uint32 kAddsImm     = 0x31000000;
const uint32 kSubsImm     = 0x71000000;
const uint32 kAddShift    = 0x0B000000;   // ADD (shifted register)
const uint32 kSubShift    = 0x4B000000;
const uint32 kAddsShift   = 0x2B000000;
const uint32 kSubsShift   = 0x6B000000;
const uint32 kAddExt      = 0x0B200000;   // ADD (extended register): bit 21 set
const uint32 kSubExt      = 0x4B200000;
const uint32 kAddsExt     = 0x2B200000;
const uint32 kSubsExt     = 0x6B200000;
const uint32 kLogicShift  = 0x0A000000;   // AND/BIC/ORR/ORN/EOR/EON/ANDS/BICS (shifted): opc in 30..29, N bit 21
const uint32 kLogicImm    = 0x12000000;   // AND/ORR/EOR/ANDS (immediate): opc in 30..29, N bit 22
const uint32 kMovz        = 0x52800000;   // MOVZ: opc 10
const uint32 kMovn        = 0x12800000;   // MOVN: opc 00
const uint32 kMovk        = 0x72800000;   // MOVK: opc 11

const uint32 kOpcAnd      = 0;            // opc values of the logical instructions
const uint32 kOpcOrr      = 1;
const uint32 kOpcEor      = 2;
const uint32 kOpcAnds     = 3;
const uint32 kNegateBit   = 1u << 21;     // N bit of the shifted logical form (BIC, ORN, EON, BICS)

// The data size in bits of a width
uint dataSize(Width width)
{
    return width == Width::X ? 64 : 32;
}

// The sf bit: 1 for the X width
uint32 sfBit(Width width)
{
    return (uint32)width << 31;
}

// The low n bits set (n up to 64)
uint64 lowBits(uint n)
{
    return n >= 64 ? ~(uint64)0 : (((uint64)1 << n) - 1);
}

// The value of x rotated right by rot within an element of e bits (x is already in the element)
uint64 rotateRight(uint64 x, uint rot, uint e)
{
    if (rot == 0)
        return x;
    return ((x >> rot) | (x << (e - rot))) & lowBits(e);
}

// The number of zero bits below the lowest one bit of x (x is not zero): a binary search over the halves
uint countTrailingZeros64(uint64 x)
{
    uint count = 0;
    if ((x & 0xFFFFFFFFu) == 0) { count += 32; x >>= 32; }
    if ((x & 0xFFFFu) == 0)     { count += 16; x >>= 16; }
    if ((x & 0xFFu) == 0)       { count += 8;  x >>= 8; }
    if ((x & 0xFu) == 0)        { count += 4;  x >>= 4; }
    if ((x & 0x3u) == 0)        { count += 2;  x >>= 2; }
    if ((x & 0x1u) == 0)        { count += 1; }
    return count;
}

// Throw when a shift amount is not below the data size of the width
void checkAmount(Width width, uint amount, const character* message)
{
    if (amount >= dataSize(width))
        XSTL_THROW(cException, message);
}

// Throw for the ROR shift, which the add, subtract and their aliases do not have
void checkNotRor(Shift shift, const character* message)
{
    if (shift == Shift::ROR)
        XSTL_THROW(cException, message);
}

// The add/subtract immediate word: base, sf, sh (lsl12), imm12, Rn and Rd
uint32 immediateWord(uint32 base, Width width, bool lsl12, uint imm12, Reg rn, Reg rd)
{
    return base | sfBit(width) | ((uint32)lsl12 << 22) | ((uint32)imm12 << 10) | ((uint32)rn << 5) | (uint32)rd;
}

// The shifted register word: base, sf, shift, Rm, amount, Rn and Rd
uint32 shiftedWord(uint32 base, Width width, Reg rd, Reg rn, Reg rm, Shift shift, uint amount)
{
    return base | sfBit(width) | ((uint32)shift << 22) | ((uint32)rm << 16) | (amount << 10) | ((uint32)rn << 5) | (uint32)rd;
}

// The extended register word: base, sf, Rm, option (the Extend value), amount (0..4), Rn and Rd
uint32 extendedWord(uint32 base, Width width, Reg rd, Reg rn, Reg rm, Extend extend, uint amount)
{
    return base | sfBit(width) | ((uint32)rm << 16) | ((uint32)extend << 13) | (amount << 10) | ((uint32)rn << 5) | (uint32)rd;
}

// Throw for the extend forms the W width does not have: UXTX and SXTX (option 011 and 111) are the 64 bit forms
void checkExtend(Width width, Extend extend, const character* message)
{
    if (width == Width::W && (extend == Extend::UXTX || extend == Extend::SXTX))
        XSTL_THROW(cException, message);
}

// Halfword index of a value
uint16 halfword(uint64 value, uint index)
{
    return (uint16)(value >> (16 * index));
}

} // anonymous namespace

// ---- Add and subtract, immediate ----

void A64Emitter::addImm(Width width, Reg rd, Reg rn, uint imm12, bool lsl12, bool setFlags)
{
    checkReg(rd, !setFlags);
    checkReg(rn, true);
    if (imm12 > 4095)
        fail(XSTL_STRING("addImm: the immediate is above 4095"));
    putWord(immediateWord(setFlags ? kAddsImm : kAddImm, width, lsl12, imm12, rn, rd));
}

void A64Emitter::subImm(Width width, Reg rd, Reg rn, uint imm12, bool lsl12, bool setFlags)
{
    checkReg(rd, !setFlags);
    checkReg(rn, true);
    if (imm12 > 4095)
        fail(XSTL_STRING("subImm: the immediate is above 4095"));
    putWord(immediateWord(setFlags ? kSubsImm : kSubImm, width, lsl12, imm12, rn, rd));
}

// CMP is SUBS with Rd = ZR, CMN is ADDS with Rd = ZR
void A64Emitter::cmpImm(Width width, Reg rn, uint imm12, bool lsl12)
{
    subImm(width, ZR, rn, imm12, lsl12, true);
}

void A64Emitter::cmnImm(Width width, Reg rn, uint imm12, bool lsl12)
{
    addImm(width, ZR, rn, imm12, lsl12, true);
}

// ---- Add and subtract, shifted register (all 31 are ZR) ----

void A64Emitter::addReg(Width width, Reg rd, Reg rn, Reg rm, Shift shift, uint amount, bool setFlags)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkNotRor(shift, XSTL_STRING("addReg: ROR is not a shift of ADD"));
    checkAmount(width, amount, XSTL_STRING("addReg: the shift amount is not below the width"));
    putWord(shiftedWord(setFlags ? kAddsShift : kAddShift, width, rd, rn, rm, shift, amount));
}

void A64Emitter::subReg(Width width, Reg rd, Reg rn, Reg rm, Shift shift, uint amount, bool setFlags)
{
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkNotRor(shift, XSTL_STRING("subReg: ROR is not a shift of SUB"));
    checkAmount(width, amount, XSTL_STRING("subReg: the shift amount is not below the width"));
    putWord(shiftedWord(setFlags ? kSubsShift : kSubShift, width, rd, rn, rm, shift, amount));
}

// CMP is SUBS with Rd = ZR, CMN is ADDS with Rd = ZR
void A64Emitter::cmpReg(Width width, Reg rn, Reg rm, Shift shift, uint amount)
{
    subReg(width, ZR, rn, rm, shift, amount, true);
}

void A64Emitter::cmnReg(Width width, Reg rn, Reg rm, Shift shift, uint amount)
{
    addReg(width, ZR, rn, rm, shift, amount, true);
}

// NEG is SUB from ZR, NEGS is SUBS from ZR
void A64Emitter::negReg(Width width, Reg rd, Reg rm, Shift shift, uint amount, bool setFlags)
{
    subReg(width, rd, ZR, rm, shift, amount, setFlags);
}

// ---- Add and subtract, extended register (Rn is SP, Rd is SP without setFlags, Rm is ZR) ----

void A64Emitter::addExt(Width width, Reg rd, Reg rn, Reg rm, Extend extend, uint amount, bool setFlags)
{
    checkReg(rd, !setFlags);
    checkReg(rn, true);
    checkReg(rm);
    checkExtend(width, extend, XSTL_STRING("addExt: UXTX and SXTX need the X width"));
    if (amount > 4)
        fail(XSTL_STRING("addExt: the shift amount is above 4"));
    putWord(extendedWord(setFlags ? kAddsExt : kAddExt, width, rd, rn, rm, extend, amount));
}

void A64Emitter::subExt(Width width, Reg rd, Reg rn, Reg rm, Extend extend, uint amount, bool setFlags)
{
    checkReg(rd, !setFlags);
    checkReg(rn, true);
    checkReg(rm);
    checkExtend(width, extend, XSTL_STRING("subExt: UXTX and SXTX need the X width"));
    if (amount > 4)
        fail(XSTL_STRING("subExt: the shift amount is above 4"));
    putWord(extendedWord(setFlags ? kSubsExt : kSubExt, width, rd, rn, rm, extend, amount));
}

// ---- Logical, shifted register (all 31 are ZR) ----

void A64Emitter::logicReg(LogicOp op, Width width, Reg rd, Reg rn, Reg rm, Shift shift, uint amount)
{
    uint32 opc = kOpcAnd;
    uint32 negate = 0;
    switch (op)
    {
    case LogicOp::AND:  opc = kOpcAnd;  break;
    case LogicOp::BIC:  opc = kOpcAnd;  negate = kNegateBit; break;
    case LogicOp::ORR:  opc = kOpcOrr;  break;
    case LogicOp::ORN:  opc = kOpcOrr;  negate = kNegateBit; break;
    case LogicOp::EOR:  opc = kOpcEor;  break;
    case LogicOp::EON:  opc = kOpcEor;  negate = kNegateBit; break;
    case LogicOp::ANDS: opc = kOpcAnds; break;
    case LogicOp::BICS: opc = kOpcAnds; negate = kNegateBit; break;
    }
    checkReg(rd);
    checkReg(rn);
    checkReg(rm);
    checkAmount(width, amount, XSTL_STRING("logicReg: the shift amount is not below the width"));
    putWord(shiftedWord(kLogicShift | (opc << 29) | negate, width, rd, rn, rm, shift, amount));
}

// MOV (register) is ORR with Rn = ZR
void A64Emitter::movReg(Width width, Reg rd, Reg rm)
{
    logicReg(LogicOp::ORR, width, rd, ZR, rm);
}

// ---- Logical, immediate ----

bool A64Emitter::logicImm(LogicOp op, Width width, Reg rd, Reg rn, uint64 value)
{
    uint32 opc = 0;
    switch (op)
    {
    case LogicOp::AND:  opc = kOpcAnd;  break;
    case LogicOp::ORR:  opc = kOpcOrr;  break;
    case LogicOp::EOR:  opc = kOpcEor;  break;
    case LogicOp::ANDS: opc = kOpcAnds; break;
    default:
        fail(XSTL_STRING("logicImm: BIC, ORN, EON and BICS have no immediate form"));
    }
    // Rd is SP for AND, ORR and EOR, and ZR for ANDS
    checkReg(rd, op != LogicOp::ANDS);
    checkReg(rn);
    uint32 fields = 0;
    if (!encodeBitmask(value, width, fields))
        return false;
    // The fields are N<<12 | immr<<6 | imms, which sit at bits 22, 16 and 10 of the word
    putWord(kLogicImm | sfBit(width) | (opc << 29) | (fields << 10) | ((uint32)rn << 5) | (uint32)rd);
    return true;
}

// The bitmask immediate of the Arm ARM (DecodeBitMasks inverted, DDI 0487, chapter C6): an
// element of e bits, a single run of ones rotated right by rot, replicated over the data size. The element size e
// is the smallest power of two over which the value repeats: if a larger size repeats a pattern with two or more
// runs, that pattern repeats too, so the element at the smallest size decides. The run is found from its start (a
// one whose lower neighbour is zero, circularly), which also handles a run that wraps around bit 0. N is set for
// e = 64, imms holds the run length minus one below the marker bits of the element size, and immr is the rotation
bool A64Emitter::encodeBitmask(uint64 value, Width width, uint32& fields)
{
    const uint size = dataSize(width);
    if (size == 32 && (value >> 32) != 0)
        return false;
    if (value == 0 || value == lowBits(size))
        return false;
    uint e = 2;
    while (e < size && ((((value >> e) ^ value) & lowBits(size - e)) != 0))
        e *= 2;
    // The element is neither zero nor all ones (value is not, and e is the smallest period), so a start exists
    const uint64 element = value & lowBits(e);
    const uint start = countTrailingZeros64(element & ~rotateRight(element, e - 1, e));
    const uint run = countTrailingZeros64(~rotateRight(element, start, e));
    const uint rot = (e - start) % e;
    if (rotateRight(lowBits(run), rot, e) != element)
        return false;
    const uint32 n = (e == 64) ? 1 : 0;
    // imms: the bits above the element size marker are ones, the marker bit is zero (log2 of e, see DecodeBitMasks)
    const uint len = countTrailingZeros64(e);
    const uint32 imms = ((0x3Fu << (len + 1)) & 0x3F) | (uint32)(run - 1);
    fields = (n << 12) | ((uint32)rot << 6) | imms;
    return true;
}

// ---- Wide moves ----

void A64Emitter::movz(Width width, Reg rd, uint16 imm, uint shift)
{
    checkReg(rd);
    if (shift % 16 != 0 || shift >= dataSize(width))
        fail(XSTL_STRING("movz: the shift is not 0, 16, 32 or 48 (0 or 16 for W)"));
    putWord(kMovz | sfBit(width) | ((shift / 16) << 21) | ((uint32)imm << 5) | (uint32)rd);
}

void A64Emitter::movn(Width width, Reg rd, uint16 imm, uint shift)
{
    checkReg(rd);
    if (shift % 16 != 0 || shift >= dataSize(width))
        fail(XSTL_STRING("movn: the shift is not 0, 16, 32 or 48 (0 or 16 for W)"));
    putWord(kMovn | sfBit(width) | ((shift / 16) << 21) | ((uint32)imm << 5) | (uint32)rd);
}

void A64Emitter::movk(Width width, Reg rd, uint16 imm, uint shift)
{
    checkReg(rd);
    if (shift % 16 != 0 || shift >= dataSize(width))
        fail(XSTL_STRING("movk: the shift is not 0, 16, 32 or 48 (0 or 16 for W)"));
    putWord(kMovk | sfBit(width) | ((shift / 16) << 21) | ((uint32)imm << 5) | (uint32)rd);
}

// The halfword count of the value is the cost of the base: a MOVZ or MOVN at halfword k, then a MOVK for every
// other halfword that is not the base's fill (zero for MOVZ, all ones for MOVN). A bitmask is one ORR from ZR.
// The cheapest candidate wins; ORR is taken only when it beats the wide moves.
void A64Emitter::moveImmediate(Width width, Reg rd, uint64 value)
{
    if (rd == ZR)
        fail(XSTL_STRING("moveImmediate: the destination is ZR"));
    checkReg(rd);
    if (width == Width::W && (value >> 32) != 0)
        fail(XSTL_STRING("moveImmediate: the W value is above 32 bits"));
    const uint halves = dataSize(width) / 16;
    enum { KIND_MOVZ, KIND_MOVN };
    uint bestCost = halves + 1;
    uint bestKind = KIND_MOVZ;
    uint bestIndex = 0;
    for (uint k = 0; k < halves; k++)
    {
        uint costZ = 1;
        uint costN = 1;
        for (uint j = 0; j < halves; j++)
        {
            if (j == k)
                continue;
            if (halfword(value, j) != 0)
                costZ++;
            if (halfword(value, j) != 0xFFFF)
                costN++;
        }
        if (costZ < bestCost)
        {
            bestCost = costZ;
            bestKind = KIND_MOVZ;
            bestIndex = k;
        }
        if (costN < bestCost)
        {
            bestCost = costN;
            bestKind = KIND_MOVN;
            bestIndex = k;
        }
    }
    if (bestCost > 1 && logicImm(LogicOp::ORR, width, rd, ZR, value))
        return;
    const uint base = bestIndex;
    const uint16 fill = bestKind == KIND_MOVZ ? 0 : 0xFFFF;
    if (bestKind == KIND_MOVZ)
        movz(width, rd, halfword(value, base), 16 * base);
    else
        movn(width, rd, (uint16)~halfword(value, base), 16 * base);
    for (uint j = 0; j < halves; j++)
        if (j != base && halfword(value, j) != fill)
            movk(width, rd, halfword(value, j), 16 * j);
}

} // namespace a64
