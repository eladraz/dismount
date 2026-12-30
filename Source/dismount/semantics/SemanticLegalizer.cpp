/*
 * SemanticLegalizer.cpp
 *
 * Implementation file
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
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

// Return true if the instruction only computes its destination: removing it
// changes nothing else in the guest state or in the memory
bool isPure(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    return !SemanticOperation::hasSideEffects(operation) &&
           !SemanticOperation::isMemoryAccess(operation) &&
           !SemanticOperation::isControlFlow(operation) &&
           (instruction.getFlagMask() == 0) &&
           ((instruction.getAttributes() &
             (SemanticInstruction::ATTRIBUTE_MAY_FAULT |
              SemanticInstruction::ATTRIBUTE_FLOAT_EXCEPTIONS)) == 0);
}

// True for the operations which compute with the floating point environment:
// the arithmetic, the rounding, the fused operations, the conversions, and the
// compares, pairwise adds, reductions and dot products of floats
bool isFloatOperation(const SemanticInstruction& instruction)
{
    const SemanticOperation::Operation operation = instruction.getOperation();
    if (((operation >= SemanticOperation::OP_FLOAT_ADD) &&
         (operation <= SemanticOperation::OP_FLOAT_RECIPROCAL_SQRT_ESTIMATE)) ||
        (operation == SemanticOperation::OP_SIGNED_TO_FLOAT) ||
        (operation == SemanticOperation::OP_UNSIGNED_TO_FLOAT) ||
        (operation == SemanticOperation::OP_FLOAT_TO_SIGNED) ||
        (operation == SemanticOperation::OP_FLOAT_TO_UNSIGNED))
        return true;
    if ((operation == SemanticOperation::OP_COMPARE) ||
        (operation == SemanticOperation::OP_PAIRWISE_ADD) ||
        (operation == SemanticOperation::OP_REDUCE) ||
        (operation == SemanticOperation::OP_DOT_PRODUCT))
    {
        return (instruction.getType().getKind() == SemanticType::KIND_FLOAT) ||
               (instruction.getSource(0).getType().getKind() ==
                                                SemanticType::KIND_FLOAT);
    }
    return false;
}

// True if the float operation 'instruction' (see isFloatOperation()) depends on
// the guest environment 'environment': it reads the rounding mode of the
// guest (ROUND_DYNAMIC), or the environment has a control field of its own
// (flush to zero, denormals are zero, the default NaN, the half precision,
// the precision or an exception mask). A field which the guest doesn't have
// is NO_FIELD, and it is no dependency
bool dependsOnControl(const SemanticInstruction& instruction,
                      const FloatEnvironment& environment)
{
    if (instruction.getRoundingMode() == SemanticOperation::ROUND_DYNAMIC)
        return true;
    if ((environment.m_precisionOffset != FloatEnvironment::NO_FIELD) ||
        (environment.m_flushToZeroOffset != FloatEnvironment::NO_FIELD) ||
        (environment.m_denormalsAreZeroOffset != FloatEnvironment::NO_FIELD) ||
        (environment.m_flushToZeroHalfOffset != FloatEnvironment::NO_FIELD) ||
        (environment.m_alternativeHalfOffset != FloatEnvironment::NO_FIELD) ||
        (environment.m_defaultNanOffset != FloatEnvironment::NO_FIELD))
        return true;
    for (uint i = 0; i < SemanticFloatFlags::FLOAT_FLAGS_COUNT; i++)
    {
        if (environment.m_maskOffsets[i] != FloatEnvironment::NO_FIELD)
            return true;
    }
    return false;
}

// True if the block has a load with the sequential order (RISC-V lr.aqrl)
bool hasSequentialLoad(const SemanticBlock& block)
{
    const cList<SemanticInstruction>& list = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = list.begin(); i != list.end(); i++)
    {
        if (((*i).getOperation() == SemanticOperation::OP_LOAD) &&
            ((*i).getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL))
            return true;
    }
    return false;
}

// The fences of a memory model: the fences of a total store order guest (x86
// TSO) on a weak target, and the full fence before a sequential load of a weak
// guest (RISC-V lr.aqrl), on any target. TSO allows one reordering only: a
// load may be performed before an earlier store. So a load is ordered before
// the later loads and stores, and a store after the earlier stores (the loads
// before a store are ordered by the fence after them). Each atomic operation
// has a full fence before it. A single threaded guest (see
// SemanticLegalizer::setSingleThreadedGuest) of the same kind gets no fence:
// its atomic operations are only relaxed, and its guest fences are kept.
class MemoryFenceRewrite {
public:
    MemoryFenceRewrite(SemanticBlock& result, bool totalStoreOrder,
                       bool singleThreaded) :
        m_result(result),
        m_totalStoreOrder(totalStoreOrder),
        m_singleThreaded(singleThreaded),
        m_previousFence(-1)
    {
    }

    // Append an instruction of the old block, with its fences
    void rewrite(const SemanticInstruction& instruction)
    {
        const SemanticOperation::Operation operation =
                                                instruction.getOperation();
        if (!m_totalStoreOrder)
        {
            // A sequential load is a load-acquire which must not pass the earlier
            // accesses: a full fence orders them, as the x86 target's mfence does
            if ((operation == SemanticOperation::OP_LOAD) &&
                (instruction.getMemoryOrder() == SemanticOperation::ORDER_SEQUENTIAL))
                fence(SemanticOperation::FENCE_ALL,
                      SemanticOperation::ORDER_SEQUENTIAL);
            append(instruction);
            return;
        }
        if (m_singleThreaded)
        {
            // Only the ordering of the atomic operations is dropped
            SemanticInstruction copy(instruction);
            if (isAtomic(operation))
                copy.setMemoryOrder(SemanticOperation::ORDER_RELAXED);
            append(copy);
            return;
        }
        if (operation == SemanticOperation::OP_STORE)
            fence(SemanticOperation::FENCE_BEFORE_STORES |
                  SemanticOperation::FENCE_AFTER_STORES);
        SemanticInstruction copy(instruction);
        if (isAtomic(operation))
        {
            // The sequential order does not order an earlier plain store with the
            // load of the operation, which a locked instruction of x86 does
            fence(SemanticOperation::FENCE_BEFORE_LOADS |
                  SemanticOperation::FENCE_BEFORE_STORES |
                  SemanticOperation::FENCE_AFTER_LOADS |
                  SemanticOperation::FENCE_AFTER_STORES);
            copy.setMemoryOrder(SemanticOperation::ORDER_SEQUENTIAL);
        }
        append(copy);
        if (operation == SemanticOperation::OP_LOAD)
            fence(SemanticOperation::FENCE_BEFORE_LOADS |
                  SemanticOperation::FENCE_AFTER_LOADS |
                  SemanticOperation::FENCE_AFTER_STORES);
    }

private:
    static bool isAtomic(SemanticOperation::Operation operation)
    {
        return (operation == SemanticOperation::OP_ATOMIC_EXCHANGE) ||
               (operation == SemanticOperation::OP_ATOMIC_COMPARE_EXCHANGE) ||
               (operation == SemanticOperation::OP_ATOMIC_RMW);
    }

    void append(const SemanticInstruction& instruction)
    {
        m_result.append(instruction);
        m_previousFence = -1;
        if (instruction.getOperation() == SemanticOperation::OP_FENCE)
            m_previousFence = (int)instruction.getFenceAccess();
    }

    // Add a fence of 'access', unless the fence right before it already orders
    // all of them (an identical fence, or a stronger one)
    void fence(uint access, SemanticOperation::MemoryOrder order =
                                                SemanticOperation::ORDER_RELAXED)
    {
        if ((m_previousFence >= 0) &&
            (((uint)m_previousFence & access) == access))
            return;
        SemanticInstruction instruction(SemanticOperation::OP_FENCE,
                                        SemanticType(), SemanticOperand());
        instruction.setFenceAccess((uint8)access);
        instruction.setMemoryOrder(order);
        append(instruction);
    }

    // The block being built
    SemanticBlock& m_result;
    // True for a total store order guest on a weak target, else a weak guest
    const bool m_totalStoreOrder;
    // True when the guest runs on one thread: no ordering fence is added
    const bool m_singleThreaded;
    // The access of the fence appended last, or -1 if that is not a fence
    int m_previousFence;
};

} // namespace

SemanticLegalizer::SemanticLegalizer(const ArchitectureDescriptionPtr& guest,
                                     const ArchitectureDescriptionPtr& target) :
    m_guest(guest),
    m_target(target),
    m_preciseFlagsAtFaults(true),
    m_singleThreadedGuest(false)
{
    CHECK((m_guest.getPointer() != NULL) && (m_target.getPointer() != NULL));
}

void SemanticLegalizer::setPreciseFlagsAtFaults(bool precise)
{
    m_preciseFlagsAtFaults = precise;
}

void SemanticLegalizer::setSingleThreadedGuest(bool singleThreaded)
{
    m_singleThreadedGuest = singleThreaded;
}

bool SemanticLegalizer::isSingleThreadedGuest() const
{
    return m_singleThreadedGuest;
}

void SemanticLegalizer::legalize(SemanticBlock& block, uint32 liveOutFlags)
{
    if (block.getArchitecture() != m_guest->getType())
        legalizeFail("legalizer: the block was not lifted from the guest");

    expandSubRegisters(block);
    refuseFloatControlWrites(block);
    expandFlags(block, true, liveOutFlags);
    splitWideValues(block);
    widenNarrowValues(block);
    expandOperations(block);
    removeDeadValues(block);
    enforceMemoryModel(block);
}

void SemanticLegalizer::refuseFloatControlWrites(SemanticBlock& block)
{
    // A target which takes the environment at the block entry never sees a
    // write of the guest control register made inside the block: the
    // operations which follow the write would run in the stale environment
    if (!m_target->takesFloatEnvironmentAtEntry())
        return;

    const uint registers = m_guest->getRegistersCount();
    cBuffer isWritten(registers);
    for (uint r = 0; r < registers; r++)
        isWritten[r] = 0;

    const cList<SemanticInstruction>& instructions = block.getInstructions();
    uint index = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, index++)
    {
        FloatEnvironment environment;
        if (isFloatOperation(*i) &&
            m_guest->getFloatEnvironment((*i).getAttributes(), environment) &&
            (environment.m_controlRegister < registers) &&
            isWritten[environment.m_controlRegister] &&
            dependsOnControl(*i, environment))
        {
            char text[256];
            snprintf(text, sizeof(text),
                     "legalizer: operation %s at guest 0x%llx: the float "
                     "control register is written inside the block",
                     SemanticOperation::getName((*i).getOperation()),
                     (unsigned long long)getGuestAddress(block, index));
            legalizeFail(text);
        }

        const SemanticOperand& destination = (*i).getDestination();
        if (SemanticOperation::hasDestination((*i).getOperation()) &&
            (destination.getKind() == SemanticOperand::KIND_REGISTER) &&
            (destination.getIndex() < registers))
            isWritten[destination.getIndex()] = 1;
    }
}

void SemanticLegalizer::removeDeadValues(SemanticBlock& block)
{
    // The temporaries are written once, so a temporary is dead when no
    // instruction reads it. A dead instruction is replaced by OP_NOP rather
    // than removed: the guest instructions of the block index their first IR
    // instruction, which must stay where it is
    const uint temporaries = block.getTemporariesCount();
    cBuffer isRead(temporaries);

    bool isRemoved = true;
    while (isRemoved)
    {
        isRemoved = false;
        for (uint t = 0; t < temporaries; t++)
            isRead[t] = 0;

        cList<SemanticInstruction>& instructions = block.getInstructions();
        for (cList<SemanticInstruction>::iterator i = instructions.begin();
             i != instructions.end(); i++)
        {
            for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
            {
                const SemanticOperand& source = (*i).getSource(s);
                if (source.getKind() == SemanticOperand::KIND_TEMPORARY)
                    isRead[source.getIndex()] = 1;
            }
        }

        // An instruction removed in this pass still counts as a reader of
        // its sources: they are found dead by the next pass
        for (cList<SemanticInstruction>::iterator i = instructions.begin();
             i != instructions.end(); i++)
        {
            const SemanticOperand& destination = (*i).getDestination();
            if (!SemanticOperation::hasDestination((*i).getOperation()) ||
                (destination.getKind() != SemanticOperand::KIND_TEMPORARY) ||
                isRead[destination.getIndex()] || !isPure(*i))
                continue;
            *i = SemanticInstruction();
            isRemoved = true;
        }
    }
}

void SemanticLegalizer::splitWideValues(SemanticBlock& block)
{
    // No split rule is implemented yet. The guest values are at most 64 bits
    // (RV64) and the AMD64 target holds 64 bit integers natively, so nothing
    // needs splitting. An operation which would need a split is refused by
    // expandOperations(), which asks the target whether it can do the
    // operation on the type
    (void)block;
}

void SemanticLegalizer::expandOperations(SemanticBlock& block)
{
    // No expansion rule is implemented yet: every operation must be one the
    // target does natively. OP_UNDEFINED is a guest instruction which has no
    // semantics, so it can't be translated at all
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    uint index = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, index++)
    {
        const SemanticOperation::Operation operation = (*i).getOperation();
        if (operation == SemanticOperation::OP_UNDEFINED)
        {
            char text[256];
            snprintf(text, sizeof(text),
                     "legalizer: undefined guest instruction at 0x%llx",
                     (unsigned long long)getGuestAddress(block, index));
            legalizeFail(text);
        }
        if (!m_target->isSupported(operation, (*i).getType()))
        {
            char text[256];
            snprintf(text, sizeof(text),
                     "legalizer: operation %s<%llu bits> at guest 0x%llx is not "
                     "supported by the target",
                     SemanticOperation::getName(operation),
                     (unsigned long long)(*i).getType().getTotalBits(),
                     (unsigned long long)getGuestAddress(block, index));
            legalizeFail(text);
        }
    }
}

void SemanticLegalizer::enforceMemoryModel(SemanticBlock& block)
{
    // A guest whose memory model is weaker than the target's (RVWMO on AMD64,
    // total store order) needs no fence for its plain accesses: the target
    // orders the accesses more than the guest requires. A total store order
    // guest on a weak target gets its order from explicit fences (see
    // MemoryFenceRewrite). A weak guest's sequential loads need a full fence
    // before them on any target, so a block without one is left as it is
    const ArchitectureDescription::MemoryModel guestModel =
                                            m_guest->getMemoryModel();
    const ArchitectureDescription::MemoryModel targetModel =
                                            m_target->getMemoryModel();
    const bool totalStoreOrder =
        (guestModel == ArchitectureDescription::MEMORY_TOTAL_STORE_ORDER) &&
        (targetModel == ArchitectureDescription::MEMORY_WEAK);
    const bool sequentialLoads =
        (guestModel == ArchitectureDescription::MEMORY_WEAK) &&
        hasSequentialLoad(block);
    if (!totalStoreOrder && !sequentialLoads)
        return;

    // The result is built in a local block and assigned at the end, as the
    // other rules do. The guest instructions begin at their new indices; the
    // fences of an access belong to the guest instruction of the access
    cList<SemanticInstruction> old = block.getInstructions();
    cList<SemanticBlock::GuestInstruction> guests =
                                            block.getGuestInstructions();
    SemanticBlock result(block.getArchitecture());
    result.setFallThroughAddress(block.getFallThroughAddress());
    // The temporaries and the labels keep their numbers
    for (uint t = 0; t < block.getTemporariesCount(); t++)
        result.newTemporary(SemanticType::integer(1));
    for (uint l = 0; l < block.getLabelsCount(); l++)
        result.newLabel();

    MemoryFenceRewrite rewrite(result, totalStoreOrder, m_singleThreadedGuest);
    cList<SemanticBlock::GuestInstruction>::iterator guest = guests.begin();
    cList<SemanticInstruction>::iterator i = old.begin();
    uint index = 0;
    while (true)
    {
        while ((guest != guests.end()) &&
               ((*guest).m_firstInstruction <= index))
        {
            result.beginGuestInstruction((*guest).m_address, (*guest).m_size);
            guest++;
        }
        if (i == old.end())
            break;
        rewrite.rewrite(*i);
        i++;
        index++;
    }
    block = result;
}
