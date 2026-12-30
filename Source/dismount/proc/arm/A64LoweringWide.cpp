/*
 * A64LoweringWide.cpp
 *
 * The values of 128 bits and the vectors of integers: the moves, loads and
 * stores of 128 bits, the lanes, the concatenation and the logic.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_MOVE (128 bits)                 TODO
 *   OP_LOAD (128 bits)                 TODO
 *   OP_STORE (128 bits)                TODO
 *   OP_EXTRACT                         TODO
 *   OP_INSERT                          TODO
 *   OP_CONCAT                          TODO
 *   OP_BROADCAST                       TODO
 *   OP_AND, OP_OR, OP_XOR, OP_NOT, OP_AND_NOT (128 bits) TODO
 *   OP_BITWISE_SELECT                  TODO
 *   OP_BITCAST                         TODO
 *   OP_MINIMUM_SIGNED, OP_MAXIMUM_UNSIGNED (lanes) TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedWide(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerWide(const SemanticInstruction&)
{
    return false;
}
