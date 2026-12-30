/*
 * TestRV64LoweringLitmus.cpp
 *
 * The memory ordering of the RV64 lowering of the TSO guest blocks.
 *
 *   - The structural fence scan (every host). The lowered words of each block are
 *     decoded into tokens (a fence with its predecessor and successor sets, a load,
 *     a store, an AMO with its aq and rl bits; only the accesses through a0, the
 *     guest address register, count). The IR of the legalized block gives the
 *     expected tokens: its OP_FENCE sets and its memory operations, with the orders
 *     of the atomics. The lowered words must give the same sequence. The TSO
 *     requirements of the litmus blocks are checked on the tokens too (the store
 *     order of the writer, the load order of the reader, the sequential exchange of
 *     the store buffering block), and a weak block (no fence) must not match them.
 *
 *   - The litmus tests (riscv64 Linux only; SKIP elsewhere). Two host threads run
 *     the lowered blocks of the two threads of a test, one iteration at a time, on
 *     the native backend, with the base feature set and with Zba and Zbb.
 *       store buffering: thread 0 "exchange X with 1 (sequential); r0 = [Y]", thread
 *       1 the same with X and Y swapped. The TSO guest must never give r0 = r1 = 0.
 *       The control is the same block without the locked exchange and without the
 *       TSO fences (a weak RISC-V guest): the 00 outcome is the forbidden one for
 *       the TSO guest, so the control shows whether the hardware reorders at all.
 *       message passing: the writer stores the data then the flag; the reader loads
 *       the flag then the data. The TSO guest must never see flag = 1 and data = 0.
 *       The control is the weak RISC-V guest with the same blocks.
 *     A control which never shows the outcome is reported as a NOTE: it is then the
 *     hardware that does not reorder, not the test.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/os/atomic.h"
#include "xStl/os/thread.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RV64Lowering.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringDifferential.h"
#include "LoweringBackendRv64.h"

using loweringdiff::STATE_BUFFER_SIZE;
using loweringdiff::STATE_CLEAR_SIZE;

namespace {

// The window of the litmus: the shared words X and Y, and the results R0 and R1
const uint64 ADDRESS_X = 0x1000;
const uint64 ADDRESS_Y = 0x1040;
const uint64 ADDRESS_R0 = 0x1100;
const uint64 ADDRESS_R1 = 0x1140;

// The token codes of the fence scan. A fence token is TOKEN_FENCE | pred << 4 | succ,
// with the RISC-V iorw fields (bit 0 W, bit 1 R); an AMO is TOKEN_AMO | aq << 1 | rl
const uint TOKEN_NONE = 0xFFFF;
const uint TOKEN_LOAD = 0x01;
const uint TOKEN_STORE = 0x02;
const uint TOKEN_FENCE = 0x100;
const uint TOKEN_AMO = 0x200;
// The load-reserved and store-conditional, which the scanned blocks never contain
const uint TOKEN_LR = 0x400;
const uint TOKEN_SC = 0x401;
const uint TOKEN_MAX = 256;

const uint RISCV_R = 2;
const uint RISCV_W = 1;

// The register map of the lowered blocks: state s11, memory base s10, the temporaries
// at 0x300 + 16 * n (as the other RV64 suites)
class LitmusRegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const { return 0x100 + 8 * guestRegister; }
    virtual uint getStateRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 27; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x300 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return (uint)riscvdis::RISCV_REG_X0 + 26; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }
};

// The features of the lowering: the base RV64GC, and with Zba and Zbb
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

// A list of tokens (fixed capacity: the blocks are small)
struct TokenList {
    TokenList() : m_count(0) {}
    void add(uint token)
    {
        TESTS_ASSERT(m_count < TOKEN_MAX);
        m_tokens[m_count++] = token;
    }
    uint m_count;
    uint m_tokens[TOKEN_MAX];
};

bool sameTokens(const TokenList& a, const TokenList& b)
{
    if (a.m_count != b.m_count)
        return false;
    for (uint i = 0; i < a.m_count; i++)
    {
        if (a.m_tokens[i] != b.m_tokens[i])
            return false;
    }
    return true;
}

void printTokens(const char* label, const TokenList& list)
{
    fprintf(stderr, "  %s:", label);
    for (uint i = 0; i < list.m_count; i++)
        fprintf(stderr, " %03llx", (unsigned long long)list.m_tokens[i]);
    fprintf(stderr, "\n");
}

// The token of a fence set of the IR: FENCE_BEFORE_* orders the accesses before the
// fence (pred), FENCE_AFTER_* the ones after it (succ)
uint irFenceToken(uint access)
{
    uint pred = 0;
    uint succ = 0;
    if (access & SemanticOperation::FENCE_BEFORE_LOADS)
        pred |= RISCV_R;
    if (access & SemanticOperation::FENCE_BEFORE_STORES)
        pred |= RISCV_W;
    if (access & SemanticOperation::FENCE_AFTER_LOADS)
        succ |= RISCV_R;
    if (access & SemanticOperation::FENCE_AFTER_STORES)
        succ |= RISCV_W;
    return TOKEN_FENCE | (pred << 4) | succ;
}

// The AMO token of an order: acquire is aq, release is rl, the others both
uint irAmoToken(SemanticOperation::MemoryOrder order)
{
    const bool aq = (order == SemanticOperation::ORDER_ACQUIRE) ||
                    (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
                    (order == SemanticOperation::ORDER_SEQUENTIAL);
    const bool rl = (order == SemanticOperation::ORDER_RELEASE) ||
                    (order == SemanticOperation::ORDER_ACQUIRE_RELEASE) ||
                    (order == SemanticOperation::ORDER_SEQUENTIAL);
    return TOKEN_AMO | ((aq ? 1U : 0U) << 1) | (rl ? 1U : 0U);
}

// The tokens of the IR of a legalized block (the expected sequence)
void irTokens(const SemanticBlock& block, TokenList& list)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        const SemanticOperation::Operation operation = (*i).getOperation();
        if (operation == SemanticOperation::OP_FENCE)
            list.add(irFenceToken((*i).getFenceAccess()));
        else if (operation == SemanticOperation::OP_LOAD)
            list.add(TOKEN_LOAD);
        else if (operation == SemanticOperation::OP_STORE)
            list.add(TOKEN_STORE);
        else if ((operation == SemanticOperation::OP_ATOMIC_EXCHANGE) ||
                 (operation == SemanticOperation::OP_ATOMIC_RMW) ||
                 (operation == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE))
            list.add(irAmoToken((*i).getMemoryOrder()));
    }
}

// The little endian word at 'index' of a code buffer
uint32 wordAt(const cBuffer& code, uint index)
{
    uint32 word = 0;
    for (uint b = 0; b < 4; b++)
        word |= (uint32)code[4 * index + b] << (8 * b);
    return word;
}

// The token of one lowered word (TOKEN_NONE for the words that are not scanned). Only
// the accesses through a0 count: the guest address register of the lowering
uint machineToken(uint32 word)
{
    const uint opcode = word & 0x7F;
    const uint funct3 = (word >> 12) & 7;
    if ((opcode == 0x0F) && (funct3 == 0))
        return TOKEN_FENCE | (((word >> 24) & 0xF) << 4) | ((word >> 20) & 0xF);
    const uint rs1 = (word >> 15) & 31;
    if (rs1 != 10)
        return TOKEN_NONE;
    if (opcode == 0x03)
        return TOKEN_LOAD;
    if (opcode == 0x23)
        return TOKEN_STORE;
    if (opcode == 0x2F)
    {
        const uint funct5 = word >> 27;
        if (funct5 == 0x02)
            return TOKEN_LR;
        if (funct5 == 0x03)
            return TOKEN_SC;
        return TOKEN_AMO | (((word >> 26) & 1) << 1) | ((word >> 25) & 1);
    }
    return TOKEN_NONE;
}

void machineTokens(const SemanticLoweredBlock& code, TokenList& list)
{
    const uint words = code.m_code.getSize() / 4;
    for (uint i = 0; i < words; i++)
    {
        const uint token = machineToken(wordAt(code.m_code, i));
        if (token != TOKEN_NONE)
            list.add(token);
    }
}

// A guest block of the litmus tests: the exchange (sequential, a TSO locked operation)
// or the plain store of 'mine' with 1, then the load of 'other' stored to 'result'
SemanticBlock buildSbThread(OpcodeSubsystems::DisassemblerType guest, bool lockedExchange,
                            uint64 mine, uint64 other, uint64 result)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    if (lockedExchange)
    {
        const SemanticOperand old = block.newTemporary(i32);
        SemanticInstruction exchange(SemanticOperation::OP_ATOMIC_EXCHANGE, i32, old,
                                     SemanticOperand::immediate((int64)mine, i64),
                                     SemanticOperand::immediate(1, i32));
        exchange.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        block.append(exchange);
    } else
    {
        block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                         SemanticOperand::immediate((int64)mine, i64),
                                         SemanticOperand::immediate(1, i32)));
    }
    const SemanticOperand seen = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, seen,
                                     SemanticOperand::immediate((int64)other, i64)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)result, i64), seen));
    return block;
}

// The message passing writer: the data, then the flag (plain stores of 1)
SemanticBlock buildWriter(OpcodeSubsystems::DisassemblerType guest, uint64 data, uint64 flag)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)data, i64),
                                     SemanticOperand::immediate(1, i32)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)flag, i64),
                                     SemanticOperand::immediate(1, i32)));
    return block;
}

// The message passing reader: the flag, then the data (plain loads), each stored to its
// result word after both loads
SemanticBlock buildReader(OpcodeSubsystems::DisassemblerType guest, uint64 data, uint64 flag,
                          uint64 seenFlag, uint64 seenData)
{
    SemanticBlock block(guest);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    const SemanticOperand loadedFlag = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, loadedFlag,
                                     SemanticOperand::immediate((int64)flag, i64)));
    const SemanticOperand loadedData = block.newTemporary(i32);
    block.append(SemanticInstruction(SemanticOperation::OP_LOAD, i32, loadedData,
                                     SemanticOperand::immediate((int64)data, i64)));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)seenFlag, i64),
                                     loadedFlag));
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                     SemanticOperand::immediate((int64)seenData, i64),
                                     loadedData));
    return block;
}

// Store buffering of an ARM64 guest with the ordered accesses of
// C++ seq_cst on AArch64: 'stlr X' (ORDER_RELEASE store) then 'ldar Y'
// (ORDER_ACQUIRE load), or the read of an acquire atomic (swpa, casa, ldadda,
// ldaddab). ARMv8 forbids r0 = r1 = 0 (a store-release is ordered before a
// later RCsc acquire read). The control uses ldapr
// (ORDER_ACQUIRE_PROCESSOR_CONSISTENT, RCpc), where 00 is allowed. Also the
// SEQUENTIAL/SEQUENTIAL pair (fence rw,rw before the load), which must give 0.
// The second access of an ordered block: a load, or the read of an atomic (the
// exchange, the add of zero, or a compare-exchange whose expected value never
// matches, so it writes nothing); the old value is the one the block stores
enum SecondAccess { SECOND_LOAD, SECOND_SWAP, SECOND_RMW_ADD, SECOND_CAS };

SemanticBlock buildOrderedSb(uint64 mine, uint64 other, uint64 result,
                             SemanticOperation::MemoryOrder storeOrder,
                             SemanticOperation::MemoryOrder loadOrder,
                             SecondAccess second = SECOND_LOAD, uint bits = 32)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
    const SemanticType i32 = SemanticType::integer(32);
    const SemanticType i64 = SemanticType::integer(64);
    const SemanticType t = SemanticType::integer(bits);
    SemanticInstruction store(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                              SemanticOperand::immediate((int64)mine, i64),
                              SemanticOperand::immediate(1, i32));
    store.setMemoryOrder(storeOrder);
    block.append(store);
    const SemanticOperand seen = block.newTemporary(t);
    if (second == SECOND_LOAD)
    {
        SemanticInstruction load(SemanticOperation::OP_LOAD, t, seen,
                                 SemanticOperand::immediate((int64)other, i64));
        load.setMemoryOrder(loadOrder);
        block.append(load);
    } else if (second == SECOND_SWAP)
    {
        SemanticInstruction swap(SemanticOperation::OP_ATOMIC_EXCHANGE, t, seen,
                                 SemanticOperand::immediate((int64)other, i64),
                                 SemanticOperand::immediate(0, t));
        swap.setMemoryOrder(loadOrder);
        block.append(swap);
    } else if (second == SECOND_RMW_ADD)
    {
        SemanticInstruction rmw(SemanticOperation::OP_ATOMIC_RMW, t, seen,
                                SemanticOperand::immediate((int64)other, i64),
                                SemanticOperand::immediate(0, t));
        rmw.setCombineOperation(SemanticOperation::OP_ADD);
        rmw.setMemoryOrder(loadOrder);
        block.append(rmw);
    } else
    {
        SemanticInstruction cas(SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE, t, seen,
                                SemanticOperand::immediate((int64)other, i64),
                                SemanticOperand::immediate(7, t),
                                SemanticOperand::immediate(9, t));
        cas.setMemoryOrder(loadOrder);
        block.append(cas);
    }
    block.append(SemanticInstruction(SemanticOperation::OP_STORE, t, SemanticOperand(),
                                     SemanticOperand::immediate((int64)result, i64), seen));
    return block;
}

// Legalize a block as a guest of 'guest' for the RV64 target, lower it with 'features',
// and return the IR tokens of the legalized block and the tokens of the lowered words
void tokensOf(const SemanticBlock& block, const ArchitectureDescriptionPtr& guest,
              const RiscvFeatureSet& features, TokenList& expected, TokenList& actual)
{
    RV64Lowering lowering;
    lowering.setFeatures(features);
    SemanticBlock legalized(block);
    SemanticLegalizer legalizer(guest, lowering.getTarget());
    legalizer.legalize(legalized);
    irTokens(legalized, expected);
    SemanticLoweredBlock code;
    lowering.lowerBlock(legalized, LitmusRegisterMap(), code);
    machineTokens(code, actual);
}

// The guests: the TSO x86-64 guest (the legalizer adds the TSO fences), and the weak
// RISC-V guest (RVWMO: the legalizer adds none)
ArchitectureDescriptionPtr tsoGuest()
{
    return ArchitectureDescriptionPtr(new AMD64Architecture());
}

ArchitectureDescriptionPtr weakGuest()
{
    return ArchitectureDescriptionPtr(new RiscvArchitecture(RiscvInstructionSet::RISCV_RV64,
                                                            128, false));
}

// The fence scan of the TSO blocks of the litmus tests and of single operations, with
// the features given: the lowered words are the IR, token by token
class StructuralScan {
public:
    explicit StructuralScan(const RiscvFeatureSet& features) :
        m_features(features), m_checked(0) {}

    void run()
    {
        scanStoreBuffering();
        scanMessagePassing();
        scanSingleAccesses();
        scanOrders();
        scanWeakIsDifferent();
        scanAcquireLoads();
    }

    uint getChecked() const { return m_checked; }

private:
    // The locked exchange then the load: the AMO has aq and rl (sequential), and the
    // load follows it
    void scanStoreBuffering()
    {
        for (uint thread = 0; thread < 2; thread++)
        {
            const uint64 mine = (thread == 0) ? ADDRESS_X : ADDRESS_Y;
            const uint64 other = (thread == 0) ? ADDRESS_Y : ADDRESS_X;
            const uint64 result = (thread == 0) ? ADDRESS_R0 : ADDRESS_R1;
            const SemanticBlock block = buildSbThread(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                                      true, mine, other, result);
            TokenList expected;
            TokenList actual;
            tokensOf(block, tsoGuest(), m_features, expected, actual);
            check("store buffering, locked exchange", expected, actual);
            int amo = -1;
            int load = -1;
            for (uint i = 0; i < actual.m_count; i++)
            {
                if ((amo < 0) && (actual.m_tokens[i] == (TOKEN_AMO | 3)))
                    amo = (int)i;
                if ((amo >= 0) && (load < 0) && (actual.m_tokens[i] == TOKEN_LOAD))
                    load = (int)i;
            }
            TESTS_ASSERT((amo >= 0) && (load > amo));
        }
    }

    // The writer orders its two stores with a fence w,w; the reader orders its two
    // loads with a fence that starts with r (the TSO rules of the legalizer)
    void scanMessagePassing()
    {
        const SemanticBlock writer = buildWriter(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                                 ADDRESS_X, ADDRESS_Y);
        TokenList expected;
        TokenList actual;
        tokensOf(writer, tsoGuest(), m_features, expected, actual);
        check("message passing writer", expected, actual);
        TESTS_ASSERT(orderedBetween(actual, TOKEN_STORE, TOKEN_STORE, RISCV_W, RISCV_W));

        const SemanticBlock reader = buildReader(OpcodeSubsystems::DISASSEMBLER_AMD_64,
                                                 ADDRESS_X, ADDRESS_Y, ADDRESS_R0, ADDRESS_R1);
        tokensOf(reader, tsoGuest(), m_features, expected, actual);
        check("message passing reader", expected, actual);
        TESTS_ASSERT(orderedBetween(actual, TOKEN_LOAD, TOKEN_LOAD, RISCV_R, RISCV_R));
    }

    // A single TSO load and a single TSO store (the fences around them)
    void scanSingleAccesses()
    {
        const SemanticType i32 = SemanticType::integer(32);
        const SemanticType i64 = SemanticType::integer(64);
        SemanticBlock load(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        load.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
        const SemanticOperand value = load.newTemporary(i64);
        load.append(SemanticInstruction(SemanticOperation::OP_LOAD, i64, value,
                                        SemanticOperand::immediate(0x1000, i64)));
        TokenList expected;
        TokenList actual;
        tokensOf(load, tsoGuest(), m_features, expected, actual);
        check("TSO load", expected, actual);

        SemanticBlock store(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        store.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x401000), 4);
        store.append(SemanticInstruction(SemanticOperation::OP_STORE, i32, SemanticOperand(),
                                         SemanticOperand::immediate(0x1000, i64),
                                         SemanticOperand::immediate(1, i32)));
        tokensOf(store, tsoGuest(), m_features, expected, actual);
        check("TSO store", expected, actual);
    }

    // The exchange and the read-modify-write of 32 and 64 bits, with every order, on a
    // weak guest (no fence): one AMO, with the aq and rl bits of the order. An acquire
    // has the fence w,r of the lowering ahead of the AMO (the IR has none)
    void scanOrders()
    {
        const SemanticOperation::MemoryOrder orders[5] = {
            SemanticOperation::ORDER_RELAXED, SemanticOperation::ORDER_ACQUIRE,
            SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE_RELEASE,
            SemanticOperation::ORDER_SEQUENTIAL };
        const uint widths[2] = { 32, 64 };
        for (uint w = 0; w < 2; w++)
        {
            for (uint o = 0; o < 5; o++)
            {
                const SemanticType type = SemanticType::integer(widths[w]);
                const SemanticType address = SemanticType::integer(64);
                for (uint kind = 0; kind < 2; kind++)
                {
                    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_RISCV_64);
                    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64,
                                                                 0x401000), 4);
                    const SemanticOperand result = block.newTemporary(type);
                    SemanticInstruction instruction(
                        (kind == 0) ? SemanticOperation::OP_ATOMIC_EXCHANGE :
                                      SemanticOperation::OP_ATOMIC_RMW,
                        type, result, SemanticOperand::immediate(0x1000, address),
                        SemanticOperand::immediate(1, type));
                    if (kind == 1)
                        instruction.setCombineOperation(SemanticOperation::OP_ADD);
                    instruction.setMemoryOrder(orders[o]);
                    block.append(instruction);
                    TokenList irOnly;
                    TokenList expected;
                    TokenList actual;
                    tokensOf(block, weakGuest(), m_features, irOnly, actual);
                    if (orders[o] == SemanticOperation::ORDER_ACQUIRE)
                        expected.add(TOKEN_FENCE | (RISCV_W << 4) | RISCV_R);
                    for (uint i = 0; i < irOnly.m_count; i++)
                        expected.add(irOnly.m_tokens[i]);
                    check("atomic order", expected, actual);
                }
            }
        }
    }

    // The acquire loads of an ARM64 guest: an RCsc acquire (LDAR) has a fence
    // with W in its predecessor set and R in its successor set before the load,
    // so an earlier release store is performed first; an RCpc one (LDAPR) has none
    void scanAcquireLoads()
    {
        const ArchitectureDescriptionPtr arm = ArchitectureDescriptionFactory::getArchitecture(
                OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
        for (uint v = 0; v < 2; v++)
        {
            const bool rcsc = (v == 0);
            const SemanticBlock block = buildOrderedSb(0x1000, 0x1040, 0x1080,
                SemanticOperation::ORDER_RELEASE,
                rcsc ? SemanticOperation::ORDER_ACQUIRE :
                       SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT);
            RV64Lowering lowering;
            lowering.setFeatures(m_features);
            SemanticLoweredBlock lowered;
            lowering.lowerBlock(block, LitmusRegisterMap(), lowered);
            TokenList tokens;
            machineTokens(lowered, tokens);
            // The release store, then the load: a W to R fence in between
            TESTS_ASSERT(orderedBetween(tokens, TOKEN_STORE, TOKEN_LOAD,
                                        1 /* W */, 2 /* R */) == rcsc);
            m_checked++;
        }
    }

    // The weak control has no fence: its tokens must not match the TSO ones, or the
    // scan could not see a missing fence
    void scanWeakIsDifferent()
    {
        const SemanticBlock tso = buildSbThread(OpcodeSubsystems::DISASSEMBLER_AMD_64, false,
                                                ADDRESS_X, ADDRESS_Y, ADDRESS_R0);
        const SemanticBlock weak = buildSbThread(OpcodeSubsystems::DISASSEMBLER_RISCV_64, false,
                                                 ADDRESS_X, ADDRESS_Y, ADDRESS_R0);
        TokenList tsoExpected;
        TokenList tsoActual;
        tokensOf(tso, tsoGuest(), m_features, tsoExpected, tsoActual);
        TokenList weakExpected;
        TokenList weakActual;
        tokensOf(weak, weakGuest(), m_features, weakExpected, weakActual);
        TESTS_ASSERT(!sameTokens(tsoExpected, weakActual));
        m_checked++;
    }

    // True when the tokens hold a 'first' token, then a fence whose pred has the 'predBit'
    // and whose succ has the 'succBit', then a 'second' token
    static bool orderedBetween(const TokenList& list, uint first, uint second,
                               uint predBit, uint succBit)
    {
        for (uint i = 0; i < list.m_count; i++)
        {
            if (list.m_tokens[i] != first)
                continue;
            for (uint j = i + 1; j < list.m_count; j++)
            {
                const uint token = list.m_tokens[j];
                if (token == second)
                    break;
                if ((token & 0xFF00) != TOKEN_FENCE)
                    continue;
                const uint pred = (token >> 4) & 0xF;
                const uint succ = token & 0xF;
                if (((pred & predBit) != 0) && ((succ & succBit) != 0))
                {
                    for (uint k = j + 1; k < list.m_count; k++)
                    {
                        if (list.m_tokens[k] == second)
                            return true;
                    }
                    return false;
                }
            }
        }
        return false;
    }

    void check(const char* label, const TokenList& expected, const TokenList& actual)
    {
        if (!sameTokens(expected, actual))
        {
            fprintf(stderr, "TestRV64LoweringLitmus: %s: the lowered fences and accesses differ "
                    "from the IR\n", label);
            printTokens("IR", expected);
            printTokens("lowered", actual);
        }
        TESTS_ASSERT(sameTokens(expected, actual));
        m_checked++;
    }

    RiscvFeatureSet m_features;
    uint m_checked;
};

// The native litmus tests: two host threads, one generation of the two blocks at a time
#if defined(__riscv) && (__riscv_xlen == 64) && defined(__linux__)
#define RV64_LITMUS_HOST 1
#endif

#ifdef RV64_LITMUS_HOST
// The window of the native runs (LITMUS_BASE and LITMUS_WINDOW)
const uint64 LITMUS_BASE = 0x1000;
const uint LITMUS_WINDOW = 0x200;

// The iterations of one litmus run
const uint ITERATIONS = 1000000;
// The spin before a run is the low bits of a pseudo-random number: 0 to 63 iterations
const uint32 SPIN_MASK = 63;

// The window is 8 byte aligned; the state buffers of the two threads
uint64 gWindowStorage[LITMUS_WINDOW / 8];
uint8 gStateRaw[2][STATE_BUFFER_SIZE + 16];

// The generation the threads run, the last one each thread finished, and the sink of
// the spin loops (a volatile store, so that the loops are not removed)
volatile uint32 gGeneration = 0;
volatile uint32 gDone[2] = { 0, 0 };
volatile uint32 gSpinSink = 0;

uint8* litmusWindow()
{
    return reinterpret_cast<uint8*>(gWindowStorage);
}

uint8* alignedStateOf(uint8* raw)
{
    return reinterpret_cast<uint8*>((((uintptr_t)raw) + 15) & ~(uintptr_t)15);
}

// The 32 bit word of the window at a guest address
uint32 windowWord(uint64 address)
{
    uint32 value = 0;
    memcpy(&value, litmusWindow() + (address - LITMUS_BASE), 4);
    return value;
}

// Spin a pseudo-random number of iterations (0 to SPIN_MASK), xorshift32 on the seed
void spin(uint32& seed)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    for (uint32 s = 0; s < (seed & SPIN_MASK); s++)
        gSpinSink = s;
}

// One thread of a litmus: its backend (linked on the main thread), its block, its state
struct LitmusThread {
    loweringdiff::RV64NativeBackend* m_backend;
    const SemanticLoweredBlock* m_code;
    uint m_index;
    uint32 m_seed;
};

void* litmusRoutine(void* argument)
{
    LitmusThread& thread = *static_cast<LitmusThread*>(argument);
    uint8* state = alignedStateOf(gStateRaw[thread.m_index]);
    loweringdiff::RowMemory memory(litmusWindow(), LITMUS_WINDOW, LITMUS_BASE);
    for (uint32 generation = 1; generation <= ITERATIONS; generation++)
    {
        while (cAtomic::load(&gGeneration) < generation)
        {
        }
        spin(thread.m_seed);
        thread.m_backend->run(*thread.m_code, state, memory);
        cAtomic::store(&gDone[thread.m_index], generation);
    }
    return NULL;
}

// Lower a block of a guest on the backend (legalized for the RV64 target first)
bool lowerOn(loweringdiff::RV64NativeBackend& backend, const SemanticBlock& block,
             const ArchitectureDescriptionPtr& guest, SemanticLoweredBlock& code)
{
    SemanticBlock legalized(block);
    SemanticLegalizer legalizer(guest, backend.target());
    legalizer.legalize(legalized);
    cString refusal;
    const bool lowered = backend.lower(legalized, LitmusRegisterMap(), code, refusal);
    if (!lowered)
    {
        cSArray<char> message = refusal.getASCIIstring();
        fprintf(stderr, "TestRV64LoweringLitmus: the block is refused: %s\n", message.getBuffer());
    }
    return lowered;
}

// Run the two blocks ITERATIONS times on two host threads. Each generation clears the
// window, runs both blocks once, and reads the results (the words resultA and resultB).
// counts[a][b] is the number of generations with the results a and b
void runPair(loweringdiff::RV64NativeBackend& backend0, const SemanticLoweredBlock& code0,
             loweringdiff::RV64NativeBackend& backend1, const SemanticLoweredBlock& code1,
             uint64 resultA, uint64 resultB, uint counts[2][2], uint& values)
{
    // Link both blocks on this thread before the threads run them
    loweringdiff::RowMemory memory(litmusWindow(), LITMUS_WINDOW, LITMUS_BASE);
    memset(litmusWindow(), 0, LITMUS_WINDOW);
    TESTS_ASSERT(backend0.run(code0, alignedStateOf(gStateRaw[0]), memory).m_ran);
    TESTS_ASSERT(backend1.run(code1, alignedStateOf(gStateRaw[1]), memory).m_ran);

    cAtomic::store(&gGeneration, (uint32)0);
    cAtomic::store(&gDone[0], (uint32)0);
    cAtomic::store(&gDone[1], (uint32)0);

    LitmusThread threads[2];
    threads[0].m_backend = &backend0;
    threads[0].m_code = &code0;
    threads[0].m_index = 0;
    threads[0].m_seed = 0x9E3779B9u;
    threads[1].m_backend = &backend1;
    threads[1].m_code = &code1;
    threads[1].m_index = 1;
    threads[1].m_seed = 0x7F4A7C15u;
    cThread workers[2];
    workers[0].execute(litmusRoutine, &threads[0]);
    workers[1].execute(litmusRoutine, &threads[1]);

    for (uint a = 0; a < 2; a++)
    {
        for (uint b = 0; b < 2; b++)
            counts[a][b] = 0;
    }
    values = 0;
    for (uint32 generation = 1; generation <= ITERATIONS; generation++)
    {
        memset(litmusWindow(), 0, LITMUS_WINDOW);
        cAtomic::store(&gGeneration, generation);
        while ((cAtomic::load(&gDone[0]) < generation) || (cAtomic::load(&gDone[1]) < generation))
        {
        }
        const uint32 a = windowWord(resultA);
        const uint32 b = windowWord(resultB);
        if ((a > 1) || (b > 1))
            values++;
        counts[a & 1][b & 1]++;
    }
    workers[0].wait();
    workers[1].wait();
}

// The litmus of one feature set. The TSO guest must show no forbidden outcome; the weak
// control (no fence, RVWMO guest) is run beside it, and a control of zero is a NOTE
#ifdef RV64_LITMUS_HOST
void runLitmusSet(const char* set, const RiscvFeatureSet& features)
{
    // Store buffering: forbidden r0 = r1 = 0 for the TSO guest
    for (uint weak = 0; weak < 2; weak++)
    {
        loweringdiff::RV64NativeBackend backend0;
        loweringdiff::RV64NativeBackend backend1;
        backend0.setFeatures(features);
        backend1.setFeatures(features);
        const OpcodeSubsystems::DisassemblerType guest = weak ?
            OpcodeSubsystems::DISASSEMBLER_RISCV_64 : OpcodeSubsystems::DISASSEMBLER_AMD_64;
        const SemanticBlock block0 = buildSbThread(guest, !weak, ADDRESS_X, ADDRESS_Y, ADDRESS_R0);
        const SemanticBlock block1 = buildSbThread(guest, !weak, ADDRESS_Y, ADDRESS_X, ADDRESS_R1);
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        TESTS_ASSERT(lowerOn(backend0, block0, weak ? weakGuest() : tsoGuest(), code0));
        TESTS_ASSERT(lowerOn(backend1, block1, weak ? weakGuest() : tsoGuest(), code1));
        uint counts[2][2];
        uint values = 0;
        runPair(backend0, code0, backend1, code1, ADDRESS_R0, ADDRESS_R1, counts, values);
        printf("rv64 litmus store buffering (%s, %s): %llu iterations, r0 r1 = 00: %llu, "
               "01: %llu, 10: %llu, 11: %llu\n", set,
               weak ? "weak control, no fence" : "locked exchange, TSO guest",
               (unsigned long long)ITERATIONS, (unsigned long long)counts[0][0],
               (unsigned long long)counts[0][1], (unsigned long long)counts[1][0],
               (unsigned long long)counts[1][1]);
        TESTS_ASSERT(values == 0);
        if (!weak)
        {
            TESTS_ASSERT(counts[0][0] == 0);
        } else if (counts[0][0] == 0)
        {
            printf("NOTE: the weak store buffering control never showed 00 on this host\n");
        }
    }

    // Message passing: forbidden flag = 1, data = 0 for the TSO guest
    for (uint weak = 0; weak < 2; weak++)
    {
        loweringdiff::RV64NativeBackend backend0;
        loweringdiff::RV64NativeBackend backend1;
        backend0.setFeatures(features);
        backend1.setFeatures(features);
        const OpcodeSubsystems::DisassemblerType guest = weak ?
            OpcodeSubsystems::DISASSEMBLER_RISCV_64 : OpcodeSubsystems::DISASSEMBLER_AMD_64;
        const SemanticBlock writer = buildWriter(guest, ADDRESS_X, ADDRESS_Y);
        const SemanticBlock reader = buildReader(guest, ADDRESS_X, ADDRESS_Y,
                                                 ADDRESS_R0, ADDRESS_R1);
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        TESTS_ASSERT(lowerOn(backend0, writer, weak ? weakGuest() : tsoGuest(), code0));
        TESTS_ASSERT(lowerOn(backend1, reader, weak ? weakGuest() : tsoGuest(), code1));
        uint counts[2][2];
        uint values = 0;
        // counts[flag][data] of the reader
        runPair(backend0, code0, backend1, code1, ADDRESS_R0, ADDRESS_R1, counts, values);
        printf("rv64 litmus message passing (%s, %s): %llu iterations, flag data = 00: %llu, "
               "01: %llu, 10: %llu, 11: %llu\n", set,
               weak ? "weak control, no fence" : "TSO guest, legalizer fences",
               (unsigned long long)ITERATIONS, (unsigned long long)counts[0][0],
               (unsigned long long)counts[0][1], (unsigned long long)counts[1][0],
               (unsigned long long)counts[1][1]);
        TESTS_ASSERT(values == 0);
        if (!weak)
        {
            TESTS_ASSERT(counts[1][0] == 0);
        } else if (counts[1][0] == 0)
        {
            printf("NOTE: the weak message passing control never showed flag 1, data 0 here\n");
        }
    }
}
void runOrderedSbSet(const char* set, const RiscvFeatureSet& features)
{
    struct Variant { const char* m_name; SemanticOperation::MemoryOrder m_store;
                     SemanticOperation::MemoryOrder m_load; bool m_forbidden;
                     SecondAccess m_second; uint m_bits; };
    const Variant variants[] = {
        { "arm64 stlr;ldar (RELEASE;ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_LOAD, 32 },
        { "arm64 stlr;ldapr (RELEASE;ACQUIRE_PC, RCpc: 00 allowed)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE_PROCESSOR_CONSISTENT, false,
          SECOND_LOAD, 32 },
        { "arm64 stlr;ldadda 32 (RELEASE; rmw add ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_RMW_ADD, 32 },
        { "arm64 stlr;ldadda 64 (RELEASE; rmw add ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_RMW_ADD, 64 },
        { "arm64 stlr;casa 32 (RELEASE; cas ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_CAS, 32 },
        { "arm64 stlr;swpa 32 (RELEASE; swap ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_SWAP, 32 },
        { "arm64 stlr;ldaddab 8 (RELEASE; rmw add ACQUIRE, RCsc: 00 forbidden)",
          SemanticOperation::ORDER_RELEASE, SemanticOperation::ORDER_ACQUIRE, true,
          SECOND_RMW_ADD, 8 },
        { "SEQUENTIAL;SEQUENTIAL (00 forbidden)",
          SemanticOperation::ORDER_SEQUENTIAL, SemanticOperation::ORDER_SEQUENTIAL, true,
          SECOND_LOAD, 32 },
        { "plain;plain (00 allowed)",
          SemanticOperation::ORDER_RELAXED, SemanticOperation::ORDER_RELAXED, false,
          SECOND_LOAD, 32 },
    };
    const ArchitectureDescriptionPtr arm = ArchitectureDescriptionFactory::getArchitecture(
            OpcodeSubsystems::DISASSEMBLER_ARM_64_LE);
    for (uint v = 0; v < sizeof(variants) / sizeof(variants[0]); v++)
    {
        loweringdiff::RV64NativeBackend backend0;
        loweringdiff::RV64NativeBackend backend1;
        backend0.setFeatures(features);
        backend1.setFeatures(features);
        const SemanticBlock block0 = buildOrderedSb(ADDRESS_X, ADDRESS_Y, ADDRESS_R0,
                                                    variants[v].m_store, variants[v].m_load,
                                                    variants[v].m_second, variants[v].m_bits);
        const SemanticBlock block1 = buildOrderedSb(ADDRESS_Y, ADDRESS_X, ADDRESS_R1,
                                                    variants[v].m_store, variants[v].m_load,
                                                    variants[v].m_second, variants[v].m_bits);
        SemanticLoweredBlock code0;
        SemanticLoweredBlock code1;
        TESTS_ASSERT(lowerOn(backend0, block0, arm, code0));
        TESTS_ASSERT(lowerOn(backend1, block1, arm, code1));
        uint counts[2][2];
        uint values = 0;
        runPair(backend0, code0, backend1, code1, ADDRESS_R0, ADDRESS_R1, counts, values);
        printf("rv64 litmus ARM64 store buffering (%s, %s): %llu iterations, r0 r1 = 00: %llu, 01: %llu, 10: %llu, 11: %llu%s\n",
               set, variants[v].m_name, (unsigned long long)ITERATIONS,
               (unsigned long long)counts[0][0], (unsigned long long)counts[0][1],
               (unsigned long long)counts[1][0], (unsigned long long)counts[1][1],
               (variants[v].m_forbidden && counts[0][0]) ? "  <== forbidden" : "");
        TESTS_ASSERT(values == 0);
        if (variants[v].m_forbidden)
            TESTS_ASSERT(counts[0][0] == 0);
    }
}
#endif

#endif // RV64_LITMUS_HOST

class TestObjectTestRV64LoweringLitmus : public cTestObject {
public:
    virtual void test()
    {
        // The structural scan: every host, both feature sets
        const RiscvFeatureSet sets[2] = { baseFeatures(), zbbFeatures() };
        for (uint s = 0; s < 2; s++)
        {
            StructuralScan scan(sets[s]);
            scan.run();
            printf("rv64 litmus structural fence scan (%s): %llu checks against the IR\n",
                   (s == 0) ? "rv64-base" : "rv64 zba zbb",
                   (unsigned long long)scan.getChecked());
        }
        printf("RV64 lowering structural fence scan passed\n");

#ifdef RV64_LITMUS_HOST
        loweringdiff::RV64NativeBackend probe;
        cString whyNot;
        if (!probe.available(whyNot))
        {
            cSArray<char> message = whyNot.getASCIIstring();
            printf("rv64 litmus: SKIP: %s\n", message.getBuffer());
            return;
        }
        runOrderedSbSet("rv64 zba zbb", zbbFeatures());
        runOrderedSbSet("rv64-base", baseFeatures());
        runLitmusSet("rv64 zba zbb", zbbFeatures());
        runLitmusSet("rv64-base", baseFeatures());
        printf("RV64 lowering litmus tests passed\n");
#else
        printf("rv64 litmus: SKIP: the litmus runs need a riscv64 Linux host\n");
#endif
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

} // namespace

// Instance test object
TestObjectTestRV64LoweringLitmus g_globalTestRV64LoweringLitmus;
