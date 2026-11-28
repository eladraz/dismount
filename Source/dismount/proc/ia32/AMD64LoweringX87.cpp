/*
 * AMD64LoweringX87.cpp
 *
 * The lowering of the 80-bit values of the x87: the integer(80) and the
 * FLOAT_EXTENDED values, in their 16 byte slots. The state holds a value of
 * 80 bits in bytes 0-9 (the significand in bytes 0-7, the sign and exponent in
 * bytes 8-9); bytes 10-15 of the slot are always written as 0 by the code of
 * this file, so the slot can be copied as a whole (see AMD64Lowering.h).
 *
 *   Section 1  the movements: OP_MOVE and OP_BITCAST (i80 and f80), OP_LOAD and
 *              OP_STORE (10 bytes in memory), OP_CONCAT of a 64 bit low part
 *              and a 16 bit high part, OP_EXTRACT and OP_TRUNCATE to 64 bits or
 *              less, OP_ZERO_EXTEND from 64 bits, OP_SELECT (a mask select of
 *              each qword, no branch).
 *   Section 2  the x87 register file: OP_READ_REGISTER_INDEXED and
 *              OP_WRITE_REGISTER_INDEXED of ST(i) (the physical register is the
 *              index modulo 8, the count is the constant 8). The fpr registers
 *              must be consecutive 16 byte slots of the state, which the
 *              lowering asserts from the register map.
 *
 *   Section 3  the f80 arithmetic through the host x87. The operations run
 *              in a frame (lineX87Begin / lineX87End): the host control word
 *              is the guest's precision and rounding (the mode of the
 *              instruction, or the guest's for ROUND_DYNAMIC) with all six
 *              exceptions masked; the host stack is empty after the operation;
 *              the host control word is the one before the frame again (it
 *              is saved in the frame: the SysV control word is callee-saved,
 *              so a host which runs with another one keeps it). With
 *              ATTRIBUTE_FLOAT_EXCEPTIONS the host status bits are OR-ed into
 *              the guest status, and an exception which is unmasked in the
 *              guest control word exits with #MF (TRAP_FAULT 16). The
 *              unmasked response is not the interpreter's (the
 *              destination is written; see the notes of this file). NEGATE, ABSOLUTE and
 *              CLASSIFY need no host x87: they work on the bits of the slot,
 *              so a signaling NaN is not quieted by a load.
 *
 * The scratch registers are rax, rcx and rdx (AMD64Lowering.h). The operations
 * which the section does not cover return false and are lowered by the other
 * files, or refused there.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include "dismount/proc/ia32/IA32Architecture.h"
#include "AMD64BlockLowering.h"

namespace {

// Return true for an 80-bit scalar value: an integer of 80 bits or a
// FLOAT_EXTENDED (no vectors)
bool isExtended(const SemanticOperand& operand)
{
    if (operand.getKind() == SemanticOperand::KIND_NONE)
        return false;
    const SemanticType& type = operand.getType();
    if (type.isVector() || type.isScalable() || (type.getTotalBits() != 80))
        return false;
    return (type.getKind() == SemanticType::KIND_INTEGER) ||
           ((type.getKind() == SemanticType::KIND_FLOAT) &&
            (type.getFloatFormat() == SemanticType::FLOAT_EXTENDED));
}

// The mask of the low 'bits' bits (all ones from 64)
uint64 maskOfBits(uint bits)
{
    return (bits >= 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

// Return true for a FLOAT_EXTENDED operand (the x87 format)
bool isFloatExtended(const SemanticOperand& operand)
{
    return (operand.getKind() != SemanticOperand::KIND_NONE) &&
           (operand.getType().getKind() == SemanticType::KIND_FLOAT) &&
           (operand.getType().getFloatFormat() == SemanticType::FLOAT_EXTENDED) &&
           !operand.getType().isVector() && !operand.getType().isScalable();
}

// The RC field of a rounding mode (control word bits 10-11): nearest 0,
// down 1, up 2, toward zero 3
uint rcOf(SemanticOperation::RoundingMode mode)
{
    switch (mode)
    {
    case SemanticOperation::ROUND_TOWARD_NEGATIVE: return 1;
    case SemanticOperation::ROUND_TOWARD_POSITIVE: return 2;
    case SemanticOperation::ROUND_TOWARD_ZERO: return 3;
    default: return 0;
    }
}

} // namespace

// The 80-bit operands which the lowering reads from a slot: a constant of 80
// bits has no form here (the lifter builds the constants with CONCAT and
// BITCAST, see IA32SemanticTableX87.cpp), so it is refused
void amd64lowering::BlockLowering::checkSlot80(const SemanticOperand& operand) const
{
    if (isConstant(operand) && (operand.getType().getTotalBits() == 80))
        fail("an 80 bit constant is not implemented");
}

bool amd64lowering::BlockLowering::isExtendedOperation(
                                    const SemanticInstruction& instruction) const
{
    if (isExtended(instruction.getDestination()) ||
        isExtended(instruction.getSource(0)) ||
        isExtended(instruction.getSource(1)) ||
        isExtended(instruction.getSource(2)))
        return true;
    return (instruction.getType().getTotalBits() == 80) &&
           !instruction.getType().isVector();
}

void amd64lowering::BlockLowering::copyExtended(
                                    const SemanticOperand& destination,
                                    const SemanticOperand& source)
{
    // The significand, then the sign and exponent word zero extended: bytes
    // 10-15 of the destination are written as 0 by the second store
    checkSlot80(source);
    loadPiece(SCRATCH_C, source, 0, 64);
    storePiece(destination, 0, SCRATCH_C, 64);
    loadPiece(SCRATCH_C, source, 8, 16);
    storePiece(destination, 8, SCRATCH_C, 64);
}

void amd64lowering::BlockLowering::extractBits(const SemanticOperand& destination,
                                               const SemanticOperand& source,
                                               uint64 position, uint bits)
{
    // The bits [position, position + bits) of the 80 bit value, zero extended
    // into rax: the low qword, the word at +8, or both (across the qwords)
    if ((bits == 0) || (bits > 64) || (position + bits > 80))
        fail("the field of an 80 bit value is out of range");
    checkSlot80(source);
    char text[100];
    if (position + bits <= 64)
    {
        loadPiece(SCRATCH_A, source, 0, 64);
        if (position != 0)
        {
            snprintf(text, sizeof(text), "shr rax, %u", (unsigned)position);
            line(text);
        }
    } else if (position >= 64)
    {
        loadPiece(SCRATCH_A, source, 8, 16);
        if (position != 64)
        {
            snprintf(text, sizeof(text), "shr rax, %u",
                     (unsigned)(position - 64));
            line(text);
        }
    } else
    {
        // Across the qwords: the low qword shifted down, the word shifted up
        loadPiece(SCRATCH_A, source, 0, 64);
        snprintf(text, sizeof(text), "shr rax, %u", (unsigned)position);
        line(text);
        loadPiece(SCRATCH_C, source, 8, 16);
        snprintf(text, sizeof(text), "shl rcx, %u",
                 (unsigned)(64 - position));
        line(text);
        line("or rax, rcx");
    }
    if (bits < 64)
    {
        snprintf(text, sizeof(text), "mov rcx, 0x%llx",
                 (unsigned long long)maskOfBits(bits));
        line(text);
        line("and rax, rcx");
    }
    storePiece(destination, 0, SCRATCH_A, bits);
}

void amd64lowering::BlockLowering::selectExtended(
                                    const SemanticInstruction& instruction)
{
    // d = c ? a : b, qword by qword. The mask is -(c) (all ones when c is 1),
    // and each half is (a & mask) | (b & ~mask); the high half is a zero
    // extended word, so its store writes the zero bytes 10-15 too
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& condition = instruction.getSource(0);
    const SemanticOperand& first = instruction.getSource(1);
    const SemanticOperand& second = instruction.getSource(2);
    checkSlot80(first);
    checkSlot80(second);
    for (uint extra = 0; extra < 16; extra += 8)
    {
        const uint bits = (extra == 0) ? 64 : 16;
        loadPiece(SCRATCH_C, condition, 0, 1);
        line("neg rcx");
        loadPiece(SCRATCH_A, first, extra, bits);
        loadPiece(SCRATCH_D, second, extra, bits);
        line("and rax, rcx");
        line("not rcx");
        line("and rdx, rcx");
        line("or rax, rdx");
        storePiece(destination, extra, SCRATCH_A, 64);
    }
}

void amd64lowering::BlockLowering::lineRegisterFile(
                                    const SemanticInstruction& instruction)
{
    // The index of ST(i) (the count is 8, so the index is ANDed with 7), the
    // address of the file in rdx: rdx + rax is the slot of the register, which
    // is a 16 byte slot (the bytes 10-15 are not part of the value)
    const SemanticOperand& file = (instruction.getOperation() ==
                                   SemanticOperation::OP_READ_REGISTER_INDEXED) ?
                                  instruction.getSource(0) :
                                  instruction.getDestination();
    const SemanticOperand& index = (instruction.getOperation() ==
                                    SemanticOperation::OP_READ_REGISTER_INDEXED) ?
                                   instruction.getSource(1) :
                                   instruction.getSource(0);
    const SemanticOperand& count = (instruction.getOperation() ==
                                    SemanticOperation::OP_READ_REGISTER_INDEXED) ?
                                   instruction.getSource(2) :
                                   instruction.getSource(1);
    if ((file.getKind() != SemanticOperand::KIND_REGISTER) ||
        !isConstant(count) || (getConstant(count, 64) != 8))
        fail("the x87 register file is not 8 registers");
    // The eight fpr slots are consecutive 16 byte slots of the state
    const uint base = getSlotOffset(file);
    for (uint i = 0; i < 8; i++)
    {
        uint offset = 0;
        if (m_map.getTargetRegister(file.getIndex() + i, offset) ||
            (m_map.getStateOffset(file.getIndex() + i) != base + 16 * i))
            fail("the x87 registers are not consecutive 16-byte slots");
    }
    loadPiece(SCRATCH_A, index, 0, index.getType().getTotalBits());
    line("and eax, 7");
    line("shl eax, 4");
    char text[120];
    snprintf(text, sizeof(text), "lea rdx, [%s+0x%x]",
             m_state.getASCIIstring().getBuffer(), (unsigned)base);
    line(text);
}

void amd64lowering::BlockLowering::lowerExtended(
                                    const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source = instruction.getSource(0);
    char text[120];
    switch (operation)
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_BITCAST:
        if (!isExtended(destination) || !isExtended(source))
            fail("a move between an 80 bit value and another size");
        copyExtended(destination, source);
        return;
    case SemanticOperation::OP_LOAD:
    {
        // The address (a guest address, zero extended), then the 10 bytes
        if (!isExtended(destination))
            fail("the load of an 80 bit value of another size");
        load(SCRATCH_A, source, EXTEND_ZERO);
        snprintf(text, sizeof(text), "mov rcx, qword [%s+rax]",
                 m_base.getASCIIstring().getBuffer());
        line(text);
        storePiece(destination, 0, SCRATCH_C, 64);
        snprintf(text, sizeof(text), "movzx ecx, word [%s+rax+8]",
                 m_base.getASCIIstring().getBuffer());
        line(text);
        storePiece(destination, 8, SCRATCH_C, 64);
        return;
    }
    case SemanticOperation::OP_STORE:
    {
        // The address, then exactly 10 bytes: the value and its word
        const SemanticOperand& value = instruction.getSource(1);
        if (!isExtended(value))
            fail("the store of an 80 bit value of another size");
        checkSlot80(value);
        load(SCRATCH_A, source, EXTEND_ZERO);
        loadPiece(SCRATCH_C, value, 0, 64);
        snprintf(text, sizeof(text), "mov qword [%s+rax], rcx",
                 m_base.getASCIIstring().getBuffer());
        line(text);
        loadPiece(SCRATCH_C, value, 8, 16);
        snprintf(text, sizeof(text), "mov word [%s+rax+8], cx",
                 m_base.getASCIIstring().getBuffer());
        line(text);
        return;
    }
    case SemanticOperation::OP_CONCAT:
    {
        // d = high:low, the low part is 64 bits, the high part 16 bits
        const SemanticOperand& low = instruction.getSource(0);
        const SemanticOperand& high = instruction.getSource(1);
        if (!isExtended(destination) || (low.getType().getTotalBits() != 64) ||
            (high.getType().getTotalBits() != 16))
            fail("the concatenation of an 80 bit value is not 64 and 16 bits");
        checkSlot80(low);
        checkSlot80(high);
        // Both parts are read before the destination is written
        loadPiece(SCRATCH_A, low, 0, 64);
        loadPiece(SCRATCH_C, high, 0, 16);
        storePiece(destination, 0, SCRATCH_A, 64);
        storePiece(destination, 8, SCRATCH_C, 64);
        return;
    }
    case SemanticOperation::OP_EXTRACT:
    {
        if (isExtended(destination) || !isExtended(source))
            fail("the extraction of an 80 bit value is not of the bits of one");
        const uint64 position = getWidePosition(instruction.getSource(1), 1);
        extractBits(destination, source, position,
                    destination.getType().getTotalBits());
        return;
    }
    case SemanticOperation::OP_TRUNCATE:
        if (isExtended(destination) || !isExtended(source))
            fail("the truncation of an 80 bit value is not from 80 bits");
        extractBits(destination, source, 0,
                    destination.getType().getTotalBits());
        return;
    case SemanticOperation::OP_ZERO_EXTEND:
        if (!isExtended(destination) || (source.getType().getTotalBits() > 64))
            fail("the zero extension to 80 bits is from 64 bits at most");
        checkSlot80(source);
        loadPiece(SCRATCH_A, source, 0, source.getType().getTotalBits());
        storePiece(destination, 0, SCRATCH_A, 64);
        zeroQword(destination, 8);
        return;
    case SemanticOperation::OP_SELECT:
        if (!isExtended(destination))
            fail("the select of an 80 bit value of another size");
        selectExtended(instruction);
        return;
    case SemanticOperation::OP_READ_REGISTER_INDEXED:
        if (!isExtended(destination))
            fail("the read of an x87 register of another size");
        lineRegisterFile(instruction);
        // rdx + rax is the slot: its 10 bytes, then the word
        line("mov rcx, qword [rdx+rax]");
        storePiece(destination, 0, SCRATCH_C, 64);
        line("movzx ecx, word [rdx+rax+8]");
        storePiece(destination, 8, SCRATCH_C, 64);
        return;
    case SemanticOperation::OP_WRITE_REGISTER_INDEXED:
    {
        const SemanticOperand& value = instruction.getSource(2);
        if (!isExtended(value))
            fail("the write of an x87 register of another size");
        // The index and the address are computed first; the value is read
        // into rcx only, so its loads don't clobber them
        lineRegisterFile(instruction);
        checkSlot80(value);
        loadPiece(SCRATCH_C, value, 0, 64);
        line("mov qword [rdx+rax], rcx");
        loadPiece(SCRATCH_C, value, 8, 16);
        line("mov qword [rdx+rax+8], rcx");
        return;
    }
    default:
        fail("the operation of an 80 bit value is not implemented");
        return;
    }
}

bool amd64lowering::BlockLowering::lowerX87(const SemanticInstruction& instruction)
{
    // The sign of an x87 operand of 32 or 64 bits (the lifter's sign tests):
    // a bit operation, as the 80 bit ones
    const SemanticOperation::Operation signOperation = instruction.getOperation();
    if (((signOperation == SemanticOperation::OP_FLOAT_NEGATE) ||
         (signOperation == SemanticOperation::OP_FLOAT_ABSOLUTE)) &&
        ((instruction.getAttributes() & SemanticInstruction::ATTRIBUTE_X87) != 0) &&
        (instruction.getType().getKind() == SemanticType::KIND_FLOAT) &&
        (instruction.getType().getTotalBits() != 80) &&
        !instruction.getType().isVector())
    {
        lowerX87Sign(instruction);
        return true;
    }
    // Only the instructions which touch an 80 bit value (the others are the
    // other files' operations)
    if (!isExtendedOperation(instruction))
        return false;
    switch (instruction.getOperation())
    {
    case SemanticOperation::OP_MOVE:
    case SemanticOperation::OP_BITCAST:
    case SemanticOperation::OP_LOAD:
    case SemanticOperation::OP_STORE:
    case SemanticOperation::OP_CONCAT:
    case SemanticOperation::OP_EXTRACT:
    case SemanticOperation::OP_TRUNCATE:
    case SemanticOperation::OP_ZERO_EXTEND:
    case SemanticOperation::OP_SELECT:
    case SemanticOperation::OP_READ_REGISTER_INDEXED:
    case SemanticOperation::OP_WRITE_REGISTER_INDEXED:
        lowerExtended(instruction);
        return true;
    default:
        return lowerExtendedFloat(instruction);
    }
}

/////////////////////////////////////////////////////////////////////////////
// Section 3: the f80 arithmetic through the host x87
/////////////////////////////////////////////////////////////////////////////

// The name of a local label of this instruction (the code is lowered by
// lowerBlock(): the labels are resolved there)
cString amd64lowering::BlockLowering::x87Label(const char* tag) const
{
    if (!m_allowLocalLabels)
        fail("the x87 operation needs its local labels: lower with lowerBlock()");
    char text[60];
    snprintf(text, sizeof(text), "L_x%u_%s", (unsigned)m_index, tag);
    return cString(text);
}

// fld, fstp, fild... of a slot: 'mnemonic <size> [state+offset]'
void amd64lowering::BlockLowering::lineX87Memory(const char* mnemonic,
                                                 const SemanticOperand& operand,
                                                 uint bits)
{
    cString text(mnemonic);
    text += cString(" ");
    text += getSlotMemory(operand, 0, bits);
    line(text);
}

// The bytes 10-15 of an 80 bit slot are zero (fstp tword writes 10 bytes)
void amd64lowering::BlockLowering::zeroPadding80(const SemanticOperand& destination)
{
    cString text("mov ");
    text += getSlotMemory(destination, 10, 32);
    text += cString(", 0");
    line(text);
    text = cString("mov ");
    text += getSlotMemory(destination, 14, 16);
    text += cString(", 0");
    line(text);
}

void amd64lowering::BlockLowering::lineX87Begin(SemanticOperation::RoundingMode mode)
{
    // The host control word: the guest's precision and rounding (the mode of
    // the instruction, or the guest's for ROUND_DYNAMIC), every exception
    // masked. The status is cleared, so it holds the operation's flags only.
    // The frame: [rsp] the control word of the operation, [rsp+2] and
    // [rsp+4] the scratch words of fscale, [rsp+6] the host control word
    line("sub rsp, 8");
    line("fnstcw word [rsp+6]");
    cString load("movzx eax, word [");
    load += m_state;
    char text[80];
    snprintf(text, sizeof(text), "+0x%x]", (unsigned)m_map.getStateOffset(ia32dis::IA32_REG_FPU_CONTROL));
    load += cString(text);
    line(load);
    line("or eax, 0x3F");
    if (mode != SemanticOperation::ROUND_DYNAMIC)
    {
        line("and eax, 0xF3FF");
        snprintf(text, sizeof(text), "or eax, 0x%x", (unsigned)(rcOf(mode) << 10));
        line(text);
    }
    line("mov word [rsp], ax");
    line("fnclex");
    line("fldcw word [rsp]");
}

// The end of the frame. With 'raises' the host exception bits of 'mask' are
// OR-ed into the guest status and an exception unmasked in the guest control
// word exits with #MF (16); with 'saved' the bits of the word [rsp+4] are
// added to them (fscale's count). The host control word is the saved one again
void amd64lowering::BlockLowering::lineX87End(bool raises, uint mask, bool saved)
{
    char text[120];
    if (raises)
    {
        line("fnstsw ax");
        if (saved)
            line("or ax, word [rsp+4]");
        snprintf(text, sizeof(text), "and eax, 0x%x", (unsigned)mask);
        line(text);
        cString orStatus("or word [");
        orStatus += m_state;
        snprintf(text, sizeof(text), "+0x%x], ax",
                 (unsigned)m_map.getStateOffset(ia32dis::IA32_REG_FPU_STATUS));
        orStatus += cString(text);
        line(orStatus);
    }
    line("fldcw word [rsp+6]");
    line("add rsp, 8");
    if (!raises)
        return;
    cString unmasked("movzx ecx, word [");
    unmasked += m_state;
    snprintf(text, sizeof(text), "+0x%x]",
             (unsigned)m_map.getStateOffset(ia32dis::IA32_REG_FPU_CONTROL));
    unmasked += cString(text);
    line(unmasked);
    line("not ecx");
    line("and ecx, eax");
    line("test ecx, 0x3F");
    const cString ok = x87Label("ok");
    line(cString("jz ") + ok);
    // The unmasked exception: #MF at the guest instruction (the same exit as
    // OP_TRAP of the fault kind, number 16)
    snprintf(text, sizeof(text), "mov rax, 0x%llx",
             (unsigned long long)getGuestAddress(m_index));
    line(text);
    snprintf(text, sizeof(text), "mov qword [%s+0x%x], rax",
             m_state.getASCIIstring().getBuffer(),
             (unsigned)m_map.getProgramCounterOffset());
    line(text);
    const uint64 reason = (uint64)AMD64Lowering::EXIT_TRAP |
        ((uint64)SemanticOperation::TRAP_FAULT << AMD64Lowering::EXIT_TRAP_KIND_SHIFT) |
        ((uint64)16 << AMD64Lowering::EXIT_TRAP_NUMBER_SHIFT);
    line(getExitReasonStore(reason));
    line(cString("jmp ") + AMD64Lowering::getExitLabel());
    defineLocalLabel(ok);
}

// The status bits an instruction records: the six exceptions, less the
// denormal operand for ATTRIBUTE_IGNORE_DENORMAL and the precision for the
// suppressed rounding (frndint in the lifter's truncation)
uint amd64lowering::BlockLowering::x87StatusMask(const SemanticInstruction& instruction) const
{
    uint mask = 0x3F;
    if ((instruction.getAttributes() & SemanticInstruction::ATTRIBUTE_IGNORE_DENORMAL) != 0)
        mask &= ~(uint)0x02;
    if ((instruction.getOperation() == SemanticOperation::OP_FLOAT_ROUND) &&
        (instruction.getKind() == SemanticOperation::FLOAT_ROUND_SUPPRESS_INEXACT))
        mask &= ~(uint)0x20;
    return mask;
}

bool amd64lowering::BlockLowering::lowerExtendedFloat(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source0 = instruction.getSource(0);
    const SemanticOperand& source1 = instruction.getSource(1);
    const SemanticOperation::RoundingMode mode = instruction.getRoundingMode();
    const bool raises = (instruction.getAttributes() &
                         SemanticInstruction::ATTRIBUTE_FLOAT_EXCEPTIONS) != 0;
    const uint mask = x87StatusMask(instruction);
    // The behaviors of the x87 operations are the default ones (the compares
    // take their quiet or signaling behavior in lowerExtendedCompare, and the
    // conversion to an integer its indefinite value)
    if ((operation != SemanticOperation::OP_COMPARE) &&
        (instruction.getBehavior() != SemanticOperation::BEHAVIOR_DEFAULT) &&
        !((operation == SemanticOperation::OP_FLOAT_TO_SIGNED) &&
          (instruction.getBehavior() == SemanticOperation::BEHAVIOR_CONVERT_INDEFINITE)))
        fail("this behavior of the x87 operation is not implemented");
    char text[120];
    switch (operation)
    {
    case SemanticOperation::OP_FLOAT_ADD:
    case SemanticOperation::OP_FLOAT_SUBTRACT:
    case SemanticOperation::OP_FLOAT_MULTIPLY:
    case SemanticOperation::OP_FLOAT_DIVIDE:
    {
        if (!isFloatExtended(destination) || !isFloatExtended(source0) ||
            !isFloatExtended(source1))
            fail("an x87 arithmetic operand is not an 80 bit float");
        // st1 = a, st0 = b: 'st1 op st0' into st1, then pop. The forms are
        // the Intel ones: fsubp st1, st0 is st1 = st1 - st0 (DE E9)
        const char* pop = (operation == SemanticOperation::OP_FLOAT_ADD) ? "faddp st1, st0" :
                          (operation == SemanticOperation::OP_FLOAT_SUBTRACT) ? "fsubp st1, st0" :
                          (operation == SemanticOperation::OP_FLOAT_MULTIPLY) ? "fmulp st1, st0" :
                                                                              "fdivp st1, st0";
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        lineX87Memory("fld", source1, 80);
        line(pop);
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask);
        return true;
    }
    case SemanticOperation::OP_FLOAT_SQUARE_ROOT:
        if (!isFloatExtended(destination) || !isFloatExtended(source0))
            fail("an x87 square root operand is not an 80 bit float");
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        line("fsqrt");
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask);
        return true;
    case SemanticOperation::OP_FLOAT_NEGATE:
    case SemanticOperation::OP_FLOAT_ABSOLUTE:
    {
        // The sign bit (bit 15 of the sign and exponent word): a copy of the
        // slot, the word flipped or cleared. No host x87, so no quieting
        if (!isFloatExtended(destination) || !isFloatExtended(source0))
            fail("an x87 sign operand is not an 80 bit float");
        checkSlot80(source0);
        loadPiece(SCRATCH_C, source0, 0, 64);
        storePiece(destination, 0, SCRATCH_C, 64);
        loadPiece(SCRATCH_C, source0, 8, 16);
        line((operation == SemanticOperation::OP_FLOAT_NEGATE) ?
             "xor ecx, 0x8000" : "and ecx, 0x7FFF");
        storePiece(destination, 8, SCRATCH_C, 64);
        return true;
    }
    case SemanticOperation::OP_FLOAT_ROUND:
    {
        if (!isFloatExtended(destination) || !isFloatExtended(source0))
            fail("an x87 round operand is not an 80 bit float");
        if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
            (mode == SemanticOperation::ROUND_TO_ODD))
            fail("this rounding of an x87 round is not implemented");
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        line("frndint");
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask);
        return true;
    }
    case SemanticOperation::OP_FLOAT_SCALE:
    {
        // d = a * 2^floor(b): the IR's scale floors its count (vscalef). The
        // x87 fscale truncates its count toward zero, so the lifter rounds
        // ST(1) toward zero first and the count here is integral (floor and
        // trunc agree). For any count the frndint in the round down mode
        // makes the floor; then the frame mode for fscale (the rounding of a
        // denormal result is the frame's). Of the flags of frndint, the
        // invalid (an sNaN count) and the denormal operand ones are the
        // scale's (SemanticFloat::scale); the precision flag is not, so the
        // two are kept in [rsp+4] and the status is cleared
        if (!isFloatExtended(destination) || !isFloatExtended(source0) ||
            !isFloatExtended(source1))
            fail("an x87 scale operand is not an 80 bit float");
        lineX87Begin(mode);
        // the round down control word, in [rsp+2]
        snprintf(text, sizeof(text), "movzx eax, word [%s+0x%x]",
                 m_state.getASCIIstring().getBuffer(),
                 (unsigned)m_map.getStateOffset(ia32dis::IA32_REG_FPU_CONTROL));
        line(text);
        line("or eax, 0x3F");
        line("and eax, 0xF3FF");
        line("or eax, 0x400");
        line("mov word [rsp+2], ax");
        line("fldcw word [rsp+2]");
        lineX87Memory("fld", source1, 80);
        line("frndint");
        line("fnstsw ax");
        line("and eax, 0x3");
        line("mov word [rsp+4], ax");
        line("fnclex");
        line("fldcw word [rsp]");
        lineX87Memory("fld", source0, 80);
        line("fscale");
        line("fstp st1");
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask, true);
        return true;
    }
    case SemanticOperation::OP_FLOAT_GET_EXPONENT:
        if (!isFloatExtended(destination) || !isFloatExtended(source0))
            fail("an x87 exponent operand is not an 80 bit float");
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        line("fxtract");
        line("fstp st0");
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask);
        return true;
    case SemanticOperation::OP_FLOAT_CONVERT:
    {
        // f32 or f64 to f80, and f80 to f32 or f64 (the rounding of the frame)
        if (isFloatExtended(destination) && !isFloatExtended(source0))
        {
            const uint bits = source0.getType().getTotalBits();
            if ((source0.getType().getKind() != SemanticType::KIND_FLOAT) ||
                ((bits != 32) && (bits != 64)))
                fail("this conversion to f80 is not implemented");
            lineX87Begin(mode);
            lineX87Memory("fld", source0, bits);
            lineX87Memory("fstp", destination, 80);
            zeroPadding80(destination);
            lineX87End(raises, mask);
            return true;
        }
        if (!isFloatExtended(source0) || isFloatExtended(destination))
            return false;
        const uint bits = destination.getType().getTotalBits();
        if ((destination.getType().getKind() != SemanticType::KIND_FLOAT) ||
            ((bits != 32) && (bits != 64)))
            fail("this conversion from f80 is not implemented");
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        lineX87Memory("fstp", destination, bits);
        lineX87End(raises, mask);
        return true;
    }
    case SemanticOperation::OP_SIGNED_TO_FLOAT:
    {
        // fild of the 16, 32 or 64 bit integer, then f80
        if (!isFloatExtended(destination))
            return false;
        const uint bits = source0.getType().getTotalBits();
        if ((source0.getType().getKind() != SemanticType::KIND_INTEGER) ||
            ((bits != 16) && (bits != 32) && (bits != 64)))
            fail("this integer to f80 conversion is not implemented");
        checkSlot80(source0);
        lineX87Begin(mode);
        lineX87Memory("fild", source0, bits);
        lineX87Memory("fstp", destination, 80);
        zeroPadding80(destination);
        lineX87End(raises, mask);
        return true;
    }
    case SemanticOperation::OP_FLOAT_TO_SIGNED:
    {
        // fistp of the rounded value: the rounding of the mode is the frame's
        // (round toward zero is RC 3, so no fisttp is needed)
        if (!isFloatExtended(source0))
            return false;
        const uint bits = destination.getType().getTotalBits();
        if ((destination.getType().getKind() != SemanticType::KIND_INTEGER) ||
            ((bits != 16) && (bits != 32) && (bits != 64)))
            fail("this f80 to integer conversion is not implemented");
        if (instruction.getSource(1).isValid() &&
            (getConstant(source1, 64) != 0))
            fail("a fixed point f80 to integer conversion is not implemented");
        if ((mode == SemanticOperation::ROUND_NEAREST_AWAY) ||
            (mode == SemanticOperation::ROUND_TO_ODD))
            fail("this rounding of an f80 to integer conversion is not implemented");
        lineX87Begin(mode);
        lineX87Memory("fld", source0, 80);
        lineX87Memory("fistp", destination, bits);
        lineX87End(raises, mask);
        return true;
    }
    case SemanticOperation::OP_COMPARE:
        if (!isFloatExtended(source0) && !isFloatExtended(source1))
            return false;
        lowerExtendedCompare(instruction);
        return true;
    case SemanticOperation::OP_FLOAT_CLASSIFY:
        if (!isFloatExtended(source0))
            return false;
        lowerExtendedClassify(instruction);
        return true;
    default:
        return false;
    }
}

// OP_COMPARE of f80 operands: the x87 compare (fucomip, or fcomip for the
// signaling conditions), then the condition as the SSE compare reads it from
// the flags (AMD64LoweringFloat.cpp, lowerFloatCompare). The flags of
// ucomisd(a, b) are got with st0 = a, st1 = b, which is the load order b then
// a; the "less" conditions compare the swapped operands (a then b), as the SSE
// path does with ucomisd xmm1, xmm0. The boolean is left in dl, so the frame
// (which uses rax and rcx) doesn't change it
void amd64lowering::BlockLowering::lowerExtendedCompare(const SemanticInstruction& instruction)
{
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& s0 = instruction.getSource(0);
    const SemanticOperand& s1 = instruction.getSource(1);
    const SemanticOperation::Condition condition = instruction.getCondition();
    if (destination.getType().getTotalBits() != 1)
        fail("the result of a float compare is a single boolean");
    if (!isFloatExtended(s0) || !isFloatExtended(s1))
        fail("the operands of an x87 compare are not both 80 bit floats");
    if ((condition == SemanticOperation::COND_ALWAYS) ||
        (condition == SemanticOperation::COND_NEVER))
    {
        cString current("mov ");
        current += getMemory(destination, 8);
        current += cString((condition == SemanticOperation::COND_ALWAYS) ?
                           ", 1" : ", 0");
        line(current);
        return;
    }
    // Quiet or signaling: the behavior of the instruction, else the
    // condition's (SemanticInterpreter, OP_COMPARE)
    bool isSignaling = (condition != SemanticOperation::COND_FLOAT_ORDERED) &&
        (condition != SemanticOperation::COND_FLOAT_UNORDERED) &&
        (condition != SemanticOperation::COND_FLOAT_EQUAL) &&
        (condition != SemanticOperation::COND_FLOAT_NOT_EQUAL) &&
        (condition != SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL);
    if (instruction.getBehavior() == SemanticOperation::BEHAVIOR_COMPARE_QUIET)
        isSignaling = false;
    else if (instruction.getBehavior() == SemanticOperation::BEHAVIOR_COMPARE_SIGNALING)
        isSignaling = true;
    else if (instruction.getBehavior() != SemanticOperation::BEHAVIOR_DEFAULT)
        fail("this behavior of the x87 compare is not implemented");

    // The condition of the flags of ucomisd(a, b) and the swap of the "less"
    // forms; the boolean in dl (cl is the scratch of the conditions)
    bool swapped = false;
    const char* set = NULL;
    const char* combine = NULL;
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
        set = "setnp dl"; break;
    case SemanticOperation::COND_FLOAT_UNORDERED:
        set = "setp dl"; break;
    case SemanticOperation::COND_FLOAT_EQUAL:
        set = "sete dl"; combine = "setnp cl"; break;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
        set = "setne dl"; combine = "setp cl"; break;
    case SemanticOperation::COND_FLOAT_LESS:
        swapped = true; set = "seta dl"; break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
        swapped = true; set = "setae dl"; break;
    case SemanticOperation::COND_FLOAT_GREATER:
        set = "seta dl"; break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
        set = "setae dl"; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        set = "sete dl"; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        set = "setb dl"; break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        set = "setbe dl"; break;
    default:
        fail("this condition is not an x87 compare");
        return;
    }
    // The flags of the quiet forms are those of ucomisd; the signaling ones
    // (fcomip) raise invalid on any NaN, and set the same flags
    const bool raises = (instruction.getAttributes() &
                         SemanticInstruction::ATTRIBUTE_FLOAT_EXCEPTIONS) != 0;
    lineX87Begin(SemanticOperation::ROUND_DYNAMIC);
    // st0 = first, st1 = second of the compare
    lineX87Memory("fld", swapped ? s0 : s1, 80);
    lineX87Memory("fld", swapped ? s1 : s0, 80);
    line(isSignaling ? "fcomip st0, st1" : "fucomip st0, st1");
    line("fstp st0");
    // The flags are read now: nothing before has changed them since the
    // compare (fstp doesn't touch EFLAGS)
    line(set);
    if (combine != NULL)
    {
        // equal: ZF and not PF; not equal: not ZF or PF
        line(combine);
        line((condition == SemanticOperation::COND_FLOAT_EQUAL) ?
             "and dl, cl" : "or dl, cl");
    }
    lineX87End(raises, x87StatusMask(instruction));
    storeBits(destination, SCRATCH_D, 8);
}

// OP_FLOAT_CLASSIFY of an f80: the RISC-V fclass bit of the value, on the
// bits of the slot (SemanticFloat::classify for the x87 format). An unnormal
// and an invalid NaN are class 0 (CLS_INVALID); a pseudo-denormal is a
// denormal; a NaN is quiet when bit 62 of the significand is set
void amd64lowering::BlockLowering::lowerExtendedClassify(const SemanticInstruction& instruction)
{
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source = instruction.getSource(0);
    checkSlot80(source);
    const cString special = x87Label("special");
    const cString invalid = x87Label("invalid");
    const cString infinity = x87Label("inf");
    const cString quiet = x87Label("quiet");
    const cString zero = x87Label("zero");
    const cString zeroValue = x87Label("zeroval");
    const cString denormal = x87Label("denormal");
    const cString normal = x87Label("normal");
    const cString storeLabel = x87Label("store");
    char text[120];
    // ecx = the sign (0 or 1), eax = the exponent field, rdx = the significand
    snprintf(text, sizeof(text), "movzx eax, word [%s+0x%x]",
             m_state.getASCIIstring().getBuffer(),
             (unsigned)(getSlotOffset(source) + 8));
    line(text);
    line("mov ecx, eax");
    line("shr ecx, 15");
    line("and eax, 0x7FFF");
    loadPiece(SCRATCH_D, source, 0, 64);
    line("cmp eax, 0x7FFF");
    line(cString("je ") + special);
    line("test eax, eax");
    line(cString("je ") + zero);
    // A normal (the integer bit set) or an unnormal (invalid)
    line("test rdx, rdx");
    line(cString("js ") + normal);
    line("xor eax, eax");
    line(cString("jmp ") + storeLabel);
    defineLocalLabel(normal);
    line("mov eax, 64");
    line("imul ecx, ecx, 5");
    line("shr eax, cl");
    line(cString("jmp ") + storeLabel);
    // The exponent is all ones: infinity, a NaN, or an invalid encoding
    defineLocalLabel(special);
    line("test rdx, rdx");
    line(cString("jns ") + invalid);
    line("mov rax, rdx");
    line("shl rax, 1");
    line(cString("jz ") + infinity);
    line("bt rdx, 62");
    line(cString("jc ") + quiet);
    line("mov eax, 256");
    line(cString("jmp ") + storeLabel);
    defineLocalLabel(quiet);
    line("mov eax, 512");
    line(cString("jmp ") + storeLabel);
    defineLocalLabel(infinity);
    line("mov eax, 128");
    line("imul ecx, ecx, 7");
    line("shr eax, cl");
    line(cString("jmp ") + storeLabel);
    defineLocalLabel(invalid);
    line("xor eax, eax");
    line(cString("jmp ") + storeLabel);
    // The exponent is zero: a zero, a denormal, or a pseudo-denormal (the
    // integer bit set, which is a denormal too)
    defineLocalLabel(zero);
    line("test rdx, rdx");
    line(cString("js ") + denormal);
    line(cString("je ") + zeroValue);
    defineLocalLabel(denormal);
    line("mov eax, 32");
    line("imul ecx, ecx, 3");
    line("shr eax, cl");
    line(cString("jmp ") + storeLabel);
    defineLocalLabel(zeroValue);
    line("mov eax, 16");
    line("imul ecx, ecx, 1");
    line("shr eax, cl");
    defineLocalLabel(storeLabel);
    store(destination, SCRATCH_A);
}

// NEGATE and ABSOLUTE of a 32 or 64 bit x87 operand: the sign bit of the
// value's bits (btc or btr of bit 31 or 63). No exception, no host x87
void amd64lowering::BlockLowering::lowerX87Sign(const SemanticInstruction& instruction)
{
    const SemanticOperand& destination = instruction.getDestination();
    const SemanticOperand& source = instruction.getSource(0);
    const uint bits = getWideBits(destination.getType());
    if ((bits != 32) && (bits != 64))
        fail("the sign of an x87 operand of this width is not implemented");
    if ((getWideBits(source.getType()) != bits) || isConstant(source))
        fail("the sign operand of an x87 operation is not a slot of its width");
    loadPiece(SCRATCH_C, source, 0, bits);
    const char* bit = (bits == 32) ? "31" : "63";
    const char* reg = (bits == 32) ? "ecx" : "rcx";
    cString text((instruction.getOperation() == SemanticOperation::OP_FLOAT_NEGATE) ?
                 "btc " : "btr ");
    text += cString(reg);
    text += cString(", ");
    text += cString(bit);
    line(text);
    storePiece(destination, 0, SCRATCH_C, bits);
}
