/*
 * A64LoweringWide.cpp
 *
 * The 128 bit values and the vectors of integers, and the bit moves of the
 * values the memory group refuses: 128 bit moves, loads and stores (the q
 * registers), the zero extension to them, the bit casts, the concatenation,
 * the extraction and the insertion, the broadcast,
 * the logic of vectors, and the minimum and maximum of integer lanes. The
 * scalar floats of 8 and 16 bits (and the vectors of them) are moved as their
 * bits, as the memory group moves the floats of 32 and 64 bits.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: operation <name><bits> at guest 0x<va>: ..."). The predicate
 * isSupportedWide() is true for exactly the DONE pairs, by the type of the
 * result (the source of a store, the value stored):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_MOVE                            DONE   128 bits (q registers); a float of 8 or 16 bits (and its vectors) to the same bits
 *   OP_LOAD                            DONE   128 bits (ldr q, [base, x9]); a float of 8 or 16 bits (ldar/ldapr for orders)
 *   OP_STORE                           DONE   the same types (str q, or the strb/strh forms, stlr for orders)
 *   OP_ZERO_EXTEND                     DONE   128 bits (not a vector) from a scalar of 1 to 64 bits, or from 128 bits (a copy)
 *   OP_SIGN_EXTEND                     DONE   128 bits (not a vector) from a scalar of 1 to 64 bits (sbfx, asr 63), or from 128 bits (a copy)
 *   OP_BITCAST                         DONE   any value of 1, 8, 16, 32, 64 or 128 bits; the bits are copied
 *   OP_CONCAT                          DONE   64 + 64 -> 128 bits (ins d[0], d[1]); 8..32 + 8..32 -> 16, 32, 64 bits
 *   OP_EXTRACT                         DONE   constant position: 1..64 bits of a value of 1..128 bits (a lane index for a vector source); 128 bits at position 0
 *   OP_INSERT                          DONE   constant position: into 1..64 bits (bfi); into 128 bits at a byte position (of 8..64 bits)
 *   OP_BROADCAST                       DONE   a vector of 8..64 bit lanes, 16..128 bits (dup)
 *   OP_AND, OP_OR, OP_XOR, OP_NOT, OP_AND_NOT  DONE  128 bits (any kind), vectors of 8..64 bits
 *   OP_BITWISE_SELECT                  DONE   the same types (bsl)
 *   OP_MINIMUM_SIGNED, OP_MINIMUM_UNSIGNED, OP_MAXIMUM_SIGNED, OP_MAXIMUM_UNSIGNED
 *                                      DONE   integer vectors of 8, 16, 32 bit lanes (64 or 128 bits), 64 bit lanes (128 bits, cmgt/cmhi + bsl)
 *   OP_DIVIDE_SIGNED, OP_DIVIDE_UNSIGNED, OP_REMAINDER_SIGNED, OP_REMAINDER_UNSIGNED
 *                                      DONE   128 bit integers with the fault behaviour (div and idiv of 64 bit operands):
 *                                             restoring division of 128 steps, a #DE exit for a zero divisor and the
 *                                             signed minimum over -1; the quotient and the remainder are in the slots
 *   other operations and widths        TODO   the groups of the other files
 *
 * Operands: a 128 bit constant is the immediate sign extended to 128 bits (its
 * high qword is all ones when it is negative), and it is materialised in the
 * q register by movi (zero, all ones) or two loads into x9 and x10 and an
 * ins of each qword. A narrow value is read at its own width. Module relative
 * operands are refused. Nothing is kept in a register between IR instructions.
 *
 * Register contract of the group: the vectors v0..v2 are scratch (the logic
 * and the compares), x9 and x10 hold the integer pieces, x11 the inserted bits,
 * and x16 the base-only address of an ordered access. The slots are read and
 * written at their offsets only: a 128 bit value is 16 bytes of its slot, and
 * no store writes outside the bytes of the destination slot.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringWideSupport.h"

namespace {

using namespace a64wide;

// True for the 128 bit integer divide and remainder (the form of idiv, and of div
// with 64 bit operands, whose dividend is rdx:rax)
bool isWideDivide(SemanticOperation::Operation operation)
{
    return (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
           (operation == SemanticOperation::OP_DIVIDE_UNSIGNED) ||
           (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
           (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
}

// The two's complement negation of the 128 bit value lo:hi (subs from zero, then sbc)
void negate128(a64::A64Emitter& e, a64::Reg lo, a64::Reg hi)
{
    e.subReg(a64::Width::X, lo, a64::ZR, lo, a64::Shift::LSL, 0, true);
    e.sbc(a64::Width::X, hi, a64::ZR, hi);
}

// Negates lo:hi when its sign bit (bit 63 of hi) is set
void negateIfSigned128(a64::A64Emitter& e, a64::Reg lo, a64::Reg hi)
{
    const a64::Label keep = e.newLabel();
    e.tbz(hi, 63, keep);
    negate128(e, lo, hi);
    e.bind(keep);
}

// The 128 bit divide or remainder of the operands (sources[0] the dividend, sources[1]
// the divisor), with the fault behaviour of the guest: a zero divisor, and the
// signed quotient which doesn't fit (the minimum over -1), branch to 'fault'.
// Otherwise the result is stored at the destination slot. Nothing is kept in a
// register. Registers: x9:x10 the dividend, then the quotient; x13:x14 the divisor;
// x11:x12 the remainder; x15 the count of the 128 steps; x17 the bit shifted out of
// the remainder and the quotient bit; v0 and v1 hold the signs of the quotient and
// of the remainder (the dividend's sign) while the magnitudes are divided.
// Returns NULL when it is written, or the reason it is refused
const char* emitWideDivide(const WideContext& c, SemanticOperation::Operation operation,
                           const WideSource* sources, a64::Label fault)
{
    if ((sources[0].bits != 128) || (sources[1].bits != 128))
        return "the divide of values other than 128 bits is not implemented";
    a64::A64Emitter& e = *c.emitter;
    const bool isSigned = (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
                          (operation == SemanticOperation::OP_REMAINDER_SIGNED);
    const bool isRemainder = (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
                             (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
    const a64::Width x = a64::Width::X;

    loadQword(c, sources[0], 0, a64::X9);
    loadQword(c, sources[0], 1, a64::X10);
    loadQword(c, sources[1], 0, a64::X13);
    loadQword(c, sources[1], 1, a64::X14);

    // The divide error: a zero divisor, and the signed dividend of 2^127 over -1
    const a64::Label nonZero = e.newLabel();
    e.cbnz(x, a64::X13, nonZero);
    e.cbz(x, a64::X14, fault);
    e.bind(nonZero);
    if (isSigned)
    {
        const a64::Label noOverflow = e.newLabel();
        e.moveImmediate(x, a64::X17, (uint64)0x8000000000000000ULL);
        e.cmpReg(x, a64::X10, a64::X17);
        e.bcond(a64::Cond::NE, noOverflow);
        e.cbnz(x, a64::X9, noOverflow);
        e.addImm(x, a64::X17, a64::X13, 1, false, true);
        e.bcond(a64::Cond::NE, noOverflow);
        e.addImm(x, a64::X17, a64::X14, 1, false, true);
        e.bcond(a64::Cond::EQ, fault);
        e.bind(noOverflow);

        // The signs: the quotient is negative when the signs differ, the remainder
        // has the sign of the dividend. Both are kept in v0 and v1 for the end
        e.logicReg(a64::LogicOp::EOR, x, a64::X11, a64::X10, a64::X14);
        e.fmovFromGp(x, a64::FpType::D64, 0, a64::X11);
        e.fmovFromGp(x, a64::FpType::D64, 1, a64::X10);
        negateIfSigned128(e, a64::X9, a64::X10);
        negateIfSigned128(e, a64::X13, a64::X14);
    }

    // The restoring division of the magnitudes, one bit of the dividend per step:
    // the remainder takes the top bit of the dividend, the divisor is subtracted
    // when it does not exceed the remainder (the quotient bit), and the quotient
    // bit shifts into the low bit of the dividend. A remainder of 129 bits (the
    // top bit shifted out) is always reduced, and a subtraction which borrows is
    // undone when the quotient bit is zero
    e.moveImmediate(x, a64::X11, 0);
    e.moveImmediate(x, a64::X12, 0);
    e.moveImmediate(x, a64::X15, 128);
    const a64::Label loop = e.newLabel();
    const a64::Label keep = e.newLabel();
    e.bind(loop);
    e.addReg(x, a64::X17, a64::X12, a64::X12, a64::Shift::LSL, 0, true);
    e.adc(x, a64::X17, a64::ZR, a64::ZR);                  // x17 = the bit shifted out
    e.extr(x, a64::X12, a64::X12, a64::X11, 63);           // remainder <<= 1 | dividend top bit
    e.extr(x, a64::X11, a64::X11, a64::X10, 63);
    e.extr(x, a64::X10, a64::X10, a64::X9, 63);            // dividend <<= 1
    e.lslImm(x, a64::X9, a64::X9, 1);
    e.logicReg(a64::LogicOp::ORR, x, a64::X9, a64::X9, a64::X17);
    e.subReg(x, a64::X11, a64::X11, a64::X13, a64::Shift::LSL, 0, true);
    e.sbcs(x, a64::X12, a64::X12, a64::X14);               // the borrow is in C
    e.adc(x, a64::X17, a64::ZR, a64::ZR);                  // x17 = no borrow
    e.logicReg(a64::LogicOp::ORR, x, a64::X9, a64::X9, a64::X17);
    e.tbnz(a64::X9, 0, keep);                              // quotient bit set: kept
    e.addReg(x, a64::X11, a64::X11, a64::X13, a64::Shift::LSL, 0, true);  // restored: adds, adc
    e.adc(x, a64::X12, a64::X12, a64::X14);
    e.bind(keep);
    e.subImm(x, a64::X15, a64::X15, 1, false, true);
    e.bcond(a64::Cond::NE, loop);

    if (isSigned)
    {
        e.fmovToGp(x, a64::FpType::D64, a64::X13, 1);
        const a64::Label keepRemainder = e.newLabel();
        e.tbz(a64::X13, 63, keepRemainder);
        negate128(e, a64::X11, a64::X12);
        e.bind(keepRemainder);
        e.fmovToGp(x, a64::FpType::D64, a64::X14, 0);
        const a64::Label keepQuotient = e.newLabel();
        e.tbz(a64::X14, 63, keepQuotient);
        negate128(e, a64::X9, a64::X10);
        e.bind(keepQuotient);
    }

    const a64::Reg low = isRemainder ? a64::X11 : a64::X9;
    const a64::Reg high = isRemainder ? a64::X12 : a64::X10;
    slotInt(c, a64::MemOp::STORE, low, c.destOffset, 64);
    slotInt(c, a64::MemOp::STORE, high, c.destOffset + 8, 64);
    return NULL;
}

// The whole IR operation. Returns NULL when it is written, or the reason it is
// not (the caller throws it with the operation's name and the guest address)
const char* emitWide(const WideContext& c, SemanticOperation::Operation operation,
                     const SemanticType& type, const WideSource* sources,
                     uint count)
{
    a64::A64Emitter& e = *c.emitter;
    const uint bits = type.getTotalBits();
    const uint dest = c.destOffset;
    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
    {
        const WideSource& s = sources[0];
        if (bits == 128)
        {
            if (s.bits != 128)
                return "a move between a wide value and a narrow one";
            loadVector(c, s, 0);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if (s.bits != bits)
            return "a move between values of other sizes";
        loadInt(c, s, 10, bits);
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
    {
        // The address (the first source) in x9; the value of a store (the second
        // source) in v0 or x10, loaded first because a constant uses x9 and x10
        const bool isStore = (operation == SemanticOperation::OP_STORE);
        const WideSource& address = sources[0];
        const uint addressBits = address.bits;
        if ((address.type.getKind() != SemanticType::KIND_INTEGER) ||
            address.type.isVector() || ((addressBits != 1) && (addressBits != 8) &&
                                        (addressBits != 16) && (addressBits != 32) &&
                                        (addressBits != 64)))
            return "the guest address is not an integer of 1 to 64 bits";
        if (isStore && (bits == 128))
            loadVector(c, sources[1], 0);
        else if (isStore)
            loadInt(c, sources[1], 10, bits);
        loadInt(c, address, 9, addressBits);
        if (bits == 128)
        {
            // An ordered 128 bit access has no acquire or release form: a store is
            // bracketed by full barriers, a load is followed by one
            if (c.ordered && isStore)
                e.dmb(a64::Barrier::ISH);
            e.ldstFpReg(isStore ? a64::MemOp::STORE : a64::MemOp::LOAD,
                        a64::MemSize::SZ128, 0, c.base, a64::X9);
            if (c.ordered)
                e.dmb(a64::Barrier::ISH);
            if (!isStore)
                slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        // A float of 8 or 16 bits (or of 32 and 64 bits in a vector): the memory
        // group's access, with its orders
        const a64::MemOp op = isStore ? a64::MemOp::STORE : a64::MemOp::LOAD;
        if (!c.ordered)
        {
            e.ldstReg(op, sizeOf(bits), false, widthOf(bits), a64::X10, c.base, a64::X9);
        } else
        {
            e.addReg(a64::Width::X, a64::X16, c.base, a64::X9);
            if (isStore)
                e.stlr(sizeOf(bits), a64::X10, a64::X16);
            else if (c.useLdapr)
                e.ldapr(sizeOf(bits), a64::X10, a64::X16);
            else
                e.ldar(sizeOf(bits), a64::X10, a64::X16);
        }
        if (!isStore)
            slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_ZERO_EXTEND:
    {
        const WideSource& s = sources[0];
        if (s.type.isVector() || type.isVector())
            return "the zero extension of vectors is not implemented";
        if (s.bits == 128)
        {
            // A zero extension of 128 bits to 128 bits is the value itself
            if (bits != 128)
                return "a zero extension from 128 bits to a narrow value is not valid";
            loadVector(c, s, 0);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if (s.bits > 64)
            return "the zero extension of vectors is not implemented";
        loadInt(c, s, 10, s.bits);
        e.vMovi(a64::VecArr::B16, 0, 0);
        e.vInsGeneral(a64::VecArr::D2, 0, 0, a64::X10);
        slotFp(c, a64::MemOp::STORE, 0, dest, 128);
        return NULL;
    }
    case SemanticOperation::OP_SIGN_EXTEND:
    {
        // A sign extension to 128 bits: the low qword is the value sign extended to 64 bits
        // (sbfx from its width), the high qword is its sign (asr 63)
        const WideSource& s = sources[0];
        if (s.type.isVector() || type.isVector())
            return "the sign extension of vectors is not implemented";
        if (s.bits == 128)
        {
            loadVector(c, s, 0);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if (s.bits > 64)
            return "the sign extension of values of this size is not implemented";
        loadInt(c, s, 9, s.bits);
        if (s.bits < 64)
            e.sbfx(a64::Width::X, a64::X9, a64::X9, 0, s.bits);
        e.asrImm(a64::Width::X, a64::X10, a64::X9, 63);
        slotInt(c, a64::MemOp::STORE, 9, dest, 64);
        slotInt(c, a64::MemOp::STORE, 10, dest + 8, 64);
        return NULL;
    }
    case SemanticOperation::OP_BITCAST:
    {
        if (sources[0].bits != bits)
            return "the bit cast of values of other sizes";
        if (bits == 128)
        {
            loadVector(c, sources[0], 0);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        loadInt(c, sources[0], 10, bits);
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_CONCAT:
    {
        // d = high:low (the low part is the first source)
        const WideSource& low = sources[0];
        const WideSource& high = sources[1];
        if (low.bits + high.bits != bits)
            return "the parts of the concatenation are not its size";
        if (bits == 128)
        {
            if ((low.bits != 64) || (high.bits != 64))
                return "a concatenation of 128 bits is two parts of 64 bits";
            loadInt(c, low, 9, 64);
            loadInt(c, high, 10, 64);
            e.vInsGeneral(a64::VecArr::D2, 0, 0, a64::X9);
            e.vInsGeneral(a64::VecArr::D2, 0, 1, a64::X10);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if ((low.bits < 8) || (high.bits < 8))
            return "the parts of the concatenation are not 8 to 64 bits";
        loadInt(c, low, 10, low.bits);
        loadInt(c, high, 11, high.bits);
        e.lslImm(a64::Width::X, a64::X11, a64::X11, low.bits);
        e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X10, a64::X10, a64::X11);
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_EXTRACT:
    {
        // d = the bits of s0 at bit s1 (a lane index for a vector source)
        const WideSource& source = sources[0];
        const WideSource& position = sources[1];
        if (!position.isConstant)
            return "the position is not a constant";
        const uint scale = (source.type.isVector() && !type.isVector()) ?
                           source.type.getElementBits() : 1;
        const uint64 at = (uint64)(uint32)position.low * scale;
        const uint sourceBits = source.bits;
        if (bits == 128)
        {
            if (at >= sourceBits)
            {
                e.vMovi(a64::VecArr::B16, 0, 0);
            } else
            {
                if (at != 0)
                    return "an extraction of 128 bits at a position other than 0 is not implemented";
                if (sourceBits == 128)
                {
                    loadVector(c, source, 0);
                } else
                {
                    loadInt(c, source, 10, sourceBits);
                    e.vMovi(a64::VecArr::B16, 0, 0);
                    e.vInsGeneral(a64::VecArr::D2, 0, 0, a64::X10);
                }
            }
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        if (at >= sourceBits)
        {
            e.moveImmediate(a64::Width::X, a64::X10, 0);
        } else if (sourceBits <= 64)
        {
            loadInt(c, source, 10, sourceBits);
            if (at > 0)
                e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)at);
        } else
        {
            // The qwords of the 128 bit source: the bits from the low one, and
            // the ones of the high one the field needs
            if (at < 64)
            {
                loadQword(c, source, 0, 10);
                if (at > 0)
                    e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)at);
                if (at + bits > 64)
                {
                    loadQword(c, source, 1, 11);
                    e.lslImm(a64::Width::X, a64::X11, a64::X11, (uint)(64 - at));
                    e.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X10, a64::X10,
                               a64::X11);
                }
            } else
            {
                loadQword(c, source, 1, 10);
                if (at > 64)
                    e.lsrImm(a64::Width::X, a64::X10, a64::X10, (uint)(at - 64));
            }
        }
        if (bits < 64)
            e.ubfx(a64::Width::X, a64::X10, a64::X10, 0, bits);
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_INSERT:
    {
        // d = s0 with s1 written at bit s2 (a lane index for a vector d)
        const WideSource& base = sources[0];
        const WideSource& inserted = sources[1];
        const WideSource& position = sources[2];
        if (base.bits != bits)
            return "the value and the result are not the same size";
        if (!position.isConstant)
            return "the position is not a constant";
        const uint scale = (type.isVector() && !inserted.type.isVector()) ?
                           type.getElementBits() : 1;
        const uint64 at = (uint64)(uint32)position.low * scale;
        if (bits == 128)
        {
            if (at >= 128)
            {
                loadVector(c, base, 0);
            } else if ((inserted.bits == 128) && (at == 0))
            {
                loadVector(c, inserted, 0);
            } else
            {
                const uint ib = inserted.bits;
                const bool isWhole = (ib == 8) || (ib == 16) || (ib == 32) || (ib == 64);
                if (!isWhole || ((at % 8) != 0) || (at + ib > 128))
                    return "an insertion into 128 bits is implemented for the whole bytes only";
                // The base is copied first (x9 may be used for it), the inserted
                // value is read before the store of the copy
                loadVector(c, base, 0);
                loadInt(c, inserted, 9, ib);
                slotFp(c, a64::MemOp::STORE, 0, dest, 128);
                slotInt(c, a64::MemOp::STORE, 9, dest + (uint)(at / 8), ib);
                return NULL;
            }
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
            return NULL;
        }
        loadInt(c, base, 10, bits);
        if (at < bits)
        {
            if (inserted.bits > 64)
                return "the inserted value is wider than the result";
            const uint count = (at + inserted.bits > bits) ? (uint)(bits - at) :
                               inserted.bits;
            loadInt(c, inserted, 11, inserted.bits);
            if (count < inserted.bits)
                e.ubfx(a64::Width::X, a64::X11, a64::X11, 0, count);
            e.bfi(a64::Width::X, a64::X10, a64::X11, (uint)at, count);
        }
        slotInt(c, a64::MemOp::STORE, 10, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_BROADCAST:
    {
        // every lane is the low element of the scalar
        const WideSource& scalar = sources[0];
        const uint lane = type.getElementBits();
        const uint lanes = type.getLanes();
        if (scalar.bits > 64)
            return "the broadcast of a value of more than 64 bits is not implemented";
        loadInt(c, scalar, 9, (scalar.bits < lane) ? scalar.bits : lane);
        if (bits == 128)
        {
            e.vDupGeneral(arrangementOf(lane, 128), 0, a64::X9);
            slotFp(c, a64::MemOp::STORE, 0, dest, 128);
        } else if (lane == 64)
        {
            return "the broadcast of these lanes is not implemented";
        } else if (bits == 64)
        {
            e.vDupGeneral(arrangementOf(lane, 64), 0, a64::X9);
            slotFp(c, a64::MemOp::STORE, 0, dest, 64);
        } else
        {
            for (uint i = 0; i < lanes; i++)
                slotInt(c, a64::MemOp::STORE, 9, dest + i * (lane / 8), lane);
        }
        return NULL;
    }
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
    {
        // The vectors of the bits: v0 (and the result), v1, v2; q for 128 bits
        const uint operands = (operation == SemanticOperation::OP_NOT) ? 1 :
                              (operation == SemanticOperation::OP_BITWISE_SELECT) ? 3 : 2;
        for (uint i = 0; i < operands; i++)
        {
            if (sources[i].bits != bits)
                return "the logic of values of other sizes is not implemented";
            loadVector(c, sources[i], i);
        }
        const bool q = (bits == 128);
        switch (operation)
        {
        case SemanticOperation::OP_AND:     e.vLogic(a64::LogicOp::AND, q, 0, 0, 1); break;
        case SemanticOperation::OP_OR:      e.vLogic(a64::LogicOp::ORR, q, 0, 0, 1); break;
        case SemanticOperation::OP_XOR:     e.vLogic(a64::LogicOp::EOR, q, 0, 0, 1); break;
        case SemanticOperation::OP_NOT:     e.vNot(q, 0, 0); break;
        case SemanticOperation::OP_AND_NOT: e.vLogic(a64::LogicOp::BIC, q, 0, 1, 0); break;
        default:  // d = (s0 & s1) | (~s0 & s2): the mask s0 is v0
            e.vBitSelect(a64::VSelectOp::BSL, q, 0, 1, 2);
            break;
        }
        slotFp(c, a64::MemOp::STORE, 0, dest, bits);
        return NULL;
    }
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
    {
        const bool isSigned = (operation == SemanticOperation::OP_MINIMUM_SIGNED) ||
                              (operation == SemanticOperation::OP_MAXIMUM_SIGNED);
        const bool isMaximum = (operation == SemanticOperation::OP_MAXIMUM_SIGNED) ||
                               (operation == SemanticOperation::OP_MAXIMUM_UNSIGNED);
        const uint lane = type.getElementBits();
        if ((sources[0].bits != bits) || (sources[1].bits != bits))
            return "the minimum or maximum of values of other sizes is not implemented";
        loadVector(c, sources[0], 0);
        loadVector(c, sources[1], 1);
        if (lane == 64)
        {
            // The mask of a > b, then the select of the lanes (bsl takes the
            // mask's bit: b or a for the minimum, a or b for the maximum)
            e.vCompare(isSigned ? a64::VCmpOp::CMGT : a64::VCmpOp::CMHI, a64::VecArr::D2,
                       2, 0, 1);
            if (isMaximum)
                e.vBitSelect(a64::VSelectOp::BSL, true, 2, 0, 1);
            else
                e.vBitSelect(a64::VSelectOp::BSL, true, 2, 1, 0);
            slotFp(c, a64::MemOp::STORE, 2, dest, 128);
            return NULL;
        }
        a64::VMinMaxOp minMax;
        if (isSigned)
            minMax = isMaximum ? a64::VMinMaxOp::SMAX : a64::VMinMaxOp::SMIN;
        else
            minMax = isMaximum ? a64::VMinMaxOp::UMAX : a64::VMinMaxOp::UMIN;
        e.vMinMax(minMax, arrangementOf(lane, bits), 0, 0, 1);
        slotFp(c, a64::MemOp::STORE, 0, dest, bits);
        return NULL;
    }
    default:
        if (isFloatPackedOperation(operation, type))
            return emitFloatPacked(c, operation, type, sources, count);
        return emitPacked(c, operation, type, sources, count);
    }
}

} // namespace

namespace a64lowering {

bool isSupportedWide(SemanticOperation::Operation operation,
                     const SemanticType& type)
{
    const uint bits = type.getTotalBits();
    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
        return (isValue(type) && (bits == 128)) || isNarrowFloat(type);
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SIGN_EXTEND:
        return isValue(type) && (bits == 128) && !type.isVector();
    case SemanticOperation::OP_EXTRACT:
    case SemanticOperation::OP_INSERT:
    case SemanticOperation::OP_BITCAST:
        return isValue(type) && ((bits == 1) || (bits == 8) || (bits == 16) ||
                                 (bits == 32) || (bits == 64) || (bits == 128));
    case SemanticOperation::OP_CONCAT:
        return isValue(type) && ((bits == 16) || (bits == 32) || (bits == 64) ||
                                 (bits == 128));
    case SemanticOperation::OP_BROADCAST:
        return isValue(type) && type.isVector() && !type.isScalable() &&
               ((type.getElementBits() == 8) || (type.getElementBits() == 16) ||
                (type.getElementBits() == 32) || (type.getElementBits() == 64)) &&
               ((bits == 16) || (bits == 32) || (bits == 64) || (bits == 128));
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
        return isValue(type) && ((bits == 128) ||
               (type.isVector() && ((bits == 8) || (bits == 16) || (bits == 32) ||
                                    (bits == 64))));
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
        return isIntegerLanes(type, true);
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
        return isValue(type) && (type.getKind() == SemanticType::KIND_INTEGER) &&
               !type.isVector() && (bits == 128);
    default:
        return isSupportedPacked(operation, type) || isSupportedFloatPacked(operation, type);
    }
}

} // namespace a64lowering

bool BlockLowering::lowerWide(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    // The forms of the other groups are not this group's (a conversion of 32 bit
    // integers to doubles is this group's: the vector group needs equal widths). The
    // packed float operations are this group's with the IA-32 behaviour; the same
    // operations with another behaviour are the vector group's
    if (!a64wide::isFloatPackedInstruction(instruction))
    {
        if (a64wide::isSupportedFloatPacked(operation, instruction.getType()) ||
            (!a64lowering::isSupportedWide(operation, instruction.getType()) &&
             !a64wide::isWidenedIntToFloat(instruction)))
            return false;
    }

    WideContext context;
    context.emitter = &m_emitter;
    context.state = getStateReg();
    context.base = getBaseReg();
    const SemanticOperation::MemoryOrder order = instruction.getMemoryOrder();
    context.ordered = (order != SemanticOperation::ORDER_RELAXED);
    context.useLdapr = (order == SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT) &&
                       m_features.has(ArmFeatures::FEAT_LRCPC);
    context.destOffset = 0;
    context.condition = instruction.getCondition();
    context.attributes = instruction.getAttributes();
    context.behavior = instruction.getBehavior();
    context.rounding = instruction.getRoundingMode();
    if (operation != SemanticOperation::OP_STORE)
        context.destOffset = getSlotOffset(instruction.getDestination());

    WideSource sources[3];
    const uint count = SemanticOperation::getSourcesCount(operation);
    for (uint i = 0; i < count; i++)
    {
        const SemanticOperand& operand = instruction.getSource(i);
        if (isModuleRelative(operand))
            fail("a module relative operand is not implemented");
        WideSource& source = sources[i];
        source.type = operand.getType();
        source.bits = source.type.getTotalBits();
        source.isConstant = isConstant(operand);
        source.low = (uint64)operand.getValue();
        // A 128 bit constant is the immediate sign extended to 128 bits
        source.high = ((source.bits == 128) && (operand.getValue() < 0)) ? ~(uint64)0 : 0;
        source.offset = source.isConstant ? 0 : getSlotOffset(operand);
    }

    if (isWideDivide(operation))
    {
        // The divide error exit is the one of OP_TRAP of the fault kind, at this instruction
        if (instruction.getBehavior() != SemanticOperation::BEHAVIOR_DIVIDE_FAULT)
            fail("the behaviour of a 128 bit division by zero is not a fault");
        const a64::Label fault = m_emitter.newLabel();
        const a64::Label done = m_emitter.newLabel();
        const char* divideReason = emitWideDivide(context, operation, sources, fault);
        if (divideReason != NULL)
            fail(divideReason);
        m_emitter.b(done);
        m_emitter.bind(fault);
        const uint64 reason = (uint64)SemanticExit::EXIT_TRAP |
            ((uint64)SemanticOperation::TRAP_FAULT << SemanticExit::EXIT_TRAP_KIND_SHIFT);
        emitExitConstant(getGuestAddress(), (uint)reason);
        m_emitter.bind(done);
        return true;
    }

    const char* reason = emitWide(context, operation, instruction.getType(),
                                  sources, count);
    if (reason != NULL)
        fail(reason);
    return true;
}
