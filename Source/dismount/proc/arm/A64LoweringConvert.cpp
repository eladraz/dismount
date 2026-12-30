/*
 * A64LoweringConvert.cpp
 *
 * The rounding and the conversions between floats and integers: every rounding
 * mode, the dynamic mode, the fixed point forms and the three behaviours of the
 * out of range and NaN results.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_FLOAT_ROUND                     TODO
 *   OP_FLOAT_CONVERT                   TODO   f32 <-> f64
 *   OP_SIGNED_TO_FLOAT                 TODO
 *   OP_UNSIGNED_TO_FLOAT               TODO
 *   OP_FLOAT_TO_SIGNED                 TODO
 *   OP_FLOAT_TO_UNSIGNED               TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedConvert(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerConvert(const SemanticInstruction&)
{
    return false;
}
