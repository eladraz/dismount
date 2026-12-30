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
    case SemanticOperation::OP_INSERT:
    case SemanticOperation::OP_BROADCAST:
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
    case SemanticOperation::OP_NOT:
    case SemanticOperation::OP_AND_NOT:
    case SemanticOperation::OP_BITWISE_SELECT:
    case SemanticOperation::OP_MINIMUM_SIGNED:
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
    case SemanticOperation::OP_MAXIMUM_SIGNED:
    case SemanticOperation::OP_MAXIMUM_UNSIGNED:
        return emitWideLanes(c, operation, type, sources);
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
