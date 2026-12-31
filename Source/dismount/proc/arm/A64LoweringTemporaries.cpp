/*
 * A64LoweringTemporaries.cpp
 *
 * The temporaries in host registers (A64Lowering::setTemporaryRegisters): the
 * pre-pass of a block, which gives each temporary of the pool its register for
 * the whole of its life (the intervals, the eligibility and the linear scan), and
 * the lookup of an access. An access of a register temporary is the register move
 * of a pinned slot (accessPinned in A64BlockLowering.cpp).
 *
 * Author: Elad Raz <e@eladraz.com>
 */

#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "dismount/semantics/SemanticLowering.h"
#include "A64BlockLowering.h"

namespace {

// The position of a temporary which is not mentioned
const uint NO_POSITION = 0xFFFFFFFF;

// The bytes of a temporary slot (SemanticRegisterMap::getTemporaryOffset) and the
// bytes its register holds
const uint TEMPORARY_SLOT_BYTES = 16;
const uint REGISTER_BYTES = 8;

} // namespace

bool BlockLowering::findTemporary(uint offset, uint bytes, uint& index) const
{
    for (uint i = 0; i < m_temporaries.getSize(); i++)
    {
        const uint start = m_temporaries[i].m_offset;
        if ((offset < start + TEMPORARY_SLOT_BYTES) && (start < offset + bytes))
        {
            index = i;
            return true;
        }
    }
    return false;
}

bool BlockLowering::isEligibleTemporary(const SemanticInstruction& instruction,
                                        const SemanticOperand& operand) const
{
    // An integer of 64 bits or less, a scalar (the register holds 8 bytes)
    const SemanticType& type = operand.getType();
    if ((type.getKind() != SemanticType::KIND_INTEGER) || type.isVector() ||
        type.isScalable() || (type.getTotalBits() > 64))
        return false;
    // Only the groups whose code reads and writes the temporary as an operand
    // (through accessSlot). Every other group may address the slots directly, or
    // needs the memory (the bracketed and the vector groups): the temporary stays
    // in its slot when the instruction is one of them
    const SemanticOperation::Operation operation = instruction.getOperation();
    const SemanticType& instructionType = instruction.getType();
    if (a64lowering::isSupportedModule(operation, instructionType) ||
        a64lowering::isSupportedFloat(operation, instructionType) ||
        a64lowering::isSupportedConvert(operation, instructionType) ||
        a64lowering::isSupportedFloatRules(operation, instructionType) ||
        a64lowering::isSupportedWide(operation, instructionType) ||
        a64lowering::isSupportedVector(operation, instructionType) ||
        a64lowering::isSupportedAtomic(operation, instructionType) ||
        a64lowering::isSupportedX87(operation, instructionType))
        return false;
    return a64lowering::isSupportedCore(operation, instructionType) ||
           a64lowering::isSupportedMemory(operation, instructionType) ||
           a64lowering::isSupportedAlu(operation, instructionType) ||
           a64lowering::isSupportedInteger(operation, instructionType);
}

void BlockLowering::assignTemporaries(const SemanticRegisterMap& registerMap, uint32 pool)
{
    m_temporaries = cArray<TemporaryRegister>();
    if (pool == 0)
        return;
    const SemanticBlock& block = getBlock();
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    const uint count = block.getTemporariesCount();
    const uint length = instructions.length();
    if (count == 0)
        return;

    // Pass 1: the first and the last mention of each temporary (the positions are
    // the instruction indices), and whether every mention is eligible
    cArray<uint> first(count);
    cArray<uint> last(count);
    cArray<uint> eligible(count);
    cArray<uint> bits(count);
    cArray<uint> whole(count);
    for (uint t = 0; t < count; t++)
    {
        first[t] = NO_POSITION;
        last[t] = 0;
        eligible[t] = 1;
        bits[t] = 0;
        whole[t] = 1;
    }
    uint position = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, position++)
    {
        for (uint s = 0; s <= SemanticInstruction::MAX_SOURCES; s++)
        {
            const SemanticOperand& operand = (s == 0) ? (*i).getDestination() :
                                                        (*i).getSource(s - 1);
            if (operand.getKind() != SemanticOperand::KIND_TEMPORARY)
                continue;
            const uint t = operand.getIndex();
            if (t >= count)
                XSTL_THROW(cException,
                           cString("A64 lowering: a temporary is not of the block").getBuffer(),
                           EXCEPTION_FAILED);
            // Every mention has the width of the first one, so a store always writes
            // the whole value (see TemporaryRegister::m_whole)
            const uint mentionBits = operand.getType().getTotalBits();
            if (first[t] == NO_POSITION)
            {
                first[t] = position;
                bits[t] = mentionBits;
            }
            else if (mentionBits != bits[t])
                whole[t] = 0;
            last[t] = position;
            if (!isEligibleTemporary(*i, operand))
                eligible[t] = 0;
        }
    }

    // Pass 2: a backward branch to a local label (a loop) is an edge [label, branch].
    // A temporary whose interval meets a loop lives over the whole loop, until no
    // interval changes
    cArray<uint> loopStart;
    cArray<uint> loopEnd;
    position = 0;
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++, position++)
    {
        const SemanticOperation::Operation operation = (*i).getOperation();
        const SemanticOperand* target = NULL;
        if (operation == SemanticOperation::OP_BRANCH)
            target = &(*i).getSource(0);
        else if (operation == SemanticOperation::OP_BRANCH_CONDITIONAL)
            target = &(*i).getSource(1);
        if ((target == NULL) || (target->getKind() != SemanticOperand::KIND_LABEL))
            continue;
        const cString name = getLocalLabel(*target);
        uint label = 0;
        uint labelPosition = 0;
        for (cList<SemanticInstruction>::iterator l = instructions.begin();
             l != instructions.end(); l++, labelPosition++)
        {
            if (((*l).getOperation() == SemanticOperation::OP_LABEL) &&
                (getLocalLabel((*l).getSource(0)) == name))
            {
                label = labelPosition;
                break;
            }
        }
        if ((labelPosition == length) || (label >= position))
            continue;
        loopStart.append(label);
        loopEnd.append(position);
    }
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (uint e = 0; e < loopStart.getSize(); e++)
        {
            for (uint t = 0; t < count; t++)
            {
                if ((eligible[t] == 0) || (first[t] == NO_POSITION))
                    continue;
                if ((first[t] > loopEnd[e]) || (last[t] < loopStart[e]))
                    continue;
                if (first[t] > loopStart[e])
                {
                    first[t] = loopStart[e];
                    changed = true;
                }
                if (last[t] < loopEnd[e])
                {
                    last[t] = loopEnd[e];
                    changed = true;
                }
            }
        }
    }

    // The eligible temporaries in the order of their first position (ties by index):
    // a counting sort, so the order is the same on every run
    cArray<uint> starts(length + 2);
    for (uint p = 0; p < length + 2; p++)
        starts[p] = 0;
    uint mentioned = 0;
    for (uint t = 0; t < count; t++)
    {
        if ((eligible[t] == 0) || (first[t] == NO_POSITION))
            continue;
        starts[first[t] + 1]++;
        mentioned++;
    }
    for (uint p = 1; p < length + 2; p++)
        starts[p] += starts[p - 1];
    cArray<uint> order(mentioned);
    for (uint t = 0; t < count; t++)
    {
        if ((eligible[t] == 0) || (first[t] == NO_POSITION))
            continue;
        order[starts[first[t]]++] = t;
    }

    // The linear scan over the pool, the lowest register first. A register is free
    // again after the last mention of its temporary, strictly before the next first
    // mention (an instruction may read a temporary and write another in one register
    // only when it doesn't; a group may write its destination before it reads its
    // sources)
    cArray<uint> registers;
    for (uint r = 0; r < 32; r++)
    {
        if (pool & (1u << r))
            registers.append(r);
    }
    cArray<uint> holder(registers.getSize());
    for (uint r = 0; r < registers.getSize(); r++)
        holder[r] = NO_POSITION;
    for (uint k = 0; k < mentioned; k++)
    {
        const uint t = order[k];
        for (uint r = 0; r < registers.getSize(); r++)
        {
            if ((holder[r] != NO_POSITION) && (last[holder[r]] >= first[t]))
                continue;
            holder[r] = t;
            TemporaryRegister entry;
            entry.m_offset = registerMap.getTemporaryOffset(t);
            entry.m_register = registers[r];
            entry.m_whole = (whole[t] == 1);
            m_temporaries.append(entry);
            break;
        }
        // No register is free over the interval: the temporary stays in its slot
    }
}
