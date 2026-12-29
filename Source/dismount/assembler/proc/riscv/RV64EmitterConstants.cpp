/*
 * RV64EmitterConstants.cpp
 *
 * The constant group of the typed RV64 emitter (see RV64Emitter.h): moveImmediate and moveImmediateLength. A constant
 * is planned first, as a list of steps on symbolic registers (the destination, the scratch register and x0), and the
 * steps are then written through the emitter's own methods. So moveImmediateLength and moveImmediate cannot disagree,
 * and every word goes through the feature and register checks of the method that encodes it. The instructions are
 * those of the RISC-V unprivileged specification: ADDI, ADDIW, LUI, XORI, SLLI, SRLI and ADD (RV64I), RORI (Zbb),
 * ADD.UW and SLLI.UW and SH1ADD, SH2ADD, SH3ADD (Zba). See the comments of planSingleAt, planSingleBest and planSplit
 * for the candidates.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

namespace rv64 {

namespace {

bool fitsSigned12(int64 value)
{
    return value >= -2048 && value <= 2047;
}

// The 32 bit low word, sign extended
int64 signExtend32(uint64 value)
{
    return (int64)(int32)(uint32)value;
}

// The low 12 bits, sign extended
int64 signExtend12(int64 value)
{
    return (int64)((uint64)value << 52) >> 52;
}

// The steps of a constant. The registers are symbolic: the destination, the scratch register and x0
enum StepKind { STEP_ADDI, STEP_LUI, STEP_ADDIW, STEP_SLLI, STEP_SRLI, STEP_RORI, STEP_XORI, STEP_ADD, STEP_ADDUW,
                STEP_SLLIUW, STEP_SHADD };
enum PlanReg { PR_DEST, PR_SCRATCH, PR_ZERO };

struct Step {
    StepKind m_kind;
    PlanReg m_rd;
    PlanReg m_rs1;
    PlanReg m_rs2;
    int64 m_imm;     // the immediate, or the shift amount, or n of SHnADD
};

// A plan is at most kMaxSteps words (the longest single register plan is about 15)
const uint kMaxSteps = 24;

struct Plan {
    Step m_steps[kMaxSteps];
    uint m_count;

    Plan() : m_count(0) {}

    void add(StepKind kind, PlanReg rd, PlanReg rs1, PlanReg rs2, int64 imm)
    {
        if (m_count == kMaxSteps)
            XSTL_THROW(cException, XSTL_STRING("moveImmediate: internal error (plan too long)"));
        Step& s = m_steps[m_count++];
        s.m_kind = kind;
        s.m_rd = rd;
        s.m_rs1 = rs1;
        s.m_rs2 = rs2;
        s.m_imm = imm;
    }

    // addi rd, rd, lo when lo is not zero
    void addLow(PlanReg rd, int64 lo)
    {
        if (lo != 0)
            add(STEP_ADDI, rd, rd, PR_ZERO, lo);
    }

    void append(const Plan& other)
    {
        for (uint i = 0; i < other.m_count; i++)
            add(other.m_steps[i].m_kind, other.m_steps[i].m_rd, other.m_steps[i].m_rs1, other.m_steps[i].m_rs2,
                other.m_steps[i].m_imm);
    }
};

// Keep the candidate when it is strictly shorter (a tie keeps the earlier one)
void considerPlan(Plan& best, const Plan& candidate)
{
    if (best.m_count == 0 || candidate.m_count < best.m_count)
        best = candidate;
}

// A signed 32 bit value into rd: addi when it fits 12 bits, else lui with addiw for the low 12 bits
void planWord32(int64 value, Plan& plan, PlanReg rd)
{
    if (fitsSigned12(value))
    {
        plan.add(STEP_ADDI, rd, PR_ZERO, PR_ZERO, value);
        return;
    }
    const int64 lo = signExtend12(value);
    plan.add(STEP_LUI, rd, PR_ZERO, PR_ZERO, (int64)(((uint64)(value - lo) >> 12) & 0xfffff));
    if (lo != 0)
        plan.add(STEP_ADDIW, rd, rd, PR_ZERO, lo);
}

// The single register form. The signed low 12 bits (lo) are split off, and the rest (a multiple of 2^tz) is built as
// the child, shifted left by tz, then lo is added: (a). Other candidates for the value, each a child shifted left and
// the low part added: (2) a shorter shift whose child fits 32 bits; (3) for an even value, its trailing zeros taken
// first; (5) with Zba, the child's low word zero extended by slli.uw; (4) at the top only, a remainder of 13 or more
// bits that lies in -4096..4094 and costs two addi. The children of the recursion are odd, so only the top call takes
// (3) and (4), and the recursion stays linear. Two more forms need no child search: a value from -2^31-2048 to
// -2^31-1 is lui 0x80000 (-2^31) and an addi of the rest, two words
void planSingleAt(int64 value, Plan& plan, PlanReg rd, bool isTop, bool hasZba)
{
    if (fitsSigned12(value))
    {
        plan.add(STEP_ADDI, rd, PR_ZERO, PR_ZERO, value);
        return;
    }
    if (value < -((int64)1 << 31) && value >= -((int64)1 << 31) - 2048)
    {
        plan.add(STEP_LUI, rd, PR_ZERO, PR_ZERO, 0x80000);
        plan.add(STEP_ADDI, rd, rd, PR_ZERO, value + ((int64)1 << 31));
        return;
    }
    if (value == (int64)(int32)value)
    {
        planWord32(value, plan, rd);
        return;
    }
    const int64 lo = signExtend12(value);
    const int64 rest = (int64)((uint64)value - (uint64)lo);   // nonzero: the value does not fit 12 bits
    uint tz = 0;
    while ((((uint64)rest >> tz) & 1) == 0)
        tz++;
    Plan best;
    planSingleAt(rest >> tz, best, rd, false, hasZba);
    best.add(STEP_SLLI, rd, rd, PR_ZERO, tz);
    best.addLow(rd, lo);
    for (uint s = 1; s < tz; s++)
    {
        const int64 child = rest >> s;
        if (child != (int64)(int32)child)
            continue;
        Plan direct;
        planWord32(child, direct, rd);
        direct.add(STEP_SLLI, rd, rd, PR_ZERO, s);
        direct.addLow(rd, lo);
        considerPlan(best, direct);
    }
    if ((value & 1) == 0)
    {
        uint trailing = 0;
        while ((((uint64)value >> trailing) & 1) == 0)
            trailing++;
        Plan shifted;
        planSingleAt(value >> trailing, shifted, rd, false, hasZba);
        shifted.add(STEP_SLLI, rd, rd, PR_ZERO, trailing);
        considerPlan(best, shifted);
    }
    for (uint s = 1; hasZba && s <= tz; s++)
    {
        const uint64 high = (uint64)rest >> s;
        if ((high >> 32) != 0)
            continue;
        Plan wordShift;
        planSingleAt(signExtend32(high), wordShift, rd, false, hasZba);
        wordShift.add(STEP_SLLIUW, rd, rd, PR_ZERO, s);
        wordShift.addLow(rd, lo);
        considerPlan(best, wordShift);
    }
    // (4): the bits 12 .. shift-1 of the value are equal, so the signed low shift bits are r, in -4096..4094
    for (uint shift = 13; isTop && shift < 64 && (((uint64)value >> (shift - 1)) & 1) == (((uint64)value >> 12) & 1);
         shift++)
    {
        const int64 r = (int64)((uint64)value << (64 - shift)) >> (64 - shift);
        if (r < -4096 || r > 4094)
            continue;
        Plan two;
        planSingleAt((int64)((uint64)value - (uint64)r) >> shift, two, rd, false, hasZba);
        two.add(STEP_SLLI, rd, rd, PR_ZERO, shift);
        if (r != 0)
        {
            const int64 first = (r > 2047) ? 2047 : ((r < -2048) ? -2048 : r);
            two.add(STEP_ADDI, rd, rd, PR_ZERO, first);
            if (r != first)
                two.add(STEP_ADDI, rd, rd, PR_ZERO, r - first);
        }
        considerPlan(best, two);
    }
    plan.append(best);
}

// The single register candidates: planSingleAt; (b) value << k with its low k bits zero or one, then srli k, for a
// value with k leading zeros; (c) with Zbb, rori of a rotation whose result fits 32 bits (a short pattern); (d) with
// Zba, a value of 32 bits unsigned is its signed low word, then add.uw with x0 (zero extension); (e) with Zba, a
// multiple of 3, 5 or 9 is rd * (2^n + 1) by sh1add, sh2add or sh3add of rd with itself, with an addi of the low 12
// bits when there are some; (f) the complement of the value (planned by the same candidates, then xori -1)
void planSingleBest(uint64 value, bool hasZbb, bool hasZba, bool allowComplement, Plan& best)
{
    Plan direct;
    planSingleAt((int64)value, direct, PR_DEST, true, hasZba);
    considerPlan(best, direct);
    if (value != 0)
    {
        uint leading = 0;
        while (((value << leading) & ((uint64)1 << 63)) == 0)
            leading++;
        for (uint k = 1; k <= leading; k++)
            for (uint fill = 0; fill < 2; fill++)
            {
                const uint64 low = fill ? (((uint64)1 << k) - 1) : 0;
                Plan shifted;
                planSingleAt((int64)((value << k) | low), shifted, PR_DEST, true, hasZba);
                shifted.add(STEP_SRLI, PR_DEST, PR_DEST, PR_ZERO, k);
                considerPlan(best, shifted);
            }
    }
    for (uint k = 1; hasZbb && k < 64; k++)
    {
        const int64 pattern = (int64)((value << k) | (value >> (64 - k)));
        if (pattern != (int64)(int32)pattern)
            continue;
        Plan rotated;
        planSingleAt(pattern, rotated, PR_DEST, true, hasZba);
        rotated.add(STEP_RORI, PR_DEST, PR_DEST, PR_ZERO, k);
        considerPlan(best, rotated);
    }
    if (hasZba && (value >> 32) == 0)
    {
        Plan zext;
        planWord32(signExtend32(value), zext, PR_DEST);
        zext.add(STEP_ADDUW, PR_DEST, PR_DEST, PR_ZERO, 0);
        considerPlan(best, zext);
    }
    for (uint n = 1; hasZba && n <= 3; n++)
    {
        const int64 multiplier = ((int64)1 << n) + 1;
        const int64 lo = signExtend12((int64)value);
        for (uint withLow = 0; withLow < 2; withLow++)
        {
            if (withLow && lo == 0)
                continue;
            const int64 base = withLow ? (int64)((uint64)value - (uint64)lo) : (int64)value;
            if (base % multiplier != 0)
                continue;
            Plan scaled;
            planSingleAt(base / multiplier, scaled, PR_DEST, true, hasZba);
            scaled.add(STEP_SHADD, PR_DEST, PR_DEST, PR_DEST, n);
            if (withLow)
                scaled.add(STEP_ADDI, PR_DEST, PR_DEST, PR_ZERO, lo);
            considerPlan(best, scaled);
        }
    }
    if (allowComplement)
    {
        Plan inverted;
        planSingleBest(~value, hasZbb, hasZba, false, inverted);
        inverted.add(STEP_XORI, PR_DEST, PR_DEST, PR_ZERO, -1);
        considerPlan(best, inverted);
    }
}

// The split form, with a scratch register: value = high * 2^32 + low. Joined by add (the signed low word; the high word
// is taken from the difference, so it is a 32 bit signed value), and with Zba by add.uw (the zero extended low word,
// and the plain high word)
void planSplit(uint64 value, bool hasZba, Plan& best)
{
    const int64 low = signExtend32(value);
    const int64 high = (int64)((uint64)value - (uint64)low) >> 32;
    Plan joined;
    planWord32(high, joined, PR_DEST);
    joined.add(STEP_SLLI, PR_DEST, PR_DEST, PR_ZERO, 32);
    if (low != 0)
    {
        planWord32(low, joined, PR_SCRATCH);
        joined.add(STEP_ADD, PR_DEST, PR_DEST, PR_SCRATCH, 0);
    }
    considerPlan(best, joined);
    if (!hasZba)
        return;
    const int64 highWord = signExtend32(value >> 32);
    Plan uw;
    if (highWord != 0)
    {
        planWord32(highWord, uw, PR_DEST);
        uw.add(STEP_SLLI, PR_DEST, PR_DEST, PR_ZERO, 32);
        if (low != 0)
        {
            planWord32(low, uw, PR_SCRATCH);
            uw.add(STEP_ADDUW, PR_DEST, PR_SCRATCH, PR_DEST, 0);
        }
    }
    else
    {
        planWord32(low, uw, PR_SCRATCH);
        uw.add(STEP_ADDUW, PR_DEST, PR_SCRATCH, PR_ZERO, 0);
    }
    considerPlan(best, uw);
}

// The shortest plan of a constant. The single register candidates come first; the split form (scratch) replaces them
// only when strictly shorter, so a tie keeps the single register form. The split form is at most 2 + 1 + 2 + 1 words
Plan moveImmediatePlan(uint64 value, const RiscvFeatureSet& features, bool withScratch)
{
    Plan best;
    const bool hasZba = features.has(RiscvFeatures::FEAT_ZBA);
    planSingleBest(value, features.has(RiscvFeatures::FEAT_ZBB), hasZba, true, best);
    if (withScratch)
        planSplit(value, hasZba, best);
    return best;
}

Reg registerOf(PlanReg reg, Reg dest, Reg scratch)
{
    if (reg == PR_DEST)
        return dest;
    return reg == PR_SCRATCH ? scratch : ZERO;
}

// Writes one step through the method of the emitter that encodes it (and so checks its feature and its registers)
void writeStep(RV64Emitter& e, const Step& s, Reg dest, Reg scratch)
{
    const Reg rd = registerOf(s.m_rd, dest, scratch);
    const Reg rs1 = registerOf(s.m_rs1, dest, scratch);
    const Reg rs2 = registerOf(s.m_rs2, dest, scratch);
    switch (s.m_kind)
    {
    case STEP_ADDI:   e.opImm(ImmOp::ADDI, rd, rs1, s.m_imm); return;
    case STEP_LUI:    e.lui(rd, (uint32)s.m_imm); return;
    case STEP_ADDIW:  e.opImmW(ImmOpW::ADDIW, rd, rs1, s.m_imm); return;
    case STEP_SLLI:   e.shiftImm(ShiftOp::SLLI, rd, rs1, (uint)s.m_imm); return;
    case STEP_SRLI:   e.shiftImm(ShiftOp::SRLI, rd, rs1, (uint)s.m_imm); return;
    case STEP_RORI:   e.rotateImm(false, rd, rs1, (uint)s.m_imm); return;
    case STEP_XORI:   e.opImm(ImmOp::XORI, rd, rs1, s.m_imm); return;
    case STEP_ADD:    e.op(RegOp::ADD, rd, rs1, rs2); return;
    case STEP_ADDUW:  e.addUw(rd, rs1, rs2); return;
    case STEP_SLLIUW: e.slliUw(rd, rs1, (uint)s.m_imm); return;
    case STEP_SHADD:  e.shiftAdd((uint)s.m_imm, false, rd, rs1, rs2); return;
    }
    XSTL_THROW(cException, XSTL_STRING("moveImmediate: internal error (step)"));
}

} // namespace

void RV64Emitter::moveImmediate(Reg d, uint64 value, Reg scratch)
{
    if (d == ZERO)
        fail(XSTL_STRING("moveImmediate: the destination is x0"));
    checkReg(d);
    if (scratch != ZERO)
    {
        checkReg(scratch);
        if (scratch == d)
            fail(XSTL_STRING("moveImmediate: the scratch register is the destination"));
    }
    const Plan plan = moveImmediatePlan(value, m_features, scratch != ZERO);
    for (uint i = 0; i < plan.m_count; i++)
        writeStep(*this, plan.m_steps[i], d, scratch);
}

uint RV64Emitter::moveImmediateLength(uint64 value, const RiscvFeatureSet& features, bool withScratch)
{
    return moveImmediatePlan(value, features, withScratch).m_count * 4;
}

} // namespace rv64
