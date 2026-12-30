#ifndef __TBA_DISMOUNT_SEMANTICS_SEMANTICFLOATENVIRONMENT_H
#define __TBA_DISMOUNT_SEMANTICS_SEMANTICFLOATENVIRONMENT_H

/*
 * SemanticFloatEnvironment.h
 *
 * The floating point environment of an IR operation, shared by the
 * interpreter and the runtime helpers: the rounding mode, the x87 precision
 * control, FTZ and DAZ are read from the guest control register, and the
 * exceptions the operation raised are recorded in the guest status register
 * (and may trap). The functions take the guest description and the register
 * values, so they don't depend on a state or a processor.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/semantics/SemanticFloat.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/ArchitectureDescription.h"

class SemanticValue;

// What recordFloatFlags() decided
enum SemanticFloatCommit {
    // Write the result
    FLOAT_COMMIT_OK,
    // An unmasked exception with a deferred trap (x87): don't write
    FLOAT_COMMIT_SUPPRESS,
    // An unmasked exception which traps now (guest.m_trapNumber)
    FLOAT_COMMIT_TRAP
};

/*
 * The environment of an operation without a guest state: the instruction's
 * rounding mode, ROUND_DYNAMIC is nearest even
 */
void defaultFloatEnvironment(const SemanticInstruction& instruction,
                             SemanticFloat::Environment& environment);

/*
 * The environment of an operation of a guest with a floating point
 * environment (guest): defaultFloatEnvironment() and then the fields of the
 * control register 'control' (ROUND_DYNAMIC takes the rounding mode, the
 * precision, FTZ, DAZ, the NaN rules and the underflow mask from it)
 */
void buildFloatEnvironmentFromControl(const FloatEnvironment& guest,
                                      uint64 control,
                                      const SemanticInstruction& instruction,
                                      SemanticFloat::Environment& environment);

/*
 * Record the exceptions 'flags' of an operation in the status register value
 * 'status' (the guest's sticky flags, and the summary and busy bits of a
 * deferred trap), and decide whether an unmasked one traps now or suppresses
 * the result. 'control' is the value of the control register (the masks).
 * The caller writes 'status' back and sets the trap from guest.m_trapNumber
 * when the result is FLOAT_COMMIT_TRAP
 */
SemanticFloatCommit recordFloatFlags(const FloatEnvironment& guest,
                                     uint64 control, uint32 flags,
                                     SemanticValue& status);

#endif // __TBA_DISMOUNT_SEMANTICS_SEMANTICFLOATENVIRONMENT_H
