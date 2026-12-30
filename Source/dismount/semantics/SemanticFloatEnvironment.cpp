/*
 * SemanticFloatEnvironment.cpp
 *
 * The floating point environment of an IR operation, see
 * SemanticFloatEnvironment.h. The bodies were the interpreter's, moved here
 * so that the runtime helpers use the same rules.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticFloatEnvironment.h"
#include "dismount/semantics/SemanticInterpreter.h"

void defaultFloatEnvironment(const SemanticInstruction& instruction,
                             SemanticFloat::Environment& environment)
{
    environment = SemanticFloat::Environment();
    if (instruction.getRoundingMode() != SemanticOperation::ROUND_DYNAMIC)
        environment.m_rounding = instruction.getRoundingMode();
    if ((instruction.getAttributes() &
         SemanticInstruction::ATTRIBUTE_X87) != 0)
        environment.m_nanRule = FloatEnvironment::NAN_LARGER_SIGNIFICAND;
}

void buildFloatEnvironmentFromControl(const FloatEnvironment& guest,
                                      uint64 control,
                                      const SemanticInstruction& instruction,
                                      SemanticFloat::Environment& environment)
{
    defaultFloatEnvironment(instruction, environment);
    if (instruction.getRoundingMode() == SemanticOperation::ROUND_DYNAMIC)
    {
        if (guest.m_roundingOffset != FloatEnvironment::NO_FIELD)
            environment.m_rounding = (SemanticOperation::RoundingMode)
                guest.m_roundingModes[(control >> guest.m_roundingOffset) &
                                      (((uint64)1 << guest.m_roundingBits) - 1)];
    }
    if (guest.m_precisionOffset != FloatEnvironment::NO_FIELD)
    {
        const uint field = (uint)((control >> guest.m_precisionOffset) & 3);
        environment.m_precision = (field == 0) ? 24 : ((field == 2) ? 53 : 64);
    }
    if (guest.m_flushToZeroOffset != FloatEnvironment::NO_FIELD)
        environment.m_flushToZero =
                ((control >> guest.m_flushToZeroOffset) & 1) != 0;
    if (guest.m_denormalsAreZeroOffset != FloatEnvironment::NO_FIELD)
        environment.m_denormalsAreZero =
                ((control >> guest.m_denormalsAreZeroOffset) & 1) != 0;
    environment.m_nanRule = guest.m_nanRule;
    environment.m_isDefaultNanNegative = guest.m_isDefaultNanNegative;
    // The underflow mask
    const uint underflow = 4;
    const bool maskBit =
        (guest.m_maskOffsets[underflow] != FloatEnvironment::NO_FIELD) &&
        (((control >> guest.m_maskOffsets[underflow]) & 1) != 0);
    environment.m_isUnderflowUnmasked =
        (guest.m_trapMode != FloatEnvironment::TRAP_NONE) &&
        (guest.m_maskOffsets[underflow] != FloatEnvironment::NO_FIELD) &&
        (guest.m_isMaskSetDisabled ? !maskBit : maskBit);
    environment.m_isInputFlushSignaled = guest.m_isInputFlushSignaled;
    environment.m_isFlushInexact = guest.m_isFlushInexact;
    environment.m_isTininessBeforeRounding = guest.m_isTininessBeforeRounding;
    environment.m_isMinMaxNanSignaling = guest.m_isMinMaxNanSignaling;
    environment.m_isAddendNanFirst = guest.m_isAddendNanFirst;
    environment.m_isNanBeforeInvalidProduct = guest.m_isNanBeforeInvalidProduct;
    if (guest.m_flushToZeroHalfOffset != FloatEnvironment::NO_FIELD)
    {
        environment.m_isHalfFlushSeparate = true;
        environment.m_flushHalfToZero =
                ((control >> guest.m_flushToZeroHalfOffset) & 1) != 0;
    }
    if (guest.m_alternativeHalfOffset != FloatEnvironment::NO_FIELD)
        environment.m_isAlternativeHalf =
                ((control >> guest.m_alternativeHalfOffset) & 1) != 0;
    // The default NaN mode (ARM DN)
    if ((guest.m_defaultNanOffset != FloatEnvironment::NO_FIELD) &&
        (((control >> guest.m_defaultNanOffset) & 1) != 0))
        environment.m_nanRule = FloatEnvironment::NAN_DEFAULT;
    if ((instruction.getAttributes() &
         SemanticInstruction::ATTRIBUTE_FLOAT_IEEE_HALF) != 0)
        environment.m_isAlternativeHalf = false;
    if ((instruction.getAttributes() &
         SemanticInstruction::ATTRIBUTE_FLOAT_DEFAULT_NAN) != 0)
        environment.m_nanRule = FloatEnvironment::NAN_DEFAULT;
    if ((instruction.getAttributes() &
         SemanticInstruction::ATTRIBUTE_FLOAT_STANDARD) != 0)
    {
        // The standard environment, whatever the control register says (an
        // explicit rounding mode of the instruction stays)
        if (instruction.getRoundingMode() == SemanticOperation::ROUND_DYNAMIC)
            environment.m_rounding = SemanticOperation::ROUND_NEAREST_EVEN;
        environment.m_flushToZero = true;
        environment.m_denormalsAreZero = true;
        environment.m_flushHalfToZero = false;
        environment.m_isUnderflowUnmasked = false;
        environment.m_nanRule = FloatEnvironment::NAN_DEFAULT;
    }
}

SemanticFloatCommit recordFloatFlags(const FloatEnvironment& guest,
                                     uint64 control, uint32 flags,
                                     SemanticValue& status)
{
    uint32 unmasked = 0;
    for (uint i = 0; i < SemanticFloatFlags::FLOAT_FLAGS_COUNT; i++)
    {
        if ((flags & ((uint32)1 << i)) == 0)
            continue;
        // An exception which the architecture doesn't record (RISC-V
        // denormal operand) or can't unmask is dropped
        if (guest.m_flagOffsets[i] != FloatEnvironment::NO_FIELD)
            status.setBits(guest.m_flagOffsets[i], 1, 1);
        if (guest.m_maskOffsets[i] == FloatEnvironment::NO_FIELD)
            continue;
        const bool maskBit = ((control >> guest.m_maskOffsets[i]) & 1) != 0;
        const bool isMasked = guest.m_isMaskSetDisabled ? maskBit : !maskBit;
        if (!isMasked)
            unmasked |= (uint32)1 << i;
    }
    if ((unmasked != 0) && (guest.m_trapMode == FloatEnvironment::TRAP_DEFERRED))
    {
        if (guest.m_summaryOffset != FloatEnvironment::NO_FIELD)
            status.setBits(guest.m_summaryOffset, 1, 1);
        if (guest.m_busyOffset != FloatEnvironment::NO_FIELD)
            status.setBits(guest.m_busyOffset, 1, 1);
    }
    if (unmasked == 0)
        return FLOAT_COMMIT_OK;
    if (guest.m_trapMode == FloatEnvironment::TRAP_IMMEDIATE)
        return FLOAT_COMMIT_TRAP;
    if (guest.m_trapMode == FloatEnvironment::TRAP_DEFERRED)
    {
        // x87: the invalid operation, denormal operand and zero divide
        // exceptions are faults, the instruction doesn't write its result. The
        // overflow, underflow and precision exceptions are traps: the result
        // is written (the masked response, not the scaled result of the
        // processor for an unmasked overflow or underflow)
        const uint32 faults = SemanticFloatFlags::FLOAT_INVALID |
                              SemanticFloatFlags::FLOAT_DENORMAL |
                              SemanticFloatFlags::FLOAT_DIVIDE_BY_ZERO;
        if ((unmasked & faults) != 0)
            return FLOAT_COMMIT_SUPPRESS;
    }
    return FLOAT_COMMIT_OK;
}
