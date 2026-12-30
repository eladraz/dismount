/*
 * A64LoweringX87.cpp
 *
 * The 80-bit values of the x87 (integer(80) and FLOAT_EXTENDED, in their
 * 16-byte slots): the data movement of the value, which is 10 bytes (the
 * significand in bytes 0-7, the sign and exponent in bytes 8-9), and the
 * register file ST(i) of the eight fpr slots. The bytes 10-15 of a slot are
 * written as 0 by this group, so a slot can be copied as a whole. The
 * arithmetic of the values is not here: it is refused (see the coverage
 * table), until a helper exit is written for it.
 *
 * Coverage of the IR operations on an 80-bit value (an operation which is not
 * DONE is refused by lowerOperation() with "A64 lowering: operation <name> ...":
 * the predicate isSupportedX87 is true for exactly the DONE rows):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   MOVE, BITCAST (80 bits)            DONE   a slot copy: 8 bytes, then the word
 *   LOAD (80 bits)                     DONE   10 bytes at [base, x9]; x9 + 8 for the word
 *   STORE (80 bits)                    DONE   the same
 *   LOAD/STORE, ordered (80 bits)      DONE   ldar/stlr of the qword, ldarh/stlrh of the word
 *   CONCAT (64 and 16 bits to 80)      DONE   the low part, then the word (immediates too)
 *   ZERO_EXTEND (1..64 to 80)          DONE   the low part, the word zero
 *   SELECT (80 bits)                   DONE   a mask select of each qword, no branch
 *   FLOAT_NEGATE, FLOAT_ABSOLUTE       DONE   the sign bit of the word (eor, and); no quieting
 *   READ_REGISTER_INDEXED (ST(i))      DONE   the slot of (index & 7), 10 bytes
 *   WRITE_REGISTER_INDEXED (ST(i))     DONE   the slot of (index & 7), 10 bytes and the zero word
 *   TRUNCATE from 80 bits              -      the memory group's (a narrower load of the slot)
 *   EXTRACT from 80 bits               -      the wide group's
 *   constants of 80 bits               DONE   the low qword, the word of the sign (see constantWord)
 *   constants with MODULE_RELATIVE     -      refused (the value depends on the module base)
 *   arithmetic, conversions, compares  -      refused: the software float and the helper exits
 *
 * Register contract of the group: x9 holds the guest address of a LOAD or a
 * STORE (x9 + 8 for the word), x10 and x11 the low and high words of a value,
 * x12 the select mask, x13 and x14 the index and the slot of a register-indexed
 * access, x15 a constant. The relaxed guest accesses are the register offset
 * forms of the memory group; an ordered access computes its address in x16 (as
 * the memory group does) and uses ldar/stlr. Nothing is kept between IR
 * instructions.
 *
 * Ordering of the 80-bit accesses: the two parts are single-copy atomic (the
 * qword and the word), but the 10 bytes are not one access. The x86 fld and
 * fstp of tword are not atomic either, so this is the guest's own granularity.
 * The TSO legalizer's fences are emitted around the access as for other types.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

// The coverage and the helper guests (A64LoweringX87Coverage.cpp)
bool isExtendedType(const SemanticType& type);
bool isExtendedOperand(const SemanticOperand& operand);
bool findX87Helper(const SemanticBlock& block, uint index, uint& guest,
                   uint& first, uint& end);

} // namespace a64lowering

using a64lowering::isExtendedType;
using a64lowering::isExtendedOperand;

namespace {

// The word of an 80-bit constant: the interpreter sign extends the 64-bit value
// to 80 bits, so the word is all ones for a negative value and 0 otherwise
uint64 constantWord(const SemanticOperand& operand)
{
    return (operand.getValue() < 0) ? 0xFFFF : 0;
}

// The bits of an integer or boolean operand, 0 for the other types
uint integerBits(const SemanticOperand& operand)
{
    const SemanticType& type = operand.getType();
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return 0;
    const uint bits = type.getTotalBits();
    if ((bits == 1) || (bits == 8) || (bits == 16) || (bits == 32) || (bits == 64))
        return bits;
    return 0;
}

} // namespace


void BlockLowering::loadExtended(uint offset)
{
    // x10 = the low qword of the slot, x11 = its word (zero extended)
    loadSlot(10, offset, 64);
    loadSlot(11, offset + 8, 16);
}

void BlockLowering::storeExtended(uint offset)
{
    // The word is stored as a qword: the bytes 10-15 of the slot are 0
    storeSlot(10, offset, 64);
    storeSlot(11, offset + 8, 64);
}

void BlockLowering::x87RegisterAddress(const SemanticOperand& file,
                                       const SemanticOperand& index,
                                       const SemanticOperand& count)
{
    // x14 = the address of ST(index): the state + the base of the file + 16 *
    // (index & 7). The eight fpr slots must be consecutive 16-byte slots
    if ((file.getKind() != SemanticOperand::KIND_REGISTER) ||
        !isConstant(count) || (getConstant(count, 64) != 8))
        fail("the x87 register file is not 8 registers");
    const SemanticRegisterMap& map = getRegisterMap();
    const uint base = getSlotOffset(file);
    for (uint i = 0; i < 8; i++)
    {
        uint targetRegister = 0;
        if (map.getTargetRegister(file.getIndex() + i, targetRegister) ||
            (map.getStateOffset(file.getIndex() + i) != base + 16 * i))
            fail("the x87 registers are not consecutive 16-byte slots");
    }
    const uint bits = integerBits(index);
    if (bits == 0)
        fail("the x87 register index is not an integer of 1 to 64 bits");
    loadOperand(index, 13, bits);
    if (!m_emitter.logicImm(a64::LogicOp::AND, a64::Width::W, a64::X13, a64::X13, 7))
        fail("the x87 register index mask does not encode");
    m_emitter.lslImm(a64::Width::X, a64::X13, a64::X13, 4);
    loadConstant(15, base, 64);
    m_emitter.addReg(a64::Width::X, a64::X14, a64::X13, a64::X15);
    m_emitter.addReg(a64::Width::X, a64::X14, a64::X14, getStateReg());
}

bool BlockLowering::lowerX87(const SemanticInstruction& instruction)
{
    // A guest instruction with an 80-bit operation which is not inline is one
    // helper exit, written at its first IR instruction (see the file comment)
    uint guest = 0;
    uint first = 0;
    uint end = 0;
    if (a64lowering::findX87Helper(getBlock(), getIndex(), guest, first, end))
    {
        if (getIndex() == first)
        {
            const cList<SemanticBlock::GuestInstruction>& guests =
                                                getBlock().getGuestInstructions();
            uint number = 0;
            for (cList<SemanticBlock::GuestInstruction>::iterator g = guests.begin();
                 g != guests.end(); g++, number++)
            {
                if (number != guest)
                    continue;
                const uint64 resume = (*g).m_address.getAddress() + (*g).m_size;
                const uint64 reason = (uint64)SemanticExit::EXIT_HELPER |
                    ((uint64)guest << SemanticExit::EXIT_HELPER_NUMBER_SHIFT);
                if ((reason >> 32) != 0)
                    fail("the x87 helper number doesn't fit the exit reason");
                emitExitConstant(resume, (uint)reason);
            }
        }
        // The rest of the guest instruction lowers to nothing, and the flow
        // doesn't continue past the instruction (no fall-through jump)
        m_leaves = true;
        return true;
    }
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (!a64lowering::isSupportedX87(operation, instruction.getType()))
        return false;
    const SemanticOperand& destination = instruction.getDestination();
    const bool isDestinationExtended = isExtendedOperand(destination);
    const uint sourcesCount = SemanticOperation::getSourcesCount(operation);
    for (uint i = 0; i < sourcesCount; i++)
    {
        if (isExtendedOperand(instruction.getSource(i)) &&
            instruction.getSource(i).isModuleRelative())
            fail("an 80 bit module relative constant is not implemented");
    }
    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_BITCAST:
    {
        const SemanticOperand& source = instruction.getSource(0);
        if (!isDestinationExtended || !isExtendedOperand(source))
            fail("a move between an 80 bit value and another size");
        if (isConstant(source))
        {
            loadOperand(source, 10, 64);
            loadConstant(11, constantWord(source), 16);
        } else
        {
            loadExtended(getSlotOffset(source));
        }
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_LOAD:
    {
        // The address in x9 (a guest address), then the 10 bytes: the qword at
        // [base, x9] and the word at [base, x9 + 8]
        const SemanticOperand& address = instruction.getSource(0);
        const uint addressBits = integerBits(address);
        if (!isDestinationExtended)
            fail("the load of an 80 bit value of another size");
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        loadOperand(address, 9, addressBits);
        if (instruction.getMemoryOrder() == SemanticOperation::ORDER_RELAXED)
        {
            accessGuest(a64::MemOp::LOAD, 10, a64::MemSize::SZ64, false, a64::Width::X);
            m_emitter.addImm(a64::Width::X, a64::X9, a64::X9, 8);
            accessGuest(a64::MemOp::LOAD, 11, a64::MemSize::SZ16, false, a64::Width::W);
        } else
        {
            computeGuestBase(16);
            m_emitter.ldar(a64::MemSize::SZ64, a64::X10, a64::X16);
            m_emitter.addImm(a64::Width::X, a64::X16, a64::X16, 8);
            m_emitter.ldar(a64::MemSize::SZ16, a64::X11, a64::X16);
        }
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_STORE:
    {
        // The address in x9, the value (its slot) in x10 and x11, then the
        // 10 bytes of the value to the guest memory
        const SemanticOperand& address = instruction.getSource(0);
        const SemanticOperand& value = instruction.getSource(1);
        const uint addressBits = integerBits(address);
        if (!isExtendedOperand(value))
            fail("the store of an 80 bit value of another size");
        if (addressBits == 0)
            fail("the guest address is not an integer of 1 to 64 bits");
        loadOperand(address, 9, addressBits);
        if (isConstant(value))
        {
            loadOperand(value, 10, 64);
            loadConstant(11, constantWord(value), 16);
        } else
        {
            loadExtended(getSlotOffset(value));
        }
        if (instruction.getMemoryOrder() == SemanticOperation::ORDER_RELAXED)
        {
            accessGuest(a64::MemOp::STORE, 10, a64::MemSize::SZ64, false, a64::Width::X);
            m_emitter.addImm(a64::Width::X, a64::X9, a64::X9, 8);
            accessGuest(a64::MemOp::STORE, 11, a64::MemSize::SZ16, false, a64::Width::W);
        } else
        {
            computeGuestBase(16);
            m_emitter.stlr(a64::MemSize::SZ64, a64::X10, a64::X16);
            m_emitter.addImm(a64::Width::X, a64::X16, a64::X16, 8);
            m_emitter.stlr(a64::MemSize::SZ16, a64::X11, a64::X16);
        }
        return true;
    }
    case SemanticOperation::OP_CONCAT:
    {
        // d = high:low, the low part is 64 bits, the high part 16 bits. Both
        // parts are read before the destination is written
        const SemanticOperand& low = instruction.getSource(0);
        const SemanticOperand& high = instruction.getSource(1);
        if (!isDestinationExtended || (integerBits(low) != 64) ||
            (high.getType().getTotalBits() != 16))
            fail("the concatenation of an 80 bit value is not 64 and 16 bits");
        loadOperand(low, 10, 64);
        loadOperand(high, 11, 16);
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_ZERO_EXTEND:
    {
        // The source (1 to 64 bits) in the low qword, the word is zero
        const SemanticOperand& source = instruction.getSource(0);
        const uint sourceBits = integerBits(source);
        if (!isDestinationExtended || (sourceBits == 0))
            fail("the zero extension to 80 bits is from 1 to 64 bits");
        loadOperand(source, 10, sourceBits);
        loadConstant(11, 0, 64);
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_SELECT:
    {
        // d = c ? a : b, qword by qword: the mask is -(c) (all ones for 1),
        // and each half is (a & mask) | (b & ~mask). The word is a zero
        // extended 16 bit value, so its half of the mask keeps it zero
        const SemanticOperand& condition = instruction.getSource(0);
        const SemanticOperand& first = instruction.getSource(1);
        const SemanticOperand& second = instruction.getSource(2);
        if (!isDestinationExtended || !isExtendedOperand(first) ||
            !isExtendedOperand(second))
            fail("the select of an 80 bit value of another size");
        loadOperand(condition, 12, 1);
        m_emitter.negReg(a64::Width::X, a64::X12, a64::X12);
        if (isConstant(first))
        {
            loadOperand(first, 10, 64);
            loadConstant(11, constantWord(first), 16);
        } else
        {
            loadExtended(getSlotOffset(first));
        }
        // The second value's halves go to x13 (low) and x14 (word)
        if (isConstant(second))
        {
            loadOperand(second, 13, 64);
            loadConstant(14, constantWord(second), 16);
        } else
        {
            loadSlot(13, getSlotOffset(second), 64);
            loadSlot(14, getSlotOffset(second) + 8, 16);
        }
        m_emitter.logicReg(a64::LogicOp::AND, a64::Width::X, a64::X10, a64::X10, a64::X12);
        m_emitter.logicReg(a64::LogicOp::BIC, a64::Width::X, a64::X13, a64::X13, a64::X12);
        m_emitter.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X10, a64::X10, a64::X13);
        m_emitter.logicReg(a64::LogicOp::AND, a64::Width::X, a64::X11, a64::X11, a64::X12);
        m_emitter.logicReg(a64::LogicOp::BIC, a64::Width::X, a64::X14, a64::X14, a64::X12);
        m_emitter.logicReg(a64::LogicOp::ORR, a64::Width::X, a64::X11, a64::X11, a64::X14);
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_FLOAT_NEGATE:
    case SemanticOperation::OP_FLOAT_ABSOLUTE:
    {
        // The sign is bit 79 (bit 15 of the word): the bits of the slot, so a
        // signaling NaN is not quieted, as the interpreter does
        const SemanticOperand& source = instruction.getSource(0);
        if (!isDestinationExtended || !isExtendedOperand(source))
            fail("the sign of an 80 bit value of another size");
        if (isConstant(source))
        {
            loadOperand(source, 10, 64);
            loadConstant(11, constantWord(source), 16);
        } else
        {
            loadExtended(getSlotOffset(source));
        }
        const bool isNegate = (operation == SemanticOperation::OP_FLOAT_NEGATE);
        if (!m_emitter.logicImm(isNegate ? a64::LogicOp::EOR : a64::LogicOp::AND,
                                a64::Width::X, a64::X11, a64::X11,
                                isNegate ? 0x8000 : 0x7FFF))
            fail("the sign mask does not encode");
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_READ_REGISTER_INDEXED:
    {
        // ST(index): the file, the index and the count (8) are the sources
        const SemanticOperand& file = instruction.getSource(0);
        if (!isDestinationExtended)
            fail("the read of an x87 register of another size");
        x87RegisterAddress(file, instruction.getSource(1), instruction.getSource(2));
        if (!m_emitter.ldst(a64::MemOp::LOAD, a64::MemSize::SZ64, false,
                            a64::Width::X, a64::X10, a64::X14, 0) ||
            !m_emitter.ldst(a64::MemOp::LOAD, a64::MemSize::SZ16, false,
                            a64::Width::W, a64::X11, a64::X14, 8))
            fail("the x87 register offset does not encode");
        storeExtended(getSlotOffset(destination));
        return true;
    }
    case SemanticOperation::OP_WRITE_REGISTER_INDEXED:
    {
        // ST(index) = value: the file is the destination, the index, the count
        // and the value are the sources. The address is computed first, the
        // value is loaded into x10 and x11 (which the address doesn't use)
        const SemanticOperand& value = instruction.getSource(2);
        if (!isExtendedOperand(value))
            fail("the write of an x87 register of another size");
        x87RegisterAddress(destination, instruction.getSource(0),
                           instruction.getSource(1));
        if (isConstant(value))
        {
            loadOperand(value, 10, 64);
            loadConstant(11, constantWord(value), 16);
        } else
        {
            loadExtended(getSlotOffset(value));
        }
        if (!m_emitter.ldst(a64::MemOp::STORE, a64::MemSize::SZ64, false,
                            a64::Width::X, a64::X10, a64::X14, 0) ||
            !m_emitter.ldst(a64::MemOp::STORE, a64::MemSize::SZ64, false,
                            a64::Width::X, a64::X11, a64::X14, 8))
            fail("the x87 register offset does not encode");
        return true;
    }
    default:
        break;
    }
    return false;
}
