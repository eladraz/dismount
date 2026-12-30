/*
 * RV64LoweringAtomic.cpp
 *
 * The atomic operations of integers of 8, 16, 32 and 64 bits: OP_ATOMIC_EXCHANGE,
 * OP_ATOMIC_COMPARE_EXCHANGE and OP_ATOMIC_RMW (the combine operations ADD,
 * SUBTRACT, AND, AND_NOT, OR, XOR and the signed and unsigned MINIMUM and
 * MAXIMUM). The destination receives the OLD value of the memory, stored at the
 * width of the type.
 *
 * Two forms, chosen by the width (the base RV64GC has no Zabha or Zacas, so the
 * byte and halfword AMOs and AMOCAS are never emitted):
 *   32 and 64 bits   one AMO (amoswap, amoadd, amoand, amoor, amoxor, amomin(u),
 *                    amomax(u)). SUBTRACT is amoadd of the negated operand, and
 *                    AND_NOT is amoand of the complemented one. COMPARE_EXCHANGE
 *                    is an LR/SC loop, which compares the full width: the .w
 *                    load sign extends its value, so the expected value is
 *                    sign extended too.
 *   8 and 16 bits    an LR/SC loop on the aligned word which contains the value
 *                    (the Zalrsc form of the masked read-modify-write). The
 *                    field is shifted into place, the other bytes of the word
 *                    are kept, and the sc.w is retried until it succeeds.
 *                    Signed MINIMUM and MAXIMUM compare the sign extended fields.
 *                    Every loop is a constrained LR/SC loop of the A extension
 *                    (at most 16 instructions from the lr to the branch back,
 *                    base instructions only), which is why the operand is sign
 *                    extended before the loop.
 *
 * Memory orders (the rule of RV64Emitter.h, the A extension's aq and rl bits):
 *   AMOs             RELAXED none, ACQUIRE 'fence w,r' then .aq, RELEASE .rl,
 *                    ACQ_REL and SEQUENTIAL .aqrl (a fully ordered AMO, no
 *                    barrier).
 *   LR/SC loops      LR takes RELAXED (RELEASE), ACQUIRE, or ACQ_REL (ACQ_REL
 *                    and SEQUENTIAL); SC takes RELAXED (ACQUIRE), RELEASE (RELEASE
 *                    and SEQUENTIAL) or ACQ_REL.
 *                    A SEQUENTIAL loop is followed by 'fence rw,rw': a release
 *                    store-conditional does not order a later plain load, the same
 *                    lesson as the A64 back end's DMB after its loops.
 *   ACQUIRE          ORDER_ACQUIRE is RCsc (an ARM LDAR-like acquire): it must not
 *                    be performed before an earlier release store (an ARM STLR),
 *                    which the .aq bit alone does not give, so 'fence w,r' precedes
 *                    the AMO or the first LR, outside the loops. The processor
 *                    consistent acquire (RCpc) takes no fence.
 *
 * Register contract of the group: a0 holds the host address (the memory base plus
 * the guest address) and the AMO address; a1 the value (the replacement of a
 * compare-exchange); a2 the old value of the masked loops and the 32/64 bit
 * compare-exchange result is t3; a3 the expected value of a compare-exchange.
 * Masked loops: t0 the aligned word address, t1 the bit shift of the field, a7
 * the complement of the field mask (in place), a6 the new field value, t3 the
 * word read by lr.w, t4 the word to store (and the sign extended old field of
 * the signed minimum and maximum), a4 the sign extended operand of the signed
 * minimum and maximum, a5 the sc.w status. t5 and t6 are not used by the loops.
 * Nothing is kept between IR instructions.
 *
 * A 16 bit atomic at an odd address is misaligned. Its loop starts with a check
 * of address bit 0: when it is set, a load-reserved on the address itself runs,
 * which traps on a misaligned address (the same fault as the AMOs and the word
 * forms), so the 16 bit masked loop never acts on the first word of a halfword
 * that spans two words. The check is not a run-time guarantee on a host whose
 * misaligned load-reserved does not trap: there the loop would act on the first
 * word only. Aligned 16 bit atomics (every guest and test one) are unaffected.
 *
 * Coverage of the IR operations (an operation which is not covered is refused by
 * lowerOperation() as "the operation is not implemented"):
 *
 *   Operation                          Note
 *   ---------------------------------  -------------------------------------
 *   OP_ATOMIC_EXCHANGE                 integer of 8, 16, 32, 64 bits
 *   OP_ATOMIC_RMW                      integer of 8, 16, 32, 64 bits; the
 *                                      combine operations listed above
 *   OP_ATOMIC_COMPARE_EXCHANGE         integer of 8, 16, 32, 64 bits
 *
 * An integer of 128 bits is refused (as on the other back ends), and so is a
 * combine operation that is not in the list above (refused with the operation
 * named).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

namespace {

// The bits of a scalar integer of 8, 16, 32 or 64 bits, 0 for the other types
uint atomicBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

// The combine operations of OP_ATOMIC_RMW which are lowered
bool isCombineSupported(SemanticOperation::Operation combine)
{
    switch (combine)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
        return true;
    default:
        return false;
    }
}

// True for the orders of a sequentially consistent access
bool isSequential(SemanticOperation::MemoryOrder order)
{
    return order == SemanticOperation::ORDER_SEQUENTIAL;
}

// The aq and rl bits of an AMO (see the file comment)
rv64::Order amoOrder(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_RELAXED:
        return rv64::RELAXED;
    case SemanticOperation::ORDER_ACQUIRE:
    case SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT:
        return rv64::ACQUIRE;
    case SemanticOperation::ORDER_RELEASE:
        return rv64::RELEASE;
    default:
        return rv64::ACQ_REL;
    }
}

// The order of the LR of a loop: aq for the acquiring orders
rv64::Order loadOrder(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_ACQUIRE:
    case SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT:
        return rv64::ACQUIRE;
    case SemanticOperation::ORDER_ACQUIRE_RELEASE:
    case SemanticOperation::ORDER_SEQUENTIAL:
        return rv64::ACQ_REL;
    default:
        return rv64::RELAXED;
    }
}

// The order of the SC of a loop: rl for the releasing orders
rv64::Order storeOrder(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_RELEASE:
    case SemanticOperation::ORDER_SEQUENTIAL:
        return rv64::RELEASE;
    case SemanticOperation::ORDER_ACQUIRE_RELEASE:
        return rv64::ACQ_REL;
    default:
        return rv64::RELAXED;
    }
}

// The AMO of an RMW combine operation (SUBTRACT and AND_NOT use the operand
// negated or complemented first, see lowerAtomic())
rv64::AmoOp amoOperation(SemanticOperation::Operation combine)
{
    switch (combine)
    {
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_ADD:
        return rv64::AmoOp::ADD;
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_AND_NOT:
        return rv64::AmoOp::AND;
    case SemanticOperation::OP_OR:
        return rv64::AmoOp::OR;
    case SemanticOperation::OP_XOR:
        return rv64::AmoOp::XOR;
    case SemanticOperation::OP_MINIMUM_SIGNED:
        return rv64::AmoOp::MIN;
    case SemanticOperation::OP_MAXIMUM_SIGNED:
        return rv64::AmoOp::MAX;
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
        return rv64::AmoOp::MINU;
    default:
        return rv64::AmoOp::MAXU;
    }
}

// The mask of a field of 'bits' bits (8 or 16), unshifted
uint64 fieldMask(uint bits)
{
    return (bits == 8) ? 0xFFULL : 0xFFFFULL;
}

} // namespace

namespace rv64lowering {

bool isSupportedAtomic(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_ATOMIC_EXCHANGE:
    case SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE:
    case SemanticOperation::OP_ATOMIC_RMW:
        return atomicBits(type) != 0;
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerAtomic(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedAtomic(operation, instruction.getType()))
        return false;
    const uint bits = atomicBits(instruction.getType());
    const uint addressBits = atomicBits(instruction.getSource(0).getType());
    if (addressBits == 0)
        fail("the guest address is not an integer of 8 to 64 bits");
    const bool isCompare = (operation == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE);
    const SemanticOperation::Operation combine = instruction.getCombineOperation();
    if ((operation == SemanticOperation::OP_ATOMIC_RMW) && !isCombineSupported(combine))
        fail("the combine operation of this atomic read-modify-write is not implemented");

    // The operands: the expected value (a3) and the replacement (a1) of a
    // compare-exchange, else the value (a1). The host address comes last
    loadOperand(instruction.getSource(0), rv64::A0, addressBits);
    if (isCompare)
    {
        const SemanticOperand& expected = instruction.getSource(1);
        const SemanticOperand& replacement = instruction.getSource(2);
        if ((atomicBits(expected.getType()) != bits) ||
            (atomicBits(replacement.getType()) != bits))
            fail("the operands have another width than the result");
        loadOperand(expected, rv64::A3, bits);
        loadOperand(replacement, rv64::A1, bits);
    } else
    {
        const SemanticOperand& value = instruction.getSource(1);
        if (atomicBits(value.getType()) != bits)
            fail("the operands have another width than the result");
        loadOperand(value, rv64::A1, bits);
    }
    computeGuestBase(rv64::A0);

    const SemanticOperation::MemoryOrder order = instruction.getMemoryOrder();
    const bool sequential = isSequential(order);
    // The register holding the old value after the operation
    rv64::Reg old = rv64::A2;
    // An RCsc acquire is performed after an earlier release store: the fence is
    // ahead of the AMO or of the first LR, never inside a loop
    if (order == SemanticOperation::ORDER_ACQUIRE)
        m_emitter.fence(rv64::FS_W, rv64::FS_R);

    if ((bits == 32) || (bits == 64))
    {
        const rv64::Width width = widthOf(bits);
        if (isCompare)
        {
            // LR/SC loop on the full width: the .w load sign extends, so the
            // expected value is sign extended to compare with it
            if (bits == 32)
                m_emitter.sextW(rv64::A3, rv64::A3);
            const rv64::Label loop = m_emitter.newLabel();
            const rv64::Label done = m_emitter.newLabel();
            m_emitter.bind(loop);
            m_emitter.lr(width, loadOrder(order), rv64::T3, rv64::A0);
            m_emitter.branch(rv64::BranchOp::BNE, rv64::T3, rv64::A3, done);
            m_emitter.sc(width, storeOrder(order), rv64::A5, rv64::A1, rv64::A0);
            m_emitter.branch(rv64::BranchOp::BNE, rv64::A5, rv64::ZERO, loop);
            m_emitter.bind(done);
            if (sequential)
                m_emitter.fence(rv64::FS_R | rv64::FS_W, rv64::FS_R | rv64::FS_W);
            old = rv64::T3;
        } else if (operation == SemanticOperation::OP_ATOMIC_EXCHANGE)
        {
            m_emitter.amo(rv64::AmoOp::SWAP, width, amoOrder(order), rv64::A2,
                          rv64::A0, rv64::A1);
        } else
        {
            // SUBTRACT is the add of the negated operand, AND_NOT the and of
            // the complement (the operand register is not kept)
            if (combine == SemanticOperation::OP_SUBTRACT)
                m_emitter.neg(rv64::A1, rv64::A1);
            else if (combine == SemanticOperation::OP_AND_NOT)
                m_emitter.notOp(rv64::A1, rv64::A1);
            m_emitter.amo(amoOperation(combine), width, amoOrder(order), rv64::A2,
                          rv64::A0, rv64::A1);
        }
    } else
    {
        // 8 and 16 bits: the LR/SC loop on the aligned word. t0 the word, t1 the
        // shift of the field (little endian), a7 the complement of the field
        // mask in place. The operand is complemented first for AND_NOT
        const uint64 mask = fieldMask(bits);
        if (bits == 16)
        {
            // A halfword at an odd address is misaligned: a load-reserved on
            // that address traps (as the AMOs and the word forms do), before
            // any byte is changed. The aligned case skips it
            const rv64::Label aligned = m_emitter.newLabel();
            m_emitter.opImm(rv64::ImmOp::ANDI, rv64::A5, rv64::A0, 1);
            m_emitter.branch(rv64::BranchOp::BEQ, rv64::A5, rv64::ZERO, aligned);
            m_emitter.lr(rv64::WW, rv64::RELAXED, rv64::T3, rv64::A0);
            m_emitter.bind(aligned);
        }
        m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::A0, -4);
        m_emitter.opImm(rv64::ImmOp::ANDI, rv64::T1, rv64::A0, 3);
        m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, 3);
        loadConstant(rv64::A7, mask, 64);
        m_emitter.op(rv64::RegOp::SLL, rv64::A7, rv64::A7, rv64::T1);
        m_emitter.notOp(rv64::A7, rv64::A7);
        const bool isRmw = (operation == SemanticOperation::OP_ATOMIC_RMW);
        if (isRmw && (combine == SemanticOperation::OP_AND_NOT))
            m_emitter.notOp(rv64::A1, rv64::A1);

        // The operand of a signed minimum or maximum, sign extended once: a4
        const bool isSigned = isRmw &&
            ((combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
             (combine == SemanticOperation::OP_MAXIMUM_SIGNED));
        if (isSigned)
        {
            m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::A4, rv64::A1, 64 - bits);
            m_emitter.shiftImm(rv64::ShiftOp::SRAI, rv64::A4, rv64::A4, 64 - bits);
        }

        const rv64::Label loop = m_emitter.newLabel();
        const rv64::Label done = m_emitter.newLabel();
        m_emitter.bind(loop);
        m_emitter.lr(rv64::WW, loadOrder(order), rv64::T3, rv64::T0);
        // The old field, zero extended: a2
        m_emitter.op(rv64::RegOp::SRL, rv64::A2, rv64::T3, rv64::T1);
        zeroExtend(rv64::A2, bits);
        if (isCompare)
            m_emitter.branch(rv64::BranchOp::BNE, rv64::A2, rv64::A3, done);

        // The new field, zero extended: a6
        if (isCompare || (operation == SemanticOperation::OP_ATOMIC_EXCHANGE))
        {
            m_emitter.mv(rv64::A6, rv64::A1);
        } else
        {
            switch (combine)
            {
            case SemanticOperation::OP_ADD:
                m_emitter.op(rv64::RegOp::ADD, rv64::A6, rv64::A2, rv64::A1);
                break;
            case SemanticOperation::OP_SUBTRACT:
                m_emitter.op(rv64::RegOp::SUB, rv64::A6, rv64::A2, rv64::A1);
                break;
            case SemanticOperation::OP_AND:
            case SemanticOperation::OP_AND_NOT:
                m_emitter.op(rv64::RegOp::AND, rv64::A6, rv64::A2, rv64::A1);
                break;
            case SemanticOperation::OP_OR:
                m_emitter.op(rv64::RegOp::OR, rv64::A6, rv64::A2, rv64::A1);
                break;
            case SemanticOperation::OP_XOR:
                m_emitter.op(rv64::RegOp::XOR, rv64::A6, rv64::A2, rv64::A1);
                break;
            default:
            {
                // Minimum and maximum: the old field is kept when it is the
                // result, else the operand. The signed forms compare the sign
                // extended fields (t4 the old one, a4 the operand); the unsigned
                // ones compare the zero extended fields as they are
                const bool isMinimum = (combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
                                       (combine == SemanticOperation::OP_MINIMUM_UNSIGNED);
                const uint shift = 64 - bits;
                m_emitter.mv(rv64::A6, rv64::A2);
                if (isSigned)
                {
                    m_emitter.shiftImm(rv64::ShiftOp::SLLI, rv64::T4, rv64::A2, shift);
                    m_emitter.shiftImm(rv64::ShiftOp::SRAI, rv64::T4, rv64::T4, shift);
                }
                const rv64::Reg current = isSigned ? rv64::T4 : rv64::A2;
                const rv64::Reg operand = isSigned ? rv64::A4 : rv64::A1;
                // Keep the old field when minimum: operand >= old; maximum: old >= operand
                const rv64::Label keep = m_emitter.newLabel();
                const rv64::BranchOp keepOp = isSigned ? rv64::BranchOp::BGE : rv64::BranchOp::BGEU;
                if (isMinimum)
                    m_emitter.branch(keepOp, operand, current, keep);
                else
                    m_emitter.branch(keepOp, current, operand, keep);
                m_emitter.mv(rv64::A6, rv64::A1);
                m_emitter.bind(keep);
                break;
            }
            }
        }
        // Only a sum or a difference can leave the field: every other new
        // value is made of zero extended fields
        if (isRmw && ((combine == SemanticOperation::OP_ADD) ||
                      (combine == SemanticOperation::OP_SUBTRACT)))
            zeroExtend(rv64::A6, bits);

        // The word: the other bytes kept, the new field in place
        m_emitter.op(rv64::RegOp::SLL, rv64::A6, rv64::A6, rv64::T1);
        m_emitter.op(rv64::RegOp::AND, rv64::T4, rv64::T3, rv64::A7);
        m_emitter.op(rv64::RegOp::OR, rv64::T4, rv64::T4, rv64::A6);
        m_emitter.sc(rv64::WW, storeOrder(order), rv64::A5, rv64::T4, rv64::T0);
        m_emitter.branch(rv64::BranchOp::BNE, rv64::A5, rv64::ZERO, loop);
        m_emitter.bind(done);
        if (sequential)
            m_emitter.fence(rv64::FS_R | rv64::FS_W, rv64::FS_R | rv64::FS_W);
    }

    if (instruction.getDestination().isValid())
        storeDestination(old, bits);
    return true;
}
