/*
 * A64EmitterMemory.cpp
 *
 * Implementation file. The loads and stores of the typed AArch64 emitter (see
 * A64Emitter.h): the integer and SIMD&FP single register forms (immediate and
 * register offset), the register pairs, the exclusives, and the load-acquire,
 * store-release and RCpc forms. The encodings are from the Arm ARM (DDI 0487),
 * chapter C6 (Loads and stores) and the atomic memory operations class of C6.
 *
 * Field conventions (C6, Load/store register): size in bits 31:30, V in bit 26,
 * opc in bits 23:22. Scaled unsigned offset: bits 29:24 = 111001, imm12 at 21:10.
 * Unscaled signed offset (LDUR/STUR): bits 29:24 = 111000, imm9 at 20:12.
 * Register offset: bits 29:24 = 111000, bit 21 = 1, option at 15:13, S at 12,
 * Rm at 20:16, bits 11:10 = 10.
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

// The base words (C6). V is added by the SIMD&FP forms (bit 26)
const uint32 kLdstScaled   = 0x39000000;   // LDR/STR (unsigned offset): bits 29:24 = 111001
const uint32 kLdstUnscaled = 0x38000000;   // LDUR/STUR (unscaled offset): bits 29:24 = 111000
const uint32 kLdstRegister = 0x38200800;   // LDR/STR (register offset): bit 21 = 1, bits 11:10 = 10
const uint32 kPair         = 0x28000000;   // LDP/STP: bits 29:27 = 101
const uint32 kExclusive    = 0x08000000;   // load/store exclusive and ordered: bits 29:24 = 001000
const uint32 kLdapr        = 0x38BFC000;   // LDAPR (RCpc): bits 29:24 = 111000, bit 23 = 1, bit 21 = 1, 15:14 = 11

// The field of an access size: the log2 of its bytes (SZ8 = 0 .. SZ64 = 3, SZ128 = 4) is the size of the integer forms
uint32 log2Bytes(MemSize size)
{
    return (uint32)size;
}

// The size and opc fields (C6 LDR/STR, LDRB/H, LDRSB/H/W, LDRSW) of an integer access. Throws for the combinations with
// no encoding: 128 bit, stores that sign extend, a 64 bit access into W, a narrow or 32 bit access into X without a sign
// extension, and LDRSW into W
void integerFields(MemOp op, MemSize size, bool signExtend, Width width, uint32& sizeField, uint32& opc)
{
    const bool isLoad = op == MemOp::LOAD;
    if (size == MemSize::SZ128)
        XSTL_THROW(cException, XSTL_STRING("ldst: SZ128 is a SIMD&FP size, use ldstFp"));
    if (signExtend && !isLoad)
        XSTL_THROW(cException, XSTL_STRING("ldst: a store cannot sign extend"));
    sizeField = log2Bytes(size);
    if (signExtend)
    {
        if (size == MemSize::SZ64)
            XSTL_THROW(cException, XSTL_STRING("ldst: a 64 bit load has no sign extension"));
        if (size == MemSize::SZ32)
        {
            if (width != Width::X)
                XSTL_THROW(cException, XSTL_STRING("ldst: LDRSW needs an X destination"));
            opc = 2;                                    // LDRSW: size 10, opc 10
            return;
        }
        opc = width == Width::X ? 2u : 3u;              // LDRSB/LDRSH to X: opc 10, to W: opc 11
        return;
    }
    if (size == MemSize::SZ64 && width != Width::X)
        XSTL_THROW(cException, XSTL_STRING("ldst: a 64 bit access needs an X register"));
    if (size != MemSize::SZ64 && width != Width::W)
        XSTL_THROW(cException, XSTL_STRING("ldst: an 8, 16 or 32 bit access without a sign extension needs a W register"));
    opc = isLoad ? 1u : 0u;                             // LDR zero extends (opc 01), STR is opc 00
}

// The size and opc fields of a SIMD&FP access: B..D are opc 01 (load) and 00 (store), Q is opc 11 and 10 with size 00
void fpFields(MemOp op, MemSize size, uint32& sizeField, uint32& opc)
{
    const bool isLoad = op == MemOp::LOAD;
    if (size == MemSize::SZ128)
    {
        sizeField = 0;
        opc = isLoad ? 3u : 2u;
        return;
    }
    sizeField = log2Bytes(size);
    opc = isLoad ? 1u : 0u;
}

// The word fields of a load or store that are not offsets: size (31:30), V (26), opc (23:22) and the registers
uint32 accessFields(uint32 sizeField, uint32 v, uint32 opc)
{
    return (sizeField << 30) | (v << 26) | (opc << 22);
}

// Rn (9:5) and Rt (4:0)
uint32 baseAndRt(Reg base, uint32 rt)
{
    return ((uint32)base << 5) | rt;
}

// The option field of a register offset (C6): UXTW 010, LSL (UXTX) 011, SXTW 110, SXTX 111
uint32 extendOption(Extend extend)
{
    switch (extend)
    {
    case Extend::UXTW: return 2;
    case Extend::UXTX: return 3;
    case Extend::SXTW: return 6;
    case Extend::SXTX: return 7;
    default:
        break;
    }
    XSTL_THROW(cException, XSTL_STRING("ldstReg: the extend must be UXTW, SXTW, UXTX or SXTX"));
}

// The word of a load or store at an immediate offset: the scaled unsigned form when the offset is a multiple of the
// access size from 0 to 4095 units, else the unscaled signed 9 bit form. false when neither fits (nothing to write)
bool immediateWord(uint32 fields, uint32 log2Unit, int64 offset, uint32 regs, uint32& word)
{
    const int64 unit = (int64)1 << log2Unit;
    if (offset >= 0 && (offset % unit) == 0 && (offset / unit) <= 4095)
    {
        word = kLdstScaled | fields | ((uint32)(offset / unit) << 10) | regs;
        return true;
    }
    if (offset >= -256 && offset <= 255)
    {
        word = kLdstUnscaled | fields | (((uint32)offset & 0x1FF) << 12) | regs;
        return true;
    }
    return false;
}

// The index bits of a pair (C6): post-indexed 001 at bit 23, signed offset 010 at bit 24, pre-indexed 011
uint32 indexBits(Index index)
{
    switch (index)
    {
    case Index::POST:   return 0x00800000;
    case Index::OFFSET: return 0x01000000;
    case Index::PRE:    return 0x01800000;
    }
    XSTL_THROW(cException, XSTL_STRING("ldp: unknown index form"));
}

// A pair word: opc (31:30), the index bits, L (22), imm7 (21:15), Rt2 (14:10), Rn (9:5), Rt (4:0). imm7 is the offset
// divided by the element size and is checked by the caller
uint32 pairWord(uint32 opcBits, uint32 vBit, uint32 load, int64 imm7, Index index, uint32 rt1, uint32 rt2, Reg base)
{
    return (opcBits << 30) | kPair | (vBit << 26) | indexBits(index) | (load << 22) | (((uint32)imm7 & 0x7F) << 15)
         | (rt2 << 10) | ((uint32)base << 5) | rt1;
}

// The word of an exclusive or an ordered access (C6, Load/store exclusive): size (31:30), o2 (23), L (22), Rs (20:16),
// o0 (15), Rt2 (14:10). The single register forms have o1 = 0
uint32 exclusiveWord(uint32 sizeField, uint32 o2, uint32 load, uint32 o0, uint32 status, uint32 rt2, Reg base, uint32 rt)
{
    return (sizeField << 30) | kExclusive | (o2 << 23) | (load << 22) | (status << 16) | (o0 << 15) | (rt2 << 10)
         | baseAndRt(base, rt);
}

// The word of an exclusive pair: bit 31 is 1, sz (30) is the element width, o1 (21) is 1
uint32 exclusivePairWord(Width width, uint32 load, uint32 o0, uint32 status, uint32 rt1, uint32 rt2, Reg base)
{
    return (1u << 31) | ((uint32)width << 30) | kExclusive | (load << 22) | (1u << 21) | (status << 16) | (o0 << 15)
         | (rt2 << 10) | baseAndRt(base, rt1);
}

// The single exclusive size: SZ8 .. SZ64 (no SIMD&FP size)
uint32 exclusiveSize(MemSize size, const character* message)
{
    if (size == MemSize::SZ128)
        XSTL_THROW(cException, message);
    return log2Bytes(size);
}

// The status register may not be the data register, even when both are 31 (WZR and XZR), and it may not be the base
// unless the base is SP (31): the status is unpredictable then (architecturally, and as the LLVM assembler checks it)
void checkStatus(Reg status, Reg rt, Reg base, const character* message)
{
    if (status == rt || (status == base && base != SP))
        XSTL_THROW(cException, message);
}

} // anonymous namespace

// ---- Single register, immediate and register offset (C6 LDR, STR, LDUR, STUR, LDRB..., LDRSW) ----

bool A64Emitter::ldst(MemOp op, MemSize size, bool signExtend, Width width, Reg rt, Reg base, int64 offset)
{
    checkReg(rt);
    checkReg(base, true);
    uint32 sizeField = 0, opc = 0, word = 0;
    integerFields(op, size, signExtend, width, sizeField, opc);
    if (!immediateWord(accessFields(sizeField, 0, opc), log2Bytes(size), offset, baseAndRt(base, rt), word))
        return false;
    putWord(word);
    return true;
}

void A64Emitter::ldstReg(MemOp op, MemSize size, bool signExtend, Width width, Reg rt, Reg base, Reg index,
                         Extend extend, bool scaled)
{
    checkReg(rt);
    checkReg(base, true);
    checkReg(index);
    uint32 sizeField = 0, opc = 0;
    integerFields(op, size, signExtend, width, sizeField, opc);
    const uint32 option = extendOption(extend);
    putWord(kLdstRegister | accessFields(sizeField, 0, opc) | (option << 13) | ((scaled ? 1u : 0u) << 12)
            | ((uint32)index << 16) | baseAndRt(base, rt));
}

bool A64Emitter::ldstFp(MemOp op, MemSize size, uint v, Reg base, int64 offset)
{
    checkReg(base, true);
    if (v > 31)
        fail(XSTL_STRING("ldstFp: the SIMD&FP register is above 31"));
    uint32 sizeField = 0, opc = 0, word = 0;
    fpFields(op, size, sizeField, opc);
    if (!immediateWord(accessFields(sizeField, 1, opc), log2Bytes(size), offset, baseAndRt(base, v), word))
        return false;
    putWord(word);
    return true;
}

void A64Emitter::ldstFpReg(MemOp op, MemSize size, uint v, Reg base, Reg index, Extend extend, bool scaled)
{
    checkReg(base, true);
    checkReg(index);
    if (v > 31)
        fail(XSTL_STRING("ldstFpReg: the SIMD&FP register is above 31"));
    uint32 sizeField = 0, opc = 0;
    fpFields(op, size, sizeField, opc);
    const uint32 option = extendOption(extend);
    putWord(kLdstRegister | accessFields(sizeField, 1, opc) | (option << 13) | ((scaled ? 1u : 0u) << 12)
            | ((uint32)index << 16) | baseAndRt(base, v));
}

// ---- Register pairs (C6 LDP, STP; SIMD&FP LDP, STP) ----

void A64Emitter::ldp(Width width, Reg rt1, Reg rt2, Reg base, int offset, Index index)
{
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    const uint32 unit = width == Width::X ? 8u : 4u;
    const int64 limit = width == Width::X ? 512 : 256;
    if (offset % (int)unit != 0 || offset < -limit || offset > limit - (int64)unit)
        fail(XSTL_STRING("ldp: the offset is not a multiple of the register size in range"));
    const uint32 opcBits = width == Width::X ? 2u : 0u;
    putWord(pairWord(opcBits, 0, 1, offset / (int)unit, index, (uint32)rt1, (uint32)rt2, base));
}

void A64Emitter::stp(Width width, Reg rt1, Reg rt2, Reg base, int offset, Index index)
{
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    const uint32 unit = width == Width::X ? 8u : 4u;
    const int64 limit = width == Width::X ? 512 : 256;
    if (offset % (int)unit != 0 || offset < -limit || offset > limit - (int64)unit)
        fail(XSTL_STRING("stp: the offset is not a multiple of the register size in range"));
    const uint32 opcBits = width == Width::X ? 2u : 0u;
    putWord(pairWord(opcBits, 0, 0, offset / (int)unit, index, (uint32)rt1, (uint32)rt2, base));
}

// The SIMD&FP pair: S (SZ32) opc 00, D (SZ64) opc 01, Q (SZ128) opc 10; the offset is a multiple of the size, imm7 scaled
void A64Emitter::ldpFp(MemSize size, uint rt1, uint rt2, Reg base, int offset, Index index)
{
    checkReg(base, true);
    if (rt1 > 31 || rt2 > 31)
        fail(XSTL_STRING("ldpFp: the SIMD&FP register is above 31"));
    if (size != MemSize::SZ32 && size != MemSize::SZ64 && size != MemSize::SZ128)
        fail(XSTL_STRING("ldpFp: the size is S, D or Q"));
    const int64 unit = (int64)1 << log2Bytes(size);
    if (offset % unit != 0 || offset < -64 * unit || offset > 63 * unit)
        fail(XSTL_STRING("ldpFp: the offset is not a multiple of the size in range"));
    const uint32 opcBits = (uint32)log2Bytes(size) - 2;
    putWord(pairWord(opcBits, 1, 1, offset / unit, index, rt1, rt2, base));
}

void A64Emitter::stpFp(MemSize size, uint rt1, uint rt2, Reg base, int offset, Index index)
{
    checkReg(base, true);
    if (rt1 > 31 || rt2 > 31)
        fail(XSTL_STRING("stpFp: the SIMD&FP register is above 31"));
    if (size != MemSize::SZ32 && size != MemSize::SZ64 && size != MemSize::SZ128)
        fail(XSTL_STRING("stpFp: the size is S, D or Q"));
    const int64 unit = (int64)1 << log2Bytes(size);
    if (offset % unit != 0 || offset < -64 * unit || offset > 63 * unit)
        fail(XSTL_STRING("stpFp: the offset is not a multiple of the size in range"));
    const uint32 opcBits = (uint32)log2Bytes(size) - 2;
    putWord(pairWord(opcBits, 1, 0, offset / unit, index, rt1, rt2, base));
}

// ---- Exclusives (C6 LDXR, LDAXR, STXR, STLXR, LDXP, LDAXP, STXP, STLXP) ----

void A64Emitter::ldxr(MemSize size, Reg rt, Reg base)
{
    checkReg(rt);
    checkReg(base, true);
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("ldxr: SZ128 has no exclusive form")), 0, 1, 0, 31, 31, base,
                          (uint32)rt));
}

void A64Emitter::ldaxr(MemSize size, Reg rt, Reg base)
{
    checkReg(rt);
    checkReg(base, true);
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("ldaxr: SZ128 has no exclusive form")), 0, 1, 1, 31, 31, base,
                          (uint32)rt));
}

void A64Emitter::stxr(MemSize size, Reg status, Reg rt, Reg base)
{
    checkReg(status);
    checkReg(rt);
    checkReg(base, true);
    checkStatus(status, rt, base, XSTL_STRING("stxr: the status register is the data or the base register"));
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("stxr: SZ128 has no exclusive form")), 0, 0, 0, (uint32)status,
                          31, base, (uint32)rt));
}

void A64Emitter::stlxr(MemSize size, Reg status, Reg rt, Reg base)
{
    checkReg(status);
    checkReg(rt);
    checkReg(base, true);
    checkStatus(status, rt, base, XSTL_STRING("stlxr: the status register is the data or the base register"));
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("stlxr: SZ128 has no exclusive form")), 0, 0, 1, (uint32)status,
                          31, base, (uint32)rt));
}

void A64Emitter::ldxp(Width width, Reg rt1, Reg rt2, Reg base)
{
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    putWord(exclusivePairWord(width, 1, 0, 31, (uint32)rt1, (uint32)rt2, base));
}

void A64Emitter::ldaxp(Width width, Reg rt1, Reg rt2, Reg base)
{
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    putWord(exclusivePairWord(width, 1, 1, 31, (uint32)rt1, (uint32)rt2, base));
}

void A64Emitter::stxp(Width width, Reg status, Reg rt1, Reg rt2, Reg base)
{
    checkReg(status);
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    checkStatus(status, rt1, base, XSTL_STRING("stxp: the status register is a data or the base register"));
    checkStatus(status, rt2, base, XSTL_STRING("stxp: the status register is a data or the base register"));
    putWord(exclusivePairWord(width, 0, 0, (uint32)status, (uint32)rt1, (uint32)rt2, base));
}

void A64Emitter::stlxp(Width width, Reg status, Reg rt1, Reg rt2, Reg base)
{
    checkReg(status);
    checkReg(rt1);
    checkReg(rt2);
    checkReg(base, true);
    checkStatus(status, rt1, base, XSTL_STRING("stlxp: the status register is a data or the base register"));
    checkStatus(status, rt2, base, XSTL_STRING("stlxp: the status register is a data or the base register"));
    putWord(exclusivePairWord(width, 0, 1, (uint32)status, (uint32)rt1, (uint32)rt2, base));
}

// ---- Load-acquire, store-release and RCpc (C6 LDAR, STLR, LDAPR) ----

void A64Emitter::ldar(MemSize size, Reg rt, Reg base)
{
    checkReg(rt);
    checkReg(base, true);
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("ldar: SZ128 has no acquire form")), 1, 1, 1, 31, 31, base,
                          (uint32)rt));
}

void A64Emitter::stlr(MemSize size, Reg rt, Reg base)
{
    checkReg(rt);
    checkReg(base, true);
    putWord(exclusiveWord(exclusiveSize(size, XSTL_STRING("stlr: SZ128 has no release form")), 1, 0, 1, 31, 31, base,
                          (uint32)rt));
}

// LDAPR (FEAT_LRCPC): the size field selects LDAPRB, LDAPRH, LDAPR (W) and LDAPR (X)
void A64Emitter::ldapr(MemSize size, Reg rt, Reg base)
{
    checkReg(rt);
    checkReg(base, true);
    const uint32 sizeField = exclusiveSize(size, XSTL_STRING("ldapr: SZ128 has no RCpc form"));
    putWord((sizeField << 30) | kLdapr | baseAndRt(base, (uint32)rt));
}

} // namespace a64
