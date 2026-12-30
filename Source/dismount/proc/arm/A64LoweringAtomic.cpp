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

bool hasAcquire(a64::Order order)
{
    return (order == a64::Order::ACQUIRE) || (order == a64::Order::ACQ_REL);
}

bool hasRelease(a64::Order order)
{
    return (order == a64::Order::RELEASE) || (order == a64::Order::ACQ_REL);
}

// True for an integer of 128 bits (a scalar, not a vector): the compare-exchange of cmpxchg16b
bool isInteger128(const SemanticType& type)
{
    return (type.getKind() == SemanticType::KIND_INTEGER) && !type.isVector() &&
           !type.isScalable() && (type.getTotalBits() == 128);
}

// The load-exclusive of the loops: rt = memory[x16]
void emitLoadExclusive(a64::A64Emitter& emitter, a64::MemSize size,
                       a64::Order order, a64::Reg rt)
{
    if (hasAcquire(order))
        emitter.ldaxr(size, rt, a64::X16);
    else
        emitter.ldxr(size, rt, a64::X16);
}

// The store-exclusive of the loops: status = store-exclusive(memory[x16], rt)
void emitStoreExclusive(a64::A64Emitter& emitter, a64::MemSize size,
                        a64::Order order, a64::Reg status, a64::Reg rt)
{
    if (hasRelease(order))
        emitter.stlxr(size, status, rt, a64::X16);
    else
        emitter.stxr(size, status, rt, a64::X16);
}

// The loop of an exchange: x11 = old value, memory = x10 (retried until the
// store succeeds)
void emitExchangeLoop(a64::A64Emitter& emitter, a64::MemSize size,
                      a64::Order order)
{
    const a64::Label loop = emitter.newLabel();
    emitter.bind(loop);
    emitLoadExclusive(emitter, size, order, a64::X11);
    emitStoreExclusive(emitter, size, order, a64::X13, a64::X10);
    emitter.cbnz(a64::Width::W, a64::X13, loop);
}

// The loop of a compare-exchange: x12 = old value; the store of x11 happens
// only when the old value equals x10 (compared at the width). A mismatch
// clears the monitor
void emitCompareExchangeLoop(a64::A64Emitter& emitter, a64::MemSize size,
                             a64::Width width, a64::Order order)
{
    const a64::Label loop = emitter.newLabel();
    const a64::Label mismatch = emitter.newLabel();
    const a64::Label done = emitter.newLabel();
    emitter.bind(loop);
    emitLoadExclusive(emitter, size, order, a64::X12);
    emitter.cmpReg(width, a64::X12, a64::X10);
    emitter.bcond(a64::Cond::NE, mismatch);
    emitStoreExclusive(emitter, size, order, a64::X13, a64::X11);
    emitter.cbnz(a64::Width::W, a64::X13, loop);
    emitter.b(done);
    emitter.bind(mismatch);
    emitter.clrex();
    emitter.bind(done);
}

// The loop of ADD, SUBTRACT, AND, AND_NOT, OR and XOR: x11 = old <op> x10,
// x12 = old value
void emitAluLoop(a64::A64Emitter& emitter, SemanticOperation::Operation combine,
                 a64::MemSize size, a64::Width width, a64::Order order)
{
    const a64::Label loop = emitter.newLabel();
    emitter.bind(loop);
    emitLoadExclusive(emitter, size, order, a64::X12);
    switch (combine)
    {
    case SemanticOperation::OP_ADD:
        emitter.addReg(width, a64::X11, a64::X12, a64::X10);
        break;
    case SemanticOperation::OP_SUBTRACT:
        emitter.subReg(width, a64::X11, a64::X12, a64::X10);
        break;
    case SemanticOperation::OP_AND:
        emitter.logicReg(a64::LogicOp::AND, width, a64::X11, a64::X12, a64::X10);
        break;
    case SemanticOperation::OP_AND_NOT:
        emitter.logicReg(a64::LogicOp::BIC, width, a64::X11, a64::X12, a64::X10);
        break;
    case SemanticOperation::OP_OR:
        emitter.logicReg(a64::LogicOp::ORR, width, a64::X11, a64::X12, a64::X10);
        break;
    default:
        emitter.logicReg(a64::LogicOp::EOR, width, a64::X11, a64::X12, a64::X10);
        break;
    }
    emitStoreExclusive(emitter, size, order, a64::X13, a64::X11);
    emitter.cbnz(a64::Width::W, a64::X13, loop);
}

// The loop of the minimum and maximum: x11 = the old value when it is the
// smaller (larger) one, else x10. Narrow signed values are compared sign
// extended (x14, x15), the others at their width
void emitMinMaxLoop(a64::A64Emitter& emitter,
                    SemanticOperation::Operation combine, uint bits,
                    a64::MemSize size, a64::Width width, a64::Order order)
{
    const bool isSigned = (combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
                          (combine == SemanticOperation::OP_MAXIMUM_SIGNED);
    const bool isMinimum = (combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
                           (combine == SemanticOperation::OP_MINIMUM_UNSIGNED);
    // The old value is kept when it is the smaller (larger) one
    a64::Cond keepOld;
    if (isSigned)
        keepOld = isMinimum ? a64::Cond::LT : a64::Cond::GT;
    else
        keepOld = isMinimum ? a64::Cond::LO : a64::Cond::HI;

    const a64::Label loop = emitter.newLabel();
    emitter.bind(loop);
    emitLoadExclusive(emitter, size, order, a64::X12);
    if (isSigned && (bits < 32))
    {
        emitter.sbfx(a64::Width::W, a64::X14, a64::X12, 0, bits);
        emitter.sbfx(a64::Width::W, a64::X15, a64::X10, 0, bits);
        emitter.cmpReg(a64::Width::W, a64::X14, a64::X15);
    } else
    {
        emitter.cmpReg(width, a64::X12, a64::X10);
    }
    emitter.csel(width, a64::X11, a64::X12, a64::X10, keepOld);
    emitStoreExclusive(emitter, size, order, a64::X13, a64::X11);
    emitter.cbnz(a64::Width::W, a64::X13, loop);
}

// The single instruction (LSE) of a combine operation, with the operand x10
// prepared: x11 = old value
void emitLseRmw(a64::A64Emitter& emitter, SemanticOperation::Operation combine,
                a64::Width width, a64::MemSize size, a64::Order order)
{
    switch (combine)
    {
    case SemanticOperation::OP_ADD:
        emitter.lseRmw(a64::LseOp::ADD, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_SUBTRACT:
        emitter.negReg(width, a64::X10, a64::X10);
        emitter.lseRmw(a64::LseOp::ADD, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_AND:
        // d & s1 = d & ~(~s1): ldclr of the inverted operand
        emitter.logicReg(a64::LogicOp::ORN, width, a64::X10, a64::ZR, a64::X10);
        emitter.lseRmw(a64::LseOp::CLR, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_AND_NOT:
        emitter.lseRmw(a64::LseOp::CLR, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_OR:
        emitter.lseRmw(a64::LseOp::SET, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_XOR:
        emitter.lseRmw(a64::LseOp::EOR, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_MINIMUM_SIGNED:
        emitter.lseRmw(a64::LseOp::SMIN, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_MAXIMUM_SIGNED:
        emitter.lseRmw(a64::LseOp::SMAX, size, order, a64::X10, a64::X11, a64::X16);
        break;
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
        emitter.lseRmw(a64::LseOp::UMIN, size, order, a64::X10, a64::X11, a64::X16);
        break;
    default:
        emitter.lseRmw(a64::LseOp::UMAX, size, order, a64::X10, a64::X11, a64::X16);
        break;
    }
}

// The store-exclusive pair of the loops: status = store-exclusive(memory[x16], rt1:rt2)
void emitStoreExclusivePair(a64::A64Emitter& emitter, a64::Order order,
                            a64::Reg status, a64::Reg rt1, a64::Reg rt2)
{
    if (hasRelease(order))
        emitter.stlxp(a64::Width::X, status, rt1, rt2, a64::X16);
    else
        emitter.stxp(a64::Width::X, status, rt1, rt2, a64::X16);
}

// The 128 bit compare-exchange, with x10:x11 the expected value (the low and the
// high halves), x12:x13 the replacement and x16 the address. FEAT_LSE: caspal,
// which leaves the old value in x10:x11. Otherwise a load-exclusive pair loop
// (x14:x15 the old value, x9 the store status): a mismatch stores the old pair
// back with stlxp and retries until that store succeeds, because ldaxp alone is
// not single-copy atomic without LSE2. Both forms leave the old value in
// 'low' and 'high'
void emitCompareExchange128(a64::A64Emitter& emitter, bool isLse, a64::Order order,
                            a64::Reg& low, a64::Reg& high)
{
    if (isLse)
    {
        emitter.casp(a64::Width::X, order, a64::X10, a64::X12, a64::X16);
        low = a64::X10;
        high = a64::X11;
        return;
    }
    low = a64::X14;
    high = a64::X15;
    const a64::Label loop = emitter.newLabel();
    const a64::Label mismatch = emitter.newLabel();
    const a64::Label done = emitter.newLabel();
    emitter.bind(loop);
    if (hasAcquire(order))
        emitter.ldaxp(a64::Width::X, a64::X14, a64::X15, a64::X16);
    else
        emitter.ldxp(a64::Width::X, a64::X14, a64::X15, a64::X16);
    emitter.cmpReg(a64::Width::X, a64::X14, a64::X10);
    emitter.bcond(a64::Cond::NE, mismatch);
    emitter.cmpReg(a64::Width::X, a64::X15, a64::X11);
    emitter.bcond(a64::Cond::NE, mismatch);
    emitStoreExclusivePair(emitter, order, a64::X9, a64::X12, a64::X13);
    emitter.cbnz(a64::Width::W, a64::X9, loop);
    emitter.b(done);
    emitter.bind(mismatch);
    emitStoreExclusivePair(emitter, order, a64::X9, a64::X14, a64::X15);
    emitter.cbnz(a64::Width::W, a64::X9, loop);
    emitter.bind(done);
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
