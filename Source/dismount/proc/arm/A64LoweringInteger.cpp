/*
 * A64LoweringInteger.cpp
 *
 * The integer operations of 8 to 64 bits: divide and remainder, counts, byte
 * and bit order, the high multiply of mixed signs, the carry chain, the minimum
 * and maximum and the saturating arithmetic.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_DIVIDE_SIGNED                   TODO
 *   OP_DIVIDE_UNSIGNED                 TODO
 *   OP_REMAINDER_SIGNED                TODO
 *   OP_REMAINDER_UNSIGNED              TODO
 *   OP_COUNT_LEADING_ZEROS             TODO
 *   OP_COUNT_TRAILING_ZEROS            TODO
 *   OP_POPULATION_COUNT                TODO
 *   OP_BYTE_SWAP                       TODO
 *   OP_BIT_REVERSE                     TODO
 *   OP_MULTIPLY_HIGH_SIGNED_UNSIGNED   TODO
 *   OP_ADD_CARRY                       TODO
 *   OP_SUBTRACT_BORROW                 TODO
 *   OP_MINIMUM_SIGNED                  TODO
 *   OP_MAXIMUM_UNSIGNED                TODO
 *   OP_ADD_SATURATE_SIGNED             TODO
 *   OP_SUBTRACT_SATURATE_UNSIGNED      TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedInteger(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerInteger(const SemanticInstruction&)
{
    return false;
}
