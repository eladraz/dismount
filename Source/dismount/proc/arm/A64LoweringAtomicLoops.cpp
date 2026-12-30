/*
 * A64LoweringAtomicLoops.cpp
 *
 * The exclusive loops, the atomic instructions and the 128 bit compare-exchange
 * of the atomic group (see A64LoweringAtomic.cpp for the register contract).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringShared.h"

namespace {

bool hasAcquire(a64::Order order)
{
    return (order == a64::Order::ACQUIRE) || (order == a64::Order::ACQ_REL);
}

bool hasRelease(a64::Order order)
{
    return (order == a64::Order::RELEASE) || (order == a64::Order::ACQ_REL);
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

} // namespace

namespace a64lowering {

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

} // namespace a64lowering

