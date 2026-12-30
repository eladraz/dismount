/*
 * TestRV64LoweringAtomic.cpp
 *
 * Tests of the atomic group of the RV64 lowering (RV64LoweringAtomic.cpp): the
 * exchange, the compare-exchange and the read-modify-write of every combine
 * operation, at 8, 16, 32 and 64 bits, with each memory order.
 *
 *   - the coverage: the predicate over the operations and the types, and the
 *     refusals (a 128 bit compare-exchange, a combine which is not lowered);
 *   - the exact words of the 32 and 64 bit forms (one AMO, or the LR/SC loop of
 *     the compare-exchange) and of the 8 bit exchange (the masked loop), at the
 *     base set and at the Zba and Zbb set, against RiscvAssemblerStream (the
 *     oracle) of the text written here. The masked loops of the other forms are
 *     checked by their instruction fields: the LR and SC count, their aq and rl
 *     bits, no AMO, and the fence of a sequential order;
 *   - the behaviour: each form on its own block is run through the
 *     SemanticInterpreter (the oracle) and through the lowered code, on the
 *     native backend (riscv64 Linux only; elsewhere it prints SKIP) and on the
 *     lift-back backend (every host), at the base and the hardware feature set.
 *     The old value and the window must match. The counts are asserted.
 *
 * The stress of the atomics across harts and the litmus tests are not part of
 * this suite: they are a separate one.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "../Source/dismount/proc/riscv/RV64BlockLowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

using loweringdiff::STATE_BUFFER_SIZE;
using loweringdiff::STATE_CLEAR_SIZE;

namespace {

// The window of the behaviour runs: the guest addresses are in [ATOMIC_BASE,
// ATOMIC_BASE + ATOMIC_WINDOW)
const uint64 ATOMIC_BASE = 0x4000ULL;
const uint ATOMIC_WINDOW = 0x100;

// The samples of each form: the directed values first, then the random ones
const uint SAMPLES = 24;
const uint DIRECTED = 14;

// The forms: the exchange, the compare-exchange and the ten combine operations
// of the read-modify-write, at 8, 16, 32 and 64 bits, with the five orders
const uint KINDS = 12;
const uint WIDTHS = 4;
const uint ORDERS = 5;
const uint FORMS = KINDS * WIDTHS * ORDERS;
const uint REQUIRED_CASES = FORMS * SAMPLES;

enum Kind { KIND_EXCHANGE, KIND_COMPARE, KIND_RMW };

const uint kWidths[WIDTHS] = { 8, 16, 32, 64 };
const SemanticOperation::MemoryOrder kOrders[ORDERS] = {
    SemanticOperation::ORDER_RELAXED, SemanticOperation::ORDER_ACQUIRE,
    SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE_RELEASE,
    SemanticOperation::ORDER_SEQUENTIAL };
const SemanticOperation::Operation kCombines[10] = {
    SemanticOperation::OP_ADD, SemanticOperation::OP_SUBTRACT,
    SemanticOperation::OP_AND, SemanticOperation::OP_AND_NOT,
    SemanticOperation::OP_OR, SemanticOperation::OP_XOR,
    SemanticOperation::OP_MINIMUM_SIGNED, SemanticOperation::OP_MINIMUM_UNSIGNED,
    SemanticOperation::OP_MAXIMUM_SIGNED, SemanticOperation::OP_MAXIMUM_UNSIGNED };

// One form of the table
struct Form {
    Kind m_kind;
    SemanticOperation::Operation m_combine;
    uint m_bits;
    SemanticOperation::MemoryOrder m_order;
};

// The form at index i of the table (the kinds, then the widths, then the orders)
Form formAt(uint i)
{
    Form form;
    const uint order = i % ORDERS;
    const uint width = (i / ORDERS) % WIDTHS;
    const uint kind = i / (ORDERS * WIDTHS);
    // The combine index of the read-modify-write: kind 2 + combine
    if (kind == 0)
    {
        form.m_kind = KIND_EXCHANGE;
        form.m_combine = SemanticOperation::OP_ADD;
    } else if (kind == 1)
    {
        form.m_kind = KIND_COMPARE;
        form.m_combine = SemanticOperation::OP_ADD;
    } else
    {
        form.m_kind = KIND_RMW;
        form.m_combine = kCombines[kind - 2];
    }
    form.m_bits = kWidths[width];
    form.m_order = kOrders[order];
    return form;
}

// The register map of the exact words: the state in s11, the base in s10, the
// temporaries at 0x300 + 16 * n (as the other RV64 suites)
class TestRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The guest registers of the behaviour runs (x5 address, x6 value, x7 expected,
// x28 replacement, x10 result)
uint guestRegister(uint n)
{
    return (uint)riscvdis::RISCV_REG_X0 + n;
}

// The features of the exact words: the base RV64GC, and with Zba and Zbb
RiscvFeatureSet baseFeatures()
{
    RiscvFeatureSet features;
    TESTS_ASSERT(features.parse("rv64gc"));
    return features;
}

RiscvFeatureSet zbbFeatures()
{
    RiscvFeatureSet features = baseFeatures();
    features.add(RiscvFeatures::FEAT_ZBA);
    features.add(RiscvFeatures::FEAT_ZBB);
    return features;
}

// The word of the text at an address (the oracle: RiscvAssemblerStream)
uint32 assembledAt(const char* text, uint64 address, const RiscvFeatureSet& features)
{
    uint32 encoding = 0;
    uint size = 0;
    try
    {
        RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64,
                                                  features, cString(text), address,
                                                  false, encoding, size);
    } catch (cException&)
    {
        fprintf(stderr, "TestRV64LoweringAtomic: the oracle refuses '%s'\n", text);
        throw;
    }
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

// True when the code is the words of the lines, line i at the address 0x1000 + 4 * i
bool sameAsText(const SemanticLoweredBlock& result, const char* const* lines,
                uint count, const RiscvFeatureSet& features)
{
    if (result.m_code.getSize() != 4 * count)
    {
        fprintf(stderr, "TestRV64LoweringAtomic: %u words, %u expected\n",
                (unsigned)(result.m_code.getSize() / 4), (unsigned)count);
        return false;
    }
    for (uint i = 0; i < count; i++)
    {
        const uint64 address = 0x1000 + 4 * i;
        const uint32 expected = assembledAt(lines[i], address, features);
        if (wordAt(result.m_code, i) != expected)
        {
            fprintf(stderr, "TestRV64LoweringAtomic: word %u differs from '%s': 0x%08x, "
                    "expected 0x%08x\n", (unsigned)i, lines[i],
                    (unsigned)wordAt(result.m_code, i), (unsigned)expected);
            return false;
        }
    }
    return true;
}

// The block of one form. With the registers, the operands are guest registers
// (for the behaviour runs); else temporaries (the exact words): the address is
// temporary 0, the value (or the expected value) temporary 1, the replacement
// temporary 2 of a compare-exchange, and the result the next one
SemanticBlock formBlock(const Form& form, bool withRegisters)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    const SemanticType type = SemanticType::integer(form.m_bits);
    const SemanticType address = SemanticType::integer(64);
    SemanticOperand addressOperand;
    SemanticOperand valueOperand;
    SemanticOperand replacementOperand;
    SemanticOperand resultOperand;
    if (withRegisters)
    {
        addressOperand = SemanticOperand::registerOperand(guestRegister(5), address);
        valueOperand = SemanticOperand::registerOperand(guestRegister(6), type);
        replacementOperand = SemanticOperand::registerOperand(guestRegister(28), type);
        resultOperand = SemanticOperand::registerOperand(guestRegister(10), type);
    } else
    {
        addressOperand = block.newTemporary(address);
        valueOperand = block.newTemporary(type);
        if (form.m_kind == KIND_COMPARE)
            replacementOperand = block.newTemporary(type);
        resultOperand = block.newTemporary(type);
    }
    if (form.m_kind == KIND_COMPARE)
    {
        SemanticInstruction instruction(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, type,
                                        resultOperand, addressOperand, valueOperand,
                                        replacementOperand);
        instruction.setMemoryOrder(form.m_order);
        block.append(instruction);
    } else
    {
        const SemanticOperation::Operation operation = (form.m_kind == KIND_EXCHANGE) ?
            SemanticOperation::OP_ATOMIC_EXCHANGE : SemanticOperation::OP_ATOMIC_RMW;
        SemanticInstruction instruction(operation, type, resultOperand, addressOperand,
                                        valueOperand);
        if (form.m_kind == KIND_RMW)
            instruction.setCombineOperation(form.m_combine);
        instruction.setMemoryOrder(form.m_order);
        block.append(instruction);
    }
    block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1004));
    return block;
}

// The mnemonic suffix of an AMO (its aq and rl bits) and of the LR and SC
const char* amoSuffix(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_ACQUIRE:
        return ".aq";
    case SemanticOperation::ORDER_RELEASE:
        return ".rl";
    case SemanticOperation::ORDER_ACQUIRE_RELEASE:
    case SemanticOperation::ORDER_SEQUENTIAL:
        return ".aqrl";
    default:
        return "";
    }
}

const char* lrSuffix(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_ACQUIRE:
        return ".aq";
    case SemanticOperation::ORDER_ACQUIRE_RELEASE:
    case SemanticOperation::ORDER_SEQUENTIAL:
        return ".aqrl";
    default:
        return "";
    }
}

const char* scSuffix(SemanticOperation::MemoryOrder order)
{
    switch (order)
    {
    case SemanticOperation::ORDER_RELEASE:
    case SemanticOperation::ORDER_SEQUENTIAL:
        return ".rl";
    case SemanticOperation::ORDER_ACQUIRE_RELEASE:
        return ".aqrl";
    default:
        return "";
    }
}

// The load of a value of 'bits' bits, zero extended
const char* loadOf(uint bits)
{
    switch (bits)
    {
    case 8:  return "lbu";
    case 16: return "lhu";
    case 32: return "lwu";
    default: return "ld";
    }
}

const char* storeOf(uint bits)
{
    switch (bits)
    {
    case 8:  return "sb";
    case 16: return "sh";
    case 32: return "sw";
    default: return "sd";
    }
}

// The AMO of a combine operation, and the operand change before the AMO
const char* amoName(SemanticOperation::Operation combine)
{
    switch (combine)
    {
    case SemanticOperation::OP_ADD:
    case SemanticOperation::OP_SUBTRACT:
        return "amoadd";
    case SemanticOperation::OP_AND:
    case SemanticOperation::OP_AND_NOT:
        return "amoand";
    case SemanticOperation::OP_OR:
        return "amoor";
    case SemanticOperation::OP_XOR:
        return "amoxor";
    case SemanticOperation::OP_MINIMUM_SIGNED:
        return "amomin";
    case SemanticOperation::OP_MAXIMUM_SIGNED:
        return "amomax";
    case SemanticOperation::OP_MINIMUM_UNSIGNED:
        return "amominu";
    default:
        return "amomaxu";
    }
}

// The fall-through jump of the block (auipc t6 + jalr, the reference is patched
// later, so its field is zero), appended to the lines
uint appendFallThrough(char text[][80], const char** lines, uint n)
{
    snprintf(text[n], 80, "auipc t6, 0");
    lines[n] = text[n];
    n++;
    snprintf(text[n], 80, "jalr zero, 0(t6)");
    lines[n] = text[n];
    return n + 1;
}

// The lines of a 32 or 64 bit form: the loads, the address, the operand change,
// the AMO or the LR/SC loop, and the store. Returns the number of lines
uint expectedWideLines(const Form& form, char text[][80], const char** lines)
{
    const uint bits = form.m_bits;
    const char* w = (bits == 32) ? "w" : "d";
    uint n = 0;
    snprintf(text[n], 80, "ld a0, -1280(s11)");
    n++;
    snprintf(text[n], 80, "%s a1, -1264(s11)", loadOf(bits));
    n++;
    if (form.m_kind == KIND_COMPARE)
    {
        // The expected value, and the replacement in a1 (the sc stores it)
        snprintf(text[1], 80, "%s a3, -1264(s11)", loadOf(bits));
        snprintf(text[2], 80, "%s a1, -1248(s11)", loadOf(bits));
        n = 3;
        snprintf(text[n++], 80, "add a0, s10, a0");
        if (bits == 32)
            snprintf(text[n++], 80, "addiw a3, a3, 0");
        const uint loop = n;
        snprintf(text[n++], 80, "lr.%s%s t3, (a0)", w, lrSuffix(form.m_order));
        // The mismatch exit is the word after the loop's branch (lr, bne, sc, bne):
        // the branches are pc relative (the offset of the word from the branch)
        const int toDone = 3 * 4;
        snprintf(text[n++], 80, "bne t3, a3, %d", toDone);
        snprintf(text[n++], 80, "sc.%s%s a5, a1, (a0)", w, scSuffix(form.m_order));
        const int backToLoop = -(int)((n - loop) * 4);
        snprintf(text[n++], 80, "bne a5, zero, %d", backToLoop);
        if (form.m_order == SemanticOperation::ORDER_SEQUENTIAL)
            snprintf(text[n++], 80, "fence rw, rw");
        snprintf(text[n++], 80, "%s t3, -1232(s11)", storeOf(bits));
    } else
    {
        snprintf(text[n++], 80, "add a0, s10, a0");
        if (form.m_kind == KIND_RMW && form.m_combine == SemanticOperation::OP_SUBTRACT)
            snprintf(text[n++], 80, "neg a1, a1");
        if (form.m_kind == KIND_RMW && form.m_combine == SemanticOperation::OP_AND_NOT)
            snprintf(text[n++], 80, "not a1, a1");
        const char* name = (form.m_kind == KIND_EXCHANGE) ? "amoswap" :
                           amoName(form.m_combine);
        snprintf(text[n++], 80, "%s.%s%s a2, a1, (a0)", name, w, amoSuffix(form.m_order));
        snprintf(text[n++], 80, "%s a2, -1248(s11)", storeOf(bits));
    }
    for (uint i = 0; i < n; i++)
        lines[i] = text[i];
    return appendFallThrough(text, lines, n);
}

// The lines of the 8 bit exchange, relaxed: the masked LR/SC loop
uint expectedByteExchangeLines(char text[][80], const char** lines)
{
    const char* table[] = {
        "ld a0, -1280(s11)", "lbu a1, -1264(s11)", "add a0, s10, a0",
        "andi t0, a0, -4", "andi t1, a0, 3", "slli t1, t1, 3",
        "addi a7, zero, 255", "sll a7, a7, t1", "not a7, a7",
        "lr.w t3, (t0)", "srl a2, t3, t1", "andi a2, a2, 255",
        "mv a6, a1", "andi a6, a6, 255", "sll a6, a6, t1",
        "and t4, t3, a7", "or t4, t4, a6", "sc.w a5, t4, (t0)",
        "bne a5, zero, -36", "sb a2, -1248(s11)" };
    const uint n = sizeof(table) / sizeof(table[0]);
    for (uint i = 0; i < n; i++)
    {
        snprintf(text[i], 80, "%s", table[i]);
        lines[i] = text[i];
    }
    return appendFallThrough(text, lines, n);
}

// The lowered block of a form for the exact words (base or hardware features)
SemanticLoweredBlock lowerForm(const Form& form, const RiscvFeatureSet& features)
{
    const SemanticBlock block = formBlock(form, false);
    RV64Lowering lowering;
    lowering.setFeatures(features);
    SemanticLoweredBlock result;
    lowering.lowerBlock(block, TestRegisterMap(), result);
    return result;
}

// The fields of an instruction word
bool isAmoOpcode(uint32 word) { return (word & 0x7F) == 0x2F; }
uint32 funct5Of(uint32 word) { return word >> 27; }
bool isFenceOpcode(uint32 word) { return (word & 0x7F) == 0x0F; }

// The coverage of the predicate and the refusals
class AtomicCoverage {
public:
    void run()
    {
        const SemanticType i8 = SemanticType::integer(8);
        const SemanticType i64 = SemanticType::integer(64);
        const SemanticType i128 = SemanticType::integer(128);
        const SemanticType f64 = SemanticType::floating(SemanticType::FLOAT_DOUBLE);
        TESTS_ASSERT(rv64lowering::isSupportedAtomic(SemanticOperation::OP_ATOMIC_EXCHANGE, i8));
        TESTS_ASSERT(rv64lowering::isSupportedAtomic(SemanticOperation::OP_ATOMIC_RMW, i64));
        TESTS_ASSERT(rv64lowering::isSupportedAtomic(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, i8));
        TESTS_ASSERT(!rv64lowering::isSupportedAtomic(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, i128));
        TESTS_ASSERT(!rv64lowering::isSupportedAtomic(SemanticOperation::OP_ATOMIC_RMW, f64));
        TESTS_ASSERT(!rv64lowering::isSupportedAtomic(SemanticOperation::OP_ADD, i64));
        TESTS_ASSERT(!rv64lowering::isSupportedAtomic(SemanticOperation::OP_LOAD_EXCLUSIVE, i64));

        // A combine operation which is not lowered is refused by the lowering
        Form form;
        form.m_kind = KIND_RMW;
        form.m_combine = SemanticOperation::OP_MULTIPLY;
        form.m_bits = 64;
        form.m_order = SemanticOperation::ORDER_RELAXED;
        const SemanticBlock block = formBlock(form, false);
        RV64Lowering lowering;
        SemanticLoweredBlock result;
        bool refused = false;
        try
        {
            lowering.lowerBlock(block, TestRegisterMap(), result);
        } catch (cException&)
        {
            refused = true;
        }
        TESTS_ASSERT(refused);
    }
};

// The exact words: the 32 and 64 bit forms, the 8 bit exchange, and the fields of
// the masked loops of the 8 and 16 bit forms
class AtomicWords {
public:
    void run()
    {
        const RiscvFeatureSet sets[2] = { baseFeatures(), zbbFeatures() };
        for (uint s = 0; s < 2; s++)
        {
            for (uint i = 0; i < FORMS; i++)
            {
                const Form form = formAt(i);
                if (form.m_bits < 32)
                    continue;
                char text[16][80];
                const char* lines[16];
                const uint count = expectedWideLines(form, text, lines);
                const SemanticLoweredBlock result = lowerForm(form, sets[s]);
                TESTS_ASSERT(sameAsText(result, lines, count, sets[s]));
                m_checked++;
            }
            // The 8 bit exchange, relaxed: the masked loop, line by line
            char text[24][80];
            const char* lines[24];
            const uint count = expectedByteExchangeLines(text, lines);
            Form form;
            form.m_kind = KIND_EXCHANGE;
            form.m_combine = SemanticOperation::OP_ADD;
            form.m_bits = 8;
            form.m_order = SemanticOperation::ORDER_RELAXED;
            const SemanticLoweredBlock result = lowerForm(form, sets[s]);
            TESTS_ASSERT(sameAsText(result, lines, count, sets[s]));
            m_checked++;
        }
        for (uint i = 0; i < FORMS; i++)
        {
            const Form form = formAt(i);
            if (form.m_bits >= 32)
                continue;
            checkMaskedFields(form);
            m_checked++;
        }
        // Per feature set: the wide forms and the 8 bit exchange; then the masked fields
        const uint wide = KINDS * 2 * ORDERS;
        TESTS_ASSERT(m_checked == 2 * (wide + 1) + wide);
    }

    uint getChecked() const { return m_checked; }

private:
    // The fields of a masked form: one LR and one SC, no AMO, the aq bit of the LR
    // and the rl bit of the SC as the order, and a fence rw,rw only after a
    // sequential order
    void checkMaskedFields(const Form& form)
    {
        const SemanticLoweredBlock result = lowerForm(form, baseFeatures());
        const uint words = result.m_code.getSize() / 4;
        uint lrs = 0;
        uint scs = 0;
        uint amos = 0;
        uint fences = 0;
        bool lrAq = false;
        bool scRl = false;
        for (uint i = 0; i < words; i++)
        {
            const uint32 word = wordAt(result.m_code, i);
            if (isAmoOpcode(word))
            {
                if (funct5Of(word) == 0x02)
                {
                    lrs++;
                    lrAq = ((word >> 26) & 1) != 0;
                } else if (funct5Of(word) == 0x03)
                {
                    scs++;
                    scRl = ((word >> 25) & 1) != 0;
                } else
                {
                    amos++;
                }
            } else if (isFenceOpcode(word) && (((word >> 20) & 0xFF) == 0x33))
            {
                fences++;
            }
        }
        const SemanticOperation::MemoryOrder order = form.m_order;
        const bool acquire = (order == SemanticOperation::ORDER_ACQUIRE) ||
                             (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
                             (order == SemanticOperation::ORDER_SEQUENTIAL);
        const bool release = (order == SemanticOperation::ORDER_RELEASE) ||
                             (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
                             (order == SemanticOperation::ORDER_SEQUENTIAL);
        const bool sequential = (order == SemanticOperation::ORDER_SEQUENTIAL);
        TESTS_ASSERT(amos == 0);
        // A 16 bit loop has a second LR: the odd-address check, which is
        // "andi a5, a0, 1; beq a5, zero, +8; lr.w t3, (a0)" ahead of the loop
        TESTS_ASSERT(lrs == ((form.m_bits == 16) ? 2U : 1U));
        if (form.m_bits == 16)
        {
            const uint32 test = assembledAt("andi a5, a0, 1", 0x1000, baseFeatures());
            uint found = words;
            for (uint i = 0; i < words; i++)
            {
                if (wordAt(result.m_code, i) == test)
                {
                    found = i;
                    break;
                }
            }
            TESTS_ASSERT(found + 2 < words);
            const uint64 branchAddress = 0x1000 + 4 * (found + 1);
            TESTS_ASSERT(wordAt(result.m_code, found + 1) ==
                         assembledAt("beq a5, zero, 8", branchAddress, baseFeatures()));
            const uint32 lr = wordAt(result.m_code, found + 2);
            TESTS_ASSERT(((lr >> 27) == 0x02) && (((lr >> 15) & 31) == 10));
        }
        TESTS_ASSERT(scs == 1);
        TESTS_ASSERT(lrAq == acquire);
        TESTS_ASSERT(scRl == release);
        TESTS_ASSERT(fences == (sequential ? 1U : 0U));
    }

    uint m_checked;
public:
    AtomicWords() : m_checked(0) {}
};

// The behaviour: the window of one sample, the interpreter's memory
class WindowMemory : public SemanticMemory {
public:
    explicit WindowMemory(const uint8* window)
    {
        memcpy(m_bytes, window, ATOMIC_WINDOW);
    }
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(buffer, m_bytes + (address - ATOMIC_BASE), size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (!inWindow(address, size))
            return false;
        memcpy(m_bytes + (address - ATOMIC_BASE), buffer, size);
        return true;
    }
    uint8 m_bytes[ATOMIC_WINDOW];
private:
    static bool inWindow(uint64 address, uint size)
    {
        return (address >= ATOMIC_BASE) && (address - ATOMIC_BASE + size <= ATOMIC_WINDOW);
    }
};

// The state buffer of the backends (over-allocated: the aligned part is used)
uint8 gStateRaw[STATE_BUFFER_SIZE + 16];

uint8* alignedState()
{
    return reinterpret_cast<uint8*>((((uintptr_t)gStateRaw) + 15) & ~(uintptr_t)15);
}

// The next value of a xorshift generator
uint64 nextRandom(uint64& state)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

// The value of 'bits' bits (the mask of the width)
uint64 maskOf(uint64 value, uint bits)
{
    return (bits == 64) ? value : (value & ((1ULL << bits) - 1));
}

// The behaviour of every form on one backend: the samples of each form are run
// through the interpreter and through the lowered code
class BehaviourRun {
public:
    BehaviourRun(loweringdiff::LoweringBackend& backend, const char* label) :
        m_backend(backend), m_label(label), m_run(0), m_failed(0) {}

    void run()
    {
        ArchitectureDescriptionPtr guest(new RiscvArchitecture(RiscvInstructionSet::RISCV_RV64, 128, false));
        m_guest = guest;
        uint64 seed = 0x9E3779B97F4A7C15ULL;
        for (uint i = 0; i < FORMS; i++)
        {
            const Form form = formAt(i);
            const SemanticBlock block = formBlock(form, true);
            SemanticBlock legalized(block);
            SemanticLegalizer legalizer(m_guest, m_backend.target());
            legalizer.legalize(legalized);
            SemanticLoweredBlock lowered;
            cString refusal;
            if (!m_backend.lower(legalized, m_layout, lowered, refusal))
            {
                cSArray<char> message = refusal.getASCIIstring();
                fprintf(stderr, "TestRV64LoweringAtomic: %s: the block is refused: %s\n",
                        m_label, message.getBuffer());
                m_failed++;
                continue;
            }
            for (uint s = 0; s < SAMPLES; s++)
                runSample(block, lowered, form, s, seed);
        }
        if (m_failed != 0 || m_run != REQUIRED_CASES)
            fprintf(stderr, "TestRV64LoweringAtomic: %s: %llu run, %llu failed\n",
                    m_label, (unsigned long long)m_run, (unsigned long long)m_failed);
    }

    uint64 getRun() const { return m_run; }
    uint64 getFailed() const { return m_failed; }

private:
    // One sample of a form: the address, the operands and the window of the sample
    void runSample(const SemanticBlock& block, const SemanticLoweredBlock& lowered,
                   const Form& form, uint sample, uint64& seed)
    {
        const uint bits = form.m_bits;
        const uint width = bits / 8;
        uint8 window[ATOMIC_WINDOW];
        for (uint i = 0; i < ATOMIC_WINDOW; i++)
            window[i] = (uint8)nextRandom(seed);
        uint offset = (uint)(nextRandom(seed) % (ATOMIC_WINDOW - 8));
        offset &= ~(width - 1);
        const uint64 address = ATOMIC_BASE + offset;
        uint64 current = 0;
        memcpy(&current, window + offset, width);

        const uint64 directed[DIRECTED] = { 0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF,
            0x7FFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL, 0x7FFFFFFFFFFFFFFFULL,
            0x8000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL };
        const uint64 value = maskOf((sample < DIRECTED) ? directed[sample] :
                                    nextRandom(seed), bits);
        // The compare-exchange: half of the samples match the memory
        uint64 expected = maskOf(nextRandom(seed), bits);
        if ((form.m_kind == KIND_COMPARE) && ((sample % 2) == 0))
            expected = current;
        const uint64 replacement = maskOf(nextRandom(seed), bits);

        // The interpreter (the oracle)
        WindowMemory memory(window);
        SemanticInterpreter interpreter(m_guest, memory);
        interpreter.setRegister(guestRegister(5), SemanticValue(address));
        interpreter.setRegister(guestRegister(6), SemanticValue(value));
        interpreter.setRegister(guestRegister(7), SemanticValue(expected));
        interpreter.setRegister(guestRegister(28), SemanticValue(replacement));
        interpreter.setRegister(guestRegister(10), SemanticValue(0));
        m_run++;
        if (interpreter.run(block) != SemanticInterpreter::EXIT_FALL_THROUGH)
        {
            fail("the interpreter does not fall through");
            return;
        }
        const uint64 oracleOld = maskOf(interpreter.getRegister(guestRegister(10)).getWord(0), bits);

        // The lowered code: the state holds the operands, the window is a copy
        uint8* state = alignedState();
        memset(state, 0, STATE_CLEAR_SIZE);
        const uint64 values[5] = { address, value, expected, replacement, 0 };
        const uint numbers[5] = { 5, 6, 7, 28, 10 };
        for (uint r = 0; r < 5; r++)
            memcpy(state + m_layout.getStateOffset(guestRegister(numbers[r])), &values[r], 8);
        uint8 copy[ATOMIC_WINDOW];
        memcpy(copy, window, ATOMIC_WINDOW);
        loweringdiff::RowMemory memory2(copy, ATOMIC_WINDOW, ATOMIC_BASE);
        const loweringdiff::RunResult result = m_backend.run(lowered, state, memory2);
        if (!result.m_ran || (result.m_error != NULL))
        {
            fail("the code doesn't run");
            return;
        }
        uint64 native = 0;
        memcpy(&native, state + m_layout.getStateOffset(guestRegister(10)), 8);
        native = maskOf(native, bits);
        if (native != oracleOld)
        {
            fprintf(stderr, "TestRV64LoweringAtomic: %s: old value differs: lowered "
                    "0x%llx, interpreter 0x%llx\n", m_label,
                    (unsigned long long)native, (unsigned long long)oracleOld);
            m_failed++;
            return;
        }
        if (memcmp(copy, memory.m_bytes, ATOMIC_WINDOW) != 0)
            fail("the window differs");
    }

    void fail(const char* text)
    {
        fprintf(stderr, "TestRV64LoweringAtomic: %s: %s\n", m_label, text);
        m_failed++;
    }

    loweringdiff::LoweringBackend& m_backend;
    const char* m_label;
    ArchitectureDescriptionPtr m_guest;
    loweringdiff::RiscvRv64StateLayout m_layout;
    uint64 m_run;
    uint64 m_failed;
};

// One backend configuration of the behaviour runs. The native backend is only
// available on riscv64 Linux: elsewhere it prints the SKIP reason and runs nothing
void runBackend(loweringdiff::LoweringBackend& backend, const char* label)
{
    cString whyNot;
    if (!backend.available(whyNot))
    {
        cSArray<char> message = whyNot.getASCIIstring();
        printf("%s: SKIP: %s\n", label, message.getBuffer());
        return;
    }
    BehaviourRun behaviour(backend, label);
    behaviour.run();
    printf("%s: %llu cases, %llu failed\n", label, (unsigned long long)behaviour.getRun(),
           (unsigned long long)behaviour.getFailed());
    TESTS_ASSERT(behaviour.getFailed() == 0);
    TESTS_ASSERT(behaviour.getRun() == REQUIRED_CASES);
}

class TestObjectTestRV64LoweringAtomic : public cTestObject {
public:
    virtual void test()
    {
        AtomicCoverage coverage;
        coverage.run();
        AtomicWords words;
        words.run();

        loweringdiff::RV64NativeBackend native;
        native.setFeatures(zbbFeatures());
        runBackend(native, "atomic rv64 native");
        native.setFeatures(baseFeatures());
        runBackend(native, "atomic rv64-base native");

        loweringdiff::RV64LiftBackBackend liftBack;
        liftBack.setFeatures(zbbFeatures());
        runBackend(liftBack, "atomic rv64 lift-back");
        liftBack.setFeatures(baseFeatures());
        runBackend(liftBack, "atomic rv64-base lift-back");
        printf("RV64 lowering atomic tests passed\n");
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringAtomic g_globalTestRV64LoweringAtomic;
