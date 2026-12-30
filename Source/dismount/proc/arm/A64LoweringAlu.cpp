/*
 * A64LoweringAlu.cpp
 *
 * The ALU operations of integers of 8 to 64 bits: add, subtract, logic,
 * multiply, shifts, rotates, compare and select.
 *
 * Coverage of the IR operations (an operation which is not DONE throws
 * "A64 lowering: ..." naming the operation and the guest address):
 *
 *   Operation                          State  Note
 *   ---------------------------------  -----  -------------------------------
 *   OP_ADD                             TODO
 *   OP_SUBTRACT                        TODO
 *   OP_AND                             TODO
 *   OP_OR                              TODO
 *   OP_XOR                             TODO
 *   OP_NOT                             TODO
 *   OP_NEGATE                          TODO
 *   OP_AND_NOT                         TODO
 *   OP_MULTIPLY                        TODO
 *   OP_MULTIPLY_HIGH_SIGNED            TODO
 *   OP_MULTIPLY_HIGH_UNSIGNED          TODO
 *   OP_SHIFT_LEFT                      TODO
 *   OP_SHIFT_RIGHT_LOGICAL             TODO
 *   OP_SHIFT_RIGHT_ARITHMETIC          TODO
 *   OP_ROTATE_LEFT                     TODO
 *   OP_ROTATE_RIGHT                    TODO
 *   OP_COMPARE                         TODO
 *   OP_SELECT                          TODO
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"

namespace a64lowering {

bool isSupportedAlu(SemanticOperation::Operation, const SemanticType&)
{
    return false;
}

} // namespace a64lowering

bool BlockLowering::lowerAlu(const SemanticInstruction&)
{
    return false;
}
