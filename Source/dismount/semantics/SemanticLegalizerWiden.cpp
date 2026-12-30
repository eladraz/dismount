/*
 * SemanticLegalizerWiden.cpp
 *
 * Implementation file: the widening rule of the SemanticLegalizer, for the
 * integers of an odd width (2 to 63 bits, but 8, 16 and 32).
 *
 * An odd value N is held in its carrier W: 8 bits if N < 8, 16 if N < 16,
 * 32 if N < 32, 64 otherwise. The bits N to W-1 of the carrier are zero (the
 * invariant), so an operation which keeps the zero bits is the target's own
 * operation at W, and the others end with a mask of N bits. The table is in
 * SemanticLegalizer.h (the widening rule); the rewrites are in
 * WidenBlock::rewrite().
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticLegalizer.h"

namespace {

// Throw the error of an illegal block: 'text' names the operation and the
// guest address which can't be legalized
void legalizeFail(const char* text)
{
    XSTL_THROW(cException, cString(text).getBuffer(), EXCEPTION_FAILED);
}

// The guest address of the instruction 'index' of the block: the address of
// the guest instruction which holds it (0 if the block has no guest
// instructions)
uint64 getGuestAddress(const SemanticBlock& block, uint index)
{
    uint64 address = 0;
    const cList<SemanticBlock::GuestInstruction>& guests =
                                            block.getGuestInstructions();
    for (cList<SemanticBlock::GuestInstruction>::iterator i = guests.begin();
         i != guests.end(); i++)
    {
        if ((*i).m_firstInstruction <= index)
            address = (*i).m_address.getAddress();
    }
    return address;
}

// Return true for the scalar integers the rule widens: 2 to 63 bits, but 8,
// 16 and 32 (the target computes those), and 1 bit booleans and 64 bits
bool isOddType(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return false;
    const uint bits = type.getTotalBits();
    return (bits >= 2) && (bits <= 63) && (bits != 8) && (bits != 16) &&
           (bits != 32);
}

// The width of the carrier of an odd width: the narrowest of 8, 16, 32 and 64
// bits which holds it
uint carrierOfOdd(uint bits)
{
    if (bits < 8)
        return 8;
    if (bits < 16)
        return 16;
    if (bits < 32)
        return 32;
    return 64;
}

// The width of the carrier of a type: the odd widths are widened, the others
// are their own carrier
uint carrierOf(const SemanticType& type)
{
    return isOddType(type) ? carrierOfOdd(type.getTotalBits())
                           : type.getTotalBits();
}

// The mask of the low 'bits' bits
uint64 maskOf(uint bits)
{
    return (bits >= 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

// The rewrite of one block: the instructions are appended to 'result' in the
// order of the old block, and each one is replaced by the IR which computes
// it in the carriers
class WidenBlock {
public:
    /*
     * result - The block which receives the rewrite (numbered as 'old')
     * old    - The block being rewritten (for the addresses of the messages)
     * guest  - The processor the block was lifted from (register names)
     */
    WidenBlock(SemanticBlock& result, const SemanticBlock& old,
               const ArchitectureDescriptionPtr& guest) :
        m_result(result),
        m_old(old),
        m_guest(guest),
        m_index(0)
    {
    }

    // Rewrite the instruction 'index' of the old block
    void rewrite(const SemanticInstruction& instruction, uint index);

private:
    // Throw the refusal of the operation of 'instruction'
    void refuseOperation(const SemanticInstruction& instruction) const;
    // Throw the refusal of a register of an odd width
    void refuseRegister(const SemanticOperand& operand) const;

    // The operand in the carrier: an odd temporary or immediate changes its
    // type (the value is masked), the other operands are kept. A destination
    // register of an odd width is refused
    SemanticOperand carried(const SemanticOperand& operand) const;
    // The source operand in the carrier: as carried(), but an odd register is
    // read (the bits above its width are the register's own), and the low N
    // bits are kept, as the interpreter reads a register at the operand width
    SemanticOperand carriedSource(const SemanticOperand& operand);
    // The carried source operand, which must be of 'width' bits
    SemanticOperand carriedOf(const SemanticOperand& operand, uint width);

    // Append an instruction of 'width' bits: dst = operation(s0, s1, s2)
    void add(SemanticOperation::Operation operation, uint width,
             const SemanticOperand& destination,
             const SemanticOperand& source0 = SemanticOperand(),
             const SemanticOperand& source1 = SemanticOperand(),
             const SemanticOperand& source2 = SemanticOperand());
    // The same, into a new temporary, which is returned
    SemanticOperand compute(SemanticOperation::Operation operation,
                            uint width, const SemanticOperand& source0,
                            const SemanticOperand& source1 = SemanticOperand());
    // A constant of 'width' bits
    static SemanticOperand constant(uint64 value, uint width);
    // The value of 'x' (of a carrier width, zero bits above its own width)
    // zero-extended to 'width'
    SemanticOperand zeroExtend(const SemanticOperand& x, uint width);
    // The sign bit of the N bit value 'x' (of its carrier width 'width')
    // copied up to the top of 'width' bits
    SemanticOperand signExtendWithin(const SemanticOperand& x, uint bits,
                                     uint width);
    // The sign extension of the 'bits' bit value 'x' to 'width' bits, where
    // 'width' is at least the carrier of 'bits' (the upper bits are copies of
    // the sign)
    SemanticOperand signExtendTo(const SemanticOperand& x, uint bits,
                                 uint width);
    // Store 'value' (of the carrier width of the destination) into the
    // destination: a mask of its bits when the destination is an odd width
    void store(const SemanticOperand& destination,
               const SemanticOperand& value);

    SemanticBlock& m_result;
    const SemanticBlock& m_old;
    ArchitectureDescriptionPtr m_guest;
    // The index of the instruction being rewritten, in the old block
    uint m_index;
};

void WidenBlock::refuseOperation(const SemanticInstruction& instruction) const
{
    char text[256];
    snprintf(text, sizeof(text),
             "legalizer: operation %s<%llu bits> at guest 0x%llx: odd width is "
             "not widened",
             SemanticOperation::getName(instruction.getOperation()),
             (unsigned long long)instruction.getType().getTotalBits(),
             (unsigned long long)getGuestAddress(m_old, m_index));
    legalizeFail(text);
}

void WidenBlock::refuseRegister(const SemanticOperand& operand) const
{
    char text[256];
    snprintf(text, sizeof(text),
             "legalizer: register %s of %llu bits at guest 0x%llx is not "
             "widened",
             m_guest->getRegister(operand.getIndex()).m_name,
             (unsigned long long)operand.getType().getTotalBits(),
             (unsigned long long)getGuestAddress(m_old, m_index));
    legalizeFail(text);
}

SemanticOperand WidenBlock::carried(const SemanticOperand& operand) const
{
    if (!isOddType(operand.getType()))
        return operand;
    const SemanticType type = SemanticType::integer(
                                carrierOf(operand.getType()));
    switch (operand.getKind())
    {
    case SemanticOperand::KIND_TEMPORARY:
        return SemanticOperand::temporary(operand.getIndex(), type);
    case SemanticOperand::KIND_IMMEDIATE:
        return SemanticOperand::immediate(
                (int64)((uint64)operand.getValue() &
                        maskOf(operand.getType().getTotalBits())), type,
                operand.getFlags());
    default:
        refuseRegister(operand);
    }
    return operand;
}

SemanticOperand WidenBlock::carriedSource(const SemanticOperand& operand)
{
    if ((operand.getKind() != SemanticOperand::KIND_REGISTER) ||
        !isOddType(operand.getType()))
        return carried(operand);
    // The register holds its own width: its low N bits are the value, read
    // at the carrier (TRUNCATE or ZERO_EXTEND of the register), then masked
    const ArchitectureRegister& reg = m_guest->getRegister(operand.getIndex());
    const uint bits = operand.getType().getTotalBits();
    if (reg.m_bits < bits)
        refuseRegister(operand);
    const uint width = carrierOf(operand.getType());
    const SemanticOperand whole = SemanticOperand::registerOperand(
                        operand.getIndex(), SemanticType::integer(reg.m_bits));
    SemanticOperand value = whole;
    if (reg.m_bits > width)
        value = compute(SemanticOperation::OP_TRUNCATE, width, whole);
    else if (reg.m_bits < width)
        value = compute(SemanticOperation::OP_ZERO_EXTEND, width, whole);
    if (bits == width)
        return value;
    return compute(SemanticOperation::OP_AND, width, value,
                   constant(maskOf(bits), width));
}

SemanticOperand WidenBlock::carriedOf(const SemanticOperand& operand,
                                      uint width)
{
    const SemanticOperand result = carriedSource(operand);
    if ((result.getKind() != SemanticOperand::KIND_NONE) &&
        (result.getType().getTotalBits() != width))
        legalizeFail("legalizer: operand width differs from the operation");
    return result;
}

void WidenBlock::add(SemanticOperation::Operation operation, uint width,
                     const SemanticOperand& destination,
                     const SemanticOperand& source0,
                     const SemanticOperand& source1,
                     const SemanticOperand& source2)
{
    m_result.append(SemanticInstruction(operation,
                                        SemanticType::integer(width),
                                        destination, source0, source1,
                                        source2));
}

SemanticOperand WidenBlock::compute(SemanticOperation::Operation operation,
                                    uint width,
                                    const SemanticOperand& source0,
                                    const SemanticOperand& source1)
{
    const SemanticOperand result =
                m_result.newTemporary(SemanticType::integer(width));
    add(operation, width, result, source0, source1);
    return result;
}

SemanticOperand WidenBlock::constant(uint64 value, uint width)
{
    return SemanticOperand::immediate((int64)value,
                                      SemanticType::integer(width));
}

SemanticOperand WidenBlock::zeroExtend(const SemanticOperand& x, uint width)
{
    if (x.getType().getTotalBits() == width)
        return x;
    return compute(SemanticOperation::OP_ZERO_EXTEND, width, x);
}

SemanticOperand WidenBlock::signExtendWithin(const SemanticOperand& x,
                                             uint bits, uint width)
{
    const SemanticOperand shifted = compute(SemanticOperation::OP_SHIFT_LEFT,
                                            width, x,
                                            constant(width - bits, width));
    return compute(SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, width,
                   shifted, constant(width - bits, width));
}

SemanticOperand WidenBlock::signExtendTo(const SemanticOperand& x, uint bits,
                                         uint width)
{
    const uint carrier = x.getType().getTotalBits();
    SemanticOperand value = x;
    if (bits != carrier)
        value = signExtendWithin(x, bits, carrier);
    if (carrier == width)
        return value;
    return compute(SemanticOperation::OP_SIGN_EXTEND, width, value);
}

void WidenBlock::store(const SemanticOperand& destination,
                       const SemanticOperand& value)
{
    const SemanticType& type = destination.getType();
    const uint width = carrierOf(type);
    const SemanticOperand target = carried(destination);
    if (isOddType(type))
        add(SemanticOperation::OP_AND, width, target, value,
            constant(maskOf(type.getTotalBits()), width));
    else
        add(SemanticOperation::OP_MOVE, width, target, value);
}

void WidenBlock::rewrite(const SemanticInstruction& instruction, uint index)
{
    m_index = index;
    const SemanticOperation::Operation operation = instruction.getOperation();
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source0 = instruction.getSource(0);
    const SemanticOperand& source1 = instruction.getSource(1);
    const SemanticOperand& source2 = instruction.getSource(2);

    // An instruction without an odd value is the same instruction
    if (!isOddType(instruction.getType()) && !isOddType(destination.getType()) &&
        !isOddType(source0.getType()) && !isOddType(source1.getType()) &&
        !isOddType(source2.getType()))
    {
        m_result.append(instruction);
        return;
    }

    // The width of the instruction: the odd width of its type (the carrier
    // of the destination for the conversions, see below)
    const SemanticType& type = instruction.getType();
    const uint bits = type.getTotalBits();
    const uint width = carrierOf(type);
    const uint64 mask = maskOf(bits);
    switch (operation)
    {
    // The operations which keep the zero bits above the width of the value
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_SELECT:
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_OR:
    case SemanticOperation::OP_XOR:
        if (!isOddType(type))
            refuseOperation(instruction);
        if (operation == SemanticOperation::OP_SELECT)
            add(operation, width, carried(destination), carriedSource(source0),
                carriedOf(source1, width), carriedOf(source2, width));
        else
            add(operation, width, carried(destination),
                carriedOf(source0, width), carriedOf(source1, width));
        break;
    case SemanticOperation::OP_NOT:
        if (!isOddType(type))
            refuseOperation(instruction);
        add(SemanticOperation::OP_XOR, width, carried(destination),
            carriedOf(source0, width), constant(mask, width));
        break;

    // The arithmetic: the operation at the carrier, then the mask
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
    case SemanticOperation::OP_MULTIPLY:
    {
        if (!isOddType(type))
            refuseOperation(instruction);
        const SemanticOperand result = compute(operation, width,
                                               carriedOf(source0, width),
                                               carriedOf(source1, width));
        add(SemanticOperation::OP_AND, width, carried(destination), result,
            constant(mask, width));
        break;
    }
    case SemanticOperation::OP_NEGATE:
    {
        if (!isOddType(type))
            refuseOperation(instruction);
        const SemanticOperand result = compute(operation, width,
                                               carriedOf(source0, width));
        add(SemanticOperation::OP_AND, width, carried(destination), result,
            constant(mask, width));
        break;
    }

    // The shifts. A count of N bits or more gives 0 on the IR, so the count
    // is compared with N; a count above the width gives 0 at the carrier too
    case SemanticOperation::OP_SHIFT_LEFT:
    {
        if (!isOddType(type))
            refuseOperation(instruction);
        const SemanticOperand shifted = compute(operation, width,
                                                carriedOf(source0, width),
                                                carriedOf(source1, width));
        const SemanticOperand masked = compute(SemanticOperation::OP_AND, width,
                                               shifted, constant(mask, width));
        const SemanticOperand inRange = m_result.newTemporary(
                                                SemanticType::integer(1));
        SemanticInstruction compare(SemanticOperation::OP_COMPARE,
                                    SemanticType::integer(width), inRange,
                                    carriedOf(source1, width),
                                    constant(bits, width));
        compare.setCondition(SemanticOperation::COND_UNSIGNED_LESS);
        m_result.append(compare);
        add(SemanticOperation::OP_SELECT, width, carried(destination), inRange,
            masked, constant(0, width));
        break;
    }
    case SemanticOperation::OP_SHIFT_RIGHT_LOGICAL:
        if (!isOddType(type))
            refuseOperation(instruction);
        add(operation, width, carried(destination), carriedOf(source0, width),
            carriedOf(source1, width));
        break;
    case SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC:
    {
        if (!isOddType(type))
            refuseOperation(instruction);
        const SemanticOperand extended = signExtendWithin(
                                    carriedOf(source0, width), bits, width);
        const SemanticOperand shifted = compute(operation, width, extended,
                                                carriedOf(source1, width));
        add(SemanticOperation::OP_AND, width, carried(destination), shifted,
            constant(mask, width));
        break;
    }

    // The rotates of N bits: the count is taken modulo N (the IR's rotate of
    // an odd width is the same), and the bits above N are masked
    case SemanticOperation::OP_ROTATE_LEFT:
    case SemanticOperation::OP_ROTATE_RIGHT:
    {
        if (!isOddType(type))
            refuseOperation(instruction);
        const SemanticOperand value = carriedOf(source0, width);
        const SemanticOperand count = compute(
                SemanticOperation::OP_REMAINDER_UNSIGNED, width,
                carriedOf(source1, width), constant(bits, width));
        const SemanticOperation::Operation lower =
                (operation == SemanticOperation::OP_ROTATE_LEFT) ?
                    SemanticOperation::OP_SHIFT_LEFT :
                    SemanticOperation::OP_SHIFT_RIGHT_LOGICAL;
        const SemanticOperation::Operation upper =
                (operation == SemanticOperation::OP_ROTATE_LEFT) ?
                    SemanticOperation::OP_SHIFT_RIGHT_LOGICAL :
                    SemanticOperation::OP_SHIFT_LEFT;
        const SemanticOperand low = compute(lower, width, value, count);
        const SemanticOperand complement = compute(
                SemanticOperation::OP_SUBTRACT, width, constant(bits, width),
                count);
        const SemanticOperand high = compute(upper, width, value, complement);
        const SemanticOperand joined = compute(SemanticOperation::OP_OR, width,
                                               low, high);
        add(SemanticOperation::OP_AND, width, carried(destination), joined,
            constant(mask, width));
        break;
    }

    // The conversions. The instruction type is the destination type, except
    // for the compare; the source operand has its own type
    case SemanticOperation::OP_ZERO_EXTEND:
    {
        // A zero extension of a zero-extended carrier is the same value, so
        // the source is the value of the operand (its own width is the
        // carrier of the source)
        const SemanticOperand value = carriedSource(source0);
        if (value.getType().getTotalBits() == width)
            add(SemanticOperation::OP_MOVE, width, carried(destination), value);
        else
            add(SemanticOperation::OP_ZERO_EXTEND, width,
                carried(destination), value);
        break;
    }
    case SemanticOperation::OP_SIGN_EXTEND:
    {
        const uint from = source0.getType().getTotalBits();
        store(destination, signExtendTo(carriedSource(source0), from, width));
        break;
    }
    case SemanticOperation::OP_TRUNCATE:
    {
        const SemanticOperand value = carriedSource(source0);
        const SemanticOperand low = (value.getType().getTotalBits() == width) ?
                value : compute(SemanticOperation::OP_TRUNCATE, width, value);
        store(destination, low);
        break;
    }
    case SemanticOperation::OP_EXTRACT:
    {
        // The offset is an immediate (the lifter's constants)
        if (source1.getKind() != SemanticOperand::KIND_IMMEDIATE)
            refuseOperation(instruction);
        SemanticOperand value;
        if (isOddType(source0.getType()))
        {
            // The shift of the odd source, at its carrier
            const uint sourceWidth = carrierOf(source0.getType());
            const SemanticOperand shifted = compute(
                    SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, sourceWidth,
                    carriedSource(source0), constant((uint64)source1.getValue(),
                                               sourceWidth));
            value = (sourceWidth == width) ? shifted :
                    compute(SemanticOperation::OP_TRUNCATE, width, shifted);
        } else
        {
            // A legal source (the lanes of a vector register, luti2): the
            // extract of the destination's carrier width, which is then masked
            value = m_result.newTemporary(SemanticType::integer(width));
            add(SemanticOperation::OP_EXTRACT, width, value, carriedSource(source0),
                source1);
        }
        store(destination, value);
        break;
    }
    case SemanticOperation::OP_CONCAT:
    {
        // d = s1:s0, s0 is the low part of L bits
        const uint low = source0.getType().getTotalBits();
        const SemanticOperand lowPart = zeroExtend(carriedSource(source0), width);
        const SemanticOperand highPart = zeroExtend(carriedSource(source1), width);
        const SemanticOperand shifted = compute(
                SemanticOperation::OP_SHIFT_LEFT, width, highPart,
                constant(low, width));
        if (isOddType(type))
        {
            const SemanticOperand joined = compute(SemanticOperation::OP_OR,
                                                   width, lowPart, shifted);
            add(SemanticOperation::OP_AND, width, carried(destination), joined,
                constant(mask, width));
        } else
        {
            add(SemanticOperation::OP_OR, width, carried(destination), lowPart,
                shifted);
        }
        break;
    }

    // The compare of two values of an odd width: the unsigned conditions as
    // they are at the carrier, the signed ones on the sign extended values
    case SemanticOperation::OP_COMPARE:
    {
        const uint compareBits = source0.getType().getTotalBits();
        const uint compareWidth = carrierOf(source0.getType());
        if (source0.getType() != source1.getType())
            refuseOperation(instruction);
        const SemanticOperation::Condition condition =
                                            instruction.getCondition();
        SemanticOperand x = carriedSource(source0);
        SemanticOperand y = carriedSource(source1);
        switch (condition)
        {
        case SemanticOperation::COND_EQUAL:
        case SemanticOperation::COND_NOT_EQUAL:
        case SemanticOperation::COND_UNSIGNED_LESS:
        case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
        case SemanticOperation::COND_UNSIGNED_GREATER:
        case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL:
            break;
        case SemanticOperation::COND_SIGNED_LESS:
        case SemanticOperation::COND_SIGNED_LESS_EQUAL:
        case SemanticOperation::COND_SIGNED_GREATER:
        case SemanticOperation::COND_SIGNED_GREATER_EQUAL:
            x = signExtendWithin(x, compareBits, compareWidth);
            y = signExtendWithin(y, compareBits, compareWidth);
            break;
        default:
            refuseOperation(instruction);
        }
        SemanticInstruction compare(SemanticOperation::OP_COMPARE,
                                    SemanticType::integer(compareWidth),
                                    destination, x, y);
        compare.setCondition(condition);
        m_result.append(compare);
        break;
    }

    // The x87 register file: the index of ST(i) is the physical number
    // (TOP + i, 3 bits). Its carrier holds it zero-extended, and the count is
    // a constant (8), so the indexed access is the same at the carrier
    case SemanticOperation::OP_READ_REGISTER_INDEXED:
    case SemanticOperation::OP_WRITE_REGISTER_INDEXED:
        if (isOddType(type))
            refuseOperation(instruction);
        add(operation, bits, carried(destination), carriedSource(source0),
            carriedSource(source1), carriedSource(source2));
        break;

    // The sign mask of an odd width: bit i is the sign of lane i of the source,
    // and the bits above the lanes are zero, so the carrier holds the same mask
    case SemanticOperation::OP_SIGN_MASK:
        if (!isOddType(type))
            refuseOperation(instruction);
        add(operation, width, carried(destination), source0);
        break;

    // The rotate through the carry, the double shifts and the flag writes
    // have been expanded before the widening; the others have no rule
    default:
        refuseOperation(instruction);
        break;
    }
}

} // namespace

void SemanticLegalizer::widenNarrowValues(SemanticBlock& block)
{
    // A block without an odd value keeps its numbering
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    bool hasOdd = false;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if (isOddType((*i).getType()) || isOddType((*i).getDestination().getType()) ||
            isOddType((*i).getSource(0).getType()) ||
            isOddType((*i).getSource(1).getType()) ||
            isOddType((*i).getSource(2).getType()))
            hasOdd = true;
    }
    if (!hasOdd)
        return;

    // The result is built in a local block and assigned at the end: a refusal
    // (a throw) in the middle leaves the caller's block as it was
    cList<SemanticInstruction> old = block.getInstructions();
    cList<SemanticBlock::GuestInstruction> guests = block.getGuestInstructions();
    SemanticBlock result(block.getArchitecture());
    result.setFallThroughAddress(block.getFallThroughAddress());
    // The temporaries and the labels keep their numbers. The types of the
    // temporaries are in their operands, so the placeholders are not read
    for (uint t = 0; t < block.getTemporariesCount(); t++)
        result.newTemporary(SemanticType::integer(1));
    for (uint l = 0; l < block.getLabelsCount(); l++)
        result.newLabel();

    WidenBlock widen(result, block, m_guest);
    cList<SemanticBlock::GuestInstruction>::iterator guest = guests.begin();
    cList<SemanticInstruction>::iterator i = old.begin();
    uint index = 0;
    while (true)
    {
        // The guest instructions which start here begin here, in order
        while ((guest != guests.end()) &&
               ((*guest).m_firstInstruction <= index))
        {
            result.beginGuestInstruction((*guest).m_address, (*guest).m_size);
            guest++;
        }
        if (i == old.end())
            break;
        widen.rewrite(*i, index);
        i++;
        index++;
    }
    block = result;
}
