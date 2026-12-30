/*
 * TestSemanticLegalizerWiden.cpp
 *
 * Tests of the widening rule of the SemanticLegalizer (the odd integer widths:
 * 2 to 63 bits, but 8, 16 and 32) against the SemanticInterpreter, which is the
 * reference of the odd widths (it computes them natively).
 *
 *   Part 1  Operation level. For each row of the rule table and each width N in
 *           {3, 5, 9, 17, 24, 33, 48, 63}, a one-instruction block with
 *           immediate operands of N bits writes its result, zero extended, into
 *           a scratch register. widenNarrowValues() rewrites a copy, and both
 *           blocks run in the interpreter: the register must be equal. 300
 *           operand pairs per (row, N), from the edge values of the width and
 *           the counts {0, 1, N-1, N, N+1, 31, 63} reduced to N bits, and
 *           random values. The widened copy must have no odd integer type.
 *   Part 2  Lifted rows. The IA-32 rows with rcl, rcr, shld and shrd on odd
 *           widths are lifted, and legalize() (all rules, the AMD64 target)
 *           rewrites them. The lifted and the legalized blocks run from 8
 *           states (the count low byte from {0, 1, 2, 7, 8, 9, 15, 16, 17, 31});
 *           the exits and the registers must be equal, and the legalized block
 *           must have no odd type. The hand-checked values of the SDM rows
 *           are checked on the legalized run.
 *   Part 3  The refusals: an odd width operation outside the table (DIVIDE)
 *           and an odd width register throw, and leave the block unchanged.
 *   Part 4  A block without odd values is unchanged (its temporaries too).
 *   Part 5  A source register of an odd width (7 bits) in a concatenation: its
 *           low bits are read, as the interpreter reads them, and the widened
 *           block gives the same bits (checked by hand as well).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/Semantics.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"

using namespace ia32dis;

namespace {

// The 128 bit register which receives the result of the one-instruction blocks
// (a 64 bit write, zero extended, so every result bit is observable)
const uint kWidenScratch = IA32_REG_XMM0;

// The 7 flags of the architecture, in the order of kEflagsBits
const uint32 kWidenFlags[7] = {
    SemanticFlags::FLAG_CARRY, SemanticFlags::FLAG_PARITY,
    SemanticFlags::FLAG_ADJUST, SemanticFlags::FLAG_ZERO,
    SemanticFlags::FLAG_SIGN, SemanticFlags::FLAG_DIRECTION,
    SemanticFlags::FLAG_OVERFLOW
};
const uint32 kWidenEflagsBits[7] = { 0x001, 0x004, 0x010, 0x040, 0x080, 0x400, 0x800 };

// The guest registers of the lifted rows: eax, ecx, edx, ebx, esp, ebp, esi, edi
const uint kWidenLifted[8] = {
    IA32_REG_EAX, IA32_REG_ECX, IA32_REG_EDX, IA32_REG_EBX,
    IA32_REG_ESP, IA32_REG_EBP, IA32_REG_ESI, IA32_REG_EDI
};

// No memory: the rows of the tests do not access it
class WidenNoMemory : public SemanticMemory {
public:
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        return false;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        return false;
    }
};

// A deterministic generator (xorshift64)
class WidenRandom {
public:
    WidenRandom(uint64 seed) : m_state(seed ? seed : 1)
    {
    }

    uint64 next()
    {
        m_state ^= m_state << 13;
        m_state ^= m_state >> 7;
        m_state ^= m_state << 17;
        return m_state;
    }

private:
    uint64 m_state;
};

// The mask of the low 'bits' bits
uint64 widenMask(uint bits)
{
    return (bits >= 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
}

// Return true for an integer of an odd width (the rule's domain)
bool isWidenOdd(const SemanticType& type)
{
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable())
        return false;
    const uint bits = type.getTotalBits();
    return (bits >= 2) && (bits <= 63) && (bits != 8) && (bits != 16) &&
           (bits != 32);
}

// Return true if an instruction of the block has an odd width type (the type
// of the operation or of an operand)
bool hasOddWidth(const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if (isWidenOdd((*i).getType()) ||
            isWidenOdd((*i).getDestination().getType()))
            return true;
        for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
        {
            if (isWidenOdd((*i).getSource(s).getType()))
                return true;
        }
    }
    return false;
}

// The rows of Part 1. The shapes build the operands of the operation; the
// result is the destination of the instruction, zero extended to 64 bits
enum WidenShape {
    // dst (N bits) = operation(s0, s1) with N bit operands (s1 is absent for
    // the unary operations)
    SHAPE_OPERATION,
    // dst (1 bit) = s0 <condition> s1 on N bit operands
    SHAPE_COMPARE,
    // dst (N bits) = s0 (1 bit) ? s1 : s2
    SHAPE_SELECT,
    // dst (N bits) = zero or sign extension of a 1 or 8 bit immediate
    SHAPE_EXTEND_TO_ODD,
    // dst (N bits) = truncation of a 64 bit immediate
    SHAPE_TRUNCATE_TO_ODD,
    // dst (8 or 1 bits) = truncation of an N bit immediate
    SHAPE_TRUNCATE_FROM_ODD,
    // dst (N bits) = extract of a 64 bit immediate at an offset
    SHAPE_EXTRACT_TO_ODD,
    // dst (1 bit) = extract of an N bit immediate at an offset
    SHAPE_EXTRACT_FROM_ODD,
    // dst (N bits) = s1:s0 with a 1 bit s0 and an N-1 bit s1
    SHAPE_CONCAT_TO_ODD,
    // dst (64 bits) = s1:s0 with an N bit s0 and a 64-N bit s1
    SHAPE_CONCAT_FROM_ODD,
    // dst (64 bits) = zero or sign extension of an N bit immediate
    SHAPE_ZERO_EXTEND_FROM_ODD,
    SHAPE_SIGN_EXTEND_FROM_ODD
};

struct WidenRow {
    SemanticOperation::Operation m_operation;
    // The condition of a compare
    SemanticOperation::Condition m_condition;
    // The number of source operands of SHAPE_OPERATION (1 or 2)
    uint m_arity;
    WidenShape m_shape;
};

static const WidenRow gWidenRows[] = {
    { SemanticOperation::OP_MOVE, SemanticOperation::COND_NONE, 1, SHAPE_OPERATION },
    { SemanticOperation::OP_NOT, SemanticOperation::COND_NONE, 1, SHAPE_OPERATION },
    { SemanticOperation::OP_NEGATE, SemanticOperation::COND_NONE, 1, SHAPE_OPERATION },
    { SemanticOperation::OP_AND, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_OR, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_XOR, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_ADD, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_SUBTRACT, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_MULTIPLY, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_SHIFT_LEFT, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_ROTATE_LEFT, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_ROTATE_RIGHT, SemanticOperation::COND_NONE, 2, SHAPE_OPERATION },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_NOT_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_UNSIGNED_LESS, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_UNSIGNED_LESS_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_UNSIGNED_GREATER, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_UNSIGNED_GREATER_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_SIGNED_LESS, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_SIGNED_LESS_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_SIGNED_GREATER, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_COMPARE, SemanticOperation::COND_SIGNED_GREATER_EQUAL, 2, SHAPE_COMPARE },
    { SemanticOperation::OP_SELECT, SemanticOperation::COND_NONE, 3, SHAPE_SELECT },
    { SemanticOperation::OP_ZERO_EXTEND, SemanticOperation::COND_NONE, 1, SHAPE_EXTEND_TO_ODD },
    { SemanticOperation::OP_SIGN_EXTEND, SemanticOperation::COND_NONE, 1, SHAPE_EXTEND_TO_ODD },
    { SemanticOperation::OP_TRUNCATE, SemanticOperation::COND_NONE, 1, SHAPE_TRUNCATE_TO_ODD },
    { SemanticOperation::OP_TRUNCATE, SemanticOperation::COND_NONE, 1, SHAPE_TRUNCATE_FROM_ODD },
    { SemanticOperation::OP_EXTRACT, SemanticOperation::COND_NONE, 1, SHAPE_EXTRACT_TO_ODD },
    { SemanticOperation::OP_EXTRACT, SemanticOperation::COND_NONE, 1, SHAPE_EXTRACT_FROM_ODD },
    { SemanticOperation::OP_CONCAT, SemanticOperation::COND_NONE, 2, SHAPE_CONCAT_TO_ODD },
    { SemanticOperation::OP_CONCAT, SemanticOperation::COND_NONE, 2, SHAPE_CONCAT_FROM_ODD },
    { SemanticOperation::OP_ZERO_EXTEND, SemanticOperation::COND_NONE, 1, SHAPE_ZERO_EXTEND_FROM_ODD },
    { SemanticOperation::OP_SIGN_EXTEND, SemanticOperation::COND_NONE, 1, SHAPE_SIGN_EXTEND_FROM_ODD },
};

// The widths of Part 1: below 8, between the carriers, and the ones above 32
static const uint gWidenWidths[] = { 3, 5, 9, 17, 24, 33, 48, 63 };

// The operands of one run: a and b are the values of the operand, c the
// third one (a 64 bit value of the immediates which are not of N bits)
struct WidenOperands {
    uint64 m_a;
    uint64 m_b;
    uint64 m_c;
};

// Build the one-instruction block of a row: the operands are immediates, the
// destination is a temporary, and its zero extension goes to the scratch
// register. The destination width is 'resultBits'
void buildWidenRow(SemanticBlock& block, const WidenRow& row, uint bits,
                   const WidenOperands& o)
{
    const uint64 m = widenMask(bits);
    const SemanticType odd = SemanticType::integer(bits);
    const SemanticType one = SemanticType::integer(1);
    const SemanticType wide = SemanticType::integer(64);
    // The operands of the shape, and the width of the result
    SemanticOperand s0 = SemanticOperand::immediate((int64)(o.m_a & m), odd);
    SemanticOperand s1 = SemanticOperand::immediate((int64)(o.m_b & m), odd);
    SemanticOperand s2 = SemanticOperand::immediate((int64)(o.m_c & m), odd);
    SemanticType resultType = odd;
    SemanticOperand result;
    const uint extendBits = (bits > 8) ? 8 : 1;
    switch (row.m_shape)
    {
    case SHAPE_OPERATION:
    {
        SemanticOperand r = block.newTemporary(odd);
        if (row.m_arity == 1)
            block.append(SemanticInstruction(row.m_operation, odd, r, s0));
        else
            block.append(SemanticInstruction(row.m_operation, odd, r, s0, s1));
        result = r;
        break;
    }
    case SHAPE_COMPARE:
    {
        SemanticOperand r = block.newTemporary(one);
        SemanticInstruction compare(SemanticOperation::OP_COMPARE, odd, r,
                                    s0, s1);
        compare.setCondition(row.m_condition);
        block.append(compare);
        result = r;
        resultType = one;
        break;
    }
    case SHAPE_SELECT:
    {
        SemanticOperand cond = SemanticOperand::immediate((int64)(o.m_b & 1),
                                                          one);
        SemanticOperand r = block.newTemporary(odd);
        block.append(SemanticInstruction(SemanticOperation::OP_SELECT, odd, r,
                                         cond, s1, s2));
        result = r;
        break;
    }
    case SHAPE_EXTEND_TO_ODD:
    {
        SemanticOperand source = SemanticOperand::immediate(
                (int64)(o.m_a & widenMask(extendBits)),
                SemanticType::integer(extendBits));
        SemanticOperand r = block.newTemporary(odd);
        block.append(SemanticInstruction(row.m_operation, odd, r, source));
        result = r;
        break;
    }
    case SHAPE_TRUNCATE_TO_ODD:
    {
        SemanticOperand source = SemanticOperand::immediate((int64)o.m_c, wide);
        SemanticOperand r = block.newTemporary(odd);
        block.append(SemanticInstruction(row.m_operation, odd, r, source));
        result = r;
        break;
    }
    case SHAPE_TRUNCATE_FROM_ODD:
    {
        const SemanticType narrow = SemanticType::integer(extendBits);
        SemanticOperand r = block.newTemporary(narrow);
        block.append(SemanticInstruction(row.m_operation, narrow, r, s0));
        result = r;
        resultType = narrow;
        break;
    }
    case SHAPE_EXTRACT_TO_ODD:
    {
        SemanticOperand source = SemanticOperand::immediate((int64)o.m_c, wide);
        SemanticOperand offset = SemanticOperand::immediate(
                (int64)(o.m_b % (64 - bits + 1)), SemanticType::integer(32));
        SemanticOperand r = block.newTemporary(odd);
        block.append(SemanticInstruction(row.m_operation, odd, r, source,
                                         offset));
        result = r;
        break;
    }
    case SHAPE_EXTRACT_FROM_ODD:
    {
        SemanticOperand offset = SemanticOperand::immediate(
                (int64)(o.m_b % bits), SemanticType::integer(32));
        SemanticOperand r = block.newTemporary(one);
        block.append(SemanticInstruction(row.m_operation, one, r, s0, offset));
        result = r;
        resultType = one;
        break;
    }
    case SHAPE_CONCAT_TO_ODD:
    {
        // The low part is one bit, the high part the rest
        SemanticOperand low = SemanticOperand::immediate((int64)(o.m_a & 1),
                                                         one);
        SemanticOperand high = SemanticOperand::immediate(
                (int64)(o.m_b & widenMask(bits - 1)),
                SemanticType::integer(bits - 1));
        SemanticOperand r = block.newTemporary(odd);
        block.append(SemanticInstruction(row.m_operation, odd, r, low, high));
        result = r;
        break;
    }
    case SHAPE_CONCAT_FROM_ODD:
    {
        SemanticOperand high = SemanticOperand::immediate(
                (int64)(o.m_c & widenMask(64 - bits)),
                SemanticType::integer(64 - bits));
        SemanticOperand r = block.newTemporary(wide);
        block.append(SemanticInstruction(row.m_operation, wide, r, s0, high));
        result = r;
        resultType = wide;
        break;
    }
    case SHAPE_ZERO_EXTEND_FROM_ODD:
    case SHAPE_SIGN_EXTEND_FROM_ODD:
    {
        SemanticOperand r = block.newTemporary(wide);
        block.append(SemanticInstruction(row.m_operation, wide, r, s0));
        result = r;
        resultType = wide;
        break;
    }
    }
    // The result, zero extended into the scratch register (a 64 bit value of
    // the same type is written as it is)
    SemanticOperand scratch = SemanticOperand::registerOperand(kWidenScratch,
                                                               wide);
    if (resultType.getTotalBits() == 64)
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, wide,
                                         scratch, result));
    else
        block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                                         wide, scratch, result));
}

// The edge values of the width: 0, 1, the middle, and the top
void widenEdges(uint bits, uint64* edges)
{
    const uint64 m = widenMask(bits);
    edges[0] = 0;
    edges[1] = 1;
    edges[2] = m / 2;
    edges[3] = m / 2 + 1;
    edges[4] = m - 1;
    edges[5] = m;
}

// The counts of the width: 0, 1, N-1, N, N+1, 31, 63 reduced to N bits
void widenCounts(uint bits, uint64* counts)
{
    const uint64 values[7] = { 0, 1, bits - 1, bits, bits + 1, 31, 63 };
    for (uint i = 0; i < 7; i++)
        counts[i] = values[i] & widenMask(bits);
}

// Run a block from an empty state and return its scratch register
bool runScratch(const ArchitectureDescriptionPtr& architecture,
                SemanticBlock& block, SemanticValue& value)
{
    WidenNoMemory memory;
    SemanticInterpreter interpreter(architecture, memory);
    const SemanticInterpreter::ExitReason reason = interpreter.run(block);
    if (reason != SemanticInterpreter::EXIT_FALL_THROUGH)
        return false;
    value = interpreter.getRegister(kWidenScratch);
    return true;
}

// Run a block from a state where 'registerId' holds 'input', and return the
// scratch register
bool runRegisterScratch(const ArchitectureDescriptionPtr& architecture,
                        SemanticBlock& block, uint registerId, uint32 input,
                        SemanticValue& value)
{
    WidenNoMemory memory;
    SemanticInterpreter interpreter(architecture, memory);
    interpreter.setRegister(registerId, SemanticValue(input));
    const SemanticInterpreter::ExitReason reason = interpreter.run(block);
    if (reason != SemanticInterpreter::EXIT_FALL_THROUGH)
        return false;
    value = interpreter.getRegister(kWidenScratch);
    return true;
}

class TestObjectTestSemanticLegalizerWiden : public cTestObject {
public:
    TestObjectTestSemanticLegalizerWiden() : m_failures(0)
    {
    }

    // Report a mismatch of a case and count it
    void fail(const char* text, const char* message)
    {
        fprintf(stderr, "TestSemanticLegalizerWiden: %s [%s]: %s\n", text,
                __FILE__, message);
        m_failures++;
    }

    // Part 1: the rows of the table at every width, widened against the
    // interpreter of the unwidened block
    void testOperations()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        SemanticLegalizer legalizer(architecture, architecture);
        const uint rows = sizeof(gWidenRows) / sizeof(gWidenRows[0]);
        const uint widths = sizeof(gWidenWidths) / sizeof(gWidenWidths[0]);
        uint cases = 0;
        for (uint r = 0; r < rows; r++)
        {
            for (uint w = 0; w < widths; w++)
            {
                const uint bits = gWidenWidths[w];
                uint64 edges[6];
                uint64 counts[7];
                widenEdges(bits, edges);
                widenCounts(bits, counts);
                WidenRandom random(0x1234 + r * 131 + bits);
                for (uint t = 0; t < 300; t++)
                {
                    WidenOperands o;
                    o.m_a = (t % 2) ? edges[(t / 2) % 6] : random.next();
                    o.m_b = (t % 3) ? counts[(t / 3) % 7] : random.next();
                    o.m_c = random.next();
                    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
                    buildWidenRow(block, gWidenRows[r], bits, o);
                    SemanticBlock widened(block);
                    legalizer.widenNarrowValues(widened);
                    char text[96];
                    snprintf(text, sizeof(text), "row %u width %u case %u",
                             (unsigned)r, (unsigned)bits, (unsigned)t);
                    if (hasOddWidth(widened))
                    {
                        fail(text, "an odd width is left after the rule");
                        continue;
                    }
                    SemanticValue expected;
                    SemanticValue actual;
                    if (!runScratch(architecture, block, expected) ||
                        !runScratch(architecture, widened, actual))
                    {
                        fail(text, "a run did not fall through");
                        continue;
                    }
                    if (expected != actual)
                        fail(text, "the widened result differs from the interpreter");
                    cases++;
                }
            }
        }
        char summary[128];
        snprintf(summary, sizeof(summary),
                 "widen operations: %u cases, %u mismatches", (unsigned)cases,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Set the guest registers and flags of a lifted run
    static void applyState(SemanticInterpreter& interpreter,
                           const ArchitectureDescriptionPtr& architecture,
                           const uint32* registers, uint32 eflags)
    {
        for (uint i = 0; i < 8; i++)
            interpreter.setRegister(kWidenLifted[i], SemanticValue(registers[i]));
        for (uint i = 0; i < 7; i++)
        {
            uint registerId;
            if (architecture->getFlagRegister(kWidenFlags[i], registerId))
                interpreter.setRegister(registerId, SemanticValue(
                                        (eflags & kWidenEflagsBits[i]) ? 1 : 0));
        }
    }

    // Lift one IA-32 instruction at 'address' into 'block'
    static bool liftOne(IA32SemanticLifter& lifter, const uint8* bytes,
                        uint size, uint64 address, SemanticBlock& block)
    {
        cBuffer buffer(bytes, size);
        cMemoryStream stream(buffer);
        StreamDisassemblerPtr disassembler =
            StreamDisassemblerFactory::disassemble(
                    OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                    BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                    ProcessorAddress(ProcessorAddress::PROCESSOR_32, address));
        OpcodePtr opcode = disassembler->next();
        if ((opcode.getPointer() == NULL) ||
            (opcode->getOpcodeSize() != size))
            return false;
        return lifter.lift(opcode, block);
    }

    // Part 2: the lifted rows, legalized by all the rules, against the lifted
    // block, from 8 states; and the hand-checked values
    void testLiftedRows()
    {
        const uint failuresBefore = m_failures;
        // The rows: the bytes of one instruction at 0x401000
        struct Row {
            const char* m_name;
            uint8 m_bytes[8];
            uint m_size;
        };
        static const Row rows[] = {
            { "rcl eax,1", { 0xd1, 0xd0 }, 2 },
            { "rcl eax,cl", { 0xd3, 0xd0 }, 2 },
            { "rcr eax,cl", { 0xd3, 0xd8 }, 2 },
            { "rcl al,1", { 0xd0, 0xd0 }, 2 },
            { "rcr al,cl", { 0xd2, 0xd8 }, 2 },
            { "rcl ax,cl", { 0x66, 0xd3, 0xd0 }, 3 },
            { "shld ax,bx,cl", { 0x66, 0x0f, 0xa5, 0xd8 }, 4 },
            { "shrd ax,bx,3", { 0x66, 0x0f, 0xac, 0xd8, 0x03 }, 5 },
            { "shrd ax,bx,cl", { 0x66, 0x0f, 0xad, 0xd8 }, 4 },
        };
        const uint counts[10] = { 0, 1, 2, 7, 8, 9, 15, 16, 17, 31 };
        const uint rowCount = sizeof(rows) / sizeof(rows[0]);
        ArchitectureDescriptionPtr target(
            ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64));
        WidenNoMemory memory;
        WidenRandom random(0x51ab);
        uint cases = 0;
        for (uint r = 0; r < rowCount; r++)
        {
            IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                      IA32SemanticLifter::SEGMENTS_FLAT);
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftOne(lifter, rows[r].m_bytes, rows[r].m_size, 0x401000,
                         lifted))
            {
                fail(rows[r].m_name, "the row does not lift");
                continue;
            }
            lifted.setFallThroughAddress(ProcessorAddress(
                    ProcessorAddress::PROCESSOR_32, 0x401000 + rows[r].m_size));
            ArchitectureDescriptionPtr guest = lifter.getArchitecture();
            SemanticBlock legalized(lifted);
            SemanticLegalizer legalizer(guest, target);
            try
            {
                legalizer.legalize(legalized);
            } catch (cException&)
            {
                fail(rows[r].m_name, "the row does not legalize");
                continue;
            }
            if (hasOddWidth(legalized))
                fail(rows[r].m_name, "an odd width is left after legalize()");
            for (uint s = 0; s < 8; s++)
            {
                uint32 registers[8];
                for (uint i = 0; i < 8; i++)
                    registers[i] = (uint32)random.next();
                registers[1] = (registers[1] & ~0xffu) | counts[s];
                const uint32 eflags = 0x202 | (uint32)(random.next() & 0x8d5);
                SemanticInterpreter interpreter(guest, memory);
                SemanticInterpreter copy(guest, memory);
                applyState(interpreter, guest, registers, eflags);
                applyState(copy, guest, registers, eflags);
                const SemanticInterpreter::ExitReason reason =
                                                    interpreter.run(lifted);
                const SemanticInterpreter::ExitReason copyReason =
                                                    copy.run(legalized);
                if (reason != copyReason)
                    fail(rows[r].m_name, "the exit of the legalized block differs");
                for (uint id = 0; id < guest->getRegistersCount(); id++)
                {
                    if (interpreter.getRegister(id) != copy.getRegister(id))
                    {
                        fail(rows[r].m_name, "a register of the legalized block differs");
                        break;
                    }
                }
                cases++;
            }
        }

        // The hand-checked rows of the SDM (run on the legalized block)
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        ArchitectureDescriptionPtr guest = lifter.getArchitecture();
        // rcl eax,1 with eax = 0x80000000 and CF = 0: eax = 0, CF = 1, OF = 1
        {
            const uint8 bytes[2] = { 0xd1, 0xd0 };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (liftOne(lifter, bytes, 2, 0x401000, block))
            {
                SemanticLegalizer legalizer(guest, target);
                legalizer.legalize(block);
                uint32 registers[8] = { 0x80000000u, 0, 0, 0, 0, 0, 0, 0 };
                SemanticInterpreter interpreter(guest, memory);
                applyState(interpreter, guest, registers, 0x202);
                interpreter.run(block);
                const uint32 eax = (uint32)interpreter.getRegister(IA32_REG_EAX).getWord(0);
                const uint32 carry = (uint32)interpreter.getRegister(
                        kWidenFlagId(guest, SemanticFlags::FLAG_CARRY)).getWord(0);
                const uint32 overflow = (uint32)interpreter.getRegister(
                        kWidenFlagId(guest, SemanticFlags::FLAG_OVERFLOW)).getWord(0);
                if ((eax != 0) || (carry != 1) || (overflow != 1))
                    fail("rcl eax,1", "the SDM row differs (eax=0 CF=1 OF=1)");
            } else
                fail("rcl eax,1", "the SDM row does not lift");
        }
        // rcr al,cl with al = 1, CF = 1 and cl = 9: al = 1, CF = 1 (a 9 bit
        // rotation by 9 is the identity)
        {
            const uint8 bytes[2] = { 0xd2, 0xd8 };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (liftOne(lifter, bytes, 2, 0x401000, block))
            {
                SemanticLegalizer legalizer(guest, target);
                legalizer.legalize(block);
                uint32 registers[8] = { 0x01, 0x09, 0, 0, 0, 0, 0, 0 };
                SemanticInterpreter interpreter(guest, memory);
                applyState(interpreter, guest, registers, 0x203);
                interpreter.run(block);
                const uint32 al = (uint32)interpreter.getRegister(IA32_REG_EAX).getWord(0) & 0xff;
                const uint32 carry = (uint32)interpreter.getRegister(
                        kWidenFlagId(guest, SemanticFlags::FLAG_CARRY)).getWord(0);
                if ((al != 0x01) || (carry != 1))
                    fail("rcr al,cl", "the SDM row differs (al=1 CF=1)");
            } else
                fail("rcr al,cl", "the SDM row does not lift");
        }
        // shld ax,bx,cl with ax = 0x1234, bx = 0xABCD and cl = 20: the 48 bit
        // value ax:bx:ax shifted left by 20 has bits 47..32 = 0xBCD1
        {
            const uint8 bytes[4] = { 0x66, 0x0f, 0xa5, 0xd8 };
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (liftOne(lifter, bytes, 4, 0x401000, block))
            {
                SemanticLegalizer legalizer(guest, target);
                legalizer.legalize(block);
                uint32 registers[8] = { 0x1234, 20, 0, 0xabcd, 0, 0, 0, 0 };
                SemanticInterpreter interpreter(guest, memory);
                applyState(interpreter, guest, registers, 0x202);
                interpreter.run(block);
                const uint32 ax = (uint32)interpreter.getRegister(IA32_REG_EAX).getWord(0) & 0xffff;
                if (ax != 0xbcd1)
                    fail("shld ax,bx,cl", "the SDM row differs (ax=0xbcd1)");
            } else
                fail("shld ax,bx,cl", "the SDM row does not lift");
        }

        char summary[128];
        snprintf(summary, sizeof(summary),
                 "widen lifted rows: %u rows, %u states, %u mismatches",
                 (unsigned)rowCount, (unsigned)cases,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // The id of a flag register of the architecture
    static uint kWidenFlagId(const ArchitectureDescriptionPtr& architecture,
                             uint32 flag)
    {
        uint registerId = 0;
        architecture->getFlagRegister(flag, registerId);
        return registerId;
    }

    // Part 3: the refusals, the block is unchanged
    void testRefusals()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        SemanticLegalizer legalizer(architecture, architecture);
        // DIVIDE of 9 bits is not in the table
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const SemanticType odd = SemanticType::integer(9);
            SemanticOperand r = block.newTemporary(odd);
            block.append(SemanticInstruction(SemanticOperation::OP_DIVIDE_UNSIGNED,
                    odd, r, SemanticOperand::immediate(7, odd),
                    SemanticOperand::immediate(3, odd)));
            SemanticBlock before(block);
            bool isRefused = false;
            try
            {
                legalizer.widenNarrowValues(block);
            } catch (cException&)
            {
                isRefused = true;
            }
            TESTS_ASSERT(isRefused);
            TESTS_ASSERT(block.getInstructions().length() == 1);
            TESTS_ASSERT(block.getTemporariesCount() ==
                         before.getTemporariesCount());
            TESTS_ASSERT((*block.getInstructions().begin()).getOperation() ==
                         SemanticOperation::OP_DIVIDE_UNSIGNED);
        }
        // An odd width register is refused
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const SemanticType odd = SemanticType::integer(9);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE, odd,
                    SemanticOperand::registerOperand(IA32_REG_XMM0, odd),
                    SemanticOperand::immediate(5, odd)));
            bool isRefused = false;
            try
            {
                legalizer.widenNarrowValues(block);
            } catch (cException&)
            {
                isRefused = true;
            }
            TESTS_ASSERT(isRefused);
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 4: a block without odd values keeps its instructions and temporaries
    void testNoOddValues()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        SemanticLegalizer legalizer(architecture, architecture);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        const SemanticType word = SemanticType::integer(16);
        SemanticOperand t = block.newTemporary(word);
        block.append(SemanticInstruction(SemanticOperation::OP_ADD, word, t,
                SemanticOperand::immediate(1, word),
                SemanticOperand::immediate(2, word)));
        SemanticBlock before(block);
        legalizer.widenNarrowValues(block);
        TESTS_ASSERT(block.getInstructions().length() == 1);
        TESTS_ASSERT(block.getTemporariesCount() == 1);
        TESTS_ASSERT(block.getInstructions().length() ==
                     before.getInstructions().length());
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 5: a source register of an odd width is the low N bits of the
    // register (the interpreter reads it at the operand width), widened for a
    // concatenation of 8 bits. The unwidened block is the oracle; the
    // hand-computed value of each row is checked too
    void testRegisterSources()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        SemanticLegalizer legalizer(architecture, architecture);
        const SemanticType seven = SemanticType::integer(7);
        const SemanticType one = SemanticType::integer(1);
        const SemanticType byte = SemanticType::integer(8);
        const SemanticType wide = SemanticType::integer(64);
        const uint32 values[] = { 0, 0x7f, 0x80, 0x12345678, 0xffffff3a, 0x55 };
        for (uint v = 0; v < sizeof(values) / sizeof(values[0]); v++)
        {
            for (uint form = 0; form < 2; form++)
            {
                // form 0: the register is the low part, form 1 the high part
                const uint registerId = (form == 0) ? IA32_REG_EAX : IA32_REG_ECX;
                SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
                const SemanticOperand joined = block.newTemporary(byte);
                const SemanticOperand part = SemanticOperand::registerOperand(
                                                            registerId, seven);
                const SemanticOperand bit = SemanticOperand::immediate(1, one);
                if (form == 0)
                    block.append(SemanticInstruction(SemanticOperation::OP_CONCAT,
                            byte, joined, part, bit));
                else
                    block.append(SemanticInstruction(SemanticOperation::OP_CONCAT,
                            byte, joined, bit, part));
                block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND,
                        wide, SemanticOperand::registerOperand(kWidenScratch, wide),
                        joined));
                // The expected value, by hand: the low 7 bits of the register
                const uint32 low7 = values[v] & 0x7f;
                const uint32 expected = (form == 0) ? (low7 | 0x80) : ((low7 << 1) | 1);
                SemanticBlock widened(block);
                legalizer.widenNarrowValues(widened);
                // Both blocks run with the register holding the value
                SemanticValue original;
                SemanticValue rewritten;
                const bool ran = runRegisterScratch(architecture, block,
                                                    registerId, values[v], original) &&
                                 runRegisterScratch(architecture, widened,
                                                    registerId, values[v], rewritten);
                if (!ran)
                {
                    fail("register source", "the block does not fall through");
                    continue;
                }
                if (original.getWord(0) != expected)
                    fail("register source", "the unwidened block is not the low 7 bits");
                if (rewritten.getWord(0) != original.getWord(0))
                    fail("register source", "the widened block differs from the interpreter");
            }
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        testOperations();
        testLiftedRows();
        testRefusals();
        testNoOddValues();
        testRegisterSources();
        TESTS_ASSERT(m_failures == failuresBefore);
        cout << "SemanticLegalizer widening tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    uint m_failures;
};

// Instance test object
TestObjectTestSemanticLegalizerWiden g_globalTestSemanticLegalizerWiden;

} // namespace
