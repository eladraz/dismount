/*
 * RV64LoweringWide.cpp
 *
 * The 128 bit integer values, scalar or vector: each one is two 64 bit halves,
 * the low qword at the slot and the high qword 8 bytes after it (the slot's
 * little endian bytes). The group moves them, loads and stores them, extends,
 * concatenates, extracts and inserts bits, broadcasts a scalar into a vector of
 * 64 or 128 bits, and applies the bit logic. A vector lane operation (add, sub,
 * min, max, compare, select per lane) is the lanes group's, not this one's.
 *
 * Coverage of the IR operations (an operation or form which is not covered is
 * refused by lowerOperation() with "the operation is not implemented", or by
 * the form's own refusal, which names the form):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_MOVE                            DONE   128 bits to 128 bits (two copies)
 *   OP_BITCAST                         DONE   any width of 1, 8, 16, 32, 64 or 128 bits: the
 *                                             bits are copied (an integer, a float or a vector);
 *                                             a 128 bit float is copied as its 16 bytes
 *   OP_LOAD OP_STORE                   DONE   128 bits: two 64 bit accesses at the host
 *                                             address and 8 bytes after it; the orders
 *                                             are the memory group's fences
 *   OP_ZERO_EXTEND                     DONE   scalar 128 bits from 1, 8, 16, 32, 64 or 128 bits
 *   OP_SIGN_EXTEND                     DONE   scalar 128 bits from 1, 8, 16, 32, 64 or 128 bits
 *   OP_DIVIDE_SIGNED, OP_DIVIDE_UNSIGNED, OP_REMAINDER_SIGNED, OP_REMAINDER_UNSIGNED
 *                                      DONE   scalar 128 bits; the IA-32 fault (a zero divisor,
 *                                             the signed -2^127 over -1), a restoring division
 *   OP_CONCAT                          DONE   128 bits from two parts of 64 bits (low first); an
 *                                             integer of 8, 16, 32 or 64 bits from two parts whose
 *                                             widths add up to it (bit by bit)
 *   OP_EXTRACT                         DONE   constant position (a lane index for a vector
 *                                             source). Into 1..64 bits from 1..128 bits; into
 *                                             128 bits at position 0 of a 128 bit value, or past
 *                                             its end (zero)
 *   OP_INSERT                          DONE   into 128 bits: a whole number of bytes (8..64 bits)
 *                                             at a byte position that fits; a 128 bit value at 0
 *                                             (a copy); a position past the end (a copy). Into an
 *                                             integer of 8, 16, 32 or 64 bits, or a 64 bit vector
 *                                             (a lane): the field at the bit position, the bits
 *                                             past the end dropped; a position past the end (a copy)
 *   OP_BROADCAST                       DONE   vectors of 64 or 128 bits of 8..64 bit lanes, and
 *                                             of 32 or 64 bit floats (the bits are copied)
 *   OP_AND OP_OR OP_XOR OP_NOT OP_AND_NOT  DONE  128 bits (scalar or vector), and 64 bit
 *                                             vectors (the scalar 64 bit forms are the ALU's)
 *   OP_BITWISE_SELECT                  DONE   128 bits, and 64 bit vectors
 *   OP_TRUNCATE                        memory group: the low bits of the source
 *   other operations and widths        refused (the lanes group, or not implemented)
 *
 * Operands: a 128 bit constant is the immediate sign extended to 128 bits. A
 * module relative operand of 128 bits is refused. A narrow operand is loaded
 * with loadOperand() at its own width.
 *
 * Register contract of the group: a0 is the host address of a guest access (as
 * the memory group), a1 and a2 the stored halves; t0-t2 are the operands and
 * the results; t6 is the address register of a far slot (see slotAccess()).
 * Nothing is kept between IR instructions.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "RV64BlockLowering.h"

namespace {

// A 128 bit integer value, scalar or vector (not scalable)
bool isWideValue(const SemanticType& type)
{
    return !type.isScalable() && (type.getKind() == SemanticType::KIND_INTEGER) &&
           (type.getTotalBits() == 128);
}

// The bits of a scalar integer of 1, 8, 16, 32 or 64 bits, 0 for the other types
uint scalarBits(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    return ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64)) ?
           bits : 0;
}

// True for the widths of an integer register value: 1, 8, 16, 32 or 64 bits
bool isNarrowBits(uint bits)
{
    return (bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64);
}

// An integer of 8, 16, 32 or 64 bits (scalar or vector): the narrow forms of the
// insert and the concatenation, which work on the bits of the value
bool isNarrowInteger(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isScalable())
        return false;
    const uint bits = type.getTotalBits();
    return (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64);
}

// The 64 bit logic: an integer vector of 64 bits (the scalar forms are the ALU's)
bool isLogic64Vector(const SemanticType& type)
{
    return type.isVector() && isNarrowInteger(type) && (type.getTotalBits() == 64);
}

// A vector of 64 or 128 bits with 8..64 bit integer lanes, or 16, 32 and 64 bit
// float lanes (the broadcast result, whose lanes are the scalar's bits)
bool isBroadcastVector(const SemanticType& type)
{
    if (!type.isVector() || type.isScalable())
        return false;
    const uint lane = type.getElementBits();
    const uint bits = type.getTotalBits();
    if ((bits != 64) && (bits != 128))
        return false;
    if (type.getKind() == SemanticType::KIND_FLOAT)
        return (lane == 16) || (lane == 32) || (lane == 64);
    return (type.getKind() == SemanticType::KIND_INTEGER) &&
           ((lane == 8) || (lane == 16) || (lane == 32) || (lane == 64));
}

// The access width of an integer slot value of 'bits' bits (1 and 8 bits are bytes)
rv64::Width widthOfBits(uint bits)
{
    switch (bits)
    {
    case 1:
    case 8:  return rv64::WB;
    case 16: return rv64::WH;
    case 32: return rv64::WW;
    default: return rv64::WD;
    }
}

// A 128 bit operand, as the group reads it: a constant (its halves are the
// immediate and its sign) or the slot of a value (the offset of its low qword)
struct WideOperand {
    bool isConstant;
    bool isModule;
    uint64 low;
    uint64 high;
    uint offset;
};

// The emitter and the slots of one IR instruction. 'bias' is the state bias
// of the lowering contract (the state register holds state + bias)
struct WideFrame {
    rv64::RV64Emitter* emitter;
    rv64::Reg state;
    uint bias;
    uint dest;
};

// The 64 bit slot at 'offset': a load into r, or a store of r. A far offset
// (one the 12 bit displacement can't reach) is addressed through t6
void slotAccess(const WideFrame& f, uint offset, bool isStore, rv64::Width width,
                rv64::Reg r)
{
    rv64::Reg base = f.state;
    int64 displacement = (int64)offset - (int64)f.bias;
    if (!rv64::RV64Emitter::fitsImm12(displacement))
    {
        // The upper part is rounded so that the low 12 bits are the signed displacement
        const int64 hi = (displacement + 0x800) >> 12;
        f.emitter->lui(rv64::T6, (uint32)hi & 0xFFFFFu);
        f.emitter->op(rv64::RegOp::ADD, rv64::T6, rv64::T6, f.state);
        displacement -= hi * 4096;
        base = rv64::T6;
    }
    if (isStore)
        f.emitter->store(width, r, base, displacement);
    else
        f.emitter->load(width, width != rv64::WD, r, base, displacement);
}

// rd = the 64 bit half 'index' (0 low, 1 high) of a 128 bit operand
void loadHalf(const WideFrame& f, const WideOperand& operand, uint index, rv64::Reg rd)
{
    if (operand.isConstant)
    {
        f.emitter->moveImmediate(rd, (index == 0) ? operand.low : operand.high);
        return;
    }
    slotAccess(f, operand.offset + 8 * index, false, rv64::WD, rd);
}

// The half 'index' of the result slot gets rs
void storeHalf(const WideFrame& f, uint index, rv64::Reg rs)
{
    slotAccess(f, f.dest + 8 * index, true, rv64::WD, rs);
}

// The result is a copy of a 128 bit operand (through t0)
void copyWide(const WideFrame& f, const WideOperand& source)
{
    loadHalf(f, source, 0, rv64::T0);
    storeHalf(f, 0, rv64::T0);
    loadHalf(f, source, 1, rv64::T0);
    storeHalf(f, 1, rv64::T0);
}

// Keeps the low 'bits' (1..63) of rd, zero extended to 64 bits
void maskBits(rv64::RV64Emitter& e, rv64::Reg rd, uint bits)
{
    e.shiftImm(rv64::ShiftOp::SLLI, rd, rd, 64 - bits);
    e.shiftImm(rv64::ShiftOp::SRLI, rd, rd, 64 - bits);
}

// The two's complement negation of lo:hi: hi = -hi - (lo != 0), lo = -lo. Clobbers t3
void negate128(rv64::RV64Emitter& e, rv64::Reg lo, rv64::Reg hi)
{
    e.snez(rv64::T3, lo);
    e.neg(lo, lo);
    e.neg(hi, hi);
    e.op(rv64::RegOp::SUB, hi, hi, rv64::T3);
}

/*
 * The 128 bit divide or remainder of operands[0] by operands[1], the IA-32 fault
 * behaviour: a zero divisor, and the signed dividend of -2^127 over -1, branch to
 * 'fault' (the caller's trap exit). Otherwise the result is stored at the
 * destination. The magnitudes are divided by a restoring division of one bit of the
 * dividend per step (128 steps). Registers: a1:a2 the dividend, then the quotient;
 * a3:a4 the divisor; a5:a6 the remainder; a7 the signs (bit 0 of the quotient, bit 1
 * of the remainder, the dividend's sign); t1 the count; t0, t2, t3, t4 scratch.
 */
void emitWideDivide(const WideFrame& f, SemanticOperation::Operation operation,
                    const WideOperand* operands, rv64::Label fault)
{
    rv64::RV64Emitter& e = *f.emitter;
    const bool isSigned = (operation == SemanticOperation::OP_DIVIDE_SIGNED) ||
                          (operation == SemanticOperation::OP_REMAINDER_SIGNED);
    const bool isRemainder = (operation == SemanticOperation::OP_REMAINDER_SIGNED) ||
                             (operation == SemanticOperation::OP_REMAINDER_UNSIGNED);
    loadHalf(f, operands[0], 0, rv64::A1);
    loadHalf(f, operands[0], 1, rv64::A2);
    loadHalf(f, operands[1], 0, rv64::A3);
    loadHalf(f, operands[1], 1, rv64::A4);

    const rv64::Label nonZero = e.newLabel();
    e.op(rv64::RegOp::OR, rv64::T0, rv64::A3, rv64::A4);
    e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, nonZero);
    e.j(fault);
    e.bind(nonZero);
    if (isSigned)
    {
        // The dividend -2^127 (hi is the sign bit alone) over a divisor of -1
        const rv64::Label noOverflow = e.newLabel();
        e.moveImmediate(rv64::T2, (uint64)1 << 63);
        e.op(rv64::RegOp::XOR, rv64::T2, rv64::A2, rv64::T2);
        e.op(rv64::RegOp::OR, rv64::T2, rv64::T2, rv64::A1);
        e.branch(rv64::BranchOp::BNE, rv64::T2, rv64::ZERO, noOverflow);
        e.op(rv64::RegOp::AND, rv64::T0, rv64::A3, rv64::A4);
        e.opImm(rv64::ImmOp::ADDI, rv64::T0, rv64::T0, 1);
        e.branch(rv64::BranchOp::BNE, rv64::T0, rv64::ZERO, noOverflow);
        e.j(fault);
        e.bind(noOverflow);

        // The quotient is negative when the signs differ; the remainder has the
        // dividend's sign. The operands are negated to magnitudes
        const rv64::Label keepDividend = e.newLabel();
        const rv64::Label keepDivisor = e.newLabel();
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::A2, 63);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A4, 63);
        e.op(rv64::RegOp::XOR, rv64::T0, rv64::T0, rv64::T2);
        e.shiftImm(rv64::ShiftOp::SLLI, rv64::A7, rv64::T2, 1);
        e.op(rv64::RegOp::OR, rv64::A7, rv64::A7, rv64::T0);
        e.branch(rv64::BranchOp::BEQ, rv64::T2, rv64::ZERO, keepDividend);
        negate128(e, rv64::A1, rv64::A2);
        e.bind(keepDividend);
        e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A4, 63);
        e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, keepDivisor);
        negate128(e, rv64::A3, rv64::A4);
        e.bind(keepDivisor);
    }

    // The restoring division: the remainder takes the top bit of the dividend, the
    // divisor is subtracted when it does not exceed the remainder (the quotient bit,
    // the low bit of the dividend). A remainder which shifted a bit out is always
    // reduced: the subtraction is then exact modulo 2^128
    e.moveImmediate(rv64::A5, 0);
    e.moveImmediate(rv64::A6, 0);
    e.moveImmediate(rv64::T1, 128);
    const rv64::Label loop = e.newLabel();
    const rv64::Label skip = e.newLabel();
    e.bind(loop);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::A2, 63);     // the dividend's top bit
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A2, rv64::A2, 1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::A1, 63);
    e.op(rv64::RegOp::OR, rv64::A2, rv64::A2, rv64::T2);
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A1, rv64::A1, 1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T2, rv64::A6, 63);     // the remainder's shifted out bit
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A6, rv64::A6, 1);
    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T3, rv64::A5, 63);
    e.op(rv64::RegOp::OR, rv64::A6, rv64::A6, rv64::T3);
    e.shiftImm(rv64::ShiftOp::SLLI, rv64::A5, rv64::A5, 1);
    e.op(rv64::RegOp::OR, rv64::A5, rv64::A5, rv64::T0);
    // The remainder is at least the divisor: no borrow out of the 128 bit compare
    e.op(rv64::RegOp::SLTU, rv64::T3, rv64::A5, rv64::A3);       // borrow of the low halves
    e.op(rv64::RegOp::SLTU, rv64::T0, rv64::A6, rv64::A4);
    e.op(rv64::RegOp::XOR, rv64::T4, rv64::A6, rv64::A4);
    e.opImm(rv64::ImmOp::SLTIU, rv64::T4, rv64::T4, 1);          // high halves equal
    e.op(rv64::RegOp::AND, rv64::T4, rv64::T4, rv64::T3);
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T4);         // borrow out
    e.opImm(rv64::ImmOp::SLTIU, rv64::T0, rv64::T0, 1);          // no borrow: remainder >= divisor
    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T2);         // or it shifted a bit out
    e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, skip);
    e.op(rv64::RegOp::SUB, rv64::A5, rv64::A5, rv64::A3);
    e.op(rv64::RegOp::SUB, rv64::A6, rv64::A6, rv64::A4);
    e.op(rv64::RegOp::SUB, rv64::A6, rv64::A6, rv64::T3);
    e.opImm(rv64::ImmOp::ORI, rv64::A1, rv64::A1, 1);
    e.bind(skip);
    e.opImm(rv64::ImmOp::ADDI, rv64::T1, rv64::T1, -1);
    e.branch(rv64::BranchOp::BNE, rv64::T1, rv64::ZERO, loop);

    if (isSigned)
    {
        const rv64::Label keepQuotient = e.newLabel();
        const rv64::Label keepRemainder = e.newLabel();
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::A7, 1);
        e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, keepQuotient);
        negate128(e, rv64::A1, rv64::A2);
        e.bind(keepQuotient);
        e.opImm(rv64::ImmOp::ANDI, rv64::T0, rv64::A7, 2);
        e.branch(rv64::BranchOp::BEQ, rv64::T0, rv64::ZERO, keepRemainder);
        negate128(e, rv64::A5, rv64::A6);
        e.bind(keepRemainder);
    }
    storeHalf(f, 0, isRemainder ? rv64::A5 : rv64::A1);
    storeHalf(f, 1, isRemainder ? rv64::A6 : rv64::A2);
}

} // namespace

namespace rv64lowering {

bool isSupportedWide(SemanticOperation::Operation operation,
                     const SemanticType& type)
{
    const bool wide = isWideValue(type);
    // A copy keeps the bits, so a 128 bit float value is copied as well
    const bool copy = !type.isScalable() && (type.getTotalBits() == 128);
    switch (operation)
    {
    case SemanticOperation::OP_BITCAST:
        // Any value of 1 to 64 bits (an integer, a float or a vector: its bits are
        // copied), the 128 bit values, and a 128 bit float (its 16 bytes are copied)
        return wide || copy || isNarrowBits(type.getTotalBits());
    case SemanticOperation::OP_MOVE:
        return wide || copy;
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
        return wide;
    case SemanticOperation::OP_CONCAT:
    case SemanticOperation::OP_INSERT:
        return wide || isNarrowInteger(type);
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
        return wide || isLogic64Vector(type);
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SIGN_EXTEND:
        return wide && !type.isVector();
    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
        return wide && !type.isVector();
    case SemanticOperation::OP_EXTRACT:
        return wide || (scalarBits(type) != 0);
    case SemanticOperation::OP_BROADCAST:
        return isBroadcastVector(type);
    default:
        return false;
    }
}

} // namespace rv64lowering

bool RV64BlockLowering::lowerWide(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!rv64lowering::isSupportedWide(operation, instruction.getType()))
        return false;

    const SemanticType& type = instruction.getType();
    const uint bits = type.getTotalBits();
    const uint count = SemanticOperation::getSourcesCount(operation);
    rv64::RV64Emitter& e = m_emitter;

    WideFrame frame;
    frame.emitter = &e;
    frame.state = getStateReg();
    frame.bias = RV64Lowering::getStateBias();
    frame.dest = (operation == SemanticOperation::OP_STORE) ? 0 :
                 getSlotOffset(instruction.getDestination());

    // The operands. A 128 bit operand is read by halves (a module relative one is
    // refused); a narrower one is loaded by loadOperand()
    WideOperand operands[3];
    for (uint i = 0; i < count; i++)
    {
        const SemanticOperand& operand = instruction.getSource(i);
        WideOperand& w = operands[i];
        w.isConstant = isConstant(operand);
        w.isModule = isModuleRelative(operand);
        w.low = (uint64)operand.getValue();
        w.high = (operand.getValue() < 0) ? ~(uint64)0 : 0;
        w.offset = 0;
        const uint operandBits = operand.getType().getTotalBits();
        if (operandBits == 128)
        {
            if (w.isModule)
                fail("a module relative operand of 128 bits is not implemented");
            w.offset = w.isConstant ? 0 : getSlotOffset(operand);
        } else if ((operandBits == 64) && !w.isConstant && !w.isModule)
        {
            // A 64 bit operand is read as one half, by the logic of 64 bit vectors
            w.offset = getSlotOffset(operand);
        }
    }

    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
        if (instruction.getSource(0).getType().getTotalBits() != 128)
            fail("a copy of 128 bits is of a 128 bit value");
        copyWide(frame, operands[0]);
        break;

    case SemanticOperation::OP_BITCAST:
        // The bits of the source are the bits of the result, of the same width
        if (instruction.getSource(0).getType().getTotalBits() != bits)
            fail("a bit cast is of a value of the same width");
        if (bits == 128)
        {
            copyWide(frame, operands[0]);
        } else
        {
            loadOperand(instruction.getSource(0), rv64::T0, bits);
            storeDestination(rv64::T0, bits);
        }
        break;

    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
    {
        // The guest address (a narrow integer) is loaded into a0 and the host
        // address computed there; the value of a store is in a1 and a2
        const bool isStore = (operation == SemanticOperation::OP_STORE);
        const SemanticOperand& address = instruction.getSource(0);
        const uint addressBits = scalarBits(address.getType());
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        const SemanticOperation::MemoryOrder order = instruction.getMemoryOrder();
        const bool ordered = (order != SemanticOperation::ORDER_RELAXED);
        if (isStore)
        {
            loadHalf(frame, operands[1], 0, rv64::A1);
            loadHalf(frame, operands[1], 1, rv64::A2);
            loadOperand(address, rv64::A0, addressBits);
            computeGuestBase(rv64::A0);
            if (ordered)
                e.fence(rv64::FS_R | rv64::FS_W, rv64::FS_W);
            e.store(rv64::WD, rv64::A1, rv64::A0, 0);
            e.store(rv64::WD, rv64::A2, rv64::A0, 8);
        } else
        {
            if (order == SemanticOperation::ORDER_SEQUENTIAL)
                e.fence(rv64::FS_R | rv64::FS_W, rv64::FS_R | rv64::FS_W);
            loadOperand(address, rv64::A0, addressBits);
            computeGuestBase(rv64::A0);
            e.load(rv64::WD, false, rv64::T0, rv64::A0, 0);
            e.load(rv64::WD, false, rv64::T1, rv64::A0, 8);
            if (ordered)
                e.fence(rv64::FS_R, rv64::FS_R | rv64::FS_W);
            storeHalf(frame, 0, rv64::T0);
            storeHalf(frame, 1, rv64::T1);
        }
        break;
    }

    case SemanticOperation::OP_ZERO_EXTEND:
    {
        const SemanticOperand& source = instruction.getSource(0);
        const uint sourceBits = source.getType().getTotalBits();
        if (sourceBits == 128)
        {
            copyWide(frame, operands[0]);
            break;
        }
        if (!isNarrowBits(sourceBits))
            fail("the zero extension is of a value of 1, 8, 16, 32, 64 or 128 bits");
        loadOperand(source, rv64::T0, sourceBits);
        storeHalf(frame, 0, rv64::T0);
        storeHalf(frame, 1, rv64::ZERO);
        break;
    }

    case SemanticOperation::OP_SIGN_EXTEND:
    {
        const SemanticOperand& source = instruction.getSource(0);
        const uint sourceBits = source.getType().getTotalBits();
        if (sourceBits == 128)
        {
            copyWide(frame, operands[0]);
            break;
        }
        if (!isNarrowBits(sourceBits))
            fail("the sign extension is of a value of 1, 8, 16, 32, 64 or 128 bits");
        // The source's sign fills the low half from bit sourceBits - 1 up; the high
        // half is the sign of the low half
        loadOperand(source, rv64::T0, sourceBits);
        if (sourceBits < 64)
        {
            e.shiftImm(rv64::ShiftOp::SLLI, rv64::T0, rv64::T0, 64 - sourceBits);
            e.shiftImm(rv64::ShiftOp::SRAI, rv64::T0, rv64::T0, 64 - sourceBits);
        }
        storeHalf(frame, 0, rv64::T0);
        e.shiftImm(rv64::ShiftOp::SRAI, rv64::T0, rv64::T0, 63);
        storeHalf(frame, 1, rv64::T0);
        break;
    }

    case SemanticOperation::OP_DIVIDE_SIGNED:
    case SemanticOperation::OP_DIVIDE_UNSIGNED:
    case SemanticOperation::OP_REMAINDER_SIGNED:
    case SemanticOperation::OP_REMAINDER_UNSIGNED:
    {
        // The IA-32 fault of a divide by zero or an overflow: the trap exit of
        // this instruction (the pc is its guest address)
        if (instruction.getBehavior() != SemanticOperation::BEHAVIOR_DIVIDE_FAULT)
            fail("the behaviour of a 128 bit division by zero is not a fault");
        if ((instruction.getSource(0).getType().getTotalBits() != 128) ||
            (instruction.getSource(1).getType().getTotalBits() != 128))
            fail("the divide of values other than 128 bits is not implemented");
        const rv64::Label fault = e.newLabel();
        const rv64::Label done = e.newLabel();
        emitWideDivide(frame, operation, operands, fault);
        e.j(done);
        e.bind(fault);
        emitExitConstant(getGuestAddress(),
            (uint)((uint64)SemanticExit::EXIT_TRAP |
                   ((uint64)SemanticOperation::TRAP_FAULT << SemanticExit::EXIT_TRAP_KIND_SHIFT)));
        e.bind(done);
        break;
    }

    case SemanticOperation::OP_CONCAT:
    {
        // The result is high:low, the low part is the first source
        if (bits <= 64)
        {
            // A narrow result: the high part shifted above the low part (the low
            // part is at least one bit, so the shift is below 64)
            const uint lowBits = instruction.getSource(0).getType().getTotalBits();
            const uint highBits = instruction.getSource(1).getType().getTotalBits();
            if (lowBits + highBits != bits)
                fail("a narrow concatenation is of two parts whose widths add up to it");
            loadOperand(instruction.getSource(0), rv64::T0, lowBits);
            loadOperand(instruction.getSource(1), rv64::T1, highBits);
            e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, lowBits);
            e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
            storeDestination(rv64::T0, bits);
            break;
        }
        if ((instruction.getSource(0).getType().getTotalBits() != 64) ||
            (instruction.getSource(1).getType().getTotalBits() != 64))
            fail("a concatenation of 128 bits is two parts of 64 bits");
        loadOperand(instruction.getSource(0), rv64::T0, 64);
        storeHalf(frame, 0, rv64::T0);
        loadOperand(instruction.getSource(1), rv64::T0, 64);
        storeHalf(frame, 1, rv64::T0);
        break;
    }

    case SemanticOperation::OP_EXTRACT:
    {
        // The bits from the position: a lane index for a vector source, a bit
        // offset for the rest
        const SemanticOperand& source = instruction.getSource(0);
        const SemanticOperand& position = instruction.getSource(1);
        if (!isConstant(position))
            fail("the position is not a constant");
        const SemanticType& sourceType = source.getType();
        const uint sourceBits = sourceType.getTotalBits();
        if ((sourceBits != 128) && !isNarrowBits(sourceBits))
            fail("an extraction is from a value of 1, 8, 16, 32, 64 or 128 bits");
        const uint scale = (sourceType.isVector() && !type.isVector()) ?
                           sourceType.getElementBits() : 1;
        const uint64 at = getConstant(position, 64) * scale;
        if (bits == 128)
        {
            if (at >= sourceBits)
            {
                storeHalf(frame, 0, rv64::ZERO);
                storeHalf(frame, 1, rv64::ZERO);
            } else if ((at == 0) && (sourceBits == 128))
            {
                copyWide(frame, operands[0]);
            } else
            {
                fail("an extraction of 128 bits is from position 0 of a 128 bit value");
            }
            break;
        }
        if (!isNarrowBits(bits) || (scalarBits(type) == 0))
            fail("an extraction is into a value of 1, 8, 16, 32 or 64 bits");
        if (at >= sourceBits)
        {
            e.moveImmediate(rv64::T0, 0);
        } else if (sourceBits == 128)
        {
            if (at < 64)
            {
                loadHalf(frame, operands[0], 0, rv64::T0);
                if (at > 0)
                    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::T0, (uint)at);
                if (at + bits > 64)
                {
                    // The field straddles the qwords: the low bits of the high qword
                    loadHalf(frame, operands[0], 1, rv64::T1);
                    e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, (uint)(64 - at));
                    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
                }
            } else
            {
                loadHalf(frame, operands[0], 1, rv64::T0);
                if (at > 64)
                    e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::T0, (uint)(at - 64));
            }
        } else
        {
            loadOperand(source, rv64::T0, sourceBits);
            if (at > 0)
                e.shiftImm(rv64::ShiftOp::SRLI, rv64::T0, rv64::T0, (uint)at);
        }
        if (bits < 64)
            maskBits(e, rv64::T0, bits);
        storeDestination(rv64::T0, bits);
        break;
    }

    case SemanticOperation::OP_INSERT:
    {
        // The result is the base with the inserted value at the position (a lane
        // index for a vector result, a bit offset for the rest)
        const SemanticOperand& inserted = instruction.getSource(1);
        const SemanticOperand& position = instruction.getSource(2);
        if (!isConstant(position))
            fail("the position is not a constant");
        const uint insertedBits = inserted.getType().getTotalBits();
        const uint scale = (type.isVector() && !inserted.getType().isVector()) ?
                           type.getElementBits() : 1;
        const uint64 at = getConstant(position, 64) * scale;
        if (bits <= 64)
        {
            // The bits of the result: the base, with the field of the inserted value
            // at the bit position (the bits past the end are dropped)
            if (insertedBits > 64)
                fail("an insertion into a value of 64 bits or less is of 64 bits or less");
            loadOperand(instruction.getSource(0), rv64::T0, bits);
            if (at < bits)
            {
                const uint field = (at + insertedBits > bits) ? (uint)(bits - at) :
                                   insertedBits;
                loadOperand(inserted, rv64::T1, insertedBits);
                if (field < insertedBits)
                    maskBits(e, rv64::T1, field);
                if (at > 0)
                    e.shiftImm(rv64::ShiftOp::SLLI, rv64::T1, rv64::T1, (uint)at);
                // t2 is the complement of the field's bits in the result
                const uint64 ones = (field == 64) ? ~(uint64)0 : (((uint64)1 << field) - 1);
                e.moveImmediate(rv64::T2, ~(ones << at));
                e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T2);
                e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
            }
            storeDestination(rv64::T0, bits);
            break;
        }
        if ((insertedBits == 128) && (at == 0))
        {
            copyWide(frame, operands[1]);
        } else if (at >= 128)
        {
            copyWide(frame, operands[0]);
        } else
        {
            if (!isNarrowBits(insertedBits) || (insertedBits < 8) || ((at % 8) != 0) ||
                (at + insertedBits > 128))
                fail("an insertion into 128 bits is a whole number of bytes that fits");
            // The inserted value is read first: the copy of the base writes the slot
            loadOperand(inserted, rv64::A1, insertedBits);
            copyWide(frame, operands[0]);
            slotAccess(frame, frame.dest + (uint)(at / 8), true, widthOfBits(insertedBits),
                       rv64::A1);
        }
        break;
    }

    case SemanticOperation::OP_BROADCAST:
    {
        // Each lane is the scalar's low bits (zero extended below the lane width).
        // The lane value times the repeat of the lane (1 + 2^lane + ...) is the
        // lanes side by side: the copies do not overlap, so there is no carry
        const SemanticOperand& scalar = instruction.getSource(0);
        const uint scalarBitsCount = scalar.getType().getTotalBits();
        if (!isNarrowBits(scalarBitsCount))
            fail("the broadcast is of a scalar of 1, 8, 16, 32 or 64 bits");
        const uint lane = type.getElementBits();
        loadOperand(scalar, rv64::T0, (scalarBitsCount < lane) ? scalarBitsCount : lane);
        uint64 repeat = 0;
        for (uint shift = 0; shift < 64; shift += lane)
            repeat |= (uint64)1 << shift;
        e.moveImmediate(rv64::T1, repeat);
        e.op(rv64::RegOp::MUL, rv64::T0, rv64::T0, rv64::T1);
        if (bits == 128)
        {
            storeHalf(frame, 0, rv64::T0);
            storeHalf(frame, 1, rv64::T0);
        } else
        {
            slotAccess(frame, frame.dest, true, rv64::WD, rv64::T0);
        }
        break;
    }

    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
        // Each half is independent: the bit operation on the halves of the sources
        // (a 64 bit vector has one half)
        for (uint s = 0; s < count; s++)
        {
            if (operands[s].isModule)
                fail("a module relative operand of the logic is not implemented");
        }
        for (uint i = 0; i < ((bits == 128) ? 2u : 1u); i++)
        {
            loadHalf(frame, operands[0], i, rv64::T0);
            if (operation == SemanticOperation::OP_NOT)
            {
                e.notOp(rv64::T0, rv64::T0);
            } else if (operation == SemanticOperation::OP_BITWISE_SELECT)
            {
                // d = s2 ^ ((s1 ^ s2) & s0): s1 where the mask s0 is set, else s2
                loadHalf(frame, operands[1], i, rv64::T1);
                loadHalf(frame, operands[2], i, rv64::T2);
                e.op(rv64::RegOp::XOR, rv64::T1, rv64::T1, rv64::T2);
                e.op(rv64::RegOp::AND, rv64::T1, rv64::T1, rv64::T0);
                e.op(rv64::RegOp::XOR, rv64::T0, rv64::T1, rv64::T2);
            } else
            {
                loadHalf(frame, operands[1], i, rv64::T1);
                switch (operation)
                {
                case SemanticOperation::OP_AND:
                    e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
                    break;
                case SemanticOperation::OP_OR:
                    e.op(rv64::RegOp::OR, rv64::T0, rv64::T0, rv64::T1);
                    break;
                case SemanticOperation::OP_XOR:
                    e.op(rv64::RegOp::XOR, rv64::T0, rv64::T0, rv64::T1);
                    break;
                default:
                    // ~s0 & s1
                    if (e.hasFeature(RiscvFeatures::FEAT_ZBB))
                    {
                        e.logicNeg(rv64::LogicNegOp::ANDN, rv64::T0, rv64::T1, rv64::T0);
                    } else
                    {
                        e.notOp(rv64::T0, rv64::T0);
                        e.op(rv64::RegOp::AND, rv64::T0, rv64::T0, rv64::T1);
                    }
                    break;
                }
            }
            storeHalf(frame, i, rv64::T0);
        }
        break;

    default:
        fail("the operation is not implemented");
        break;
    }
    return true;
}
