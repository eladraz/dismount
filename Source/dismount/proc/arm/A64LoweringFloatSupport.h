/*
 * A64LoweringFloatSupport.h
 *
 * The shared part of the float group of the A64 lowering: the x86 NaN policy
 * helpers, which A64LoweringFloatNan.cpp defines and A64LoweringFloat.cpp calls.
 * Nothing here is installed.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_PROC_ARM_A64LOWERINGFLOATSUPPORT_H
#define __TBA_DISMOUNT_PROC_ARM_A64LOWERINGFLOATSUPPORT_H

#include "xStl/types.h"
#include "A64BlockLowering.h"

namespace a64float {

// The guest has the x86 NaN policy (IA-32 or AMD64)
bool isX86Guest(OpcodeSubsystems::DisassemblerType guest);

// The x86 NaN policy around one arithmetic operation: the part before it and the part
// after it (A64LoweringFloatNan.cpp); the operands and the scratch are those of the comment there
void emitX86NanBefore(a64::A64Emitter& e, a64::FpType type, bool isBinary,
                      bool isSoftware);
void emitX86NanAfter(a64::A64Emitter& e, a64::FpType type, uint bits,
                     bool isBinary, bool isSoftware);

} // namespace a64float

#endif // __TBA_DISMOUNT_PROC_ARM_A64LOWERINGFLOATSUPPORT_H