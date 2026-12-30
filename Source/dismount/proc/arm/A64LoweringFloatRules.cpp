/*
 * A64LoweringFloatRules.cpp
 *
 * The float operations where the guests disagree: the minimum and the maximum
 * by the NaN rule of the guest, and the classification.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_MINIMUM                   TODO
 *   OP_FLOAT_MAXIMUM                   TODO
 *   OP_FLOAT_CLASSIFY                  TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedFloatRules(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerFloatRules(const SemanticInstruction&)
{
    return false;
}
