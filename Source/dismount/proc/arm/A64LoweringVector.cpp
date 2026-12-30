/*
 * A64LoweringVector.cpp
 *
 * The vector float operations of 2 x f64 and 4 x f32: arithmetic, compare,
 * select, the integer to float and the float to integer conversions.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD, SUBTRACT, MULTIPLY, DIVIDE (vector) TODO
 *   OP_FLOAT_NEGATE (vector)           TODO
 *   OP_COMPARE (vector float)          TODO
 *   OP_SELECT (vector float)           TODO
 *   OP_SIGNED_TO_FLOAT (vector)        TODO
 *   OP_FLOAT_TO_SIGNED (vector)        TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedVector(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerVector(const SemanticInstruction&)
{
    return false;
}
