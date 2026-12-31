/*
 * RV64LoweringMemory.cpp
 *
 * Data movement of integers, floats and vectors of up to 64 bits: moves, zero
 * and sign extensions, truncations, guest loads and stores (with the memory
 * orders of the IR), and fences. A value is moved as its bits: the scalar
 * floats of 32 and 64 bits and the vectors of 8 to 64 bits go through the
 * integer registers. The 128 bit forms are not written here.
 *
 * Coverage of the IR operations (an operation or width which is not covered is
 * refused by lowerOperation()):
 *
 *   Operation                          Note
 *   ---------------------------------  -------------------------------------
 *   MOVE                               scalar 1, 8, 16, 32, 64; f32, f64;
 *                                      vectors of 8..64 bits
 *   ZERO_EXTEND SIGN_EXTEND            scalar 1..64 (source narrower or equal)
 *   TRUNCATE                           scalar 1..64 (source at least as wide)
 *   LOAD STORE                         the types of MOVE
 *   FENCE                              fence pred, succ of the FENCE_* sets
 *   FENCE_INSTRUCTION                  nothing (guest code that rewrites
 *                                      itself runs in the interpreter)
 *   STORE_MASKED                       a 128 bit vector of 8..64 bit lanes: the lanes
 *                                      whose mask bit is set, in order. As the
 *                                      interpreter, the set lanes are read first (a
 *                                      fault stops before any store), then stored
 *
 * Register contract of the group: a0 holds the guest address of an access and
 * then the host address (memory base plus guest address), a1 the value.
 * Nothing is kept between IR instructions.
 *
 * Memory orders (the RISC-V unprivileged specification, the recommended
 * mapping with fences only, so there is no alignment requirement):
 *   load, RELAXED              l
 *   load, ACQUIRE_PC           l; fence r,rw
 *   load, ACQUIRE and others   fence w,r; l; fence r,rw
 *   load, SEQUENTIAL           fence rw,rw; l; fence r,rw
 *   store, RELAXED             s
 *   store, RELEASE and others  fence rw,w; s
 * A fence with ORDER_SEQUENTIAL is fence rw,rw; the others take their sets
 * from the FENCE_* bits (the legalizer's TSO fences are of that form).
 *
 * ORDER_ACQUIRE is RCsc (an ARM LDAR): it must not be performed before an
 * earlier release store (an ARM STLR), which the release form 'fence rw,w; s'
 * alone does not give; the leading 'fence w,r' does. The processor consistent
 * acquire (ORDER_ACQUIRE_PROCESSOR_CONSISTENT, an ARM LDAPR) may pass it.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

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

// True for a float of single or double precision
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

// The lane bits (8, 16, 32 or 64) of a 128 bit integer vector, 0 for the others
uint maskedLaneBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || !type.isVector() ||
        type.isScalable() || (type.getTotalBits() != 128))
        return 0;
    const uint bits = type.getElementBits();
    return ((bits == 8) || (bits == 16) || (bits == 32) || (bits == 64)) ? bits : 0;
}

} // namespace

namespace rv64lowering {

bool isSupportedMemory(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_FENCE:
    case SemanticOperation::OP_FENCE_INSTRUCTION:
        return true;
    case SemanticOperation::OP_STORE_MASKED:
        return maskedLaneBits(type) != 0;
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

} // namespace rv64lowering

bool RV64BlockLowering::lowerMemory(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedMemory(operation, instruction.getType()))
        return false;
    if (operation == SemanticOperation::OP_STORE_MASKED)
    {
        // The address (a narrow integer), the data (the lanes) and the mask (a bit per lane)
        const uint laneBits = maskedLaneBits(instruction.getType());
        const uint lanes = 128 / laneBits;
        const SemanticOperand& address = instruction.getSource(0);
        const SemanticOperand& mask = instruction.getSource(2);
        const uint addressBits = scalarIntegerBits(address.getType());
        if ((addressBits == 0) || (mask.getType().getTotalBits() != lanes) ||
            (instruction.getSource(1).getType().getTotalBits() != 128))
            fail("a masked store is of a 128 bit vector, a bit of the mask per lane, at an integer address");
        const rv64::Width width = widthOf(laneBits);
        const uint laneBytes = laneBits / 8;
        // The host address in a0 (the probe reads through it), the mask in a2
        loadOperand(address, rv64::A0, addressBits);
        computeGuestBase(rv64::A0);
        loadOperand(mask, rv64::A2, lanes);
        for (uint lane = 0; lane < lanes; lane++)
        {
            const rv64::Label skip = m_emitter.newLabel();
            m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A2, lane);
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, 1);
            m_emitter.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, skip);
            m_emitter.load(width, true, rv64::T3, rv64::A0, lane * laneBytes);
            m_emitter.bind(skip);
        }
        const uint dataOffset = getSlotOffset(instruction.getSource(1));
        for (uint lane = 0; lane < lanes; lane++)
        {
            const rv64::Label skip = m_emitter.newLabel();
            m_emitter.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A2, lane);
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::T0, 1);
            m_emitter.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, skip);
            loadSlot(rv64::A1, dataOffset + lane * laneBytes, laneBits);
            m_emitter.store(width, rv64::A1, rv64::A0, lane * laneBytes);
            m_emitter.bind(skip);
        }
        return true;
    }
    if (operation == SemanticOperation::OP_FENCE_INSTRUCTION)
        return true;
    if (operation == SemanticOperation::OP_FENCE)
    {
        // The sets of the access bits; a sequential fence is the full one
        if (instruction.getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL)
        {
            m_emitter.fence(rv64::FS_R | rv64::FS_W, rv64::FS_R | rv64::FS_W);
            return true;
        }
        const uint access = instruction.getFenceAccess();
        uint pred = 0;
        uint succ = 0;
        if (access & SemanticOperation::FENCE_BEFORE_LOADS)
            pred |= rv64::FS_R;
        if (access & SemanticOperation::FENCE_BEFORE_STORES)
            pred |= rv64::FS_W;
        if (access & SemanticOperation::FENCE_AFTER_LOADS)
            succ |= rv64::FS_R;
        if (access & SemanticOperation::FENCE_AFTER_STORES)
            succ |= rv64::FS_W;
        m_emitter.fence(pred, succ);
        return true;
    }

    const SemanticType& type = instruction.getType();
    const SemanticOperation::MemoryOrder order = instruction.getMemoryOrder();
    if (operation == SemanticOperation::OP_LOAD ||
        operation == SemanticOperation::OP_STORE)
    {
        const uint bits = valueBits(type);
        const uint addressBits = scalarIntegerBits(instruction.getSource(0).getType());
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        // The host address in a0, the value in a1
        loadOperand(instruction.getSource(0), rv64::A0, addressBits);
        if (operation == SemanticOperation::OP_STORE)
        {
            loadOperand(instruction.getSource(1), rv64::A1, bits);
            computeGuestBase(rv64::A0);
            if (order != SemanticOperation::ORDER_RELAXED)
                m_emitter.fence(rv64::FS_R | rv64::FS_W, rv64::FS_W);
            storeGuest(rv64::A1, bits);
            return true;
        }
        computeGuestBase(rv64::A0);
        if (order == SemanticOperation::ORDER_SEQUENTIAL)
            m_emitter.fence(rv64::FS_R | rv64::FS_W, rv64::FS_R | rv64::FS_W);
        else if ((order != SemanticOperation::ORDER_RELAXED) &&
                 (order != SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT))
            m_emitter.fence(rv64::FS_W, rv64::FS_R);
        loadGuest(rv64::A1, bits, true);
        if (order != SemanticOperation::ORDER_RELAXED)
            m_emitter.fence(rv64::FS_R, rv64::FS_R | rv64::FS_W);
        // A boolean is bit 0 of its byte
        if (bits == 1)
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::A1, rv64::A1, 1);
        storeDestination(rv64::A1, bits);
        return true;
    }

    // MOVE, ZERO_EXTEND, SIGN_EXTEND, TRUNCATE: the source is loaded at the
    // width of the result (zero extended, so the low bits of a wider source
    // are its low bytes), extended in the register, and stored
    const SemanticOperand& source = instruction.getSource(0);
    if (operation == SemanticOperation::OP_MOVE)
    {
        const uint bits = valueBits(type);
        if ((bits == 0) || (valueBits(source.getType()) != bits))
            fail("a move is between two values of the same type of 8 to 64 bits");
        loadOperand(source, rv64::A1, bits);
        storeDestination(rv64::A1, bits);
        return true;
    }
    const uint bits = scalarIntegerBits(type);
    if (operation == SemanticOperation::OP_TRUNCATE)
    {
        if (source.getType().getTotalBits() < bits)
            fail("the destination of a truncation is wider than the source");
        loadOperand(source, rv64::A1, bits);
        if (bits == 1)
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::A1, rv64::A1, 1);
        storeDestination(rv64::A1, bits);
        return true;
    }
    const uint sourceBits = scalarIntegerBits(source.getType());
    if ((sourceBits == 0) || (bits < sourceBits))
        fail("an extension is of an integer of 1 to 64 bits to a wider one");
    loadOperand(source, rv64::A1, sourceBits);
    if ((operation == SemanticOperation::OP_SIGN_EXTEND) && (sourceBits < 64))
    {
        // The value is shifted to the top and back: the sign of the source
        // fills the rest. A 32 bit source is addiw 0 (sign extended by the word form)
        if (sourceBits == 32)
        {
            m_emitter.sextW(rv64::A1, rv64::A1);
        } else
        {
            m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::A1, rv64::A1, 64 - sourceBits);
            m_emitter.shiftImm(rv64::ShiftOp::SRAI, rv64::A1, rv64::A1, 64 - sourceBits);
        }
    }
    storeDestination(rv64::A1, bits);
    return true;
}

void RV64BlockLowering::computeGuestBase(rv64::Reg rd)
{
    // The host address of an access is written where loadGuest() and
    // storeGuest() address it (a0)
    if (rd != rv64::A0)
        fail("the host address of a guest access is computed in a0");
    m_emitter.op(rv64::RegOp::ADD, rd, getBaseReg(), rv64::A0);
}

void RV64BlockLowering::loadGuest(rv64::Reg rd, uint bits, bool isUnsigned)
{
    // There is no unsigned doubleword load: a 64 bit value is ld
    const rv64::Width width = widthOf(bits);
    m_emitter.load(width, isUnsigned && (width != rv64::WD), rd, rv64::A0, 0);
}

void RV64BlockLowering::storeGuest(rv64::Reg rs, uint bits)
{
    m_emitter.store(widthOf(bits), rs, rv64::A0, 0);
}
