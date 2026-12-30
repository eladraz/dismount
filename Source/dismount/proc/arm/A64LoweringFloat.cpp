/*
 * A64LoweringFloat.cpp
 *
 * The scalar float operations of f32 and f64: arithmetic, square root, sign,
 * compare, select, fused multiply-add. The static rounding of an operation
 * is done with beginStaticRounding() and endStaticRounding().
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ADD                       TODO
 *   OP_FLOAT_SUBTRACT                  TODO
 *   OP_FLOAT_MULTIPLY                  TODO
 *   OP_FLOAT_DIVIDE                    TODO
 *   OP_FLOAT_SQUARE_ROOT               TODO
 *   OP_FLOAT_ABSOLUTE                  TODO
 *   OP_FLOAT_NEGATE                    TODO
 *   OP_FLOAT_MULTIPLY_ADD              TODO
 *   OP_COMPARE (float)                 TODO
 *   OP_SELECT (float)                  TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedFloat(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerFloat(const SemanticInstruction&)
{
    return false;
}
