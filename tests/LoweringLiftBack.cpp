/*
 * LoweringLiftBack.cpp
 *
 * The generic lift-back loop (see LoweringLiftBack.h): fetch a word of the code,
 * lift it through the target, interpret the block, and follow the program counter.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "dismount/ProcessorAddress.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "LoweringLiftBack.h"

namespace loweringdiff {

namespace {

// The most instructions a run may take before it is a failure
const uint DEFAULT_STEP_LIMIT = 100000;

// The memory of a run: the data regions and the code region, addressed as the
// interpreter addresses them. An access outside them is a failed access
class LiftBackMemory : public SemanticMemory {
public:
    explicit LiftBackMemory(const LiftBackRun& run) : m_run(run) {}

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        uint8* at = locate(address, size);
        if (at == NULL)
            return false;
        memcpy(buffer, at, size);
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        uint8* at = locate(address, size);
        if (at == NULL)
            return false;
        memcpy(at, buffer, size);
        return true;
    }

private:
    // The bytes of [address, address + size) when one region holds all of them
    uint8* locate(uint64 address, uint size) const
    {
        const LiftBackRegion* regions[3] = { &m_run.m_code, &m_run.m_data[0], &m_run.m_data[1] };
        const uint count = 1 + m_run.m_dataCount;
        for (uint i = 0; i < count; i++)
        {
            const LiftBackRegion& region = *regions[i];
            if ((region.m_bytes != NULL) && (address >= region.m_base) &&
                (size <= region.m_size) && (address - region.m_base <= region.m_size - size))
                return region.m_bytes + (address - region.m_base);
        }
        return NULL;
    }

    const LiftBackRun& m_run;
};

// The word at address in the code region, little endian. False outside the region
bool fetchWord(const LiftBackRegion& code, uint64 address, uint32& word)
{
    if ((code.m_bytes == NULL) || (address < code.m_base) || (address - code.m_base + 4 > code.m_size))
        return false;
    const uint8* at = code.m_bytes + (address - code.m_base);
    word = (uint32)at[0] | ((uint32)at[1] << 8) | ((uint32)at[2] << 16) | ((uint32)at[3] << 24);
    return true;
}

} // namespace

bool runLiftBack(const LiftBackTarget& target, const LiftBackRun& run, cString& failure)
{
    if (run.m_dataCount > 2)
    {
        failure = cString("lift-back: at most two data regions");
        return false;
    }
    LiftBackMemory memory(run);
    SemanticInterpreter interpreter(target.architecture(), memory);
    for (uint i = 0; i < run.m_registerCount; i++)
        interpreter.setRegister(run.m_registers[i].m_id, SemanticValue(run.m_registers[i].m_value));

    const uint limit = (run.m_stepLimit != 0) ? run.m_stepLimit : DEFAULT_STEP_LIMIT;
    uint64 pc = run.m_entry;
    for (uint step = 0; (step < limit) && (pc != run.m_exit); step++)
    {
        uint32 word = 0;
        if (!fetchWord(run.m_code, pc, word))
        {
            failure = cString("lift-back: the code runs out of its region");
            return false;
        }
        SemanticBlock block(target.architecture()->getType());
        cString liftFailure;
        if (!target.liftWord(word, pc, block, liftFailure))
        {
            failure = liftFailure;
            return false;
        }
        block.setFallThroughAddress(ProcessorAddress(ProcessorAddress::PROCESSOR_64, pc + 4));
        const SemanticInterpreter::ExitReason reason = interpreter.run(block);
        if (reason == SemanticInterpreter::EXIT_FALL_THROUGH)
            pc += 4;
        else if (reason == SemanticInterpreter::EXIT_BRANCH)
            pc = interpreter.getNextAddress();
        else
        {
            failure = cString("lift-back: the interpreter stops on an instruction (a trap or a failed access)");
            return false;
        }
    }
    if (pc != run.m_exit)
    {
        failure = cString("lift-back: the code doesn't reach its exit");
        return false;
    }
    return true;
}

} // namespace loweringdiff
