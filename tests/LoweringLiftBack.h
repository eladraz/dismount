/*
 * LoweringLiftBack.h
 *
 * The target-neutral lift-back loop of the lowering tests. The words of a lowered
 * block are read from a code region, decoded and lifted one at a time (the
 * target supplies both steps through LiftBackTarget), and each lifted word is
 * interpreted with the semantic interpreter on the state and the guest memory
 * regions of the run. The run stops when the program counter reaches the exit
 * address. The loop never edits the code it runs, and it knows no guest.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGLIFTBACK_H
#define __TBA_DISMOUNT_TESTS_LOWERINGLIFTBACK_H

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticBlock.h"

namespace loweringdiff {

// The decode and lift steps of a target: one 32 bit word at an address, lifted into
// a block. The loop sets the fall-through address of the block itself
class LiftBackTarget {
public:
    virtual ~LiftBackTarget() {}

    // The architecture the interpreter runs the lifted blocks with
    virtual ArchitectureDescriptionPtr architecture() const = 0;

    // Decode the word at address and lift it into block. Return false and the
    // failure text when the word does not decode or does not lift
    virtual bool liftWord(uint32 word, uint64 address, SemanticBlock& block,
                          cString& failure) const = 0;
};

// A register set before the run
struct LiftBackRegister {
    uint m_id;
    uint64 m_value;
};

// A region of the interpreter's address space, backed by bytes of the host
struct LiftBackRegion {
    LiftBackRegion() : m_base(0), m_size(0), m_bytes(NULL) {}
    LiftBackRegion(uint64 base, uint size, uint8* bytes) :
        m_base(base), m_size(size), m_bytes(bytes) {}
    uint64 m_base;
    uint m_size;
    uint8* m_bytes;
};

// One run: the code region (its words are fetched from it, 4 bytes each), the entry
// and the exit addresses, the registers set before the run, the data regions the
// code may access (the state and the guest window), and the instruction limit
struct LiftBackRun {
    LiftBackRun() : m_entry(0), m_exit(0), m_registers(NULL), m_registerCount(0),
                    m_dataCount(0), m_stepLimit(0) {}
    LiftBackRegion m_code;
    uint64 m_entry;
    uint64 m_exit;
    const LiftBackRegister* m_registers;
    uint m_registerCount;
    // The data regions (at most 2 are used by the lowering tests)
    LiftBackRegion m_data[2];
    uint m_dataCount;
    uint m_stepLimit;
};

/*
 * Run the code of 'run' from its entry until its exit, through 'target'. Return
 * true when the exit is reached. Otherwise return false and the failure (a word
 * which doesn't decode or lift, an access outside the regions, an interpreter stop
 * which is not a fall through or a branch, the step limit). The registers and the
 * memory are the run's own: the caller reads its results from them afterwards.
 */
bool runLiftBack(const LiftBackTarget& target, const LiftBackRun& run, cString& failure);

} // namespace loweringdiff

#endif // __TBA_DISMOUNT_TESTS_LOWERINGLIFTBACK_H
