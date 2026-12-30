/*
 * A64LoweringMemory.cpp
 *
 * Data movement of integers, floats and vectors of up to 64 bits: moves,
 * zero and sign extensions, truncations, guest loads and stores (with the
 * memory orders of the IR), and fences. A value is moved as its bits: the
 * scalar floats of 32 and 64 bits and the vectors go through the integer
 * registers. The 16 bit floats and the 128 bit forms are not written here.
 *
 * Coverage of the IR operations (an operation or width which is not DONE is
 * refused by lowerOperation() with "A64 lowering: operation <name><bits> at
 * guest 0x<va>: ..."):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   MOVE                               DONE   scalar 1, 8, 16, 32, 64; f32, f64; vectors of 8..64 bits
 *   ZERO_EXTEND SIGN_EXTEND            DONE   scalar 1..64 (source narrower or equal); sxtb/sxth/sxtw, neg for a boolean
 *   TRUNCATE                           DONE   scalar 1..64 (source wider or equal); a boolean keeps bit 0
 *   LOAD                               DONE   scalar 1, 8..64; f32, f64; vectors of 8..64 bits; [base, x9]; ldar/ldapr for orders
 *   STORE                              DONE   the same types; [base, x9]; stlr for orders other than relaxed
 *   FENCE                              DONE   dmb ishld (loads before), dmb ishst (stores before stores), dmb ish otherwise
 *   FENCE_INSTRUCTION                  DONE   nothing (guest code that rewrites itself runs in the interpreter)
 *   16 bit floats, 128 bit forms       TODO   the wide group (A64LoweringWide.cpp) and the float groups
 *   other operations                   TODO   the groups of the other files
 *
 * Register contract of the group: x9 holds the guest address, x10 the value
 * (both written before each access), and x16 the base-only address of an
 * ordered access (ldar, ldapr, stlr). x17 is used only by the slot helpers.
 * Nothing is kept between IR instructions.
 *
 * Memory orders: a load with ORDER_RELAXED is ldr. ORDER_ACQUIRE_PROCESSOR_CONSISTENT
 * is ldapr with FEAT_LRCPC, and ldar otherwise. Any other load order is ldar,
 * which is at least as strong as the order asked. A store with ORDER_RELAXED is
 * str; any other order is stlr, again at least as strong.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace {

// The bits of a scalar integer (a boolean is 1), 0 for the other types
uint scalarIntegerBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

// True for a float of single or double precision (the element of a vector, or the scalar)
bool isSingleOrDouble(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_FLOAT) &&
           ((type.getFloatFormat() == SemanticType::FLOAT_SINGLE) ||
            (type.getFloatFormat() == SemanticType::FLOAT_DOUBLE));
}

// The bits of a value moved as its bits: a scalar integer, a scalar float of 32
// or 64 bits, or a vector of 8..64 bits whose lanes are integers or floats of
// 32 or 64 bits. 0 for the other types (16 bit floats, 128 bit forms, masks)
uint valueBits(const SemanticType& type)
{
    if (type.isScalable())
        return 0;
    if (type.isVector())
    {
        const SemanticType element = type.getElementType();
        const bool isElement = (element.getKind() == SemanticType::KIND_INTEGER) ||
                               isSingleOrDouble(element);
        const uint bits = type.getTotalBits();
        if (isElement && ((bits == 8) || (bits == 16) || (bits == 32) || (bits == 64)))
            return bits;
        return 0;
    }
    if (type.getKind() == SemanticType::KIND_FLOAT)
        return isSingleOrDouble(type) ? type.getTotalBits() : 0;
    return scalarIntegerBits(type);
}

// The barrier of OP_FENCE. DMB ISHLD orders the loads before the fence against
// the later loads and stores (and nothing else); DMB ISHST orders the stores
// before it against the later stores only. A fence that orders the stores
// before against a later load, or a sequential fence, needs DMB ISH
a64::Barrier fenceBarrier(const SemanticInstruction& instruction)
{
    if (instruction.getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL)
        return a64::Barrier::ISH;
    const uint access = instruction.getFenceAccess();
    const uint before = access & ((uint)SemanticOperation::FENCE_BEFORE_LOADS |
                                  (uint)SemanticOperation::FENCE_BEFORE_STORES);
    const uint after = access & ((uint)SemanticOperation::FENCE_AFTER_LOADS |
                                 (uint)SemanticOperation::FENCE_AFTER_STORES);
    if (before == (uint)SemanticOperation::FENCE_BEFORE_LOADS)
        return a64::Barrier::ISHLD;
    if ((before == (uint)SemanticOperation::FENCE_BEFORE_STORES) &&
        (after == (uint)SemanticOperation::FENCE_AFTER_STORES))
        return a64::Barrier::ISHST;
    return a64::Barrier::ISH;
}

} // namespace

namespace a64lowering {

bool isSupportedMemory(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FENCE:
    case SemanticOperation::OP_FENCE_INSTRUCTION:
        return true;
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
        return valueBits(type) != 0;
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SIGN_EXTEND:
    case SemanticOperation::OP_TRUNCATE:
        return scalarIntegerBits(type) != 0;
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerMemory(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (operation == SemanticOperation::OP_FENCE_INSTRUCTION)
        return true;
    if (operation == SemanticOperation::OP_FENCE)
    {
        m_emitter.dmb(fenceBarrier(instruction));
        return true;
    }
    // The forms of the other groups (the 128 bit ones) are not this group's
    if (!a64lowering::isSupportedMemory(operation, instruction.getType()))
        return false;
    const SemanticType& type = instruction.getType();
    const bool isRelaxed =
        (instruction.getMemoryOrder() == SemanticOperation::ORDER_RELAXED);

    if (operation == SemanticOperation::OP_STORE)
    {
        // memory[address] = value: the address in x9, the value in x10
        const uint bits = valueBits(type);
        const uint addressBits = scalarIntegerBits(instruction.getSource(0).getType());
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        loadOperand(instruction.getSource(0), 9, addressBits);
        loadOperand(instruction.getSource(1), 10, bits);
        if (isRelaxed)
        {
            accessGuest(a64::MemOp::STORE, 10, memSizeOf(bits), false, widthOf(bits));
        } else
        {
            computeGuestBase(16);
            m_emitter.stlr(memSizeOf(bits), a64::X10, a64::X16);
        }
        return true;
    }

    if (operation == SemanticOperation::OP_LOAD)
    {
        // x10 = memory[address] (address in x9), then the destination
        const uint bits = valueBits(type);
        const uint addressBits = scalarIntegerBits(instruction.getSource(0).getType());
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        loadOperand(instruction.getSource(0), 9, addressBits);
        if (isRelaxed)
        {
            accessGuest(a64::MemOp::LOAD, 10, memSizeOf(bits), false, widthOf(bits));
        } else
        {
            computeGuestBase(16);
            if ((instruction.getMemoryOrder() ==
                 SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT) &&
                m_features.has(ArmFeatures::FEAT_LRCPC))
            {
                m_emitter.ldapr(memSizeOf(bits), a64::X10, a64::X16);
            } else
            {
                m_emitter.ldar(memSizeOf(bits), a64::X10, a64::X16);
            }
        }
        // A boolean is bit 0 of its byte
        if (bits == 1)
            m_emitter.ubfx(a64::Width::W, a64::X10, a64::X10, 0, 1);
        storeDestination(10, bits);
        return true;
    }

    // MOVE, ZERO_EXTEND, SIGN_EXTEND, TRUNCATE: the source is loaded at its own
    // width (zero extended), extended in the register, and stored at the width
    // of the destination
    const SemanticOperand& source = instruction.getSource(0);
    const uint bits = (operation == SemanticOperation::OP_MOVE) ? valueBits(type) :
                                                                  scalarIntegerBits(type);
    const uint sourceBits = (operation == SemanticOperation::OP_MOVE) ?
                        valueBits(source.getType()) : scalarIntegerBits(source.getType());
    if ((sourceBits == 0) && (operation == SemanticOperation::OP_TRUNCATE) &&
        !isConstant(source) && !isModuleRelative(source) &&
        (source.getType().getTotalBits() >= bits))
    {
        // The low bits of a wider value (a float, a vector or a 128 bit integer
        // in its slot) are the first bytes of the slot: a narrower load
        loadSlot(10, getSlotOffset(source), bits);
        if (bits == 1)
            m_emitter.ubfx(a64::Width::W, a64::X10, a64::X10, 0, 1);
        storeDestination(10, bits);
        return true;
    }
    if (sourceBits == 0)
        fail("the source is not an integer of 1 to 64 bits, or a value of 8 to 64 bits");
    if ((operation == SemanticOperation::OP_ZERO_EXTEND) ||
        (operation == SemanticOperation::OP_SIGN_EXTEND))
    {
        if (bits < sourceBits)
            fail("the destination is narrower than the source");
    } else if ((operation == SemanticOperation::OP_TRUNCATE) && (bits > sourceBits))
    {
        fail("the destination is wider than the source");
    }
    loadOperand(source, 10, sourceBits);
    if ((operation == SemanticOperation::OP_SIGN_EXTEND) && (sourceBits < bits))
    {
        switch (sourceBits)
        {
        case 1:  m_emitter.negReg(a64::Width::X, a64::X10, a64::X10); break;
        case 8:  m_emitter.sxtb(a64::Width::X, a64::X10, a64::X10); break;
        case 16: m_emitter.sxth(a64::Width::X, a64::X10, a64::X10); break;
        case 32: m_emitter.sxtw(a64::X10, a64::X10); break;
        default: break;
        }
    }
    // A wider value moved or truncated into a boolean keeps its low bit
    if ((bits == 1) && (sourceBits != 1))
        m_emitter.ubfx(a64::Width::W, a64::X10, a64::X10, 0, 1);
    storeDestination(10, bits);
    return true;
}

void BlockLowering::accessGuest(a64::MemOp op, uint rt, a64::MemSize size,
                                bool signExtend, a64::Width width)
{
    // [base, x9]: the guest address is in x9 (no clobber)
    m_emitter.ldstReg(op, size, signExtend, width, (a64::Reg)rt, getBaseReg(),
                      a64::X9);
}

void BlockLowering::accessGuestFp(a64::MemOp op, uint v, a64::MemSize size)
{
    m_emitter.ldstFpReg(op, size, v, getBaseReg(), a64::X9);
}

void BlockLowering::computeGuestBase(uint rd)
{
    // rd = base + x9, a plain address for the forms without an offset
    m_emitter.addReg(a64::Width::X, (a64::Reg)rd, getBaseReg(), a64::X9);
}
