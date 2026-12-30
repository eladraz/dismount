/*
 * TestA64LoweringAtomic.cpp
 *
 * Tests of the atomic group of the A64 lowering (A64LoweringAtomic.cpp): the
 * coverage predicate of the target walked over the operations and the types,
 * the exact words of OP_ATOMIC_EXCHANGE, OP_ATOMIC_COMPARE_EXCHANGE and
 * OP_ATOMIC_RMW (every combine operation) for each width, each memory order,
 * and both forms (FEAT_LSE, and the load-exclusive and store-exclusive loops
 * of the baseline features), the sequential loops (a full barrier after the
 * loop), the default features (FEAT_LSE exactly when the host implements it),
 * the refusals, a register scan of every word, and the opcodes of every word by
 * their mnemonics in the disassembly (the LSE instruction of each operation with
 * its size and its a/l order, and no loop; the exclusive loads and stores of the
 * order, the barrier, and no LSE instruction in the loop form).
 * The expected words are assembled by the text assembler (ArmAssemblerStream)
 * from the text written here: the mnemonics come from the names of the
 * instructions, and the branch targets are the addresses of the instructions
 * counted by hand.
 *
 * The temporaries of the blocks are at 0x300 (the address), 0x310 (the
 * operand), 0x320 (the replacement of a compare-exchange, else the result) and
 * 0x330 (the result of a compare-exchange); the state is x28 and the memory
 * base is x27.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/datastream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/exceptions.h"
#include "xStl/os/processorFeatures.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"

namespace {

// The register map of the tests: state x28, base x27, the temporaries at 0x300 + 16 * n
class AtomicRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return 28; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The word the text assembler gives for one line at an address
uint32 assembled(const char* text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64,
            ArmFeatureSet::all(), cString(text), address, 0, word, size);
    return word;
}

// The word of a fall-through jump before its reference is resolved (the field is zero)
uint32 placeholderBranch(uint64 address)
{
    char text[40];
    snprintf(text, sizeof(text), "b 0x%llx", (unsigned long long)address);
    return assembled(text, address);
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// Start the guest instruction of the block (the fall-through is to 0x1004)
SemanticBlock newBlock()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

// The reference of the result to a label, NULL when there is none
const SemanticLoweredBlock::LabelDependency* findDependency(
                                const SemanticLoweredBlock& result, const cString& name)
{
    for (cList<SemanticLoweredBlock::LabelDependency>::iterator d = result.m_dependencies.begin();
         d != result.m_dependencies.end(); d++)
    {
        if ((*d).m_name == name)
            return &(*d);
    }
    return NULL;
}

// The text the stream disassembler prints for one word
cString disassemble(uint32 word, uint64 address)
{
    uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
    cBuffer data(bytes, 4);
    cMemoryStream stream(data);
    ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, ArmFeatureSet::all());
    OpcodePtr opcode = disassembler.next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
    return formatted->string();
}

// True when the token (length chars at text) equals word
bool isToken(const char* text, uint length, const char* word)
{
    uint i = 0;
    for (; word[i] != 0; i++)
    {
        if ((i >= length) || (text[i] != word[i]))
            return false;
    }
    return i == length;
}

// Check one token of the disassembly: the allowed registers are x9..x17, the state and the
// base, and v0..v7 and v16..v31 (the w, s, d, q, h and b names are the same registers)
void checkToken(const char* text, uint length, uint state, uint base,
                uint& registers, uint& disallowed)
{
    if (isToken(text, length, "sp") || isToken(text, length, "wsp") ||
        isToken(text, length, "xzr") || isToken(text, length, "wzr") ||
        isToken(text, length, "lr") || isToken(text, length, "fp"))
    {
        registers++;
        disallowed++;
        return;
    }
    if ((length < 2) || (text[0] == 0))
        return;
    const char kind = text[0];
    if (kind != 'x' && kind != 'w' && kind != 'v' && kind != 'q' && kind != 'd' &&
        kind != 's' && kind != 'h' && kind != 'b')
        return;
    uint number = 0;
    for (uint i = 1; i < length; i++)
    {
        if ((text[i] < '0') || (text[i] > '9'))
            return;
        number = number * 10 + (uint)(text[i] - '0');
    }
    registers++;
    bool allowed = false;
    if ((kind == 'x') || (kind == 'w'))
        allowed = ((number >= 9) && (number <= 17)) || (number == state) || (number == base);
    else
        allowed = (number <= 7) || ((number >= 16) && (number <= 31));
    if (!allowed)
        disallowed++;
}

// The register tokens of the disassembly of one word
void scanWord(uint32 word, uint64 address, uint state, uint base,
              uint& registers, uint& disallowed)
{
    const cString text = disassemble(word, address);
    const cSArray<char> ascii = text.getASCIIstring();
    const char* p = ascii.getBuffer();
    const char* token = p;
    uint length = 0;
    for (;; p++)
    {
        const char c = *p;
        const bool isWordChar = ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) ||
                                ((c >= '0') && (c <= '9')) || (c == '_');
        if (isWordChar)
        {
            length++;
            continue;
        }
        if (length != 0)
            checkToken(token, length, state, base, registers, disallowed);
        length = 0;
        token = p + 1;
        if (c == 0)
            break;
    }
}

// The features of the default lowering (the load-exclusive loops) and of FEAT_LSE
ArmFeatureSet loopFeatures()
{
    return ArmFeatureSet();
}

ArmFeatureSet lseFeatures()
{
    ArmFeatureSet features;
    features.add(ArmFeatures::FEAT_LSE);
    return features;
}

// The expected lines of one block, written in order. A line is a formatted text
class Lines {
public:
    Lines() : m_count(0) {}

    void add(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        vsnprintf(m_text[m_count], sizeof(m_text[0]), format, args);
        va_end(args);
        m_count++;
    }

    uint count() const { return m_count; }
    const char* at(uint index) const { return m_text[index]; }

private:
    static const uint MAX_LINES = 40;
    char m_text[MAX_LINES][96];
    uint m_count;
};

// The kinds of the atomic operations of the tests
enum AtomicKind {
    KIND_EXCHANGE,
    KIND_COMPARE_EXCHANGE,
    KIND_RMW
};

// The combine operations of OP_ATOMIC_RMW, and their names in the instruction set
const SemanticOperation::Operation kCombines[] = {
    SemanticOperation::OP_ADD, SemanticOperation::OP_SUBTRACT,
    SemanticOperation::OP_AND, SemanticOperation::OP_AND_NOT,
    SemanticOperation::OP_OR, SemanticOperation::OP_XOR,
    SemanticOperation::OP_MINIMUM_SIGNED, SemanticOperation::OP_MAXIMUM_SIGNED,
    SemanticOperation::OP_MINIMUM_UNSIGNED, SemanticOperation::OP_MAXIMUM_UNSIGNED
};
const uint COMBINES = sizeof(kCombines) / sizeof(kCombines[0]);

// The memory orders of the IR, all of them
const SemanticOperation::MemoryOrder kOrders[] = {
    SemanticOperation::ORDER_RELAXED, SemanticOperation::ORDER_ACQUIRE,
    SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT,
    SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE_RELEASE,
    SemanticOperation::ORDER_SEQUENTIAL
};
const uint ORDERS = sizeof(kOrders) / sizeof(kOrders[0]);

// The widths of the atomic operations
const uint kWidths[] = { 8, 16, 32, 64 };
const uint WIDTHS = sizeof(kWidths) / sizeof(kWidths[0]);

// The size suffix of the instructions: b, h, or none for the words and doublewords
const char* sizeSuffix(uint bits)
{
    return (bits == 8) ? "b" : ((bits == 16) ? "h" : "");
}

// The register prefix: x for 64 bits, w for the others
char registerPrefix(uint bits)
{
    return (bits == 64) ? 'x' : 'w';
}

// The order of the LSE instructions (A and L bits)
const char* lseOrder(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_RELAXED:
        return "";
    case SemanticOperation::ORDER_ACQUIRE:
    case SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT:
        return "a";
    case SemanticOperation::ORDER_RELEASE:
        return "l";
    default:
        return "al";
    }
}

// The loop's load is ldaxr for the orders with an acquire, and its store is stlxr for the
// orders with a release
bool loadsAcquire(SemanticOperation::MemoryOrder order)
{
    return (order == SemanticOperation::ORDER_ACQUIRE) ||
           (order == SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT) ||
           (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
           (order == SemanticOperation::ORDER_SEQUENTIAL);
}

bool storesRelease(SemanticOperation::MemoryOrder order)
{
    return (order == SemanticOperation::ORDER_RELEASE) ||
           (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
           (order == SemanticOperation::ORDER_SEQUENTIAL);
}

// The LSE mnemonic of a combine operation (without the order and size suffixes)
const char* lseName(SemanticOperation::Operation combine)
{
    switch (combine)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
        return "ldadd";
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_AND_NOT:
        return "ldclr";
    case SemanticOperation::OP_OR:
        return "ldset";
    case SemanticOperation::OP_XOR:
        return "ldeor";
    case SemanticOperation::OP_MINIMUM_SIGNED:
        return "ldsmin";
    case SemanticOperation::OP_MAXIMUM_SIGNED:
        return "ldsmax";
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
        return "ldumin";
    default:
        return "ldumax";
    }
}

// The expected text of one atomic block. The block is: the address into x9 (0x300),
// the operand into x10 (0x310), the replacement into x11 (0x320, compare-exchange only),
// the base x16 = x27 + x9, the operation, and the store of the old value (the result slot
// is 0x320, or 0x330 for a compare-exchange)
void expectAtomic(Lines& lines, AtomicKind kind, SemanticOperation::Operation combine,
                  uint bits, SemanticOperation::MemoryOrder order, bool lse)
{
    const char* load = (bits == 8) ? "ldrb" : ((bits == 16) ? "ldrh" : "ldr");
    const char* store = (bits == 8) ? "strb" : ((bits == 16) ? "strh" : "str");
    const char size = registerPrefix(bits);
    const char* suffix = sizeSuffix(bits);
    const bool isCas = (kind == KIND_COMPARE_EXCHANGE);
    // The register of the old value, and the offset of the result slot
    uint result = 12;
    if (kind == KIND_EXCHANGE)
        result = 11;
    else if (kind == KIND_RMW)
        result = lse ? 11 : 12;
    else
        result = lse ? 10 : 12;

    lines.add("ldr x9, [x28, #0x300]");
    lines.add("%s %c10, [x28, #0x310]", load, size);
    if (isCas)
        lines.add("%s %c11, [x28, #0x320]", load, size);
    lines.add("add x16, x27, x9");

    if (lse)
    {
        if (kind == KIND_EXCHANGE)
        {
            lines.add("swp%s%s %c10, %c11, [x16]", lseOrder(order), suffix, size, size);
        } else if (isCas)
        {
            lines.add("cas%s%s %c10, %c11, [x16]", lseOrder(order), suffix, size, size);
        } else
        {
            if ((combine == SemanticOperation::OP_SUBTRACT))
                lines.add("neg %c10, %c10", size, size);
            if ((combine == SemanticOperation::OP_AND))
                lines.add("mvn %c10, %c10", size, size);
            lines.add("%s%s%s %c10, %c11, [x16]", lseName(combine), lseOrder(order), suffix,
                      size, size);
        }
    } else if (kind == KIND_EXCHANGE)
    {
        const uint loop = lines.count();
        lines.add("%s%s %c11, [x16]", loadsAcquire(order) ? "ldaxr" : "ldxr", suffix, size);
        lines.add("%s%s w13, %c10, [x16]", storesRelease(order) ? "stlxr" : "stxr", suffix,
                  size);
        lines.add("cbnz w13, 0x%x", 4 * loop);
    } else if (isCas)
    {
        // The loop: mismatch to the clrex (index 6 of the loop), the success to the store
        const uint loop = lines.count();
        lines.add("%s%s %c12, [x16]", loadsAcquire(order) ? "ldaxr" : "ldxr", suffix, size);
        lines.add("cmp %c12, %c10", size, size);
        lines.add("b.ne 0x%x", 4 * (loop + 6));
        lines.add("%s%s w13, %c11, [x16]", storesRelease(order) ? "stlxr" : "stxr", suffix,
                  size);
        lines.add("cbnz w13, 0x%x", 4 * loop);
        lines.add("b 0x%x", 4 * (loop + 7));
        lines.add("clrex");
    } else
    {
        const uint loop = lines.count();
        lines.add("%s%s %c12, [x16]", loadsAcquire(order) ? "ldaxr" : "ldxr", suffix, size);
        switch (combine)
        {
        case SemanticOperation::OP_ADD:
            lines.add("add %c11, %c12, %c10", size, size, size);
            break;
        case SemanticOperation::OP_SUBTRACT:
            lines.add("sub %c11, %c12, %c10", size, size, size);
            break;
        case SemanticOperation::OP_AND:
            lines.add("and %c11, %c12, %c10", size, size, size);
            break;
        case SemanticOperation::OP_AND_NOT:
            lines.add("bic %c11, %c12, %c10", size, size, size);
            break;
        case SemanticOperation::OP_OR:
            lines.add("orr %c11, %c12, %c10", size, size, size);
            break;
        case SemanticOperation::OP_XOR:
            lines.add("eor %c11, %c12, %c10", size, size, size);
            break;
        default:
        {
            const bool isSigned = (combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
                                  (combine == SemanticOperation::OP_MAXIMUM_SIGNED);
            const bool isMinimum = (combine == SemanticOperation::OP_MINIMUM_SIGNED) ||
                                   (combine == SemanticOperation::OP_MINIMUM_UNSIGNED);
            if (isSigned && (bits < 32))
            {
                lines.add("sbfx w14, %c12, #0, #%u", size, bits);
                lines.add("sbfx w15, %c10, #0, #%u", size, bits);
                lines.add("cmp w14, w15");
            } else
            {
                lines.add("cmp %c12, %c10", size, size);
            }
            const char* keep = isSigned ? (isMinimum ? "lt" : "gt") :
                                          (isMinimum ? "lo" : "hi");
            lines.add("csel %c11, %c12, %c10, %s", size, size, size, keep);
            break;
        }
        }
        lines.add("%s%s w13, %c11, [x16]", storesRelease(order) ? "stlxr" : "stxr", suffix,
                  size);
        lines.add("cbnz w13, 0x%x", 4 * loop);
    }
    // The sequential loops end with a full barrier (after the done label of a compare-exchange)
    if (!lse && (order == SemanticOperation::ORDER_SEQUENTIAL))
        lines.add("dmb ish");
    lines.add("%s %c%u, [x28, #0x%x]", store, size, result, isCas ? 0x330u : 0x320u);
}

// The block of an atomic operation of the kind, combine operation, width and order
SemanticBlock atomicBlock(AtomicKind kind, SemanticOperation::Operation combine,
                          uint bits, SemanticOperation::MemoryOrder order)
{
    SemanticBlock block = newBlock();
    const SemanticType type = SemanticType::integer(bits);
    const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
    const SemanticOperand value = block.newTemporary(type);
    if (kind == KIND_COMPARE_EXCHANGE)
    {
        const SemanticOperand replacement = block.newTemporary(type);
        const SemanticOperand result = block.newTemporary(type);
        SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, type,
                                        result, address, value, replacement);
        instruction.setMemoryOrder(order);
        block.append(instruction);
    } else
    {
        const SemanticOperand result = block.newTemporary(type);
        const SemanticOperation::Operation operation = (kind == KIND_EXCHANGE) ?
                                    SemanticOperation::OP_ATOMIC_EXCHANGE :
                                    SemanticOperation::OP_ATOMIC_RMW;
        SemanticInstruction instruction(operation, type, result, address, value);
        if (kind == KIND_RMW)
            instruction.setCombineOperation(combine);
        instruction.setMemoryOrder(order);
        block.append(instruction);
    }
    return block;
}

// The 128 bit compare-exchange of the block (the address at 0x300, the expected value at
// 0x310, the replacement at 0x320, the result at 0x330)
SemanticBlock atomicBlock128(SemanticOperation::MemoryOrder order)
{
    SemanticBlock block = newBlock();
    const SemanticType wide = SemanticType::integer(128);
    const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
    const SemanticOperand expected = block.newTemporary(wide);
    const SemanticOperand replacement = block.newTemporary(wide);
    const SemanticOperand result = block.newTemporary(wide);
    SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, wide,
                                    result, address, expected, replacement);
    instruction.setMemoryOrder(order);
    block.append(instruction);
    return block;
}

// The expected lines of the 128 bit compare-exchange. FEAT_LSE: caspal (the pairs x10:x11
// and x12:x13). The loop: the old pair in x14:x15, the mismatch branch to the store back of
// the old pair (word 16), the success branch past it to the end (word 18, where a
// SEQUENTIAL order has its barrier); the old value then goes to v0 and the result slot
void expectCompareExchange128(Lines& lines, SemanticOperation::MemoryOrder order, bool lse)
{
    lines.add("ldr x9, [x28, #0x300]");
    lines.add("ldr q0, [x28, #0x310]");
    lines.add("ldr q1, [x28, #0x320]");
    lines.add("add x16, x27, x9");
    lines.add("umov x10, v0.d[0]");
    lines.add("umov x11, v0.d[1]");
    lines.add("umov x12, v1.d[0]");
    lines.add("umov x13, v1.d[1]");
    if (lse)
    {
        lines.add("casp%s x10, x11, x12, x13, [x16]", lseOrder(order));
        lines.add("ins v0.d[0], x10");
        lines.add("ins v0.d[1], x11");
    } else
    {
        const char* store = storesRelease(order) ? "stlxp" : "stxp";
        lines.add("%s x14, x15, [x16]", loadsAcquire(order) ? "ldaxp" : "ldxp");
        lines.add("cmp x14, x10");
        lines.add("b.ne 0x40");
        lines.add("cmp x15, x11");
        lines.add("b.ne 0x40");
        lines.add("%s w9, x12, x13, [x16]", store);
        lines.add("cbnz w9, 0x20");
        lines.add("b 0x48");
        lines.add("%s w9, x14, x15, [x16]", store);
        lines.add("cbnz w9, 0x20");
        if (order == SemanticOperation::ORDER_SEQUENTIAL)
            lines.add("dmb ish");
        lines.add("ins v0.d[0], x14");
        lines.add("ins v0.d[1], x15");
    }
    lines.add("str q0, [x28, #0x330]");
}

// The number of the words of a lowered block whose disassembly starts with the text:
// the exact mnemonic, or (prefix) a prefix of the mnemonic. The last word is the
// fall-through jump and is not counted
uint countWords(const SemanticLoweredBlock& result, const char* text, bool prefix)
{
    uint count = 0;
    const uint length = (uint)strlen(text);
    const uint words = result.m_code.getSize() / 4 - 1;
    for (uint i = 0; i < words; i++)
    {
        const cString line = disassemble(wordAt(result.m_code, i), 4 * i);
        const cSArray<char> ascii = line.getASCIIstring();
        const char* p = ascii.getBuffer();
        if ((strncmp(p, text, length) == 0) &&
            (prefix || (p[length] == ' ') || (p[length] == 0)))
            count++;
    }
    return count;
}

// True if the word at index of a lowered block disassembles to the text: the exact
// mnemonic, or (prefix) a prefix of the mnemonic
bool matchesWord(const SemanticLoweredBlock& result, uint index, const char* text,
                 bool prefix)
{
    const cString line = disassemble(wordAt(result.m_code, index), 4 * index);
    const cSArray<char> ascii = line.getASCIIstring();
    const char* p = ascii.getBuffer();
    const uint length = (uint)strlen(text);
    return (strncmp(p, text, length) == 0) &&
           (prefix || (p[length] == ' ') || (p[length] == 0));
}

// The index of the first word of a lowered block which matches the text, -1 if none
int firstWord(const SemanticLoweredBlock& result, const char* text, bool prefix)
{
    const uint words = result.m_code.getSize() / 4 - 1;
    for (uint i = 0; i < words; i++)
    {
        if (matchesWord(result, i, text, prefix))
            return (int)i;
    }
    return -1;
}

// Lift the RV64 load of 'bits' bits with the memory order (the IR of RISC-V lr.w.aqrl
// and lr.d.aqrl for the sequential order), legalize it for the A64 target and lower it
void lowerGuestLoad(const ArchitectureDescriptionPtr& guest,
                    const ArchitectureDescriptionPtr& target, uint bits,
                    SemanticOperation::MemoryOrder order, SemanticLoweredBlock& result)
{
    const SemanticType type = SemanticType::integer(bits);
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    const SemanticOperand value = block.newTemporary(type);
    SemanticInstruction load(SemanticOperation::OP_LOAD, type, value,
                             SemanticOperand::immediate(0x1000, SemanticType::integer(64)));
    load.setMemoryOrder(order);
    block.append(load);
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1004));
    SemanticLegalizer legalizer(guest, target);
    legalizer.legalize(block);
    A64Lowering lowering;
    lowering.lowerBlock(block, AtomicRegisterMap(), result);
    TESTS_ASSERT(result.m_code.getSize() >= 8);
}

class TestObjectTestA64LoweringAtomic : public cTestObject {
public:
    // Lower a block with the features (no check of the words)
    void lowerWith(const SemanticBlock& block, const ArmFeatureSet& features,
                   SemanticLoweredBlock& result)
    {
        A64Lowering lowering;
        lowering.setFeatures(features);
        lowering.lowerBlock(block, AtomicRegisterMap(), result);
        TESTS_ASSERT(result.m_code.getSize() >= 8);
    }

    // The mnemonics of one lowered block: with FEAT_LSE the single instruction of the
    // operation (its name, order and size), and for the fallbacks of SUBTRACT (a
    // negation) and AND (an inversion, mvn or orn with the zero register); no exclusive
    // loop, and no barrier (the single instructions are ordered by their a/l bits).
    // Without FEAT_LSE the exclusive load and store of the order, one each, the clrex of
    // a compare-exchange, the barrier of a sequential order, and no LSE instruction
    void checkOpcodes(const SemanticLoweredBlock& result, AtomicKind kind,
                      SemanticOperation::Operation combine, uint bits,
                      SemanticOperation::MemoryOrder order, bool lse)
    {
        const char* const lseBases[] = { "ldadd", "ldclr", "ldset", "ldeor", "ldsmin",
                                         "ldsmax", "ldumin", "ldumax", "swp", "cas" };
        const uint lseBaseCount = sizeof(lseBases) / sizeof(lseBases[0]);
        const char* suffix = sizeSuffix(bits);
        const bool sequential = (order == SemanticOperation::ORDER_SEQUENTIAL);
        char mnemonic[32];
        if (lse)
        {
            const char* base = (kind == KIND_EXCHANGE) ? "swp" :
                               ((kind == KIND_COMPARE_EXCHANGE) ? "cas" : lseName(combine));
            snprintf(mnemonic, sizeof(mnemonic), "%s%s%s", base, lseOrder(order), suffix);
            TESTS_ASSERT(countWords(result, mnemonic, false) == 1);
            if ((kind == KIND_RMW) && (combine == SemanticOperation::OP_SUBTRACT))
                TESTS_ASSERT(countWords(result, "neg", false) == 1);
            if ((kind == KIND_RMW) && (combine == SemanticOperation::OP_AND))
                TESTS_ASSERT(countWords(result, "mvn", false) +
                             countWords(result, "orn", false) == 1);
            TESTS_ASSERT(countWords(result, "ldxr", true) == 0);
            TESTS_ASSERT(countWords(result, "ldaxr", true) == 0);
            TESTS_ASSERT(countWords(result, "stxr", true) == 0);
            TESTS_ASSERT(countWords(result, "stlxr", true) == 0);
            TESTS_ASSERT(countWords(result, "clrex", false) == 0);
            TESTS_ASSERT(countWords(result, "dmb", true) == 0);
        } else
        {
            snprintf(mnemonic, sizeof(mnemonic), "%s%s", loadsAcquire(order) ? "ldaxr" : "ldxr",
                     suffix);
            TESTS_ASSERT(countWords(result, mnemonic, false) == 1);
            snprintf(mnemonic, sizeof(mnemonic), "%s%s", storesRelease(order) ? "stlxr" : "stxr",
                     suffix);
            TESTS_ASSERT(countWords(result, mnemonic, false) == 1);
            TESTS_ASSERT(countWords(result, "clrex", false) ==
                         ((kind == KIND_COMPARE_EXCHANGE) ? 1u : 0u));
            TESTS_ASSERT(countWords(result, "dmb", true) == (sequential ? 1u : 0u));
            for (uint b = 0; b < lseBaseCount; b++)
                TESTS_ASSERT(countWords(result, lseBases[b], true) == 0);
        }
        m_checkedOpcodes++;
    }

    // Every width, order, operation and form: the opcodes of the words by their mnemonics
    void testOpcodes()
    {
        for (uint form = 0; form < 2; form++)
        {
            const bool lse = (form == 1);
            const ArmFeatureSet features = lse ? lseFeatures() : loopFeatures();
            for (uint w = 0; w < WIDTHS; w++)
            {
                for (uint o = 0; o < ORDERS; o++)
                {
                    const uint bits = kWidths[w];
                    const SemanticOperation::MemoryOrder order = kOrders[o];
                    // The exchange, the compare-exchange, then each combine operation
                    for (uint k = 0; k < 2 + COMBINES; k++)
                    {
                        AtomicKind kind = KIND_RMW;
                        SemanticOperation::Operation combine = SemanticOperation::OP_NOP;
                        if (k == 0)
                            kind = KIND_EXCHANGE;
                        else if (k == 1)
                            kind = KIND_COMPARE_EXCHANGE;
                        else
                            combine = kCombines[k - 2];
                        SemanticLoweredBlock result;
                        lowerWith(atomicBlock(kind, combine, bits, order), features, result);
                        checkOpcodes(result, kind, combine, bits, order, lse);
                    }
                }
            }
        }
        // 2 forms x 4 widths x 6 orders x 12 operations
        TESTS_ASSERT(m_checkedOpcodes == 2 * 4 * 6 * (2 + COMBINES));
    }

    // Lower a block; returns the exception text, or "" when it lowers
    cString lowerFailure(const SemanticBlock& block, bool& thrown)
    {
        cString message;
        thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            SemanticLoweredBlock result;
            lowering.lowerBlock(block, AtomicRegisterMap(), result);
        }
        XSTL_CATCH(cException& e)
        {
            thrown = true;
            message = cString(e.getMessage());
        }
        return message;
    }

    // Lower a block with the features, and check its words against the expected lines:
    // then the fall-through jump to 0x1004 (its reference is B_1004). Every word is scanned
    // for the registers of the contract
    void checkLines(const SemanticBlock& block, const ArmFeatureSet& features,
                    const Lines& expected)
    {
        A64Lowering lowering;
        lowering.setFeatures(features);
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, AtomicRegisterMap(), result);

        TESTS_ASSERT(result.m_code.getSize() == 4 * (expected.count() + 1));
        for (uint i = 0; i < expected.count(); i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == assembled(expected.at(i), 4 * i));
        TESTS_ASSERT(wordAt(result.m_code, expected.count()) ==
                     placeholderBranch(4 * expected.count()));
        const SemanticLoweredBlock::LabelDependency* fall =
                                    findDependency(result, cString("B_1004"));
        TESTS_ASSERT(fall != NULL && fall->m_offset == 4 * expected.count());
        TESTS_ASSERT(result.m_dependencies.length() == 1);

        uint registers = 0;
        uint disallowed = 0;
        for (uint i = 0; i < result.m_code.getSize() / 4; i++)
        {
            scanWord(wordAt(result.m_code, i), i * 4, 28, 27, registers, disallowed);
            m_scannedWords++;
        }
        TESTS_ASSERT(disallowed == 0);
        m_seenRegisters += registers;
        m_checkedBlocks++;
    }

    // The coverage of the target: the atomics of the integers of 8 to 64 bits
    void testCoverage()
    {
        const SemanticType types[] = {
            SemanticType::integer(1), SemanticType::integer(8), SemanticType::integer(16),
            SemanticType::integer(32), SemanticType::integer(64), SemanticType::integer(128),
            SemanticType::floating(SemanticType::FLOAT_SINGLE),
            SemanticType::vector(SemanticType::integer(32), 4)
        };
        const uint TYPES = sizeof(types) / sizeof(types[0]);
        // The types lowered: 8, 16, 32 and 64 bits
        const bool expectedTypes[TYPES] = { 0, 1, 1, 1, 1, 0, 0, 0 };
        // The 128 bit compare-exchange (cmpxchg16b) is the one 128 bit integer lowered
        const uint wideType = 5;
        const SemanticOperation::Operation operations[] = {
            SemanticOperation::OP_ATOMIC_EXCHANGE,
            SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE,
            SemanticOperation::OP_ATOMIC_RMW
        };

        A64Lowering lowering;
        ArchitectureDescriptionPtr target = lowering.getTarget();
        uint supported = 0;
        for (uint o = 0; o < 3; o++)
        {
            for (uint t = 0; t < TYPES; t++)
            {
                const bool expected = expectedTypes[t] ||
                    ((o == 1) && (t == wideType));
                TESTS_ASSERT(target->isSupported(operations[o], types[t]) == expected);
                supported += expected ? 1 : 0;
            }
        }
        TESTS_ASSERT(supported == 3 * 4 + 1);
    }

    // Every width, order, combine operation and form, against the expected lines
    void testAllForms()
    {
        for (uint form = 0; form < 2; form++)
        {
            const bool lse = (form == 1);
            const ArmFeatureSet features = lse ? lseFeatures() : loopFeatures();
            for (uint w = 0; w < WIDTHS; w++)
            {
                for (uint o = 0; o < ORDERS; o++)
                {
                    const uint bits = kWidths[w];
                    const SemanticOperation::MemoryOrder order = kOrders[o];
                    {
                        Lines lines;
                        expectAtomic(lines, KIND_EXCHANGE, SemanticOperation::OP_NOP, bits,
                                     order, lse);
                        checkLines(atomicBlock(KIND_EXCHANGE, SemanticOperation::OP_NOP,
                                               bits, order), features, lines);
                    }
                    {
                        Lines lines;
                        expectAtomic(lines, KIND_COMPARE_EXCHANGE, SemanticOperation::OP_NOP,
                                     bits, order, lse);
                        checkLines(atomicBlock(KIND_COMPARE_EXCHANGE, SemanticOperation::OP_NOP,
                                               bits, order), features, lines);
                    }
                    for (uint c = 0; c < COMBINES; c++)
                    {
                        Lines lines;
                        expectAtomic(lines, KIND_RMW, kCombines[c], bits, order, lse);
                        checkLines(atomicBlock(KIND_RMW, kCombines[c], bits, order),
                                   features, lines);
                    }
                }
            }
        }
        // 2 forms x 4 widths x 6 orders x 12 operations
        TESTS_ASSERT(m_checkedBlocks == 2 * 4 * 6 * (2 + COMBINES));
    }

    // A constant operand: the immediate is moved into x10 (and the replacement of a
    // compare-exchange into x11) before the access
    void testConstantOperand()
    {
        SemanticBlock block = newBlock();
        const SemanticType type = SemanticType::integer(64);
        const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
        const SemanticOperand result = block.newTemporary(type);
        SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_RMW, type, result,
                                        address, SemanticOperand::immediate(0x1234, type));
        instruction.setCombineOperation(SemanticOperation::OP_ADD);
        instruction.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        block.append(instruction);
        Lines lines;
        lines.add("ldr x9, [x28, #0x300]");
        lines.add("movz x10, #0x1234");
        lines.add("add x16, x27, x9");
        lines.add("ldaxr x12, [x16]");
        lines.add("add x11, x12, x10");
        lines.add("stlxr w13, x11, [x16]");
        lines.add("cbnz w13, 0x%x", 4 * 3);
        lines.add("dmb ish");
        lines.add("str x12, [x28, #0x310]");
        checkLines(block, loopFeatures(), lines);
    }

    // The default features are FEAT_LSE exactly when the host implements the atomics,
    // and the default lowering is the form of the host
    void testDefaultFeatures()
    {
        const bool lse = cProcessorFeatures::isSupported(cProcessorFeatures::ARM64_ATOMICS);
        A64Lowering lowering;
        TESTS_ASSERT(lowering.getFeatures().has(ArmFeatures::FEAT_LSE) == lse);
        TESTS_ASSERT(!lowering.getFeatures().has(ArmFeatures::FEAT_LRCPC));

        const SemanticType type = SemanticType::integer(32);
        SemanticBlock block = newBlock();
        const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
        const SemanticOperand value = block.newTemporary(type);
        const SemanticOperand result = block.newTemporary(type);
        SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_EXCHANGE, type, result,
                                        address, value);
        instruction.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        block.append(instruction);
        Lines expected;
        expectAtomic(expected, KIND_EXCHANGE, SemanticOperation::OP_NOP, 32,
                     SemanticOperation::ORDER_SEQUENTIAL, lse);
        SemanticLoweredBlock result2;
        lowering.lowerBlock(block, AtomicRegisterMap(), result2);
        TESTS_ASSERT(result2.m_code.getSize() == 4 * (expected.count() + 1));
        for (uint i = 0; i < expected.count(); i++)
            TESTS_ASSERT(wordAt(result2.m_code, i) == assembled(expected.at(i), 4 * i));
        m_checkedBlocks++;
    }

    // The refusals: the types and operands the group does not lower, and the combine
    // operations which are not AMD64's
    void testRefusals()
    {
        {   // A 128 bit exchange: the operation is refused, as on AMD64
            SemanticBlock block = newBlock();
            const SemanticType t128 = SemanticType::integer(128);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(t128);
            const SemanticOperand result = block.newTemporary(t128);
            block.append(SemanticInstruction(SemanticOperation::OP_ATOMIC_EXCHANGE, t128,
                                             result, address, value));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("atomic_exchange<128 bits>")) < message.length());
        }
        {   // A 16 bit compare-exchange with a 32 bit replacement: the widths must agree
            SemanticBlock block = newBlock();
            const SemanticType t16 = SemanticType::integer(16);
            const SemanticType t32 = SemanticType::integer(32);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(t16);
            const SemanticOperand replacement = block.newTemporary(t32);
            const SemanticOperand result = block.newTemporary(t16);
            block.append(SemanticInstruction(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, t16,
                                             result, address, value, replacement));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the operands have another width")) <
                         message.length());
        }
        {   // A combine operation which is not one of the AMD64 ones (a multiply)
            SemanticBlock block = newBlock();
            const SemanticType t32 = SemanticType::integer(32);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(64));
            const SemanticOperand value = block.newTemporary(t32);
            const SemanticOperand result = block.newTemporary(t32);
            SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_RMW, t32, result,
                                            address, value);
            instruction.setCombineOperation(SemanticOperation::OP_MULTIPLY);
            block.append(instruction);
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the combine operation")) < message.length());
        }
        {   // A 128 bit guest address
            SemanticBlock block = newBlock();
            const SemanticType t32 = SemanticType::integer(32);
            const SemanticOperand address = block.newTemporary(SemanticType::integer(128));
            const SemanticOperand value = block.newTemporary(t32);
            const SemanticOperand result = block.newTemporary(t32);
            block.append(SemanticInstruction(SemanticOperation::OP_ATOMIC_EXCHANGE, t32, result,
                                             address, value));
            bool thrown = false;
            cString message = lowerFailure(block, thrown);
            TESTS_ASSERT(thrown);
            TESTS_ASSERT(message.find(cString("the guest address is not an integer")) <
                         message.length());
        }
    }

    // The sequential load of a weak guest (RISC-V lr.w.aqrl and lr.d.aqrl) is a full barrier
    // (dmb ish) and then the load-acquire, with no store between them. The relaxed load of
    // the same width (lr.w) has neither
    void testSequentialLoads()
    {
        const ArchitectureDescriptionPtr guest(new RiscvArchitecture(
                    RiscvInstructionSet::RISCV_RV64, 128, false));
        A64Lowering lowering;
        const ArchitectureDescriptionPtr target = lowering.getTarget();
        const uint widths[] = { 32, 64 };
        for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
        {
            SemanticLoweredBlock sequential;
            SemanticLoweredBlock relaxed;
            lowerGuestLoad(guest, target, widths[w], SemanticOperation::ORDER_SEQUENTIAL,
                           sequential);
            lowerGuestLoad(guest, target, widths[w], SemanticOperation::ORDER_RELAXED, relaxed);

            TESTS_ASSERT(countWords(sequential, "dmb ish", false) == 1);
            const int barrier = firstWord(sequential, "dmb ish", false);
            const int acquire = firstWord(sequential, "ldar", true);
            TESTS_ASSERT(barrier >= 0);
            TESTS_ASSERT(acquire > barrier);
            TESTS_ASSERT(countWords(sequential, "ldar", true) == 1);
            for (int i = barrier + 1; i < acquire; i++)
                TESTS_ASSERT(!matchesWord(sequential, (uint)i, "st", true));

            TESTS_ASSERT(countWords(relaxed, "dmb", true) == 0);
            TESTS_ASSERT(countWords(relaxed, "ldar", true) == 0);
            TESTS_ASSERT(countWords(relaxed, "ldr", true) >= 1);
        }
    }

    // The 128 bit compare-exchange (cmpxchg16b): the exact words of both forms and every order
    void testWide128()
    {
        for (uint form = 0; form < 2; form++)
        {
            const bool lse = (form == 1);
            const ArmFeatureSet features = lse ? lseFeatures() : loopFeatures();
            for (uint o = 0; o < ORDERS; o++)
            {
                Lines lines;
                expectCompareExchange128(lines, kOrders[o], lse);
                checkLines(atomicBlock128(kOrders[o]), features, lines);
            }
        }
    }

    // The register scan of the group's words: a store exclusive status and an LSE operand
    // are checked on their own
    void testRegisterScan()
    {
        TESTS_ASSERT(m_scannedWords > 1000);
        TESTS_ASSERT(m_seenRegisters > 0);
        uint registers = 0;
        uint disallowed = 0;
        scanWord(assembled("swpalb w10, w11, [x16]", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 0);
        registers = 0;
        disallowed = 0;
        scanWord(assembled("stlxr w13, x20, [x16]", 0), 0, 28, 27, registers, disallowed);
        TESTS_ASSERT(registers == 3);
        TESTS_ASSERT(disallowed == 1);
    }

    TestObjectTestA64LoweringAtomic() : m_scannedWords(0), m_seenRegisters(0),
                                        m_checkedBlocks(0), m_checkedOpcodes(0) {}

    virtual void test()
    {
        testCoverage();
        testAllForms();
        testConstantOperand();
        testDefaultFeatures();
        testRefusals();
        testWide128();
        testRegisterScan();
        testSequentialLoads();
        testOpcodes();
        printf("A64 lowering atomic tests passed (%u blocks lowered, %u words scanned, "
               "%u opcode checks)\n", (unsigned)m_checkedBlocks, (unsigned)m_scannedWords,
               (unsigned)m_checkedOpcodes);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The words scanned by the register check, the register tokens seen, the blocks checked
    uint m_scannedWords;
    uint m_seenRegisters;
    uint m_checkedBlocks;
    uint m_checkedOpcodes;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringAtomic g_globalTestA64LoweringAtomic;
