/*
 * RV64EmitterAtomic.cpp
 *
 * Implementation file. The atomic group of the typed RV64 emitter (see
 * RV64Emitter.h): LR and SC, the AMOs and AMOCAS. The encodings are from the
 * RISC-V unprivileged specification, the "A" extension (Atomic Instructions):
 * the AMO format (funct5, aq, rl, rs2, rs1, funct3, rd) under the AMO opcode
 * (0101111). LR has rs2 = 0. The word and doubleword forms (funct3 010 and 011)
 * are in the base set (Zalrsc and Zaamo). The byte and halfword AMOs (funct3
 * 000 and 001) are Zabha, and AMOCAS is Zacas (AMOCAS.B and AMOCAS.H need both).
 *
 * The Zabha and Zacas encodings are NOT natively verified: the test machine has
 * neither extension. They are checked by llvm-mc and by the lift-back only.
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

// The AMO major opcode (bits 6:0)
const uint32 kOpAmo = 0x2F;

// The funct5 field (bits 31:27) of LR, SC and AMOCAS
const uint32 kFunct5Lr     = 0x02;   // 00010
const uint32 kFunct5Sc     = 0x03;   // 00011
const uint32 kFunct5Amocas = 0x05;   // 00101

// The aq (bit 26) and rl (bit 25) bits of an order
uint32 orderBits(Order order)
{
    switch (order)
    {
    case RELAXED:
        return 0;
    case RELEASE:
        return 1u << 25;
    case ACQUIRE:
        return 1u << 26;
    case ACQ_REL:
        return (1u << 26) | (1u << 25);
    }
    XSTL_THROW(cException, XSTL_STRING("the memory order is not one of RELAXED RELEASE ACQUIRE ACQ_REL"));
}

// The funct3 field: byte 000, halfword 001, word 010, doubleword 011
uint32 widthField(Width width)
{
    switch (width)
    {
    case WB:
        return 0;
    case WH:
        return 1;
    case WW:
        return 2;
    case WD:
        return 3;
    }
    XSTL_THROW(cException, XSTL_STRING("the memory width is not one of WB WH WW WD"));
}

// The funct5 field of each AMO operation (the specification's AMO table)
uint32 amoFunct5(AmoOp op)
{
    switch (op)
    {
    case AmoOp::ADD:
        return 0x00;   // 00000
    case AmoOp::SWAP:
        return 0x01;   // 00001
    case AmoOp::XOR:
        return 0x04;   // 00100
    case AmoOp::OR:
        return 0x08;   // 01000
    case AmoOp::AND:
        return 0x0C;   // 01100
    case AmoOp::MIN:
        return 0x10;   // 10000
    case AmoOp::MAX:
        return 0x14;   // 10100
    case AmoOp::MINU:
        return 0x18;   // 11000
    case AmoOp::MAXU:
        return 0x1C;   // 11100
    }
    XSTL_THROW(cException, XSTL_STRING("the AMO operation is not one of SWAP ADD XOR AND OR MIN MAX MINU MAXU"));
}

// AMO format: funct5 aq rl rs2 rs1 funct3 rd opcode. aqrl is orderBits() (already in place)
uint32 amoType(uint32 funct5, uint32 aqrl, uint32 rs2, uint32 rs1, uint32 funct3, uint32 rd)
{
    return (funct5 << 27) | aqrl | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | kOpAmo;
}

// LR and SC take only the word and doubleword widths in the base set
void requireWordOrDouble(Width width)
{
    if (width != WW && width != WD)
        XSTL_THROW(cException, XSTL_STRING("LR and SC take only the word (WW) or doubleword (WD) width"));
}

} // namespace

// Zalrsc: the base. The address is rs1, the result is rd
void RV64Emitter::lr(Width width, Order order, Reg d, Reg addr)
{
    requireWordOrDouble(width);
    checkReg(d);
    checkReg(addr);
    putWord(amoType(kFunct5Lr, orderBits(order), 0, (uint32)addr, widthField(width), (uint32)d));
}

// Zalrsc: rd receives the store status (0 on success), src is stored at addr
void RV64Emitter::sc(Width width, Order order, Reg status, Reg src, Reg addr)
{
    requireWordOrDouble(width);
    checkReg(status);
    checkReg(src);
    checkReg(addr);
    putWord(amoType(kFunct5Sc, orderBits(order), (uint32)src, (uint32)addr, widthField(width), (uint32)status));
}

// Zaamo: WW and WD are in the base. WB and WH are Zabha (not natively verified: the test machine lacks it), so amo()
// throws for them, before anything is written, when the set has no Zabha
void RV64Emitter::amo(AmoOp op, Width width, Order order, Reg d, Reg addr, Reg src)
{
    if (width == WB || width == WH)
        requireFeature(RiscvFeatures::FEAT_ZABHA, XSTL_STRING("amo: the byte and halfword AMOs need Zabha"));
    checkReg(d);
    checkReg(addr);
    checkReg(src);
    putWord(amoType(amoFunct5(op), orderBits(order), (uint32)src, (uint32)addr, widthField(width), (uint32)d));
}

// Zacas (not natively verified: the test machine lacks it): AMOCAS.W and AMOCAS.D. AMOCAS.B and AMOCAS.H also need
// Zabha. rd holds the expected value and receives the old value, src is the new value
void RV64Emitter::amocas(Width width, Order order, Reg rd, Reg addr, Reg src)
{
    requireFeature(RiscvFeatures::FEAT_ZACAS, XSTL_STRING("amocas: needs Zacas"));
    if (width == WB || width == WH)
        requireFeature(RiscvFeatures::FEAT_ZABHA, XSTL_STRING("amocas: the byte and halfword forms need Zabha"));
    checkReg(rd);
    checkReg(addr);
    checkReg(src);
    putWord(amoType(kFunct5Amocas, orderBits(order), (uint32)src, (uint32)addr, widthField(width), (uint32)rd));
}

} // namespace rv64
