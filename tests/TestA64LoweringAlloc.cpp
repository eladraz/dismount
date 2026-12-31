/*
 * TestA64LoweringAlloc.cpp
 *
 * The pinned guest state slots of the A64 lowering (A64Lowering::setPinnedSlots,
 * A64BlockLowering.cpp). A pinned slot is an 8 byte slot of the state that lives
 * in a host register for the whole block. The tests check:
 *   - the access of a slot at the choke point (BlockLowering::accessSlot) for
 *     every access width, the sign and the direction. The words are the llvm-mc
 *     encodings written here (llvm-mc -show-encoding, the comment is the
 *     assembler text); they are not taken from the assembler of dismount;
 *   - the refusals: the registers the contract keeps, two slots in one register,
 *     overlapping slots, an access which starts inside a slot but not at its
 *     start (or is wider than the slot), and a float or vector access outside a
 *     bracket;
 *   - a configuration with no pinned access lowers to the words of the default
 *     configuration, and a bracketed operation stores the pinned registers before
 *     it and reloads them after it (the exact words of the first and last ones);
 *   - the runs: the blocks of the groups which address the state directly (the
 *     128 bit divide, a vector move from general registers, x87 moves and atomics),
 *     and the integer moves of every width and sign, run on the A64 backends
 *     (native on arm64, lift-back on every host) with the pinned slots and without
 *     them. The full state and the guest window must be the same bytes (a pinned
 *     access is exactly the memory access), the exit must be the same, and the
 *     destination registers and the window must agree with SemanticInterpreter.
 *
 * The temporary pool (A64Lowering::setTemporaryRegisters) is tested too: an empty pool
 * gives the words of the default lowering, the words of a block with ten live temporaries
 * show the overflow (the temporaries beyond the pool stay in their slots), a temporary of a
 * loop lives over the loop (the loop subject runs against the interpreter), the groups which
 * are not the core, memory, ALU or integer ones keep their temporaries in memory, and the
 * refusals (registers outside x0..x8 and x19..x26, a register of a pinned slot). The runs
 * of the subjects also run with the pool, against the plain lowering and the interpreter.
 *
 * The choke point is protected: the probe class below calls it through the private
 * header of the lowering (Source/dismount/proc/arm/A64BlockLowering.h).
 *
 * The state is x28, the memory base x27 (the lowering contract). The guest is the
 * AMD64 one: the general registers at 0x100 + 8 * n, the xmm registers at
 * 0x200 + 16 * n, the x87 registers at 0x300 + 16 * n, the program counter at
 * 0x400, the exit reason at 0x408 and the temporaries at 0x500 + 16 * t.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/data/array.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/A64Lowering.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticLoweredBlock.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "LoweringDifferential.h"
#include "../Source/dismount/proc/arm/A64BlockLowering.h"

namespace {

// ----------------------------------------------------------------------
// The register map: the AMD64 guest state of the tests
// ----------------------------------------------------------------------

class StateMap : public SemanticRegisterMap {
public:
    StateMap() : m_state(28) {}
    explicit StateMap(uint stateRegister) : m_state(stateRegister) {}
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= ia32dis::AMD64_REG_RAX) && (guestRegister <= ia32dis::AMD64_REG_R15))
            return 0x100 + 8 * (guestRegister - ia32dis::AMD64_REG_RAX);
        if ((guestRegister >= ia32dis::IA32_REG_XMM0) && (guestRegister <= ia32dis::IA32_REG_XMM1))
            return 0x200 + 16 * (guestRegister - ia32dis::IA32_REG_XMM0);
        if ((guestRegister >= ia32dis::IA32_REG_FPR0) && (guestRegister <= ia32dis::IA32_REG_FPR1))
            return 0x300 + 16 * (guestRegister - ia32dis::IA32_REG_FPR0);
        return 0x800 + 8 * (guestRegister & 0xFF);
    }
    virtual uint getStateRegister() const { return m_state; }
    virtual uint getTemporaryOffset(uint temporary) const { return 0x500 + 16 * temporary; }
    virtual uint getMemoryBaseRegister() const { return 27; }
    virtual uint getProgramCounterOffset() const { return 0x400; }
    virtual uint getExitReasonOffset() const { return 0x408; }

private:
    uint m_state;
};

// The pinned slots of the tests: the guest registers rax, rcx, rdx, rbx and rsi
// (offsets from the map), in host registers x0, x3, x19 (callee saved), x20
// (callee saved) and x8
cArray<A64Lowering::PinnedSlot> testPins(const SemanticRegisterMap& map)
{
    cArray<A64Lowering::PinnedSlot> pins;
    A64Lowering::PinnedSlot slot;
    slot.stateOffset = map.getStateOffset(ia32dis::AMD64_REG_RAX);
    slot.hostRegister = 0;
    pins.append(slot);
    slot.stateOffset = map.getStateOffset(ia32dis::AMD64_REG_RCX);
    slot.hostRegister = 3;
    pins.append(slot);
    slot.stateOffset = map.getStateOffset(ia32dis::AMD64_REG_RDX);
    slot.hostRegister = 19;
    pins.append(slot);
    slot.stateOffset = map.getStateOffset(ia32dis::AMD64_REG_RBX);
    slot.hostRegister = 20;
    pins.append(slot);
    slot.stateOffset = map.getStateOffset(ia32dis::AMD64_REG_RSI);
    slot.hostRegister = 8;
    pins.append(slot);
    return pins;
}

// The word at index of a code buffer (little endian)
uint32 wordAt(const cBuffer& code, uint index)
{
    const uint at = index * 4;
    return (uint32)code[at] | ((uint32)code[at + 1] << 8) |
           ((uint32)code[at + 2] << 16) | ((uint32)code[at + 3] << 24);
}

// The probe of the choke point: the protected accessors of a block lowering, and
// the words of what they wrote (finishBlock)
class SlotProbe : public BlockLowering {
public:
    SlotProbe(const SemanticBlock& block, const SemanticRegisterMap& map,
              SemanticLoweredBlock& result, const cArray<A64Lowering::PinnedSlot>& pins) :
        BlockLowering(block, map, result, ArmFeatureSet(), false,
                      cString("dismount_module_base"), pins)
    {
    }
    void access(a64::MemOp op, uint rt, uint offset, a64::MemSize size, bool sign,
                a64::Width width)
    {
        accessSlot(op, rt, offset, size, sign, width);
    }
    void accessFp(a64::MemOp op, uint v, uint offset, a64::MemSize size)
    {
        accessSlotFp(op, v, offset, size);
    }
    void finish() { finishBlock(); }
};

// The words of one access of a slot (the probe's own result)
void probeWords(const cArray<A64Lowering::PinnedSlot>& pins, const SemanticRegisterMap& map,
                a64::MemOp op, uint rt, uint offset, a64::MemSize size, bool sign,
                a64::Width width, SemanticLoweredBlock& result)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    SlotProbe probe(block, map, result, pins);
    probe.access(op, rt, offset, size, sign, width);
    probe.finish();
}

// True when the access (the probe) throws
bool accessThrows(const cArray<A64Lowering::PinnedSlot>& pins, const SemanticRegisterMap& map,
                  a64::MemOp op, uint rt, uint offset, a64::MemSize size)
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    SemanticLoweredBlock result;
    bool thrown = false;
    XSTL_TRY
    {
        SlotProbe probe(block, map, result, pins);
        probe.access(op, rt, offset, size, false, a64::Width::X);
        probe.finish();
    }
    XSTL_CATCH(cException&)
    {
        thrown = true;
    }
    return thrown;
}

// True when the configuration (the lowering's setPinnedSlots) throws
bool configurationThrows(const cArray<A64Lowering::PinnedSlot>& slots)
{
    bool thrown = false;
    XSTL_TRY
    {
        A64Lowering lowering;
        lowering.setPinnedSlots(slots);
    }
    XSTL_CATCH(cException&)
    {
        thrown = true;
    }
    return thrown;
}

// The words of a block lowered with the temporary pool 'pool' (legalized for the target)
void lowerWithPool(const SemanticBlock& block, uint32 pool, SemanticLoweredBlock& result)
{
    StateMap map;
    A64Lowering lowering;
    lowering.setFeatures(ArmFeatureSet());
    lowering.setTemporaryRegisters(pool);
    SemanticBlock legalized(block);
    ArchitectureDescriptionPtr guest(new AMD64Architecture());
    SemanticLegalizer legalizer(guest, lowering.getTarget());
    legalizer.legalize(legalized);
    lowering.lowerBlock(legalized, map, result);
}

// The same block lowered by an A64Lowering which never had a pool set
void lowerWithoutPoolCall(const SemanticBlock& block, SemanticLoweredBlock& result)
{
    StateMap map;
    A64Lowering lowering;
    lowering.setFeatures(ArmFeatureSet());
    SemanticBlock legalized(block);
    ArchitectureDescriptionPtr guest(new AMD64Architecture());
    SemanticLegalizer legalizer(guest, lowering.getTarget());
    legalizer.legalize(legalized);
    lowering.lowerBlock(legalized, map, result);
}

bool sameCode(const SemanticLoweredBlock& a, const SemanticLoweredBlock& b)
{
    return (a.m_code.getSize() == b.m_code.getSize()) &&
           (memcmp(a.m_code.getBuffer(), b.m_code.getBuffer(), a.m_code.getSize()) == 0);
}

// The loads and stores of the state at a slot offset (the 64 bit unsigned forms, base x28)
uint slotAccesses(const SemanticLoweredBlock& code, uint offset)
{
    uint count = 0;
    const uint words = code.m_code.getSize() / 4;
    for (uint i = 0; i < words; i++)
    {
        const uint32 word = wordAt(code.m_code, i);
        const uint32 opcode = word & 0xFFC00000u;
        const bool memory = (opcode == 0xF9000000u) || (opcode == 0xF9400000u);
        if (memory && (((word >> 5) & 31) == 28) && (((word >> 10) & 0xFFF) == offset / 8))
            count++;
    }
    return count;
}

cArray<A64Lowering::PinnedSlot> oneSlot(uint stateOffset, uint hostRegister)
{
    cArray<A64Lowering::PinnedSlot> slots;
    A64Lowering::PinnedSlot slot;
    slot.stateOffset = stateOffset;
    slot.hostRegister = hostRegister;
    slots.append(slot);
    return slots;
}

// ----------------------------------------------------------------------
// The blocks of the runs
// ----------------------------------------------------------------------

SemanticBlock newBlock()
{
    SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
    block.beginGuestInstruction(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1000), 4);
    return block;
}

SemanticOperand gpr(uint id, uint bits)
{
    return SemanticOperand::registerOperand(id, SemanticType::integer(bits));
}

// True when the temporary pool (setTemporaryRegisters) throws, at the setter or at the
// lowering of a block with the pinned slots 'pins'
bool poolThrows(uint32 pool, const cArray<A64Lowering::PinnedSlot>& pins)
{
    bool thrown = false;
    XSTL_TRY
    {
        A64Lowering lowering;
        lowering.setPinnedSlots(pins);
        lowering.setTemporaryRegisters(pool);
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(SemanticType::integer(64));
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64), t0,
                                         gpr(ia32dis::AMD64_REG_RAX, 64)));
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64),
                                         gpr(ia32dis::AMD64_REG_RDI, 64), t0));
        StateMap map;
        SemanticLoweredBlock result;
        lowering.lowerBlock(block, map, result);
    }
    XSTL_CATCH(cException&)
    {
        thrown = true;
    }
    return thrown;
}

// A guest register the block compares after the run: its width (80 for the x87
// registers, 128 for the xmm registers, 64 or less for the general ones)
struct RegisterCheck {
    uint m_guest;
    uint m_bits;
};

// One block of the runs and the registers it compares
struct Subject {
    Subject() : m_name(""), m_block(OpcodeSubsystems::DISASSEMBLER_AMD_64), m_checkCount(0),
                m_pairBits(0)
    {
    }
    Subject(const char* name, const SemanticBlock& block) :
        m_name(name), m_block(block), m_checkCount(0), m_pairBits(0)
    {
    }
    const char* m_name;
    SemanticBlock m_block;
    RegisterCheck m_checks[4];
    uint m_checkCount;
    // Non zero: the trials take the operand pairs of comparePairs() (rax and rcx at this
    // width) instead of the random inputs
    uint m_pairBits;
};

void addCheck(Subject& subject, uint guest, uint bits)
{
    subject.m_checks[subject.m_checkCount].m_guest = guest;
    subject.m_checks[subject.m_checkCount].m_bits = bits;
    subject.m_checkCount++;
}

// An integer move of 'bits' bits from the pinned rax into rdi (zero or sign extended to
// 64 bits), and a store of the low bits of rsi into the pinned rcx
Subject integerSubject(uint bits, bool sign)
{
    Subject subject("integer move", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticOperand t0 = block.newTemporary(SemanticType::integer(bits));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(bits),
                                     t0, gpr(ia32dis::AMD64_REG_RAX, bits)));
    if (bits == 64)
    {
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64),
                                         gpr(ia32dis::AMD64_REG_RDI, 64), t0));
    } else
    {
        block.append(SemanticInstruction(sign ? SemanticOperation::OP_SIGN_EXTEND :
                                                SemanticOperation::OP_ZERO_EXTEND,
                                         SemanticType::integer(64),
                                         gpr(ia32dis::AMD64_REG_RDI, 64), t0));
    }
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(bits),
                                     gpr(ia32dis::AMD64_REG_RCX, bits),
                                     gpr(ia32dis::AMD64_REG_RSI, bits)));
    addCheck(subject, ia32dis::AMD64_REG_RDI, 64);
    addCheck(subject, ia32dis::AMD64_REG_RCX, bits);
    return subject;
}

// A temporary written with 8 bits and read with 32 bits: a width mixed temporary, which
// the register form stores with the merge (the bytes above the written byte are kept)
Subject partialWriteSubject()
{
    Subject subject("partial write", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticOperand t0 = block.newTemporary(SemanticType::integer(8));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(8),
                                     t0, gpr(ia32dis::AMD64_REG_RAX, 8)));
    block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, SemanticType::integer(64),
                                     gpr(ia32dis::AMD64_REG_RDI, 64),
                                     SemanticOperand::temporary(t0.getIndex(),
                                                                SemanticType::integer(32))));
    return subject;
}

// The 128 bit divide (div and idiv of 64 bit operands, rdx:rax by rcx): the quotient
// in xmm0, the remainder in xmm1, and rdx copied to the pinned rbx. A zero divisor is
// the divide fault
Subject divideSubject(bool isSigned)
{
    Subject subject(isSigned ? "idiv 128" : "div 128", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType wide = SemanticType::integer(128);
    const SemanticOperand dividend = block.newTemporary(wide);
    const SemanticOperand divisor = block.newTemporary(wide);
    const SemanticOperand quotient = block.newTemporary(wide);
    const SemanticOperand remainder = block.newTemporary(wide);
    block.append(SemanticInstruction(SemanticOperation::OP_CONCAT, wide, dividend,
                                     gpr(ia32dis::AMD64_REG_RAX, 64),
                                     gpr(ia32dis::AMD64_REG_RDX, 64)));
    block.append(SemanticInstruction(isSigned ? SemanticOperation::OP_SIGN_EXTEND :
                                                SemanticOperation::OP_ZERO_EXTEND,
                                     wide, divisor, gpr(ia32dis::AMD64_REG_RCX, 64)));
    SemanticInstruction divide(isSigned ? SemanticOperation::OP_DIVIDE_SIGNED :
                                          SemanticOperation::OP_DIVIDE_UNSIGNED,
                               wide, quotient, dividend, divisor);
    divide.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_FAULT);
    block.append(divide);
    SemanticInstruction rest(isSigned ? SemanticOperation::OP_REMAINDER_SIGNED :
                                        SemanticOperation::OP_REMAINDER_UNSIGNED,
                             wide, remainder, dividend, divisor);
    rest.setBehavior(SemanticOperation::BEHAVIOR_DIVIDE_FAULT);
    block.append(rest);
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, wide,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_XMM0, wide),
                                     quotient));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, wide,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_XMM1, wide),
                                     remainder));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64),
                                     gpr(ia32dis::AMD64_REG_RBX, 64),
                                     gpr(ia32dis::AMD64_REG_RDX, 64)));
    addCheck(subject, ia32dis::IA32_REG_XMM0, 128);
    addCheck(subject, ia32dis::IA32_REG_XMM1, 128);
    addCheck(subject, ia32dis::AMD64_REG_RBX, 64);
    return subject;
}

// A vector move from general registers: a 64 bit pinned register zero extended into
// xmm0, and two general registers (one pinned) concatenated into xmm1
Subject vectorSubject()
{
    Subject subject("vector from general", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType wide = SemanticType::integer(128);
    block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, wide,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_XMM0, wide),
                                     gpr(ia32dis::AMD64_REG_RBX, 64)));
    block.append(SemanticInstruction(SemanticOperation::OP_CONCAT, wide,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_XMM1, wide),
                                     gpr(ia32dis::AMD64_REG_RSI, 64),
                                     gpr(ia32dis::AMD64_REG_RDI, 64)));
    addCheck(subject, ia32dis::IA32_REG_XMM0, 128);
    addCheck(subject, ia32dis::IA32_REG_XMM1, 128);
    return subject;
}

// x87 moves: an 80 bit value concatenated from the pinned rax and the pinned rsi (16
// bits), moved to the next register, and the pinned rcx from rdi
Subject x87Subject()
{
    Subject subject("x87 move", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType extended = SemanticType::integer(80);
    block.append(SemanticInstruction(SemanticOperation::OP_CONCAT, extended,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_FPR0, extended),
                                     gpr(ia32dis::AMD64_REG_RAX, 64),
                                     gpr(ia32dis::AMD64_REG_RSI, 16)));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, extended,
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_FPR1, extended),
                                     SemanticOperand::registerOperand(ia32dis::IA32_REG_FPR0, extended)));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64),
                                     gpr(ia32dis::AMD64_REG_RCX, 64),
                                     gpr(ia32dis::AMD64_REG_RDI, 64)));
    addCheck(subject, ia32dis::IA32_REG_FPR0, 80);
    addCheck(subject, ia32dis::IA32_REG_FPR1, 80);
    addCheck(subject, ia32dis::AMD64_REG_RCX, 64);
    return subject;
}

// Atomics on the window at the address of the pinned rbx (8 byte aligned, inside
// the window): an add of the pinned rsi with the result in rdi, and an exchange of
// the low 32 bits of rcx with the result in r9
Subject atomicSubject()
{
    Subject subject("atomics", newBlock());
    SemanticBlock& block = subject.m_block;
    SemanticInstruction add(SemanticOperation::OP_ATOMIC_RMW, SemanticType::integer(64),
                            gpr(ia32dis::AMD64_REG_RDI, 64), gpr(ia32dis::AMD64_REG_RBX, 64),
                            gpr(ia32dis::AMD64_REG_RSI, 64));
    add.setCombineOperation(SemanticOperation::OP_ADD);
    add.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
    block.append(add);
    SemanticInstruction exchange(SemanticOperation::OP_ATOMIC_EXCHANGE, SemanticType::integer(32),
                                 gpr(ia32dis::AMD64_REG_R9, 32), gpr(ia32dis::AMD64_REG_RBX, 64),
                                 gpr(ia32dis::AMD64_REG_RCX, 32));
    exchange.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
    block.append(exchange);
    addCheck(subject, ia32dis::AMD64_REG_RDI, 64);
    addCheck(subject, ia32dis::AMD64_REG_R9, 32);
    return subject;
}

// ----------------------------------------------------------------------
// The memory of the runs: a window at guest address 0 (the native run addresses it
// through the memory base, the interpreter through SemanticMemory)
// ----------------------------------------------------------------------

const uint WINDOW_SIZE = 0x100;

class WindowMemory : public SemanticMemory {
public:
    explicit WindowMemory(uint8* bytes) : m_bytes(bytes) {}
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if ((address > WINDOW_SIZE) || (size > WINDOW_SIZE - address))
            return false;
        memcpy(buffer, m_bytes + address, size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if ((address > WINDOW_SIZE) || (size > WINDOW_SIZE - address))
            return false;
        memcpy(m_bytes + address, buffer, size);
        return true;
    }

private:
    uint8* m_bytes;
};

// ----------------------------------------------------------------------
// The runs
// ----------------------------------------------------------------------

const uint STATE_BYTES = 0x1000;
const uint TRIALS = 8;

uint8 gStateRawA[STATE_BYTES + 16];
uint8 gStateRawB[STATE_BYTES + 16];

uint8* alignedA() { return (uint8*)(((uintptr_t)gStateRawA + 15) & ~(uintptr_t)15); }
uint8* alignedB() { return (uint8*)(((uintptr_t)gStateRawB + 15) & ~(uintptr_t)15); }

// The inputs of a trial: the general registers from a xorshift stream (one in four
// is an edge value), rbx limited to the window (the atomic address)
class TrialInputs {
public:
    explicit TrialInputs(uint trial) : m_state(0x9E3779B97F4A7C15ULL * (trial + 1)) {}
    uint64 next()
    {
        m_state ^= m_state << 13;
        m_state ^= m_state >> 7;
        m_state ^= m_state << 17;
        return m_state;
    }
    uint64 value()
    {
        static const uint64 edges[] = { 0, 1, ~(uint64)0, 0x8000000000000000ULL,
                                        0x7FFFFFFFFFFFFFFFULL, 0xFFFFFFFF, 0x80000000ULL };
        const uint64 r = next();
        if ((r & 3) == 0)
            return edges[(r >> 8) % (sizeof(edges) / sizeof(edges[0]))];
        return next();
    }
private:
    uint64 m_state;
};

const uint kGuestInputs[] = { ia32dis::AMD64_REG_RAX, ia32dis::AMD64_REG_RCX,
                              ia32dis::AMD64_REG_RDX, ia32dis::AMD64_REG_RBX,
                              ia32dis::AMD64_REG_RSI, ia32dis::AMD64_REG_RDI,
                              ia32dis::AMD64_REG_R8,  ia32dis::AMD64_REG_R9 };

// The value of the input registers of a trial, in the interpreter and in the state
void makeInputs(uint trial, uint64* values)
{
    TrialInputs inputs(trial);
    for (uint i = 0; i < sizeof(kGuestInputs) / sizeof(kGuestInputs[0]); i++)
        values[i] = inputs.value();
    // rbx (index 3) is the atomic address: 8 byte aligned, inside the window
    values[3] &= 0x78;
}

void fillWindow(uint trial, uint8* window)
{
    for (uint i = 0; i < WINDOW_SIZE; i++)
        window[i] = (uint8)((i * 37) ^ (trial * 91) ^ 0x5A);
}

// Read the low bits of a state slot of a check (the value the interpreter gives back)
void stateValue(const uint8* state, uint offset, uint bits, uint64& lo, uint64& hi)
{
    lo = 0;
    hi = 0;
    memcpy(&lo, state + offset, 8);
    if (bits > 64)
        memcpy(&hi, state + offset + 8, 8);
    if (bits < 64)
        lo &= ((uint64)1 << bits) - 1;
    // An 80 bit value is its 64 bit significand and its 16 bit word
    if ((bits > 64) && (bits < 128))
        hi &= ((uint64)1 << (bits - 64)) - 1;
}

// The interpreter's value of a register, with the same masks
void interpreterValue(const SemanticInterpreter& interpreter, uint guest, uint bits,
                      uint64& lo, uint64& hi)
{
    const SemanticValue value = interpreter.getRegister(guest);
    lo = value.getWord(0);
    hi = value.getWord(1);
    if (bits < 64)
        lo &= ((uint64)1 << bits) - 1;
    if ((bits > 64) && (bits < 128))
        hi &= ((uint64)1 << (bits - 64)) - 1;
}

// The lowering of a subject for a backend: legalized, then lowered
bool lowerSubject(loweringdiff::LoweringBackend& backend, const SemanticBlock& block,
                  const SemanticRegisterMap& map, SemanticLoweredBlock& lowered,
                  cString& refusal)
{
    ArchitectureDescriptionPtr guest(new AMD64Architecture());
    SemanticBlock legalized(block);
    XSTL_TRY
    {
        SemanticLegalizer legalizer(guest, backend.target());
        legalizer.legalize(legalized);
    }
    XSTL_CATCH(cException& e)
    {
        refusal = cString(e.getMessage());
        return false;
    }
    return backend.lower(legalized, map, lowered, refusal);
}

// One run of a lowered block: the native (or lift-back) run on the state and the window
loweringdiff::RunResult runLowered(loweringdiff::LoweringBackend& backend,
                                   const SemanticLoweredBlock& lowered, uint8* state,
                                   uint8* window)
{
    loweringdiff::RowMemory memory(window, WINDOW_SIZE, 0, 0);
    return backend.run(lowered, state, memory);
}

// The operand pairs of the compare subjects (rax, rcx) of 'bits' bits: equal, less and
// greater, signed and unsigned (the sign bit set, the maximum and the minimum)
const uint PAIR_COUNT = 8;

void comparePairs(uint bits, uint index, uint64& a, uint64& b)
{
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    const uint64 low = (uint64)1 << (bits - 1);
    const uint64 high = low - 1;
    switch (index % PAIR_COUNT)
    {
    case 0:  a = 0;    b = 0;   break;
    case 1:  a = 1;    b = 0;   break;
    case 2:  a = 0;    b = 1;   break;
    case 3:  a = low;  b = 1;   break;
    case 4:  a = 1;    b = low; break;
    case 5:  a = mask; b = mask; break;
    case 6:  a = high; b = low; break;
    default: a = low;  b = low; break;
    }
}

void comparePairInputs(uint bits, uint trial, uint64* values)
{
    comparePairs(bits, trial, values[0], values[1]);
}

// Compare the runs of one trial of a subject on one backend: the pinned run (the
// backend's pins are set, and the block is lowered with them) and the plain run (no
// pins; the block is lowered without them): the same bytes and exit, and the
// interpreter (the checks, the exit and the window). Returns the failure text, or an
// empty string
cString compareTrial(loweringdiff::LoweringBackend& backend, const Subject& subject,
                     const SemanticRegisterMap& map, const SemanticLoweredBlock& pinned,
                     const SemanticLoweredBlock& plain,
                     const cArray<A64Lowering::PinnedSlot>& pins,
                     const cArray<A64Lowering::PinnedSlot>& none, uint32 pool, uint trial,
                     const ArchitectureDescriptionPtr& guest)
{
    uint64 values[sizeof(kGuestInputs) / sizeof(kGuestInputs[0])];
    makeInputs(trial, values);
    if (subject.m_pairBits != 0)
        comparePairInputs(subject.m_pairBits, trial, values);
    uint8 windowPinned[WINDOW_SIZE];
    uint8 windowPlain[WINDOW_SIZE];
    fillWindow(trial, windowPinned);
    fillWindow(trial, windowPlain);

    // The state of each run: zero, the inputs, then the run
    uint8* statePinned = alignedA();
    uint8* statePlain = alignedB();
    memset(statePinned, 0, STATE_BYTES);
    memset(statePlain, 0, STATE_BYTES);
    for (uint i = 0; i < sizeof(kGuestInputs) / sizeof(kGuestInputs[0]); i++)
    {
        const uint offset = map.getStateOffset(kGuestInputs[i]);
        memcpy(statePinned + offset, &values[i], 8);
        memcpy(statePlain + offset, &values[i], 8);
    }

    backend.setPinnedSlots(pins);
    backend.setTemporaryRegisters(pool);
    const loweringdiff::RunResult runPinned = runLowered(backend, pinned, statePinned, windowPinned);
    backend.setPinnedSlots(none);
    backend.setTemporaryRegisters(0);
    const loweringdiff::RunResult runPlain = runLowered(backend, plain, statePlain, windowPlain);
    if (!runPinned.m_ran || !runPlain.m_ran)
        return cString("the backend ran nothing");
    if ((runPinned.m_error != NULL) || (runPlain.m_error != NULL))
        return cString("the run failed");
    if ((runPinned.m_kind != runPlain.m_kind) || (runPinned.m_address != runPlain.m_address) ||
        (runPinned.m_trapKind != runPlain.m_trapKind) ||
        (runPinned.m_trapNumber != runPlain.m_trapNumber))
        return cString("the exit of the pinned run differs from the plain run");
    // The temporaries of a pool live in registers: their slots (0x500..0x7FF of the map,
    // 16 bytes each) are not written by the pooled run, and are not compared then
    const uint temporariesFrom = 0x500;
    const uint temporariesTo = 0x800;
    for (uint i = 0; i < STATE_BYTES; i++)
    {
        if ((pool != 0) && (i >= temporariesFrom) && (i < temporariesTo))
            continue;
        if (statePinned[i] != statePlain[i])
        {
            printf("  %s: state byte 0x%x differs (pinned 0x%02x, plain 0x%02x)\n",
                   subject.m_name, (unsigned)i, (unsigned)statePinned[i],
                   (unsigned)statePlain[i]);
            return cString("the state of the pinned run differs from the plain run");
        }
    }
    if (memcmp(windowPinned, windowPlain, WINDOW_SIZE) != 0)
        return cString("the window of the pinned run differs from the plain run");

    // The interpreter on the unlegalized block, from the same inputs and window
    uint8 windowOracle[WINDOW_SIZE];
    fillWindow(trial, windowOracle);
    WindowMemory memory(windowOracle);
    SemanticInterpreter interpreter(guest, memory);
    for (uint i = 0; i < sizeof(kGuestInputs) / sizeof(kGuestInputs[0]); i++)
        interpreter.setRegister(kGuestInputs[i], SemanticValue(values[i]));
    // The oracle's copy of the block knows its fall-through address (the next guest
    // address, as the lowering's label exit gives it)
    SemanticBlock oracle(subject.m_block);
    oracle.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1004));
    const SemanticInterpreter::ExitReason reason = interpreter.run(oracle);
    if (reason == SemanticInterpreter::EXIT_TRAP)
    {
        // A trap: the exit is the same; the registers are not compared after it
        const bool same = (runPinned.m_kind == loweringdiff::RUN_TRAP) &&
                          (runPinned.m_address == interpreter.getNextAddress()) &&
                          (runPinned.m_trapKind == interpreter.getTrapKind()) &&
                          (runPinned.m_trapNumber == interpreter.getTrapNumber());
        return same ? cString() : cString("the trap exit differs from the interpreter");
    }
    if ((reason != SemanticInterpreter::EXIT_FALL_THROUGH) ||
        (runPinned.m_kind != loweringdiff::RUN_LABEL) ||
        (runPinned.m_address != interpreter.getNextAddress()))
        return cString("the exit differs from the interpreter");
    for (uint i = 0; i < subject.m_checkCount; i++)
    {
        const RegisterCheck& check = subject.m_checks[i];
        const uint offset = map.getStateOffset(check.m_guest);
        uint64 lo = 0;
        uint64 hi = 0;
        uint64 expectedLo = 0;
        uint64 expectedHi = 0;
        stateValue(statePinned, offset, check.m_bits, lo, hi);
        interpreterValue(interpreter, check.m_guest, check.m_bits, expectedLo, expectedHi);
        if ((lo != expectedLo) || (hi != expectedHi))
        {
            printf("  %s: register %u of %u bits: pinned 0x%llx:0x%llx, interpreter 0x%llx:0x%llx\n",
                   subject.m_name, (unsigned)check.m_guest, (unsigned)check.m_bits,
                   (unsigned long long)hi, (unsigned long long)lo,
                   (unsigned long long)expectedHi, (unsigned long long)expectedLo);
            return cString("a register differs from the interpreter");
        }
    }
    if (memcmp(windowPinned, windowOracle, WINDOW_SIZE) != 0)
        return cString("the window differs from the interpreter");
    return cString();
}

// Lower a subject with the pinned slots and without them, then run every trial on
// the backend. The backend must be available. Returns the number of trials run
uint runSubject(loweringdiff::LoweringBackend& backend, Subject& subject,
                const SemanticRegisterMap& map, const cArray<A64Lowering::PinnedSlot>& pins,
                uint32 pool)
{
    ArchitectureDescriptionPtr guest(new AMD64Architecture());
    const cArray<A64Lowering::PinnedSlot> none;
    SemanticLoweredBlock pinned;
    SemanticLoweredBlock plain;
    cString refusal;
    backend.setPinnedSlots(none);
    backend.setTemporaryRegisters(0);
    if (!lowerSubject(backend, subject.m_block, map, plain, refusal))
    {
        printf("  %s: the plain block is refused: %s\n", subject.m_name, refusal.getASCIIstring().getBuffer());
        TESTS_ASSERT(false);
    }
    backend.setPinnedSlots(pins);
    backend.setTemporaryRegisters(pool);
    if (!lowerSubject(backend, subject.m_block, map, pinned, refusal))
    {
        printf("  %s: the pinned block is refused: %s\n", subject.m_name, refusal.getASCIIstring().getBuffer());
        TESTS_ASSERT(false);
    }
    uint runs = 0;
    for (uint trial = 0; trial < TRIALS; trial++)
    {
        const cString failure = compareTrial(backend, subject, map, pinned, plain, pins, none,
                                             pool, trial, guest);
        if (failure.length() != 0)
        {
            printf("  %s (trial %u): %s\n", subject.m_name, (unsigned)trial,
                   failure.getASCIIstring().getBuffer());
            TESTS_ASSERT(false);
        }
        runs++;
    }
    backend.setPinnedSlots(none);
    backend.setTemporaryRegisters(0);
    return runs;
}

// The rep style loop: the count is rcx (1, 3, 5 or 7, so the loop runs that many times),
// the step is rsi and it is a temporary defined before the loop label and read inside it.
// The scaled temporary is defined after the step's last read, so it could take the step's
// register unless the step lives over the loop
Subject loopSubject()
{
    Subject subject("loop with a loop carried temporary", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType t64 = SemanticType::integer(64);
    const SemanticType t1 = SemanticType::integer(1);
    const SemanticOperand loop = block.newLabel();
    block.append(SemanticInstruction(SemanticOperation::OP_AND, t64, gpr(ia32dis::AMD64_REG_RCX, 64),
                                     gpr(ia32dis::AMD64_REG_RCX, 64), SemanticOperand::immediate(7, t64)));
    block.append(SemanticInstruction(SemanticOperation::OP_OR, t64, gpr(ia32dis::AMD64_REG_RCX, 64),
                                     gpr(ia32dis::AMD64_REG_RCX, 64), SemanticOperand::immediate(1, t64)));
    const SemanticOperand step = block.newTemporary(t64);
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64, step,
                                     gpr(ia32dis::AMD64_REG_RSI, 64)));
    block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), loop));
    const SemanticOperand sum = block.newTemporary(t64);
    block.append(SemanticInstruction(SemanticOperation::OP_ADD, t64, sum,
                                     gpr(ia32dis::AMD64_REG_RAX, 64), step));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RAX, 64), sum));
    const SemanticOperand scaled = block.newTemporary(t64);
    block.append(SemanticInstruction(SemanticOperation::OP_MULTIPLY, t64, scaled,
                                     gpr(ia32dis::AMD64_REG_RAX, 64),
                                     SemanticOperand::immediate(2, t64)));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RDX, 64), scaled));
    block.append(SemanticInstruction(SemanticOperation::OP_SUBTRACT, t64,
                                     gpr(ia32dis::AMD64_REG_RCX, 64),
                                     gpr(ia32dis::AMD64_REG_RCX, 64),
                                     SemanticOperand::immediate(1, t64)));
    const SemanticOperand more = block.newTemporary(t1);
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, t64, more,
                                gpr(ia32dis::AMD64_REG_RCX, 64), SemanticOperand::immediate(0, t64));
    compare.setCondition(SemanticOperation::COND_NOT_EQUAL);
    block.append(compare);
    block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                     SemanticOperand(), more, loop));
    addCheck(subject, ia32dis::AMD64_REG_RAX, 64);
    addCheck(subject, ia32dis::AMD64_REG_RDX, 64);
    addCheck(subject, ia32dis::AMD64_REG_RCX, 64);
    return subject;
}

// A shift by a count of zero held in a temporary, of 'bits' bits: the left and the logical
// right shifts of rax, widened into rdi and rsi
Subject shiftZeroSubject(uint bits, const char* name)
{
    Subject subject(name, newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType type = SemanticType::integer(bits);
    const SemanticType t64 = SemanticType::integer(64);
    const SemanticOperand count = block.newTemporary(type);
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, type, count,
                                     gpr(ia32dis::AMD64_REG_RCX, bits)));
    const SemanticOperand zero = block.newTemporary(type);
    block.append(SemanticInstruction(SemanticOperation::OP_AND, type, zero, count,
                                     SemanticOperand::immediate(0, type)));
    const SemanticOperand value = block.newTemporary(type);
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, type, value,
                                     gpr(ia32dis::AMD64_REG_RAX, bits)));
    const SemanticOperand left = block.newTemporary(type);
    block.append(SemanticInstruction(SemanticOperation::OP_SHIFT_LEFT, type, left, value, zero));
    const SemanticOperand right = block.newTemporary(type);
    block.append(SemanticInstruction(SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, type, right,
                                     value, zero));
    block.append(SemanticInstruction(bits == 64 ? SemanticOperation::OP_MOVE :
                                                  SemanticOperation::OP_ZERO_EXTEND,
                                     t64, gpr(ia32dis::AMD64_REG_RDI, 64), left));
    block.append(SemanticInstruction(bits == 64 ? SemanticOperation::OP_MOVE :
                                                  SemanticOperation::OP_ZERO_EXTEND,
                                     t64, gpr(ia32dis::AMD64_REG_RSI, 64), right));
    addCheck(subject, ia32dis::AMD64_REG_RDI, 64);
    addCheck(subject, ia32dis::AMD64_REG_RSI, 64);
    return subject;
}

// Ten temporaries live at once (each a general register, all read at the end): more
// than the eight registers of the small pool, so two of them stay in their slots
Subject overflowSubject()
{
    Subject subject("ten live temporaries", newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType t64 = SemanticType::integer(64);
    const uint guests[10] = { ia32dis::AMD64_REG_RAX, ia32dis::AMD64_REG_RCX,
                              ia32dis::AMD64_REG_RDX, ia32dis::AMD64_REG_RBX,
                              ia32dis::AMD64_REG_RSI, ia32dis::AMD64_REG_RDI,
                              ia32dis::AMD64_REG_R8, ia32dis::AMD64_REG_R9,
                              ia32dis::AMD64_REG_R10, ia32dis::AMD64_REG_R11 };
    SemanticOperand values[10];
    for (uint i = 0; i < 10; i++)
    {
        values[i] = block.newTemporary(t64);
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64, values[i],
                                         gpr(guests[i], 64)));
    }
    SemanticOperand total = values[0];
    for (uint i = 1; i < 10; i++)
    {
        const SemanticOperand next = block.newTemporary(t64);
        block.append(SemanticInstruction(SemanticOperation::OP_ADD, t64, next, total, values[i]));
        total = next;
    }
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RDI, 64), total));
    block.append(SemanticInstruction(SemanticOperation::OP_XOR, t64,
                                     gpr(ia32dis::AMD64_REG_RSI, 64), values[0], values[9]));
    addCheck(subject, ia32dis::AMD64_REG_RDI, 64);
    addCheck(subject, ia32dis::AMD64_REG_RSI, 64);
    return subject;
}

// The subjects of the runs
void buildSubjects(cArray<Subject>& subjects)
{
    subjects.append(integerSubject(64, false));
    for (uint i = 0; i < 2; i++)
    {
        const bool sign = (i == 1);
        subjects.append(integerSubject(8, sign));
        subjects.append(integerSubject(16, sign));
        subjects.append(integerSubject(32, sign));
    }
    subjects.append(divideSubject(false));
    subjects.append(divideSubject(true));
    subjects.append(vectorSubject());
    subjects.append(x87Subject());
    subjects.append(atomicSubject());
    subjects.append(loopSubject());
    subjects.append(shiftZeroSubject(8, "shift by zero 8"));
    subjects.append(shiftZeroSubject(16, "shift by zero 16"));
    subjects.append(shiftZeroSubject(32, "shift by zero 32"));
    subjects.append(shiftZeroSubject(64, "shift by zero 64"));
    subjects.append(overflowSubject());
}

const uint SUBJECT_COUNT = 18;

// The pools of the runs, without the pinned registers of testPins() (x0, x3, x8, x19, x20):
// all the others (x1, x2, x4..x7 and x21..x26), and eight of them (x1, x2, x4..x7, x21, x22),
// which the ten live temporaries of overflowSubject() overflow
const uint32 POOL_ALL = 0x07E000F6u;
const uint32 POOL_EIGHT = 0x006000F6u;

// The runs of the subjects on one backend, with the pinned slots of the tests and the
// temporary pool 'pool'
uint runAll(loweringdiff::LoweringBackend& backend, const char* label, uint32 pool)
{
    StateMap map;
    const cArray<A64Lowering::PinnedSlot> pins = testPins(map);
    cArray<Subject> subjects;
    buildSubjects(subjects);
    TESTS_ASSERT(subjects.getSize() == SUBJECT_COUNT);
    const uint count = subjects.getSize();
    uint runs = 0;
    for (uint s = 0; s < count; s++)
        runs += runSubject(backend, subjects[s], map, pins, pool);
    printf("A64 lowering pinned slots and temporaries (%s, pool 0x%x): %u subjects, "
           "%u trials passed\n", label, (unsigned)pool, (unsigned)count, (unsigned)runs);
    return runs;
}

// ----------------------------------------------------------------------
// The compare and branch fusion (A64LoweringAlu.cpp, planCompareBranches). A compare
// of 'bits' bits of rax and rcx (or of two temporaries which hold them) writes its
// boolean to a temporary, which is read once: by the branch, or by a NOT or MOVE and
// then the branch. The subjects branch to a taken block (rdi = 0x22) or fall through
// (rdi = 0x11); a second use of the boolean after the branch (rsi) keeps it unfused
// ----------------------------------------------------------------------

const uint FUSED_NAME_SLOTS = 1024;
char gFusedNames[FUSED_NAME_SLOTS][64];
uint gFusedNameNext = 0;

// The compare's operands: the guest registers (0), or temporaries of them (1). The
// pass: none (0), a NOT (1) or a MOVE (2) of the boolean before the branch
Subject fusedSubject(uint bits, SemanticOperation::Condition condition, bool temporaries,
                     uint pass, bool secondUse)
{
    char* name = gFusedNames[gFusedNameNext++ % FUSED_NAME_SLOTS];
    snprintf(name, 64, "fused compare %u bits, condition %d, %s, pass %u%s", (unsigned)bits,
             (int)condition, temporaries ? "temporary operands" : "guest operands",
             (unsigned)pass, secondUse ? ", second use" : "");
    Subject subject(name, newBlock());
    SemanticBlock& block = subject.m_block;
    const SemanticType type = SemanticType::integer(bits);
    const SemanticType t1 = SemanticType::integer(1);
    const SemanticType t64 = SemanticType::integer(64);
    SemanticOperand left = gpr(ia32dis::AMD64_REG_RAX, bits);
    SemanticOperand right = gpr(ia32dis::AMD64_REG_RCX, bits);
    if (temporaries)
    {
        left = block.newTemporary(type);
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, type, left,
                                         gpr(ia32dis::AMD64_REG_RAX, bits)));
        right = block.newTemporary(type);
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, type, right,
                                         gpr(ia32dis::AMD64_REG_RCX, bits)));
    }
    const SemanticOperand result = block.newTemporary(t1);
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, type, result, left, right);
    compare.setCondition(condition);
    block.append(compare);
    SemanticOperand flag = result;
    if (pass != 0)
    {
        flag = block.newTemporary(t1);
        block.append(SemanticInstruction((pass == 1) ? SemanticOperation::OP_NOT :
                                         SemanticOperation::OP_MOVE, t1, flag, result));
    }
    const SemanticOperand taken = block.newLabel();
    const SemanticOperand end = block.newLabel();
    block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                     SemanticOperand(), flag, taken));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RDI, 64),
                                     SemanticOperand::immediate(0x11, t64)));
    block.append(SemanticInstruction(SemanticOperation::OP_BRANCH, t64, SemanticOperand(), end));
    block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), taken));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RDI, 64),
                                     SemanticOperand::immediate(0x22, t64)));
    block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), end));
    if (secondUse)
        block.append(SemanticInstruction(SemanticOperation::OP_ZERO_EXTEND, t64,
                                         gpr(ia32dis::AMD64_REG_RSI, 64), result));
    addCheck(subject, ia32dis::AMD64_REG_RDI, 64);
    if (secondUse)
        addCheck(subject, ia32dis::AMD64_REG_RSI, 64);
    subject.m_pairBits = bits;
    return subject;
}

// An expected word of testFusedWords: the condition, its A64 code, the llvm-mc mnemonic
struct FusedWord {
    SemanticOperation::Condition m_condition;
    uint m_code;
    const char* m_text;
};

// The integer conditions of the compares, in the order of the tests
const SemanticOperation::Condition kIntegerConditions[] = {
    SemanticOperation::COND_EQUAL,                  SemanticOperation::COND_NOT_EQUAL,
    SemanticOperation::COND_SIGNED_LESS,            SemanticOperation::COND_SIGNED_LESS_EQUAL,
    SemanticOperation::COND_SIGNED_GREATER,         SemanticOperation::COND_SIGNED_GREATER_EQUAL,
    SemanticOperation::COND_UNSIGNED_LESS,          SemanticOperation::COND_UNSIGNED_LESS_EQUAL,
    SemanticOperation::COND_UNSIGNED_GREATER,       SemanticOperation::COND_UNSIGNED_GREATER_EQUAL
};
const uint INTEGER_CONDITION_COUNT = sizeof(kIntegerConditions) / sizeof(kIntegerConditions[0]);

// The relation of a compare, from the definitions (the reference of the tests, not the
// lowering): the operands are the low 'bits' bits, signed relations read them as two's
// complement
bool referenceRelation(SemanticOperation::Condition condition, uint64 a, uint64 b, uint bits)
{
    const uint64 mask = (bits == 64) ? ~(uint64)0 : (((uint64)1 << bits) - 1);
    a &= mask;
    b &= mask;
    const uint64 sign = (uint64)1 << (bits - 1);
    const int64_t sa = (int64_t)((a & sign) ? (a | ~mask) : a);
    const int64_t sb = (int64_t)((b & sign) ? (b | ~mask) : b);
    switch (condition)
    {
    case SemanticOperation::COND_EQUAL:                  return a == b;
    case SemanticOperation::COND_NOT_EQUAL:              return a != b;
    case SemanticOperation::COND_SIGNED_LESS:            return sa < sb;
    case SemanticOperation::COND_SIGNED_LESS_EQUAL:      return sa <= sb;
    case SemanticOperation::COND_SIGNED_GREATER:         return sa > sb;
    case SemanticOperation::COND_SIGNED_GREATER_EQUAL:   return sa >= sb;
    case SemanticOperation::COND_UNSIGNED_LESS:          return a < b;
    case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:    return a <= b;
    case SemanticOperation::COND_UNSIGNED_GREATER:       return a > b;
    case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL: return a >= b;
    default:                                             return false;
    }
}

// The number of words of a code buffer which match a mask and a value
uint countWords(const SemanticLoweredBlock& code, uint32 mask, uint32 value)
{
    uint count = 0;
    const uint words = code.m_code.getSize() / 4;
    for (uint i = 0; i < words; i++)
    {
        if ((wordAt(code.m_code, i) & mask) == value)
            count++;
    }
    return count;
}

// The bitfield moves with opc 01 (bfi and bfxil, the merge of the low bits into a
// register, the bytes above kept): 32 bit 0x33000000, 64 bit 0xB3000000; bit 22 (N) is free
uint countBitfieldInserts(const SemanticLoweredBlock& code)
{
    return countWords(code, 0xFF800000u, 0x33000000u) + countWords(code, 0xFF800000u, 0xB3000000u);
}

// A block lowered with the pinned slots 'pins' and the pool 'pool' (legalized for the target)
void lowerWithPins(const SemanticBlock& block, const cArray<A64Lowering::PinnedSlot>& pins,
                   uint32 pool, SemanticLoweredBlock& result)
{
    StateMap map;
    A64Lowering lowering;
    lowering.setFeatures(ArmFeatureSet());
    lowering.setPinnedSlots(pins);
    lowering.setTemporaryRegisters(pool);
    SemanticBlock legalized(block);
    ArchitectureDescriptionPtr guest(new AMD64Architecture());
    SemanticLegalizer legalizer(guest, lowering.getTarget());
    legalizer.legalize(legalized);
    lowering.lowerBlock(legalized, map, result);
}

// The block of the words: rax (pinned in x21) compared with 5, the branch to the next
// instruction. The compare with a NOT (pass 1) or a MOVE (pass 2) of the boolean between
SemanticBlock immediateCompareBlock(SemanticOperation::Condition condition, uint pass)
{
    SemanticBlock block = newBlock();
    const SemanticType t1 = SemanticType::integer(1);
    const SemanticType t64 = SemanticType::integer(64);
    const SemanticOperand result = block.newTemporary(t1);
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, t64, result,
                                gpr(ia32dis::AMD64_REG_RAX, 64),
                                SemanticOperand::immediate(5, t64));
    compare.setCondition(condition);
    block.append(compare);
    SemanticOperand flag = result;
    if (pass != 0)
    {
        flag = block.newTemporary(t1);
        block.append(SemanticInstruction((pass == 1) ? SemanticOperation::OP_NOT :
                                         SemanticOperation::OP_MOVE, t1, flag, result));
    }
    const SemanticOperand next = block.newLabel();
    block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                     SemanticOperand(), flag, next));
    block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), next));
    return block;
}

// The words of a block: the integer compare with an immediate of the fusion
// (cmp + b.cond), and the same block with a label between the compare and the branch
// (not fused): the difference is the words the fusion saves. The block is add, compare
// and branch on the sum (rax + rcx)
SemanticBlock addCompareBranchBlock(bool labelBetween)
{
    SemanticBlock block = newBlock();
    const SemanticType t1 = SemanticType::integer(1);
    const SemanticType t64 = SemanticType::integer(64);
    const SemanticOperand sum = block.newTemporary(t64);
    block.append(SemanticInstruction(SemanticOperation::OP_ADD, t64, sum,
                                     gpr(ia32dis::AMD64_REG_RAX, 64),
                                     gpr(ia32dis::AMD64_REG_RCX, 64)));
    const SemanticOperand result = block.newTemporary(t1);
    SemanticInstruction compare(SemanticOperation::OP_COMPARE, t64, result, sum,
                                SemanticOperand::immediate(10, t64));
    compare.setCondition(SemanticOperation::COND_UNSIGNED_LESS);
    block.append(compare);
    const SemanticOperand label = block.newLabel();
    const SemanticOperand taken = block.newLabel();
    if (labelBetween)
        block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), label));
    block.append(SemanticInstruction(SemanticOperation::OP_BRANCH_CONDITIONAL, t64,
                                     SemanticOperand(), result, taken));
    block.append(SemanticInstruction(SemanticOperation::OP_MOVE, t64,
                                     gpr(ia32dis::AMD64_REG_RDI, 64),
                                     SemanticOperand::immediate(0x11, t64)));
    block.append(SemanticInstruction(SemanticOperation::OP_LABEL, t64, SemanticOperand(), taken));
    return block;
}

// ----------------------------------------------------------------------
// The tests
// ----------------------------------------------------------------------

// The access words of a slot pinned in x21, at offset 0x100 of the AMD64 map: the load
// into x9 (or w9) and the store of x11 (or w11). The words are llvm-mc's
struct AccessWord {
    a64::MemSize m_size;
    bool m_sign;
    a64::Width m_width;
    uint32 m_word;
    const char* m_text;
};

class TestObjectTestA64LoweringAlloc : public cTestObject {
public:
    TestObjectTestA64LoweringAlloc() : m_runs(0) {}

    // Every width and sign of a load, both widths of the register, as llvm-mc encodes them
    void testLoadWords()
    {
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = oneSlot(0x100, 21);
        const AccessWord loads[] = {
            { a64::MemSize::SZ8,  false, a64::Width::W, 0x53001EA9, "uxtb w9, w21" },
            { a64::MemSize::SZ8,  false, a64::Width::X, 0xD3401EA9, "ubfx x9, x21, #0, #8" },
            { a64::MemSize::SZ8,  true,  a64::Width::W, 0x13001EA9, "sxtb w9, w21" },
            { a64::MemSize::SZ8,  true,  a64::Width::X, 0x93401EA9, "sxtb x9, w21" },
            { a64::MemSize::SZ16, false, a64::Width::W, 0x53003EA9, "uxth w9, w21" },
            { a64::MemSize::SZ16, false, a64::Width::X, 0xD3403EA9, "ubfx x9, x21, #0, #16" },
            { a64::MemSize::SZ16, true,  a64::Width::W, 0x13003EA9, "sxth w9, w21" },
            { a64::MemSize::SZ16, true,  a64::Width::X, 0x93403EA9, "sxth x9, w21" },
            { a64::MemSize::SZ32, false, a64::Width::W, 0x2A1503E9, "mov w9, w21" },
            { a64::MemSize::SZ32, false, a64::Width::X, 0x2A1503E9, "mov w9, w21" },
            { a64::MemSize::SZ32, true,  a64::Width::W, 0x2A1503E9, "mov w9, w21" },
            { a64::MemSize::SZ32, true,  a64::Width::X, 0x93407EA9, "sxtw x9, w21" },
            { a64::MemSize::SZ64, false, a64::Width::X, 0xAA1503E9, "mov x9, x21" }
        };
        for (uint i = 0; i < sizeof(loads) / sizeof(loads[0]); i++)
        {
            SemanticLoweredBlock result;
            probeWords(pins, map, a64::MemOp::LOAD, 9, 0x100, loads[i].m_size, loads[i].m_sign,
                       loads[i].m_width, result);
            TESTS_ASSERT(result.m_code.getSize() == 4);
            if (wordAt(result.m_code, 0) != loads[i].m_word)
                printf("  load %u: %s is 0x%08x\n", (unsigned)i, loads[i].m_text,
                       (unsigned)wordAt(result.m_code, 0));
            TESTS_ASSERT(wordAt(result.m_code, 0) == loads[i].m_word);
        }
    }

    // Every width of a store: the low bits of the register are replaced (bfi #0, N),
    // the other bytes of the slot keep their value, as the memory store does
    void testStoreWords()
    {
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = oneSlot(0x100, 21);
        const AccessWord stores[] = {
            { a64::MemSize::SZ8,  false, a64::Width::W, 0xB3401D75, "bfxil x21, x11, #0, #8 (bfi)" },
            { a64::MemSize::SZ16, false, a64::Width::W, 0xB3403D75, "bfxil x21, x11, #0, #16 (bfi)" },
            { a64::MemSize::SZ32, false, a64::Width::W, 0xB3407D75, "bfxil x21, x11, #0, #32 (bfi)" },
            { a64::MemSize::SZ64, false, a64::Width::X, 0xAA0B03F5, "mov x21, x11" }
        };
        for (uint i = 0; i < sizeof(stores) / sizeof(stores[0]); i++)
        {
            SemanticLoweredBlock result;
            probeWords(pins, map, a64::MemOp::STORE, 11, 0x100, stores[i].m_size, false,
                       stores[i].m_width, result);
            TESTS_ASSERT(result.m_code.getSize() == 4);
            if (wordAt(result.m_code, 0) != stores[i].m_word)
                printf("  store %u: %s is 0x%08x\n", (unsigned)i, stores[i].m_text,
                       (unsigned)wordAt(result.m_code, 0));
            TESTS_ASSERT(wordAt(result.m_code, 0) == stores[i].m_word);
        }
        // A slot that is not pinned is the memory access (the control of the words)
        SemanticLoweredBlock result;
        probeWords(cArray<A64Lowering::PinnedSlot>(), map, a64::MemOp::LOAD, 9, 0x100,
                   a64::MemSize::SZ64, false, a64::Width::X, result);
        TESTS_ASSERT(wordAt(result.m_code, 0) == 0xF9408389);
    }

    // The refusals of the access: the start inside a slot, the crossing, the 128 bit
    // access and a float or vector access outside a bracket
    void testAccessRefusals()
    {
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = oneSlot(0x100, 21);
        TESTS_ASSERT(accessThrows(pins, map, a64::MemOp::LOAD, 9, 0x104, a64::MemSize::SZ32));
        TESTS_ASSERT(accessThrows(pins, map, a64::MemOp::STORE, 11, 0x107, a64::MemSize::SZ8));
        TESTS_ASSERT(accessThrows(pins, map, a64::MemOp::LOAD, 9, 0xFC, a64::MemSize::SZ64));
        TESTS_ASSERT(accessThrows(pins, map, a64::MemOp::LOAD, 9, 0x100, a64::MemSize::SZ128));
        // Outside the slot: the access is the memory access, no refusal
        TESTS_ASSERT(!accessThrows(pins, map, a64::MemOp::LOAD, 9, 0x108, a64::MemSize::SZ64));
        TESTS_ASSERT(!accessThrows(pins, map, a64::MemOp::LOAD, 9, 0xF8, a64::MemSize::SZ64));
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
            SemanticLoweredBlock result;
            bool thrown = false;
            XSTL_TRY
            {
                SlotProbe probe(block, map, result, pins);
                probe.accessFp(a64::MemOp::LOAD, 0, 0x100, a64::MemSize::SZ64);
            }
            XSTL_CATCH(cException&)
            {
                thrown = true;
            }
            TESTS_ASSERT(thrown);
        }
    }

    // The configurations: the registers the contract keeps are refused, the others are
    // accepted, two slots in one register and overlapping slots are refused
    void testConfigurationRefusals()
    {
        const uint refused[] = { 9, 10, 15, 16, 17, 18, 27, 28, 29, 30, 31 };
        for (uint i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
            TESTS_ASSERT(configurationThrows(oneSlot(0x100, refused[i])));
        const uint accepted[] = { 0, 8, 19, 20, 26 };
        for (uint i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++)
            TESTS_ASSERT(!configurationThrows(oneSlot(0x100, accepted[i])));

        cArray<A64Lowering::PinnedSlot> twoRegisters = oneSlot(0x100, 21);
        A64Lowering::PinnedSlot second;
        second.stateOffset = 0x108;
        second.hostRegister = 21;
        twoRegisters.append(second);
        TESTS_ASSERT(configurationThrows(twoRegisters));

        cArray<A64Lowering::PinnedSlot> overlapping = oneSlot(0x100, 21);
        second.stateOffset = 0x104;
        second.hostRegister = 22;
        overlapping.append(second);
        TESTS_ASSERT(configurationThrows(overlapping));

        cArray<A64Lowering::PinnedSlot> sameOffset = oneSlot(0x100, 21);
        second.stateOffset = 0x100;
        second.hostRegister = 22;
        sameOffset.append(second);
        TESTS_ASSERT(configurationThrows(sameOffset));

        // The state register and the memory base are refused by the block lowering
        const cArray<A64Lowering::PinnedSlot> inState = oneSlot(0x100, 20);
        StateMap stateIn20(20);
        SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        SemanticLoweredBlock result;
        bool thrown = false;
        XSTL_TRY
        {
            A64Lowering lowering;
            lowering.setPinnedSlots(inState);
            lowering.lowerBlock(block, stateIn20, result);
        }
        XSTL_CATCH(cException&)
        {
            thrown = true;
        }
        TESTS_ASSERT(thrown);
    }

    // An empty configuration, and a configuration whose slots no block of the lowering
    // touches, give the words of the default configuration
    void testDefaultWords()
    {
        StateMap map;
        SemanticBlock block = newBlock();
        const SemanticOperand t0 = block.newTemporary(SemanticType::integer(64));
        block.append(SemanticInstruction(SemanticOperation::OP_ADD, SemanticType::integer(64),
                                         t0, gpr(ia32dis::AMD64_REG_RDI, 64),
                                         SemanticOperand::immediate(4, SemanticType::integer(64))));
        block.append(SemanticInstruction(SemanticOperation::OP_MOVE, SemanticType::integer(64),
                                         gpr(ia32dis::AMD64_REG_R8, 64), t0));
        A64Lowering defaults;
        SemanticLoweredBlock plain;
        defaults.lowerBlock(block, map, plain);

        A64Lowering empty;
        empty.setPinnedSlots(cArray<A64Lowering::PinnedSlot>());
        SemanticLoweredBlock none;
        empty.lowerBlock(block, map, none);
        TESTS_ASSERT(plain.m_code.getSize() == none.m_code.getSize());
        TESTS_ASSERT(memcmp(plain.m_code.getBuffer(), none.m_code.getBuffer(), plain.m_code.getSize()) == 0);

        A64Lowering pinned;
        pinned.setPinnedSlots(testPins(map));
        SemanticLoweredBlock untouched;
        pinned.lowerBlock(block, map, untouched);
        TESTS_ASSERT(plain.m_code.getSize() == untouched.m_code.getSize());
        TESTS_ASSERT(memcmp(plain.m_code.getBuffer(), untouched.m_code.getBuffer(), plain.m_code.getSize()) == 0);
    }

    // A bracketed operation stores every pinned register before it and reloads it after
    // it: the first words are the stores in order, the last ones are the reloads
    void testBracketWords()
    {
        StateMap map;
        Subject subject = divideSubject(false);
        A64Lowering lowering;
        lowering.setFeatures(ArmFeatureSet());
        lowering.setPinnedSlots(testPins(map));
        SemanticBlock legalized(subject.m_block);
        ArchitectureDescriptionPtr guest(new AMD64Architecture());
        SemanticLegalizer legalizer(guest, lowering.getTarget());
        legalizer.legalize(legalized);
        SemanticLoweredBlock result;
        lowering.lowerBlock(legalized, map, result);
        const uint words = result.m_code.getSize() / 4;
        TESTS_ASSERT(words > 10);
        // The stores, in the order of the pins: x0, x3, x19, x20, x8 to the slots of
        // rax, rcx, rdx, rbx, rsi (the first instruction is the 128 bit concatenation)
        const uint32 stores[] = { 0xF9008380, 0xF9008783, 0xF9008B93, 0xF9008F94, 0xF9009B88 };
        const uint32 reloads[] = { 0xF9408380, 0xF9408783, 0xF9408B93, 0xF9408F94, 0xF9409B88 };
        for (uint i = 0; i < 5; i++)
            TESTS_ASSERT(wordAt(result.m_code, i) == stores[i]);
        // The reloads come after the bracketed instructions that wrote the memory: they
        // are one run of five words, after the stores
        bool found = false;
        for (uint i = 5; (i + 5 <= words) && !found; i++)
        {
            found = true;
            for (uint j = 0; j < 5; j++)
                found = found && (wordAt(result.m_code, i + j) == reloads[j]);
        }
        TESTS_ASSERT(found);
    }

    // The runs of the subjects on the native backend (arm64 hosts) and on the lift-back
    // backend (every host). The pinned and plain blocks are the same bytes in the state
    void testRuns()
    {
        loweringdiff::A64LiftBackBackend liftBack;
        liftBack.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        m_runs += runAll(liftBack, "lift-back", 0);
        m_runs += runAll(liftBack, "lift-back", POOL_ALL);
        m_runs += runAll(liftBack, "lift-back", POOL_EIGHT);
        loweringdiff::A64NativeBackend native;
        native.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        cString whyNot;
        if (native.available(whyNot))
        {
            m_runs += runAll(native, "native", 0);
            m_runs += runAll(native, "native", POOL_ALL);
            m_runs += runAll(native, "native", POOL_EIGHT);
        }
        else
            printf("  native runs skipped: %s\n", whyNot.getASCIIstring().getBuffer());
    }

    // The empty pool is the default: the same words, and a pool changes them (the test
    // is not vacuous)
    void testEmptyPoolWords()
    {
        Subject subject = overflowSubject();
        SemanticLoweredBlock plain;
        SemanticLoweredBlock empty;
        SemanticLoweredBlock pooled;
        lowerWithoutPoolCall(subject.m_block, plain);
        lowerWithPool(subject.m_block, 0, empty);
        lowerWithPool(subject.m_block, POOL_ALL, pooled);
        TESTS_ASSERT(plain.m_code.getSize() > 0);
        TESTS_ASSERT(sameCode(plain, empty));
        TESTS_ASSERT(!sameCode(plain, pooled));
    }

    // Ten live temporaries: with the eight registers of the small pool, the temporaries
    // 0..7 (the first ones) take the registers and the 8th and 9th stay in their slots.
    // With the whole pool none of the ten is in memory
    void testOverflowWords()
    {
        StateMap map;
        Subject subject = overflowSubject();
        SemanticLoweredBlock eight;
        SemanticLoweredBlock all;
        lowerWithPool(subject.m_block, POOL_EIGHT, eight);
        lowerWithPool(subject.m_block, POOL_ALL, all);
        for (uint t = 0; t < 10; t++)
        {
            const uint offset = map.getTemporaryOffset(t);
            TESTS_ASSERT(slotAccesses(all, offset) == 0);
            // A temporary in memory: its definition, and each read (temporary 9 is read twice)
            TESTS_ASSERT(slotAccesses(eight, offset) == ((t < 8) ? 0u : ((t == 8) ? 2u : 3u)));
        }
    }

    // A temporary of a group which is not one of the core, memory, ALU or integer groups
    // stays in its slot: the blocks of the bracketed groups lower to the same words with
    // any pool, and an integer temporary of the ALU group is in a register
    void testIneligibleWords()
    {
        Subject divide = divideSubject(false);
        Subject vector = vectorSubject();
        Subject x87 = x87Subject();
        Subject atomic = atomicSubject();
        Subject* subjects[] = { &divide, &vector, &x87, &atomic };
        for (uint i = 0; i < sizeof(subjects) / sizeof(subjects[0]); i++)
        {
            SemanticLoweredBlock plain;
            SemanticLoweredBlock pooled;
            lowerWithoutPoolCall(subjects[i]->m_block, plain);
            lowerWithPool(subjects[i]->m_block, POOL_ALL, pooled);
            if (!sameCode(plain, pooled))
                printf("  %s: the words differ with the pool\n", subjects[i]->m_name);
            TESTS_ASSERT(sameCode(plain, pooled));
        }
        Subject integer = integerSubject(64, false);
        SemanticLoweredBlock plain;
        SemanticLoweredBlock pooled;
        lowerWithoutPoolCall(integer.m_block, plain);
        lowerWithPool(integer.m_block, POOL_ALL, pooled);
        TESTS_ASSERT(!sameCode(plain, pooled));
    }

    // A temporary whose mentions all have one width is stored with a plain move (no merge
    // with the old register contents) at 8, 16, 32 and 64 bits, and stays out of its slot.
    // A temporary written at one width and read at another keeps the merge store
    void testWholeStoreWords()
    {
        StateMap map;
        for (uint bits = 8; bits <= 64; bits *= 2)
        {
            Subject subject = integerSubject(bits, false);
            SemanticLoweredBlock pooled;
            lowerWithPool(subject.m_block, POOL_ALL, pooled);
            TESTS_ASSERT(countBitfieldInserts(pooled) == 0);
            TESTS_ASSERT(slotAccesses(pooled, map.getTemporaryOffset(0)) == 0);
        }
        Subject partial = partialWriteSubject();
        SemanticLoweredBlock mixed;
        lowerWithPool(partial.m_block, POOL_ALL, mixed);
        TESTS_ASSERT(countBitfieldInserts(mixed) == 1);
        TESTS_ASSERT(slotAccesses(mixed, map.getTemporaryOffset(0)) == 0);
        printf("  whole stores: no merge in the 8, 16, 32 and 64 bit temporaries; a mixed one keeps 1\n");
    }

    // The loop of loopSubject(): the step is defined before the label and read in the loop.
    // Its register must not be given to the scaled temporary: the loop's words are
    // the same as the words of the loop lowered without a pool, with the step and the
    // scaled temporary in two registers (checked by the runs against the interpreter)
    void testLoopWords()
    {
        Subject subject = loopSubject();
        SemanticLoweredBlock plain;
        SemanticLoweredBlock pooled;
        lowerWithoutPoolCall(subject.m_block, plain);
        lowerWithPool(subject.m_block, POOL_ALL, pooled);
        TESTS_ASSERT(!sameCode(plain, pooled));
        // The backward branch is still the last word of the loop (a b.cond or cbnz to the label)
        TESTS_ASSERT(pooled.m_code.getSize() >= 4);
        StateMap map;
        uint plainSlots = 0;
        uint pooledSlots = 0;
        for (uint t = 0; t < 4; t++)
        {
            plainSlots += slotAccesses(plain, map.getTemporaryOffset(t));
            pooledSlots += slotAccesses(pooled, map.getTemporaryOffset(t));
        }
        printf("  loop words: %u without a pool, %u with the whole pool; temporary slot "
               "accesses %u and %u\n", (unsigned)(plain.m_code.getSize() / 4),
               (unsigned)(pooled.m_code.getSize() / 4), (unsigned)plainSlots, (unsigned)pooledSlots);
    }

    // The refusals: a register outside x0..x8 and x19..x26, and a pool register which is a
    // pinned slot's register (the state and the base are outside the allowed registers)
    void testRefusedTemporaries()
    {
        const uint32 refused[] = { 1u << 9, 1u << 16, 1u << 18, 1u << 27, 1u << 28, 1u << 30 };
        for (uint i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
        {
            A64Lowering lowering;
            bool thrown = false;
            XSTL_TRY
            {
                lowering.setTemporaryRegisters(refused[i]);
            }
            XSTL_CATCH(cException&)
            {
                thrown = true;
            }
            TESTS_ASSERT(thrown);
        }
        A64Lowering accepted;
        accepted.setTemporaryRegisters(POOL_ALL);
        TESTS_ASSERT(accepted.getTemporaryRegisters() == POOL_ALL);
        TESTS_ASSERT(!poolThrows(0x40, cArray<A64Lowering::PinnedSlot>()));
        // The pinned slots of testPins() are in x0, x3, x19, x20 and x8
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = testPins(map);
        TESTS_ASSERT(poolThrows(1u << 0, pins));
        TESTS_ASSERT(poolThrows(1u << 3, pins));
        TESTS_ASSERT(poolThrows(1u << 19, pins));
        TESTS_ASSERT(poolThrows(1u << 8, pins));
        TESTS_ASSERT(!poolThrows(1u << 1, pins));
        TESTS_ASSERT(!poolThrows(1u << 21, pins));
    }

    // The words of a compare with an immediate and its branch, one example per condition:
    // mov x9, x21 (the pinned rax), cmp x9, #5, b.<cond> #4 (to the next word), and the
    // fall-through jump. The words are llvm-mc's (llvm-mc -show-encoding): mov x9, x21 is
    // 0xAA1503E9, cmp x9, #5 is 0xF100153F, and b.<cond> #4 is 0x54000020 | the condition
    void testFusedWords()
    {
        const cArray<A64Lowering::PinnedSlot> pins = oneSlot(0x100, 21);
        const FusedWord words[] = {
            { SemanticOperation::COND_EQUAL,                  0,  "b.eq" },
            { SemanticOperation::COND_NOT_EQUAL,              1,  "b.ne" },
            { SemanticOperation::COND_SIGNED_LESS,            11, "b.lt" },
            { SemanticOperation::COND_SIGNED_LESS_EQUAL,      13, "b.le" },
            { SemanticOperation::COND_SIGNED_GREATER,         12, "b.gt" },
            { SemanticOperation::COND_SIGNED_GREATER_EQUAL,   10, "b.ge" },
            { SemanticOperation::COND_UNSIGNED_LESS,          3,  "b.lo" },
            { SemanticOperation::COND_UNSIGNED_LESS_EQUAL,    9,  "b.ls" },
            { SemanticOperation::COND_UNSIGNED_GREATER,       8,  "b.hi" },
            { SemanticOperation::COND_UNSIGNED_GREATER_EQUAL, 2,  "b.hs" }
        };
        TESTS_ASSERT(sizeof(words) / sizeof(words[0]) == INTEGER_CONDITION_COUNT);
        for (uint i = 0; i < INTEGER_CONDITION_COUNT; i++)
        {
            // The direct branch, and the branch after a NOT (the inverted condition)
            for (uint pass = 0; pass < 2; pass++)
            {
                SemanticLoweredBlock result;
                const uint code = words[i].m_code ^ pass;
                lowerWithPins(immediateCompareBlock(words[i].m_condition, pass), pins, 0, result);
                if ((result.m_code.getSize() != 16) || (wordAt(result.m_code, 0) != 0xAA1503E9u) ||
                    (wordAt(result.m_code, 1) != 0xF100153Fu) ||
                    (wordAt(result.m_code, 2) != (0x54000020u | code)))
                {
                    printf("  %s (pass %u): %u bytes, words 0x%08x 0x%08x 0x%08x\n",
                           words[i].m_text, (unsigned)pass, (unsigned)result.m_code.getSize(),
                           (unsigned)wordAt(result.m_code, 0), (unsigned)wordAt(result.m_code, 1),
                           (unsigned)wordAt(result.m_code, 2));
                }
                TESTS_ASSERT(result.m_code.getSize() == 16);
                TESTS_ASSERT(wordAt(result.m_code, 0) == 0xAA1503E9u);
                TESTS_ASSERT(wordAt(result.m_code, 1) == 0xF100153Fu);
                TESTS_ASSERT(wordAt(result.m_code, 2) == (0x54000020u | code));
                // No boolean is set and tested: no cset, no cbnz
                TESTS_ASSERT(countWords(result, 0x7F000000u, 0x35000000u) == 0);
                TESTS_ASSERT(countWords(result, 0xFFFF0FE0u, 0x1A9F07E0u) == 0);
            }
        }
    }

    // A second use of the boolean after the branch: the compare is not fused, so the
    // boolean is set (cset) and tested (cbnz); the same block with one use is fused
    void testSecondUseWords()
    {
        for (uint i = 0; i < INTEGER_CONDITION_COUNT; i++)
        {
            Subject unfused = fusedSubject(64, kIntegerConditions[i], false, 0, true);
            Subject fused = fusedSubject(64, kIntegerConditions[i], false, 0, false);
            SemanticLoweredBlock plain;
            SemanticLoweredBlock single;
            lowerWithPins(unfused.m_block, cArray<A64Lowering::PinnedSlot>(), 0, plain);
            lowerWithPins(fused.m_block, cArray<A64Lowering::PinnedSlot>(), 0, single);
            TESTS_ASSERT(countWords(plain, 0x7F000000u, 0x35000000u) == 1);
            TESTS_ASSERT(countWords(plain, 0xFFFF0FE0u, 0x1A9F07E0u) == 1);
            TESTS_ASSERT(countWords(single, 0x7F000000u, 0x35000000u) == 0);
            TESTS_ASSERT(countWords(single, 0xFFFF0FE0u, 0x1A9F07E0u) == 0);
        }
    }

    // The words a fusion saves: the add, compare and branch block, fused and with a label
    // between the compare and the branch (which keeps them apart). The pins and the pool
    // of the runs are used, and without them
    void testFusedWordsSaved()
    {
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = testPins(map);
        const cArray<A64Lowering::PinnedSlot> none;
        const uint32 pools[] = { 0, POOL_ALL };
        const cArray<A64Lowering::PinnedSlot> pinned[] = { none, pins };
        for (uint p = 0; p < 2; p++)
        {
            for (uint c = 0; c < sizeof(pools) / sizeof(pools[0]); c++)
            {
                SemanticLoweredBlock fused;
                SemanticLoweredBlock unfused;
                lowerWithPins(addCompareBranchBlock(false), pinned[p], pools[c], fused);
                lowerWithPins(addCompareBranchBlock(true), pinned[p], pools[c], unfused);
                const uint fusedWords = fused.m_code.getSize() / 4;
                const uint unfusedWords = unfused.m_code.getSize() / 4;
                printf("  add, compare and branch (%s pins, pool 0x%x): %u words fused, %u unfused, "
                       "%u saved\n", (p == 1) ? "with" : "without", (unsigned)pools[c],
                       (unsigned)fusedWords, (unsigned)unfusedWords,
                       (unsigned)(unfusedWords - fusedWords));
                TESTS_ASSERT(unfusedWords > fusedWords);
                TESTS_ASSERT(countWords(fused, 0x7F000000u, 0x35000000u) == 0);
                TESTS_ASSERT(countWords(unfused, 0x7F000000u, 0x35000000u) == 1);
            }
        }
    }

    // The fused subjects against the interpreter and the reference relation, from the
    // definitions: each trial's operand pair gives the taken or not taken branch, and the
    // rdi of the block, the rsi of a second use. Every condition is taken and not taken
    void testFusedOracle()
    {
        ArchitectureDescriptionPtr guest(new AMD64Architecture());
        uint checked = 0;
        for (uint bits = 8; bits <= 64; bits *= 2)
        {
            for (uint i = 0; i < INTEGER_CONDITION_COUNT; i++)
            {
                uint taken = 0;
                uint notTaken = 0;
                for (uint temporaries = 0; temporaries < 2; temporaries++)
                {
                    for (uint pass = 0; pass < 3; pass++)
                    {
                        for (uint second = 0; second < 2; second++)
                        {
                            // A second use with the direct branch of each operand kind,
                            // and the NOT and MOVE of the boolean with guest operands
                            if (second && (pass != 0) && !((pass == 1) && (temporaries == 0)))
                                continue;
                            Subject subject = fusedSubject(bits, kIntegerConditions[i],
                                                           temporaries != 0, pass, second != 0);
                            for (uint k = 0; k < PAIR_COUNT; k++)
                            {
                                uint64 a = 0;
                                uint64 b = 0;
                                comparePairs(bits, k, a, b);
                                uint8 window[WINDOW_SIZE];
                                memset(window, 0, sizeof(window));
                                WindowMemory memory(window);
                                SemanticInterpreter interpreter(guest, memory);
                                interpreter.setRegister(ia32dis::AMD64_REG_RAX, SemanticValue(a));
                                interpreter.setRegister(ia32dis::AMD64_REG_RCX, SemanticValue(b));
                                SemanticBlock oracle(subject.m_block);
                                oracle.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, 0x1004));
                                const SemanticInterpreter::ExitReason reason = interpreter.run(oracle);
                                TESTS_ASSERT(reason == SemanticInterpreter::EXIT_FALL_THROUGH);
                                const bool relation = referenceRelation(kIntegerConditions[i], a, b, bits);
                                const bool isTaken = relation != (pass == 1);
                                const uint64 rdi = interpreter.getRegister(ia32dis::AMD64_REG_RDI).getWord(0);
                                TESTS_ASSERT(rdi == (isTaken ? 0x22u : 0x11u));
                                if (second)
                                {
                                    const uint64 rsi = interpreter.getRegister(ia32dis::AMD64_REG_RSI).getWord(0);
                                    TESTS_ASSERT(rsi == (relation ? 1u : 0u));
                                }
                                if (isTaken)
                                    taken++;
                                else
                                    notTaken++;
                                checked++;
                            }
                        }
                    }
                }
                TESTS_ASSERT(taken > 0);
                TESTS_ASSERT(notTaken > 0);
            }
        }
        printf("  fused compares against the reference relation: %u trials\n", (unsigned)checked);
        m_runs += checked;
    }

    // The fused subjects on one backend: the subjects with the pinned slots and the pool
    // are run against the plain lowering and the interpreter (runSubject), with no pool
    // and the pins, with the pool and no pins, and with both
    uint runFused(loweringdiff::LoweringBackend& backend, const char* label)
    {
        StateMap map;
        const cArray<A64Lowering::PinnedSlot> pins = testPins(map);
        const cArray<A64Lowering::PinnedSlot> none;
        uint runs = 0;
        uint count = 0;
        const uint widths[] = { 8, 16, 32, 64 };
        for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
        {
            for (uint i = 0; i < INTEGER_CONDITION_COUNT; i++)
            {
                for (uint temporaries = 0; temporaries < 2; temporaries++)
                {
                    for (uint pass = 0; pass < 3; pass++)
                    {
                        Subject subject = fusedSubject(widths[w], kIntegerConditions[i],
                                                       temporaries != 0, pass, false);
                        runs += runSubject(backend, subject, map, pins, 0);
                        runs += runSubject(backend, subject, map, none, POOL_ALL);
                        runs += runSubject(backend, subject, map, pins, POOL_ALL);
                        count++;
                    }
                }
                // A second use of the boolean, with the pool and the pins
                Subject second = fusedSubject(widths[w], kIntegerConditions[i], true, 0, true);
                runs += runSubject(backend, second, map, pins, POOL_ALL);
                count++;
            }
        }
        printf("A64 lowering compare and branch fusion (%s): %u subjects, %u trials passed\n",
               label, (unsigned)count, (unsigned)runs);
        return runs;
    }

    void testFusedRuns()
    {
        loweringdiff::A64LiftBackBackend liftBack;
        liftBack.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        m_runs += runFused(liftBack, "lift-back");
        loweringdiff::A64NativeBackend native;
        native.setGuest(OpcodeSubsystems::DISASSEMBLER_AMD_64);
        cString whyNot;
        if (native.available(whyNot))
            m_runs += runFused(native, "native");
        else
            printf("  native fused runs skipped: %s\n", whyNot.getASCIIstring().getBuffer());
    }

    virtual void test()
    {
        testLoadWords();
        testStoreWords();
        testAccessRefusals();
        testConfigurationRefusals();
        testDefaultWords();
        testBracketWords();
        testEmptyPoolWords();
        testOverflowWords();
        testIneligibleWords();
        testWholeStoreWords();
        testLoopWords();
        testRefusedTemporaries();
        testRuns();
        testFusedWords();
        testSecondUseWords();
        testFusedWordsSaved();
        testFusedOracle();
        testFusedRuns();
        
        TESTS_ASSERT(m_runs >= TRIALS * SUBJECT_COUNT);
        printf("A64 lowering pinned slot and temporary tests passed (%u runs)\n", (unsigned)m_runs);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    uint m_runs;
};

} // namespace

// Instance test object
TestObjectTestA64LoweringAlloc g_globalTestA64LoweringAlloc;
