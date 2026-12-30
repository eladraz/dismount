/*
 * A64EmitterAtomic.cpp
 *
 * Implementation file. The atomic memory operations of the typed AArch64 emitter (see A64Emitter.h), FEAT_LSE: the
 * read-modify-write forms LDADD, LDCLR, LDEOR, LDSET, LDSMAX, LDSMIN, LDUMAX, LDUMIN and SWP (lseRmw), the single
 * compare and swap CAS (cas) and the compare and swap pair CASP (casp). The encodings are from the Arm ARM (DDI 0487),
 * chapter C6, sections "Atomic memory operations" and "Compare and swap".
 *
 * Field conventions (C6, Atomic memory operations): size (31:30), bits 29:24 = 111000, A (23), R (22), bit 21 = 1, Rs
 * (20:16), o3 (15), opc (14:12), bits 11:10 = 00, Rn (9:5), Rt (4:0). SWP is o3 = 1 with opc = 000.
 * Compare and swap (C6): size (31:30), bits 29:23 = 0010001, L (22, the acquire bit), bit 21 = 1, Rs (20:16), o0 (15, the
 * release bit), bits 14:10 = 11111, Rn (9:5), Rt (4:0).
 * Compare and swap pair (C6): bit 31 = 0, sz (30), bits 29:23 = 0010000, L (22), bit 21 = 1, Rs (20:16), o0 (15), bits
 * 14:10 = 11111, Rn, Rt. The second register of each pair is the next register (Rs + 1, Rt + 1, 31 is ZR).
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

// The base words (C6). Each one has the fixed bits of its class; the A, R (or L, o0) and the registers are added
const uint32 kAtomicMemory     = 0x38200000;   // LD<op>, SWP: bits 29:24 = 111000, bit 21 = 1
const uint32 kCompareSwap      = 0x08A07C00;   // CAS: bits 29:24 = 001000, bit 23 = 1, bit 21 = 1, bits 14:10 = 11111
const uint32 kCompareSwapPair  = 0x08207C00;   // CASP: bits 29:23 = 0010000, bit 21 = 1, bits 14:10 = 11111

// The size field (31:30) of an access: the log2 of its bytes (SZ8 = 0 .. SZ64 = 3). SZ128 has no atomic form
uint32 atomicSize(MemSize size, const character* message)
{
    if (size == MemSize::SZ128)
        XSTL_THROW(cException, message);
    return (uint32)size;
}

// The order is A * 2 + R (acquire is the A bit, release the R bit). Any other value is refused
uint32 orderValue(Order order, const character* message)
{
    const uint32 value = (uint32)order;
    if (value > 3)
        XSTL_THROW(cException, message);
    return value;
}

// The LSE operation bits: opc (14:12) and o3 (15). SWP is o3 = 1 with opc = 000, every LD<op> is o3 = 0
uint32 lseOperation(LseOp op)
{
    switch (op)
    {
    case LseOp::ADD:  return 0 << 12;
    case LseOp::CLR:  return 1 << 12;
    case LseOp::EOR:  return 2 << 12;
    case LseOp::SET:  return 3 << 12;
    case LseOp::SMAX: return 4 << 12;
    case LseOp::SMIN: return 5 << 12;
    case LseOp::UMAX: return 6 << 12;
    case LseOp::UMIN: return 7 << 12;
    case LseOp::SWP:  return 1 << 15;
    default:
        break;
    }
    XSTL_THROW(cException, XSTL_STRING("lseRmw: unknown operation"));
}

} // anonymous namespace

// ---- Atomic memory operations (C6 LDADD, LDCLR, LDEOR, LDSET, LDSMAX, LDSMIN, LDUMAX, LDUMIN, SWP) ----

void A64Emitter::lseRmw(LseOp op, MemSize size, Order order, Reg rs, Reg rt, Reg base)
{
    checkReg(rs);
    checkReg(rt);
    checkReg(base, true);
    const uint32 sizeField = atomicSize(size, XSTL_STRING("lseRmw: SZ128 has no atomic memory operation"));
    const uint32 value = orderValue(order, XSTL_STRING("lseRmw: unknown order"));
    const uint32 acquire = value >> 1;
    const uint32 release = value & 1;
    putWord((sizeField << 30) | kAtomicMemory | (acquire << 23) | (release << 22) | ((uint32)rs << 16)
            | lseOperation(op) | ((uint32)base << 5) | (uint32)rt);
}

// ---- Compare and swap (C6 CAS) ----

void A64Emitter::cas(MemSize size, Order order, Reg rs, Reg rt, Reg base)
{
    checkReg(rs);
    checkReg(rt);
    checkReg(base, true);
    const uint32 sizeField = atomicSize(size, XSTL_STRING("cas: SZ128 has no compare and swap form"));
    const uint32 value = orderValue(order, XSTL_STRING("cas: unknown order"));
    const uint32 acquire = value >> 1;
    const uint32 release = value & 1;
    putWord((sizeField << 30) | kCompareSwap | (acquire << 22) | (release << 15) | ((uint32)rs << 16)
            | ((uint32)base << 5) | (uint32)rt);
}

// ---- Compare and swap pair (C6 CASP): rs and rt are the first registers of even pairs. The width selects W (sz = 0)
// or X (sz = 1) ----

void A64Emitter::casp(Width width, Order order, Reg rs, Reg rt, Reg base)
{
    checkReg(rs);
    checkReg(rt);
    checkReg(base, true);
    if ((rs & 1) != 0 || (rt & 1) != 0)
        fail(XSTL_STRING("casp: the first register of a pair is odd"));
    const uint32 value = orderValue(order, XSTL_STRING("casp: unknown order"));
    const uint32 acquire = value >> 1;
    const uint32 release = value & 1;
    putWord(((uint32)width << 30) | kCompareSwapPair | (acquire << 22) | (release << 15) | ((uint32)rs << 16)
            | ((uint32)base << 5) | (uint32)rt);
}

} // namespace a64
