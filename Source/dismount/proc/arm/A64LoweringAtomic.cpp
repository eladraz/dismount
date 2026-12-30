/*
 * A64LoweringAtomic.cpp
 *
 * The atomic operations of integers of 8, 16, 32 and 64 bits: OP_ATOMIC_EXCHANGE,
 * OP_ATOMIC_COMPARE_EXCHANGE and OP_ATOMIC_RMW (the combine operations ADD,
 * SUBTRACT, AND, AND_NOT, OR, XOR and the signed and unsigned MINIMUM and
 * MAXIMUM). The result of every one is the OLD value of the memory, zero
 * extended into the destination (the value is stored at the width of the type).
 *
 * Two forms, chosen by the features (A64Lowering::setFeatures):
 *   FEAT_LSE   the single instructions: swp, cas, and ldadd, ldclr, ldset,
 *              ldeor, ldsmin, ldsmax, ldumin, ldumax (the operand of SUBTRACT
 *              is negated, and the operand of AND is inverted, first).
 *   otherwise  the baseline load-exclusive and store-exclusive loops (ARMv8.0):
 *              ldxr/ldaxr, stxr/stlxr and a branch back on a failed store.
 *              A compare-exchange that mismatches clears the monitor (clrex).
 *              The signed narrow minimum and maximum compare the sign extended
 *              values (sbfx).
 *
 * The memory order: RELAXED has no acquire or release bit, ACQUIRE (and the
 * processor consistent acquire, which is at least as strong here) has A,
 * RELEASE has L, and ACQUIRE_RELEASE and SEQUENTIAL have AL. An AL store-
 * exclusive does not order the store before a later plain load, so a
 * SEQUENTIAL loop is followed by DMB ISH. The single instructions with AL
 * (LSE) are fully ordered and need no barrier.
 *
 * The RISC-V AMOs with only the .aq bit or only the .rl bit (and the .aq or .rl
 * forms of the other atomics) are lowered at the strength of their memory order
 * on the A64 target (A or L on the exclusive pair, or swpa and swpl): the
 * acquire side orders the later accesses after the read of the operation, and
 * the release side orders the earlier accesses before its write. RVWMO treats
 * the AMO as one memory operation, so an .aq-only AMO also orders its write
 * before the later accesses, and an .rl-only AMO its read after the earlier
 * ones: that is weaker here. It is accepted because C11 and C++ acquire and
 * release read-modify-writes need only that strength, and the compilers emit
 * .aqrl for the sequentially consistent operations and for the psABI's compare
 * and swap, which keep the full barrier.
 *
 * Register contract: x9 holds the guest address (loaded before the base is
 * computed), x10 the operand (the expected value for a compare-exchange),
 * x11 the replacement or the new value, x12 the old value of the loops, x13 the
 * store status (never the data register), x14 and x15 the sign extended
 * operands of the narrow signed minimum and maximum. The base address is
 * x16 = getBaseReg() + x9, and it is the last register written before the
 * access (a MODULE_RELATIVE operand uses x16).
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ATOMIC_EXCHANGE                 DONE   8, 16, 32, 64 bits
 *   OP_ATOMIC_COMPARE_EXCHANGE         DONE   8, 16, 32, 64 bits (and 128, see below)
 *   OP_ATOMIC_RMW                      DONE   8, 16, 32, 64 bits; every AMD64 combine
 *   OP_ATOMIC_COMPARE_EXCHANGE         DONE   integer of 128 bits (cmpxchg16b): caspal, or the pair loop
 *   OP_ATOMIC_EXCHANGE, OP_ATOMIC_RMW  refused  128 bits, as on AMD64
 *
 * The 128 bit compare-exchange takes its operands from the slots as the vectors
 * v0 (expected) and v1 (replacement), moved into the pairs x10:x11 and x12:x13,
 * and the old value is returned in v0. The baseline form is an ldaxp/stlxp loop
 * (or ldxp/stxp for a relaxed order) in x14:x15 with the status in x9: a mismatch
 * stores the old pair back and retries, so the monitor always ends in a store.
 * A SEQUENTIAL baseline loop is followed by DMB ISH, as the 8 to 64 bit loops are.
 * FEAT_LSE uses caspal (AL for SEQUENTIAL), which needs no barrier.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

using a64lowering::emitAluLoop;
using a64lowering::emitCompareExchange128;
using a64lowering::emitCompareExchangeLoop;
using a64lowering::emitExchangeLoop;
using a64lowering::emitLseRmw;
using a64lowering::emitMinMaxLoop;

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

// The memory order of the single instructions (LSE) and of the loops
a64::Order getOrder(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_RELAXED:
        return a64::Order::RELAXED;
    case SemanticOperation::ORDER_ACQUIRE:
    case SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT:
        return a64::Order::ACQUIRE;
    case SemanticOperation::ORDER_RELEASE:
        return a64::Order::RELEASE;
    default:
        break;
    }
    return a64::Order::ACQ_REL;
}

// True for an integer of 128 bits (a scalar, not a vector): the compare-exchange of cmpxchg16b
bool isInteger128(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_INTEGER) && !type.isVector() &&
           !type.isScalable() && (type.getTotalBits() == 128);
}


} // namespace

namespace a64lowering {

bool isSupportedAtomic(SemanticOperation::Operation operation,
                       const SemanticType& type)
{
    switch (operation)
    {
    case SemanticOperation::OP_ATOMIC_EXCHANGE:
    case SemanticOperation::OP_ATOMIC_RMW:
        return atomicBits(type) != 0;
    case SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE:
        return (atomicBits(type) != 0) || isInteger128(type);
    default:
        return false;
    }
}

} // namespace a64lowering

bool BlockLowering::lowerAtomic(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedAtomic(operation, instruction.getType()))
        return false;
    if (isInteger128(instruction.getType()))
    {
        // The 128 bit compare-exchange: the operands are in the vectors v0 (expected)
        // and v1 (replacement), split into the pairs x10:x11 and x12:x13
        const uint addressBits = atomicBits(instruction.getSource(0).getType());
        if (addressBits == 0)
            fail("the guest address is not an integer of 8 to 64 bits");
        const SemanticOperand& expected = instruction.getSource(1);
        const SemanticOperand& replacement = instruction.getSource(2);
        if (!isInteger128(expected.getType()) || !isInteger128(replacement.getType()))
            fail("the operands have another width than the result");
        loadOperand(instruction.getSource(0), 9, addressBits);
        loadOperandVector(expected, 0);
        loadOperandVector(replacement, 1);
        computeGuestBase(16);
        m_emitter.vUmov(a64::VecArr::D2, a64::X10, 0, 0);
        m_emitter.vUmov(a64::VecArr::D2, a64::X11, 0, 1);
        m_emitter.vUmov(a64::VecArr::D2, a64::X12, 1, 0);
        m_emitter.vUmov(a64::VecArr::D2, a64::X13, 1, 1);

        const bool isLse = m_features.has(ArmFeatures::FEAT_LSE);
        a64::Reg low = a64::X10;
        a64::Reg high = a64::X11;
        emitCompareExchange128(m_emitter, isLse, getOrder(instruction.getMemoryOrder()),
                               low, high);
        if (!isLse && (instruction.getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL))
            m_emitter.dmb(a64::Barrier::ISH);
        if (instruction.getDestination().isValid())
        {
            m_emitter.vInsGeneral(a64::VecArr::D2, 0, 0, low);
            m_emitter.vInsGeneral(a64::VecArr::D2, 0, 1, high);
            storeDestinationVector(0);
        }
        return true;
    }
    const uint bits = atomicBits(instruction.getType());
    const uint addressBits = atomicBits(instruction.getSource(0).getType());
    if (addressBits == 0)
        fail("the guest address is not an integer of 8 to 64 bits");
    const SemanticOperation::Operation combine = instruction.getCombineOperation();
    if ((operation == SemanticOperation::OP_ATOMIC_RMW) &&
        !isCombineSupported(combine))
        fail("the combine operation of this atomic read-modify-write is not implemented");

    // The operands: the MODULE_RELATIVE forms use x16, so the base comes last
    loadOperand(instruction.getSource(0), 9, addressBits);
    const SemanticOperand& value = instruction.getSource(1);
    if (atomicBits(value.getType()) != bits)
        fail("the operands have another width than the result");
    loadOperand(value, 10, bits);
    if (operation == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE)
    {
        const SemanticOperand& replacement = instruction.getSource(2);
        if (atomicBits(replacement.getType()) != bits)
            fail("the operands have another width than the result");
        loadOperand(replacement, 11, bits);
    }
    computeGuestBase(16);

    const a64::MemSize size = memSizeOf(bits);
    const a64::Width width = widthOf(bits);
    const a64::Order order = getOrder(instruction.getMemoryOrder());
    const bool isLse = m_features.has(ArmFeatures::FEAT_LSE);
    // The register holding the old value after the operation
    a64::Reg old = a64::X11;

    if (operation == SemanticOperation::OP_ATOMIC_EXCHANGE)
    {
        if (isLse)
        {
            m_emitter.lseRmw(a64::LseOp::SWP, size, order, a64::X10, a64::X11, a64::X16);
        } else
        {
            emitExchangeLoop(m_emitter, size, order);
        }
    } else if (operation == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE)
    {
        // rs (x10) is the expected value and receives the old one
        if (isLse)
        {
            m_emitter.cas(size, order, a64::X10, a64::X11, a64::X16);
            old = a64::X10;
        } else
        {
            emitCompareExchangeLoop(m_emitter, size, width, order);
            old = a64::X12;
        }
    } else if (isLse)
    {
        emitLseRmw(m_emitter, combine, width, size, order);
    } else if ((combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
               (combine == SemanticOperation::OP_MINIMUM_UNSIGNED) ||
               (combine == SemanticOperation::OP_MAXIMUM_SIGNED) ||
               (combine == SemanticOperation::OP_MAXIMUM_UNSIGNED))
    {
        emitMinMaxLoop(m_emitter, combine, bits, size, width, order);
        old = a64::X12;
    } else
    {
        emitAluLoop(m_emitter, combine, size, width, order);
        old = a64::X12;
    }
    if (!isLse && (instruction.getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL))
        m_emitter.dmb(a64::Barrier::ISH);
    if (instruction.getDestination().isValid())
        storeDestination(old, bits);
    return true;
}
