/*
 * A64LoweringAtomic.cpp
 *
 * The atomic operations of integers of 8 to 64 bits: exchange, compare and
 * exchange, and the read-modify-write forms, with the memory order of the IR.
 * FEAT_LSE gives the single instruction forms; otherwise the load-exclusive and
 * store-exclusive loops.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ATOMIC_EXCHANGE                 TODO
 *   OP_ATOMIC_COMPARE_EXCHANGE         TODO
 *   OP_ATOMIC_RMW                      TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedAtomic(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerAtomic(const SemanticInstruction&)
{
    return false;
}
