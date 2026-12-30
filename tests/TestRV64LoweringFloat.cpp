/*
 * TestRV64LoweringFloat.cpp
 *
 * Tests of the scalar float group of the RV64 lowering (RV64LoweringFloat.cpp):
 *
 *   - the coverage predicate over the operations and the types;
 *   - the exact words of the arithmetic (add, subtract, multiply, divide, square
 *     root, fused multiply-add) with each static rounding mode and DYN, the sign
 *     operations, for single and double precision;
 *   - the exact words of the compare, for every float condition and both widths,
 *     and the truth table of the words: an interpreter of the compare encodings
 *     (feq, flt, fle, and, or, xori, sb) runs each block for the four relations
 *     (less, equal, greater, unordered), and the boolean is checked against the
 *     IEEE definition of the condition written here, not against the code;
 *   - the exact words of the select (the bit select, branch free);
 *   - the NaN policy: a RISC-V guest gets the hardware operation alone, an ARM
 *     or IA-32 guest gets the selection after it, and every word decodes;
 *   - the refusals: round to nearest away and round to odd for the arithmetic,
 *     a condition which is not a float compare, a half precision float.
 *
 * The expected words are written as text and assembled by RiscvAssemblerStream,
 * which is the oracle. The temporaries of the blocks are at 0x300 + 16 * n and
 * the state is s11 (x27), the memory base s10 (x26), so the slot of temporary n
 * is at displacement 0x300 + 16 * n - 2048 from s11.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

namespace {

// The register map of the tests: the state s11 and the base s10, the guest
// registers at 0x100 + 8 * id and the temporaries at 0x300 + 16 * n
class FloatRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The RV64 base features of the tests (RV64GC, no Zba or Zbb)
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

// The word of one line of text, as RiscvAssemblerStream encodes it at 0x1000
uint32 assemble(const char* text)
{
    uint32 encoding = 0;
    uint size = 0;
    RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                              baseFeatures(), cString(text), 0x1000,
                                              false, encoding, size);
    TESTS_ASSERT(size == 4);
    return encoding;
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// True when the code is the words of the lines, in order
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines, uint count)
{
    if (result.m_code.getSize() != 4 * count)
        return false;
    for (uint i = 0; i < count; i++)
    {
        if (wordAt(result.m_code, i) != assemble(lines[i]))
            return false;
    }
    return true;
}

// Decode one word with the stream disassembler (RV64, base features): false
// when the word is an invalid instruction
bool decodes(uint32 word)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), false, baseFeatures());
    bool valid = true;
    XSTL_TRY
    {
        OpcodePtr opcode = disassembler.next();
        TESTS_ASSERT(opcode->getOpcodeSize() == 4);
    }
    XSTL_CATCH(DisassemblerInvalidOpcodeException&)
    {
        valid = false;
    }
    return valid;
}

// The lowering of one block: the float group (through lowerOperation, as the
// walk does), without the fall-through and the exits, which are the block
// group's
class FloatBlock : public RV64BlockLowering {
public:
    FloatBlock(const SemanticBlock& block, const SemanticRegisterMap& map,
               SemanticLoweredBlock& result) :
        RV64BlockLowering(block, map, result, baseFeatures(), false,
                          cString("dismount_module_base"))
    {
    }
    void operation(const SemanticInstruction& instruction)
    {
        lowerOperation(instruction);
    }
    void finish()
    {
        finishBlock();
    }
};

// Lower every instruction of the block in order and return the result
SemanticLoweredBlock lowerAll(const SemanticBlock& block)
{
    SemanticLoweredBlock result;
    const FloatRegisterMap map;
    FloatBlock lowering(block, map, result);
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
        lowering.operation(*i);
    lowering.finish();
    return result;
}

// A block of one guest instruction at 0x1000 with the instructions appended
SemanticBlock newBlock(OpcodeSubsystems::DisassemblerType guest)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The float type of the width (32 or 64)
SemanticType floatOf(uint bits)
{
    return SemanticType::floating((bits == 64) ? SemanticType::FLOAT_DOUBLE :
                                                 SemanticType::FLOAT_SINGLE);
}

// The displacement from s11 of the slot of temporary n
int slotOf(uint temporary)
{
    return (int)(0x300 + 16 * temporary) - 2048;
}

// The message of the exception of a lowering, or empty when it is not refused
cString refusalOf(const SemanticBlock& block)
{
    cString message;
    XSTL_TRY
    {
        lowerAll(block);
    }
    XSTL_CATCH(cException& e)
    {
        message = cString(e.getMessage());
    }
    return message;
}

// The relation of the two operands of a compare: a < b, a == b, a > b, or a NaN
enum Relation { REL_LESS, REL_EQUAL, REL_GREATER, REL_UNORDERED, REL_COUNT };

// The IEEE 754 truth of each float condition for a relation (the definitions
// of the conditions, written here as a table)
bool expectedCondition(SemanticOperation::Condition condition, Relation relation)
{
    const bool ordered = (relation != REL_UNORDERED);
    const bool less = (relation == REL_LESS);
    const bool equal = (relation == REL_EQUAL);
    const bool greater = (relation == REL_GREATER);
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:                 return ordered;
    case SemanticOperation::COND_FLOAT_UNORDERED:               return !ordered;
    case SemanticOperation::COND_FLOAT_EQUAL:                   return equal;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:               return !equal;
    case SemanticOperation::COND_FLOAT_LESS:                    return less;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:              return less || equal;
    case SemanticOperation::COND_FLOAT_GREATER:                 return greater;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:           return greater || equal;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:      return !ordered || equal;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:       return !ordered || less;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL: return !ordered || less || equal;
    default:                                                    return false;
    }
}

// The values of the operands of a relation: f0 is a, f1 is b (a NaN has no value)
struct FloatValue {
    bool m_isNaN;
    int m_value;
};

void operandsOf(Relation relation, FloatValue& a, FloatValue& b)
{
    a.m_isNaN = (relation == REL_UNORDERED);
    b.m_isNaN = false;
    a.m_value = (relation == REL_LESS) ? 1 : ((relation == REL_GREATER) ? 2 : 1);
    b.m_value = (relation == REL_GREATER) ? 1 : ((relation == REL_LESS) ? 2 : 1);
}

// Run the compare words of a block for a relation. The loads are not run (the
// operands are set from the relation); the byte the block stores is the result.
// Returns false for a word which is not one of the compare encodings
bool evaluateCompare(const cBuffer& code, Relation relation, uint64& stored)
{
    FloatValue f[2];
    operandsOf(relation, f[0], f[1]);
    uint64 x[32];
    for (uint i = 0; i < 32; i++)
        x[i] = 0;
    bool hasStore = false;
    for (uint i = 0; i < code.getSize() / 4; i++)
    {
        const uint32 w = wordAt(code, i);
        const uint opcode = w & 0x7F;
        const uint rd = (w >> 7) & 31;
        const uint funct3 = (w >> 12) & 7;
        const uint rs1 = (w >> 15) & 31;
        const uint rs2 = (w >> 20) & 31;
        const uint funct7 = w >> 25;
        switch (opcode)
        {
        case 0x07:  // FLW: the operands are set from the relation
            break;
        case 0x53:  // OP-FP: FEQ, FLT, FLE (single 0x50, double 0x51) to an integer register
            if (((funct7 != 0x50) && (funct7 != 0x51)) || (rs1 > 1) || (rs2 > 1))
                return false;
            {
                const bool nan = f[rs1].m_isNaN || f[rs2].m_isNaN;
                const int a = f[rs1].m_value;
                const int b = f[rs2].m_value;
                uint64 result = 0;
                if (!nan)
                {
                    if (funct3 == 2)
                        result = (a == b);
                    else if (funct3 == 1)
                        result = (a < b);
                    else if (funct3 == 0)
                        result = (a <= b);
                    else
                        return false;
                }
                if (rd != 0)
                    x[rd] = result;
            }
            break;
        case 0x13:  // OP-IMM: XORI with a 12 bit immediate
            if (funct3 != 4)
                return false;
            if (rd != 0)
                x[rd] = x[rs1] ^ (uint64)(int64)((int32)w >> 20);
            break;
        case 0x33:  // OP: AND, OR, XOR
            if (funct7 != 0)
                return false;
            if (funct3 == 7)
                x[rd] = x[rs1] & x[rs2];
            else if (funct3 == 6)
                x[rd] = x[rs1] | x[rs2];
            else if (funct3 == 4)
                x[rd] = x[rs1] ^ x[rs2];
            else
                return false;
            break;
        case 0x23:  // SB
            if (funct3 != 0)
                return false;
            stored = x[rs2] & 0xFF;
            hasStore = true;
            break;
        default:
            return false;
        }
    }
    return hasStore;
}

// True when a word writes frm (CSRRW, CSRRS or CSRRC of the CSR 0x002)
bool writesFrm(uint32 w)
{
    return ((w & 0x7F) == 0x73) && (((w >> 12) & 7) != 0) && ((w >> 20) == 0x002);
}

// The compare lines of a condition at one width (the boolean of the condition
// is in t0, t1 is scratch). Returns the count of lines
uint compareLines(SemanticOperation::Condition condition, bool isDouble,
                  char lines[8][64])
{
    const char s = isDouble ? 'd' : 's';
    uint n = 0;
    switch (condition)
    {
    case SemanticOperation::COND_FLOAT_ORDERED:
    case SemanticOperation::COND_FLOAT_UNORDERED:
        snprintf(lines[0], 64, "feq.%c t0, ft0, ft0", s);
        snprintf(lines[1], 64, "feq.%c t1, ft1, ft1", s);
        snprintf(lines[2], 64, "and t0, t0, t1");
        n = 3;
        break;
    case SemanticOperation::COND_FLOAT_EQUAL:
        snprintf(lines[0], 64, "feq.%c t0, ft0, ft1", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_NOT_EQUAL:
        snprintf(lines[0], 64, "feq.%c t0, ft0, ft1", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_LESS:
        snprintf(lines[0], 64, "flt.%c t0, ft0, ft1", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_LESS_EQUAL:
        snprintf(lines[0], 64, "fle.%c t0, ft0, ft1", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_GREATER:
        snprintf(lines[0], 64, "flt.%c t0, ft1, ft0", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_GREATER_EQUAL:
        snprintf(lines[0], 64, "fle.%c t0, ft1, ft0", s);
        n = 1;
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL:
        snprintf(lines[0], 64, "flt.%c t0, ft0, ft1", s);
        snprintf(lines[1], 64, "flt.%c t1, ft1, ft0", s);
        snprintf(lines[2], 64, "or t0, t0, t1");
        n = 3;
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS:
        snprintf(lines[0], 64, "feq.%c t0, ft0, ft1", s);
        snprintf(lines[1], 64, "flt.%c t1, ft1, ft0", s);
        snprintf(lines[2], 64, "or t0, t0, t1");
        n = 3;
        break;
    case SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL:
        snprintf(lines[0], 64, "flt.%c t0, ft1, ft0", s);
        n = 1;
        break;
    default:
        return 0;
    }
    // The negated conditions (unordered, not equal, and the unordered forms of the
    // relations written as negations of the ordered tests)
    if ((condition == SemanticOperation::COND_FLOAT_UNORDERED) ||
        (condition == SemanticOperation::COND_FLOAT_NOT_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS) ||
        (condition == SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL))
    {
        snprintf(lines[n], 64, "xori t0, t0, 1");
        n++;
    }
    return n;
}

class TestObjectTestRV64LoweringFloat : public cTestObject {
public:
    // The predicate of the group, over the operations and the types
    void testPredicate()
    {
        const SemanticType f32 = floatOf(32);
        const SemanticType f64 = floatOf(64);
        const SemanticOperation::Operation supported[] = {
            SemanticOperation::OP_FLOAT_ADD, SemanticOperation::OP_FLOAT_SUBTRACT,
            SemanticOperation::OP_FLOAT_MULTIPLY, SemanticOperation::OP_FLOAT_DIVIDE,
            SemanticOperation::OP_FLOAT_SQUARE_ROOT, SemanticOperation::OP_FLOAT_ABSOLUTE,
            SemanticOperation::OP_FLOAT_NEGATE, SemanticOperation::OP_FLOAT_MULTIPLY_ADD,
            SemanticOperation::OP_COMPARE, SemanticOperation::OP_SELECT };
        uint claimed = 0;
        for (uint i = 0; i < sizeof(supported) / sizeof(supported[0]); i++)
        {
            TESTS_ASSERT(rv64lowering::isSupportedFloat(supported[i], f32));
            TESTS_ASSERT(rv64lowering::isSupportedFloat(supported[i], f64));
            claimed += 2;
        }
        TESTS_ASSERT(claimed == 20);
        // Not claimed: an integer, a half precision float, a vector, an operation
        // of another group
        TESTS_ASSERT(!rv64lowering::isSupportedFloat(SemanticOperation::OP_FLOAT_ADD,
                                                     SemanticType::integer(64)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloat(SemanticOperation::OP_FLOAT_ADD,
            SemanticType::floating(SemanticType::FLOAT_HALF)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloat(SemanticOperation::OP_FLOAT_ADD,
            SemanticType::vector(f32, 4)));
        TESTS_ASSERT(!rv64lowering::isSupportedFloat(SemanticOperation::OP_ADD, f64));
        TESTS_ASSERT(!rv64lowering::isSupportedFloat(SemanticOperation::OP_FLOAT_ROUND, f64));
    }

    // The arithmetic: exact words for each static mode and DYN, both widths
    void testArithmeticWords()
    {
        struct Case {
            SemanticOperation::Operation m_operation;
            SemanticOperation::RoundingMode m_mode;
            const char* m_mnemonic;
            const char* m_rounding;
        };
        const Case cases[] = {
            { SemanticOperation::OP_FLOAT_ADD, SemanticOperation::ROUND_NEAREST_EVEN, "fadd", "rne" },
            { SemanticOperation::OP_FLOAT_SUBTRACT, SemanticOperation::ROUND_TOWARD_ZERO, "fsub", "rtz" },
            { SemanticOperation::OP_FLOAT_MULTIPLY, SemanticOperation::ROUND_TOWARD_NEGATIVE, "fmul", "rdn" },
            { SemanticOperation::OP_FLOAT_DIVIDE, SemanticOperation::ROUND_TOWARD_POSITIVE, "fdiv", "rup" },
            { SemanticOperation::OP_FLOAT_ADD, SemanticOperation::ROUND_DYNAMIC, "fadd", "dyn" }
        };
        uint checked = 0;
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const char w = (bits == 64) ? 'd' : 'w';
            const char s = (bits == 64) ? 'd' : 's';
            for (uint c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
            {
                SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                SemanticInstruction instruction(cases[c].m_operation, floatOf(bits),
                    SemanticOperand::temporary(2, floatOf(bits)),
                    SemanticOperand::temporary(0, floatOf(bits)),
                    SemanticOperand::temporary(1, floatOf(bits)));
                instruction.setRoundingMode(cases[c].m_mode);
                block.append(instruction);

                char l0[64], l1[64], l2[64], l3[64];
                snprintf(l0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
                snprintf(l1, 64, "fl%c ft1, %d(s11)", w, slotOf(1));
                snprintf(l2, 64, "%s.%c ft3, ft0, ft1, %s", cases[c].m_mnemonic, s, cases[c].m_rounding);
                snprintf(l3, 64, "fs%c ft3, %d(s11)", w, slotOf(2));
                const char* lines[] = { l0, l1, l2, l3 };
                const SemanticLoweredBlock result = lowerAll(block);
                TESTS_ASSERT(sameAsText(result, lines, 4));
                checked++;
            }

            // The square root (static, RTZ), the fused multiply-add (static, RDN)
            SemanticBlock sqrtBlock = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction root(SemanticOperation::OP_FLOAT_SQUARE_ROOT, floatOf(bits),
                SemanticOperand::temporary(2, floatOf(bits)),
                SemanticOperand::temporary(0, floatOf(bits)));
            root.setRoundingMode(SemanticOperation::ROUND_TOWARD_ZERO);
            sqrtBlock.append(root);
            char r0[64], r1[64], r2[64];
            snprintf(r0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
            snprintf(r1, 64, "fsqrt.%c ft3, ft0, rtz", s);
            snprintf(r2, 64, "fs%c ft3, %d(s11)", w, slotOf(2));
            const char* rootLines[] = { r0, r1, r2 };
            TESTS_ASSERT(sameAsText(lowerAll(sqrtBlock), rootLines, 3));
            checked++;

            SemanticBlock fusedBlock = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction fused(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, floatOf(bits),
                SemanticOperand::temporary(3, floatOf(bits)),
                SemanticOperand::temporary(0, floatOf(bits)),
                SemanticOperand::temporary(1, floatOf(bits)),
                SemanticOperand::temporary(2, floatOf(bits)));
            fused.setRoundingMode(SemanticOperation::ROUND_TOWARD_NEGATIVE);
            fusedBlock.append(fused);
            char f0[64], f1[64], f2[64], f3[64], f4[64];
            snprintf(f0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
            snprintf(f1, 64, "fl%c ft1, %d(s11)", w, slotOf(1));
            snprintf(f2, 64, "fl%c ft2, %d(s11)", w, slotOf(2));
            snprintf(f3, 64, "fmadd.%c ft3, ft0, ft1, ft2, rdn", s);
            snprintf(f4, 64, "fs%c ft3, %d(s11)", w, slotOf(3));
            const char* fusedLines[] = { f0, f1, f2, f3, f4 };
            TESTS_ASSERT(sameAsText(lowerAll(fusedBlock), fusedLines, 5));
            checked++;

            // The sign operations: fsgnjx (absolute) and fsgnjn (negate), exact
            const SemanticOperation::Operation signs[] = {
                SemanticOperation::OP_FLOAT_ABSOLUTE, SemanticOperation::OP_FLOAT_NEGATE };
            const char* signText[] = { "fsgnjx", "fsgnjn" };
            for (uint g = 0; g < 2; g++)
            {
                SemanticBlock signBlock = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                SemanticInstruction sign(signs[g], floatOf(bits),
                    SemanticOperand::temporary(2, floatOf(bits)),
                    SemanticOperand::temporary(0, floatOf(bits)));
                signBlock.append(sign);
                char g0[64], g1[64], g2[64];
                snprintf(g0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
                snprintf(g1, 64, "%s.%c ft3, ft0, ft0", signText[g], s);
                snprintf(g2, 64, "fs%c ft3, %d(s11)", w, slotOf(2));
                const char* signLines[] = { g0, g1, g2 };
                TESTS_ASSERT(sameAsText(lowerAll(signBlock), signLines, 3));
                checked++;
            }
        }
        TESTS_ASSERT(checked == 2 * 9);
    }

    // The compare: exact words of every condition, and the truth table of the words
    void testCompare()
    {
        const SemanticOperation::Condition conditions[] = {
            SemanticOperation::COND_FLOAT_ORDERED, SemanticOperation::COND_FLOAT_UNORDERED,
            SemanticOperation::COND_FLOAT_EQUAL, SemanticOperation::COND_FLOAT_NOT_EQUAL,
            SemanticOperation::COND_FLOAT_LESS, SemanticOperation::COND_FLOAT_LESS_EQUAL,
            SemanticOperation::COND_FLOAT_GREATER, SemanticOperation::COND_FLOAT_GREATER_EQUAL,
            SemanticOperation::COND_FLOAT_UNORDERED_OR_EQUAL,
            SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS,
            SemanticOperation::COND_FLOAT_UNORDERED_OR_LESS_EQUAL };
        uint checked = 0;
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const bool isDouble = (bits == 64);
            const char w = isDouble ? 'd' : 'w';
            for (uint c = 0; c < sizeof(conditions) / sizeof(conditions[0]); c++)
            {
                SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                SemanticInstruction compare(SemanticOperation::OP_COMPARE, floatOf(bits),
                    SemanticOperand::temporary(2, SemanticType::integer(1)),
                    SemanticOperand::temporary(0, floatOf(bits)),
                    SemanticOperand::temporary(1, floatOf(bits)));
                compare.setCondition(conditions[c]);
                block.append(compare);

                char lines[8][64];
                char l0[64], l1[64];
                snprintf(l0, 64, "fl%c ft0, %d(s11)", w, slotOf(0));
                snprintf(l1, 64, "fl%c ft1, %d(s11)", w, slotOf(1));
                const uint n = compareLines(conditions[c], isDouble, lines);
                TESTS_ASSERT(n > 0);
                char store[64];
                snprintf(store, 64, "sb t0, %d(s11)", slotOf(2));
                const char* all[10];
                all[0] = l0;
                all[1] = l1;
                for (uint i = 0; i < n; i++)
                    all[2 + i] = lines[i];
                all[2 + n] = store;
                const SemanticLoweredBlock result = lowerAll(block);
                TESTS_ASSERT(sameAsText(result, all, 3 + n));

                // The truth table: each relation gives the IEEE boolean of the condition
                for (uint r = 0; r < REL_COUNT; r++)
                {
                    uint64 stored = 2;
                    TESTS_ASSERT(evaluateCompare(result.m_code, (Relation)r, stored));
                    TESTS_ASSERT(stored == (expectedCondition(conditions[c], (Relation)r) ? 1u : 0u));
                }
                checked++;
            }
        }
        TESTS_ASSERT(checked == 22);

        // ALWAYS and NEVER are constants: one word each and the byte store
        const SemanticOperation::Condition constants[] = {
            SemanticOperation::COND_ALWAYS, SemanticOperation::COND_NEVER };
        const char* constantLines[] = { "addi t0, zero, 1", "addi t0, zero, 0" };
        for (uint c = 0; c < 2; c++)
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, floatOf(32),
                SemanticOperand::temporary(2, SemanticType::integer(1)),
                SemanticOperand::temporary(0, floatOf(32)),
                SemanticOperand::temporary(1, floatOf(32)));
            compare.setCondition(constants[c]);
            block.append(compare);
            char store[64];
            snprintf(store, 64, "sb t0, %d(s11)", slotOf(2));
            const char* lines[] = { constantLines[c], store };
            TESTS_ASSERT(sameAsText(lowerAll(block), lines, 2));
        }
    }

    // The select: the bits of the chosen value, selected without a branch
    void testSelect()
    {
        for (uint bits = 32; bits <= 64; bits += 32)
        {
            const char w = (bits == 64) ? 'd' : 'w';
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction select(SemanticOperation::OP_SELECT, floatOf(bits),
                SemanticOperand::temporary(2, floatOf(bits)),
                SemanticOperand::temporary(3, SemanticType::integer(1)),
                SemanticOperand::temporary(0, floatOf(bits)),
                SemanticOperand::temporary(1, floatOf(bits)));
            block.append(select);

            char l0[64], l1[64], l2[64], l3[64], l4[64], l5[64], l6[64], l7[64];
            snprintf(l0, 64, "lbu a0, %d(s11)", slotOf(3));
            snprintf(l1, 64, "l%s a1, %d(s11)", (bits == 64) ? "d" : "wu", slotOf(0));
            snprintf(l2, 64, "l%s a2, %d(s11)", (bits == 64) ? "d" : "wu", slotOf(1));
            snprintf(l3, 64, "neg t0, a0");
            snprintf(l4, 64, "xor t1, a1, a2");
            snprintf(l5, 64, "and t1, t1, t0");
            snprintf(l6, 64, "xor a1, a2, t1");
            snprintf(l7, 64, "s%c a1, %d(s11)", w, slotOf(2));
            const char* lines[] = { l0, l1, l2, l3, l4, l5, l6, l7 };
            TESTS_ASSERT(sameAsText(lowerAll(block), lines, 8));
        }

        // A constant condition chooses one value: the load and the store of it
        SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
        SemanticInstruction select(SemanticOperation::OP_SELECT, floatOf(32),
            SemanticOperand::temporary(2, floatOf(32)),
            SemanticOperand::immediate(0, SemanticType::integer(1)),
            SemanticOperand::temporary(0, floatOf(32)),
            SemanticOperand::temporary(1, floatOf(32)));
        block.append(select);
        char c0[64], c1[64];
        snprintf(c0, 64, "lwu a1, %d(s11)", slotOf(1));
        snprintf(c1, 64, "sw a1, %d(s11)", slotOf(2));
        const char* constantLines[] = { c0, c1 };
        TESTS_ASSERT(sameAsText(lowerAll(block), constantLines, 2));
    }

    // The NaN policy: the RISC-V guest keeps the hardware operation alone; the
    // ARM and IA-32 guests add the selection after it, and every word decodes
    void testNanPolicy()
    {
        const OpcodeSubsystems::DisassemblerType guests[] = {
            OpcodeSubsystems::DISASSEMBLER_RISCV_64,
            OpcodeSubsystems::DISASSEMBLER_ARM_64_LE,
            OpcodeSubsystems::DISASSEMBLER_AMD_64 };
        uint riscvWords = 0;
        for (uint g = 0; g < 3; g++)
        {
            SemanticBlock block = newBlock(guests[g]);
            SemanticInstruction add(SemanticOperation::OP_FLOAT_ADD, floatOf(64),
                SemanticOperand::temporary(2, floatOf(64)),
                SemanticOperand::temporary(0, floatOf(64)),
                SemanticOperand::temporary(1, floatOf(64)));
            add.setRoundingMode(SemanticOperation::ROUND_NEAREST_EVEN);
            block.append(add);
            const SemanticLoweredBlock result = lowerAll(block);
            // The hardware operation is the third word in every guest
            TESTS_ASSERT(wordAt(result.m_code, 2) == assemble("fadd.d ft3, ft0, ft1, rne"));
            if (guests[g] == OpcodeSubsystems::DISASSEMBLER_RISCV_64)
            {
                TESTS_ASSERT(result.m_code.getSize() == 16);
                riscvWords = result.m_code.getSize() / 4;
            } else
            {
                TESTS_ASSERT(result.m_code.getSize() > 16);
            }
            for (uint i = 0; i < result.m_code.getSize() / 4; i++)
            {
                TESTS_ASSERT(decodes(wordAt(result.m_code, i)));
                TESTS_ASSERT(!writesFrm(wordAt(result.m_code, i)));
            }
        }
        TESTS_ASSERT(riscvWords == 4);

        // A fused multiply-add of an ARM guest (the addend is the first operand of
        // the selection) and of a square root
        SemanticBlock fused = newBlock(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        SemanticInstruction multiplyAdd(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, floatOf(32),
            SemanticOperand::temporary(3, floatOf(32)),
            SemanticOperand::temporary(0, floatOf(32)),
            SemanticOperand::temporary(1, floatOf(32)),
            SemanticOperand::temporary(2, floatOf(32)));
        multiplyAdd.setRoundingMode(SemanticOperation::ROUND_DYNAMIC);
        fused.append(multiplyAdd);
        const SemanticLoweredBlock fusedResult = lowerAll(fused);
        TESTS_ASSERT(wordAt(fusedResult.m_code, 3) == assemble("fmadd.s ft3, ft0, ft1, ft2, dyn"));
        TESTS_ASSERT(fusedResult.m_code.getSize() > 4 * 5);
        for (uint i = 0; i < fusedResult.m_code.getSize() / 4; i++)
            TESTS_ASSERT(decodes(wordAt(fusedResult.m_code, i)));
    }

    // The NaN rows of an ARM and an x86 fused multiply-add, run on the lowering's
    // code: the expected bits are the interpreter's. The ARM rule: an invalid product
    // (infinity times zero) gives the default NaN unless the addend is a signaling
    // NaN; otherwise the addend is picked first, then the multiplicands, the first
    // signaling NaN of the order else the first NaN, quieted. The rows run on the
    // lift-back backend on every host, and on the native backend where it runs
    void testNanRows()
    {
        struct NanRow
        {
            bool m_isX86;
            uint m_bits;
            uint64 m_a;
            uint64 m_b;
            uint64 m_c;
            uint64 m_expected;
        };
        const uint64 inf64 = 0x7ff0000000000000ULL;
        const uint64 one64 = 0x3ff0000000000000ULL;
        const NanRow rows[] = {
            // Invalid product with a quiet NaN addend: the default NaN
            { false, 64, 0, inf64, 0x7ff8000000000005ULL, 0x7ff8000000000000ULL },
            { false, 32, 0, 0x7f800000ULL, 0x7fc00005ULL, 0x7fc00000ULL },
            // Invalid product with a signaling NaN addend: the addend, quieted
            { false, 64, 0, inf64, 0x7ff0000000000001ULL, 0x7ff8000000000001ULL },
            // The addend is picked before the multiplicands, even when it is quiet
            { false, 64, 0x7ff8000000000001ULL, 0x3ff0000000000000ULL, 0x7ff8000000000002ULL,
              0x7ff8000000000002ULL },
            // No signaling NaN in the addend: the signaling multiplicand, quieted
            { false, 64, 0x7ff0000000000001ULL, 0x3ff0000000000000ULL, 0x7ff8000000000002ULL,
              0x7ff8000000000001ULL },
            // A quiet NaN multiplicand of a single precision value keeps its payload
            { false, 32, 0x7fc00001ULL, 0x3f800000ULL, 0x3f800000ULL, 0x7fc00001ULL },
            // Infinity minus infinity in the addition: no NaN operand, the default NaN
            { false, 64, inf64, 0x3ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff8000000000000ULL },
            // x86: a NaN addend is the result also for the invalid product,
            // quieted; without a NaN operand it is the negative default NaN
            { true, 64, 0, inf64, 0x7ff8000000000005ULL, 0x7ff8000000000005ULL },
            { true, 32, 0x7f800000ULL, 0, 0x7f800005ULL, 0x7fc00005ULL },
            { true, 64, 0, inf64, one64, 0xfff8000000000000ULL },
            // x86: the first NaN operand in source order, quieted, signaling or not
            { true, 64, 0x7ff8000000000004ULL, 0x7ff0000000000001ULL, one64,
              0x7ff8000000000004ULL },
            { true, 64, one64, 0x7ff8000000000001ULL, 0x7ff0000000000002ULL,
              0x7ff8000000000001ULL },
            { true, 32, 0x3f800000ULL, 0x3f800000ULL, 0x7f800003ULL, 0x7fc00003ULL },
            // x86: a NaN addend of an infinite product which is valid
            { true, 64, inf64, one64, 0x7ff8000000000006ULL, 0x7ff8000000000006ULL },
            // x86: infinity minus infinity
            { true, 64, inf64, one64, 0xfff0000000000000ULL, 0xfff8000000000000ULL }
        };
        const uint rowCount = sizeof(rows) / sizeof(rows[0]);

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(baseFeatures());
        loweringdiff::RV64NativeBackend native;
        native.setFeatures(baseFeatures());
        loweringdiff::LoweringBackend* backends[2] = { &liftBack, &native };
        uint ran = 0;
        for (uint b = 0; b < 2; b++)
        {
            cString whyNot;
            loweringdiff::LoweringBackend& backend = *backends[b];
            if (!backend.available(whyNot))
            {
                cSArray<char> text = whyNot.getASCIIstring();
                printf("SKIP: float NaN rows %s: %s\n", (b == 0) ? "lift-back" : "native",
                       text.getBuffer());
                continue;
            }
            backend.setModuleRelative(false);
            for (uint r = 0; r < rowCount; r++)
            {
                const NanRow& row = rows[r];
                const SemanticType type = floatOf(row.m_bits);
                const OpcodeSubsystems::DisassemblerType guest = row.m_isX86 ?
                        OpcodeSubsystems::DISASSEMBLER_AMD_64 :
                        OpcodeSubsystems::DISASSEMBLER_ARM_64_LE;
                backend.setGuest(guest);
                SemanticBlock block = newBlock(guest);
                SemanticInstruction fused(SemanticOperation::OP_FLOAT_MULTIPLY_ADD, type,
                    SemanticOperand::temporary(3, type),
                    SemanticOperand::temporary(0, type),
                    SemanticOperand::temporary(1, type),
                    SemanticOperand::temporary(2, type));
                fused.setRoundingMode(SemanticOperation::ROUND_NEAREST_EVEN);
                block.append(fused);

                const FloatRegisterMap map;
                SemanticLoweredBlock lowered;
                cString refusal;
                TESTS_ASSERT(backend.lower(block, map, lowered, refusal));

                // The state: the three sources in temporaries 0, 1 and 2, the result
                // in temporary 3 (the offsets are the map's), 16 byte aligned. The
                // block also writes the pc and exit slots, up to 0x410, and the
                // alignment may skip up to 15 bytes of the array
                uint64 storage[0x800 / 8];
                uint8* state = (uint8*)(((size_t)storage + 15) & ~(size_t)15);
                memset(state, 0, 0x400);
                *(uint64*)(state + 0x300) = row.m_a;
                *(uint64*)(state + 0x310) = row.m_b;
                *(uint64*)(state + 0x320) = row.m_c;
                uint8 window[16];
                memset(window, 0, sizeof(window));
                loweringdiff::RowMemory memory(window, sizeof(window), 0x10000000ULL, 0);
                const loweringdiff::RunResult result = backend.run(lowered, state, memory);
                TESTS_ASSERT(result.m_ran);
                TESTS_ASSERT(result.m_error == NULL);
                const uint64 mask = (row.m_bits == 64) ? ~(uint64)0 : 0xffffffffULL;
                const uint64 actual = *(uint64*)(state + 0x330) & mask;
                TESTS_ASSERT(actual == row.m_expected);
                ran++;
            }
        }
        printf("RV64 lowering float NaN rows: %llu run\n", (unsigned long long)ran);
    }

    // The refusals: the modes without an rm field for the arithmetic, a condition
    // which is not a float compare, a half precision float, an operation of
    // another group
    void testRefusals()
    {
        uint refused = 0;
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction add(SemanticOperation::OP_FLOAT_ADD, floatOf(32),
                SemanticOperand::temporary(2, floatOf(32)),
                SemanticOperand::temporary(0, floatOf(32)),
                SemanticOperand::temporary(1, floatOf(32)));
            add.setRoundingMode(SemanticOperation::ROUND_NEAREST_AWAY);
            block.append(add);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the rounding mode has no rm field")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction add(SemanticOperation::OP_FLOAT_MULTIPLY, floatOf(64),
                SemanticOperand::temporary(2, floatOf(64)),
                SemanticOperand::temporary(0, floatOf(64)),
                SemanticOperand::temporary(1, floatOf(64)));
            add.setRoundingMode(SemanticOperation::ROUND_TO_ODD);
            block.append(add);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the rounding mode has no rm field")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction compare(SemanticOperation::OP_COMPARE, floatOf(32),
                SemanticOperand::temporary(2, SemanticType::integer(1)),
                SemanticOperand::temporary(0, floatOf(32)),
                SemanticOperand::temporary(1, floatOf(32)));
            compare.setCondition(SemanticOperation::COND_EQUAL);
            block.append(compare);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("this condition is not a float compare")) < message.length());
            refused++;
        }
        {
            SemanticBlock block = newBlock(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
            SemanticInstruction add(SemanticOperation::OP_FLOAT_ADD,
                SemanticType::floating(SemanticType::FLOAT_HALF),
                SemanticOperand::temporary(2, SemanticType::floating(SemanticType::FLOAT_HALF)),
                SemanticOperand::temporary(0, SemanticType::floating(SemanticType::FLOAT_HALF)),
                SemanticOperand::temporary(1, SemanticType::floating(SemanticType::FLOAT_HALF)));
            add.setRoundingMode(SemanticOperation::ROUND_NEAREST_EVEN);
            block.append(add);
            const cString message = refusalOf(block);
            TESTS_ASSERT(message.find(cString("the operation is not implemented")) < message.length());
            refused++;
        }
        TESTS_ASSERT(refused == 4);
    }

    virtual void test()
    {
        testPredicate();
        testArithmeticWords();
        testCompare();
        testSelect();
        testNanPolicy();
        testNanRows();
        testRefusals();
        printf("RV64 lowering float tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringFloat g_globalTestRV64LoweringFloat;
