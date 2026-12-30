/*
 * A64Emitter.cpp
 *
 * Implementation file. The core of the typed AArch64 emitter (see
 * A64Emitter.h): the word buffer, the local labels and their fixups, the
 * external references, and the control flow and system instructions. The
 * encodings are from the Arm ARM (DDI 0487), chapter C6, one formula per
 * method.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/array.h"
#include "xStl/data/char.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

namespace {

// The encoding bases (C6): B, BL, B.cond, CBZ/CBNZ, TBZ/TBNZ, BR/BLR/RET, ADR/ADRP, barriers, MRS/MSR
const uint32 kB          = 0x14000000;
const uint32 kBl         = 0x94000000;
const uint32 kBcond      = 0x54000000;
const uint32 kCbz        = 0x34000000;   // CBNZ is bit 24 set
const uint32 kTbz        = 0x36000000;   // TBNZ is bit 24 set
const uint32 kBr         = 0xD61F0000;
const uint32 kBlr        = 0xD63F0000;
const uint32 kRet        = 0xD65F0000;
const uint32 kAdr        = 0x10000000;
const uint32 kAdrp       = 0x90000000;
const uint32 kNop        = 0xD503201F;
const uint32 kBrk        = 0xD4200000;
const uint32 kDmb        = 0xD50330BF;   // CRm in bits 11..8
const uint32 kDsb        = 0xD503309F;
const uint32 kIsb        = 0xD5033FDF;   // CRm 15 (SY)
const uint32 kClrex      = 0xD5033F5F;   // CRm 15
const uint32 kMrs        = 0xD5300000;   // L = 1
const uint32 kMsr        = 0xD5100000;   // L = 0

// The system register field of MRS and MSR: op0 at bit 19, op1 at 16, CRn at 12, CRm at 8, op2 at 5
uint32 systemRegister(uint32 op0, uint32 op1, uint32 crn, uint32 crm, uint32 op2)
{
    return (op0 << 19) | (op1 << 16) | (crn << 12) | (crm << 8) | (op2 << 5);
}

const uint32 kFpcr = systemRegister(3, 3, 4, 4, 0);   // S3_3_C4_C4_0
const uint32 kFpsr = systemRegister(3, 3, 4, 4, 1);   // S3_3_C4_C4_1
const uint32 kNzcv = systemRegister(3, 3, 4, 2, 0);   // S3_3_C4_C2_0

// Throw when the object is finished (every emitting call and the label calls)
void requireOpen(bool finished, const character* message)
{
    if (finished)
        XSTL_THROW(cException, message);
}

// The bits a fixup fills in its word (they are zero in the emitted word)
uint32 fixupMask(FixupKind kind)
{
    switch (kind)
    {
    case FIXUP_BRANCH26:    return 0x03FFFFFF;
    case FIXUP_BRANCH19:    return 0x00FFFFE0;               // imm19 at bit 5
    case FIXUP_BRANCH14:    return 0x0007FFE0;               // imm14 at bit 5
    case FIXUP_ADR21:
    case FIXUP_ADRP21:      return (0x3u << 29) | (0x7FFFFu << 5);   // immlo at 29, immhi at 5
    case FIXUP_ADD_LO12:
    case FIXUP_LDST64_LO12: return 0xFFFu << 10;             // imm12 at bit 10
    }
    return 0;
}

// Throw when a signed distance is not in [-limit, limit), or (aligned) is not a multiple of 4
void checkDistance(int64 distance, int64 limit, bool aligned, const character* message)
{
    if (aligned && (distance & 3) != 0)
        XSTL_THROW(cException, XSTL_STRING("patch: branch target is not 4 byte aligned"));
    if (distance < -limit || distance >= limit)
        XSTL_THROW(cException, message);
}

// The field of a fixup for the word at place, with its target. Branches and ADR use target - place,
// ADRP the page distance, the LO12 kinds the low bits of the target
uint32 fixupField(FixupKind kind, uint64 place, uint64 target)
{
    const int64 distance = (int64)target - (int64)place;
    const int64 pages = (int64)(target >> 12) - (int64)(place >> 12);
    const uint64 bytes = (uint64)distance;
    const uint64 pageBits = (uint64)pages;
    switch (kind)
    {
    case FIXUP_BRANCH26:
        checkDistance(distance, (int64)1 << 27, true, XSTL_STRING("patch: B or BL target is out of the +-128 MiB range"));
        return (uint32)(((uint64)(distance / 4)) & 0x3FFFFFF);
    case FIXUP_BRANCH19:
        checkDistance(distance, (int64)1 << 20, true, XSTL_STRING("patch: branch target is out of the +-1 MiB range"));
        return (uint32)((((uint64)(distance / 4)) & 0x7FFFF) << 5);
    case FIXUP_BRANCH14:
        checkDistance(distance, (int64)1 << 15, true, XSTL_STRING("patch: TBZ or TBNZ target is out of the +-32 KiB range"));
        return (uint32)((((uint64)(distance / 4)) & 0x3FFF) << 5);
    case FIXUP_ADR21:
        checkDistance(distance, (int64)1 << 20, false, XSTL_STRING("patch: ADR target is out of the +-1 MiB range"));
        return (uint32)(((bytes & 3) << 29) | (((bytes >> 2) & 0x7FFFF) << 5));
    case FIXUP_ADRP21:
        checkDistance(pages, (int64)1 << 20, false, XSTL_STRING("patch: ADRP target is out of the +-4 GiB range"));
        return (uint32)(((pageBits & 3) << 29) | (((pageBits >> 2) & 0x7FFFF) << 5));
    case FIXUP_ADD_LO12:
        return (uint32)((target & 0xFFF) << 10);
    case FIXUP_LDST64_LO12:
        if ((target & 7) != 0)
            XSTL_THROW(cException, XSTL_STRING("patch: LDR or STR (64 bit) target is not 8 byte aligned"));
        return (uint32)(((target & 0xFFF) >> 3) << 10);
    }
    XSTL_THROW(cException, XSTL_STRING("patch: unknown fixup kind"));
}

} // anonymous namespace

A64Emitter::A64Emitter()
    : m_reserved(0),
      m_finished(false)
{
}

uint A64Emitter::getOffset() const
{
    return m_code.getSize();
}

const cBuffer& A64Emitter::getCode() const
{
    return m_code;
}

void A64Emitter::putWord(uint32 word)
{
    requireOpen(m_finished, XSTL_STRING("emit: called after finish()"));
    for (uint i = 0; i < 4; i++)
        m_code.append((uint8)(word >> (8 * i)));
}

void A64Emitter::emit(uint32 word)
{
    putWord(word);
}

void A64Emitter::setReservedRegisters(uint32 mask)
{
    m_reserved = mask;
}

void A64Emitter::fail(const character* message)
{
    XSTL_THROW(cException, message);
}

void A64Emitter::checkReg(Reg reg, bool asSp) const
{
    if (reg > ZR)
        fail(XSTL_STRING("register: the register number is above 31"));
    if (reg == ZR && !asSp)
        return;
    if (m_reserved & (1u << (uint)reg))
        fail(XSTL_STRING("register: a reserved register is used"));
}

Label A64Emitter::newLabel()
{
    Label label;
    label.m_id = m_labelOffsets.getSize();
    m_labelOffsets.append(-1);
    return label;
}

void A64Emitter::bind(Label label)
{
    requireOpen(m_finished, XSTL_STRING("bind: called after finish()"));
    if (label.m_id >= m_labelOffsets.getSize())
        fail(XSTL_STRING("bind: the label was not created by newLabel"));
    if (m_labelOffsets[label.m_id] >= 0)
        fail(XSTL_STRING("bind: the label is bound already"));
    m_labelOffsets[label.m_id] = (int64)getOffset();
}

void A64Emitter::useLabel(Label label, FixupKind kind)
{
    requireOpen(m_finished, XSTL_STRING("label use: called after finish()"));
    if (label.m_id >= m_labelOffsets.getSize())
        fail(XSTL_STRING("label use: the label was not created by newLabel"));
    LabelUse use;
    use.m_offset = getOffset();
    use.m_label = label.m_id;
    use.m_kind = kind;
    m_labelUses.append(use);
}

void A64Emitter::addExternal(const cString& name, FixupKind kind)
{
    requireOpen(m_finished, XSTL_STRING("addExternal: called after finish()"));
    External external;
    external.m_name = name;
    external.m_offset = getOffset();
    external.m_kind = kind;
    m_externals.append(external);
}

// Once: a second call throws, and so does any emit after it, even when the first call threw
void A64Emitter::finish()
{
    requireOpen(m_finished, XSTL_STRING("finish: called twice"));
    m_finished = true;
    for (cList<LabelUse>::iterator it = m_labelUses.begin(); it != m_labelUses.end(); ++it)
    {
        const int64 target = m_labelOffsets[(*it).m_label];
        if (target < 0)
            fail(XSTL_STRING("finish: a branch uses a label that is never bound"));
        patch(m_code, (*it).m_offset, (*it).m_kind, (*it).m_offset, (uint64)target);
    }
}

const cList<A64Emitter::External>& A64Emitter::getExternals() const
{
    return m_externals;
}

void A64Emitter::patch(cBuffer& code, uint offset, FixupKind kind, uint64 placeAddress, uint64 targetAddress)
{
    if (offset > code.getSize() || code.getSize() - offset < 4)
        fail(XSTL_STRING("patch: the offset is outside the code"));
    if ((offset & 3) != 0)
        fail(XSTL_STRING("patch: the offset is not a word"));
    uint8* p = code.getBuffer() + offset;
    const uint32 word = (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
    const uint32 field = fixupField(kind, placeAddress, targetAddress);
    if ((word & fixupMask(kind)) != 0)
        fail(XSTL_STRING("patch: the field of the word is not zero"));
    for (uint i = 0; i < 4; i++)
        p[i] = (uint8)((word | field) >> (8 * i));
}

void A64Emitter::b(Label target)
{
    useLabel(target, FIXUP_BRANCH26);
    putWord(kB);
}

void A64Emitter::bl(Label target)
{
    useLabel(target, FIXUP_BRANCH26);
    putWord(kBl);
}

void A64Emitter::bcond(Cond cond, Label target)
{
    useLabel(target, FIXUP_BRANCH19);
    putWord(kBcond | (uint32)cond);
}

void A64Emitter::cbz(Width width, Reg rt, Label target)
{
    checkReg(rt);
    useLabel(target, FIXUP_BRANCH19);
    putWord(((uint32)width << 31) | kCbz | (uint32)rt);
}

void A64Emitter::cbnz(Width width, Reg rt, Label target)
{
    checkReg(rt);
    useLabel(target, FIXUP_BRANCH19);
    putWord(((uint32)width << 31) | kCbz | (1u << 24) | (uint32)rt);
}

void A64Emitter::tbz(Reg rt, uint bit, Label target)
{
    checkReg(rt);
    if (bit > 63)
        fail(XSTL_STRING("tbz: the bit number is above 63"));
    useLabel(target, FIXUP_BRANCH14);
    putWord(((bit >> 5) << 31) | kTbz | ((bit & 0x1F) << 19) | (uint32)rt);
}

void A64Emitter::tbnz(Reg rt, uint bit, Label target)
{
    checkReg(rt);
    if (bit > 63)
        fail(XSTL_STRING("tbnz: the bit number is above 63"));
    useLabel(target, FIXUP_BRANCH14);
    putWord(((bit >> 5) << 31) | kTbz | (1u << 24) | ((bit & 0x1F) << 19) | (uint32)rt);
}

void A64Emitter::br(Reg rn)
{
    if (rn == ZR)
        fail(XSTL_STRING("br: Rn 31 is not a register"));
    checkReg(rn);
    putWord(kBr | ((uint32)rn << 5));
}

void A64Emitter::blr(Reg rn)
{
    if (rn == ZR)
        fail(XSTL_STRING("blr: Rn 31 is not a register"));
    checkReg(rn);
    putWord(kBlr | ((uint32)rn << 5));
}

void A64Emitter::ret(Reg rn)
{
    if (rn == ZR)
        fail(XSTL_STRING("ret: Rn 31 is not a register"));
    checkReg(rn);
    putWord(kRet | ((uint32)rn << 5));
}

void A64Emitter::bExternal(const cString& symbol)
{
    addExternal(symbol, FIXUP_BRANCH26);
    putWord(kB);
}

void A64Emitter::adrp(Reg rd, const cString& symbol)
{
    checkReg(rd);
    addExternal(symbol, FIXUP_ADRP21);
    putWord(kAdrp | (uint32)rd);
}

void A64Emitter::adr(Reg rd, Label target)
{
    checkReg(rd);
    useLabel(target, FIXUP_ADR21);
    putWord(kAdr | (uint32)rd);
}

void A64Emitter::nop()
{
    putWord(kNop);
}

void A64Emitter::brk(uint16 imm)
{
    putWord(kBrk | ((uint32)imm << 5));
}

void A64Emitter::dmb(Barrier domain)
{
    putWord(kDmb | ((uint32)domain << 8));
}

void A64Emitter::dsb(Barrier domain)
{
    putWord(kDsb | ((uint32)domain << 8));
}

void A64Emitter::isb()
{
    putWord(kIsb);
}

void A64Emitter::clrex()
{
    putWord(kClrex);
}

void A64Emitter::mrsFpcr(Reg rt)
{
    checkReg(rt);
    putWord(kMrs | kFpcr | (uint32)rt);
}

void A64Emitter::msrFpcr(Reg rt)
{
    checkReg(rt);
    putWord(kMsr | kFpcr | (uint32)rt);
}

void A64Emitter::mrsFpsr(Reg rt)
{
    checkReg(rt);
    putWord(kMrs | kFpsr | (uint32)rt);
}

void A64Emitter::msrFpsr(Reg rt)
{
    checkReg(rt);
    putWord(kMsr | kFpsr | (uint32)rt);
}

void A64Emitter::mrsNzcv(Reg rt)
{
    checkReg(rt);
    putWord(kMrs | kNzcv | (uint32)rt);
}

void A64Emitter::msrNzcv(Reg rt)
{
    checkReg(rt);
    putWord(kMsr | kNzcv | (uint32)rt);
}

} // namespace a64
