/*
 * A64LoweringFloatNan.cpp
 *
 * The x86 NaN policy of the float group (A64LoweringFloat.cpp): the IA-32 and the
 * AMD64 guests give the default NaN for an invalid operation and the first operand
 * NaN otherwise. The policy is emitted around one arithmetic operation: the
 * software sequence is emitted only without FEAT_AFP, where the hardware gives the
 * same results. See the file comment of the group.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "A64BlockLowering.h"
#include "A64LoweringFloatSupport.h"

namespace a64float {


// Is the guest an IA-32 or an AMD64 one (the x86 NaN policy of the file comment)
bool isX86Guest(OpcodeSubsystems::DisassemblerType guest)
{
    return (guest == OpcodeSubsystems::DISASSEMBLER_INTEL_32) ||
           (guest == OpcodeSubsystems::DISASSEMBLER_AMD_64);
}

/*
 * The x86 NaN policy around an arithmetic operation (see the file comment).
 * The operands are in v0 (first) and v1 (second), the result is in v0, and
 * the scratch are x10 (first operand NaN), x11 (second operand NaN), x12, x13
 * (the software policy) and x14 (the default NaN), v2 (the quiet first operand)
 * and v3 (the default NaN). Nothing is kept after the operation. The 'before'
 * part is emitted before the operation and the 'after' part after it, outside
 * a static rounding bracket. Nothing is emitted for a square root under
 * FEAT_AFP: the hardware gives both results.
 *
 * The flags of fcmp are unordered (VS) for a NaN operand, and FP arithmetic
 * doesn't change NZCV, so the flags of the 'before' part are not needed after
 * the operation.
 */
void emitX86NanBefore(a64::A64Emitter& e, a64::FpType type, bool isBinary,
                      bool isSoftware)
{
    if (!isBinary && !isSoftware)
        return;
    e.fcmp(type, 0, 0, false);
    e.cset(a64::Width::W, a64::X10, a64::Cond::VS);
    if (isBinary)
    {
        if (isSoftware)
        {
            e.fcmp(type, 1, 1, false);
            e.cset(a64::Width::W, a64::X11, a64::Cond::VS);
        }
        // v2 = the first operand quieted (a + a is the quiet form of a NaN a)
        e.fpArith(a64::FpOp2::FADD, type, 2, 0, 0);
    }
}

void emitX86NanAfter(a64::A64Emitter& e, a64::FpType type, uint bits,
                     bool isBinary, bool isSoftware)
{
    if (!isBinary && !isSoftware)
        return;
    if (isSoftware)
    {
        // x12 = a NaN from operands that are not NaNs (an invalid operation):
        // it is replaced by the x86 default NaN, negative and quiet
        const a64::Width width = (bits == 64) ? a64::Width::X : a64::Width::W;
        e.fcmp(type, 0, 0, false);
        e.cset(a64::Width::W, a64::X12, a64::Cond::VS);
        if (isBinary)
            e.logicReg(a64::LogicOp::ORR, a64::Width::W, a64::X13, a64::X10, a64::X11);
        e.logicReg(a64::LogicOp::BIC, a64::Width::W, a64::X12, a64::X12,
                   isBinary ? a64::X13 : a64::X10);
        e.moveImmediate(width, a64::X14, (bits == 64) ? 0xFFF8000000000000ULL : 0xFFC00000ULL);
        e.fmovFromGp(width, type, 3, a64::X14);
        e.cmpImm(a64::Width::W, a64::X12, 0);
        e.fcsel(type, 0, 3, 0, a64::Cond::NE);
    }
    if (isBinary)
    {
        // A first operand NaN is the quiet copy of it (v2), which wins over all
        e.cmpImm(a64::Width::W, a64::X10, 0);
        e.fcsel(type, 0, 2, 0, a64::Cond::NE);
    }
}

} // namespace a64float
