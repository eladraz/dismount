/*
 * TestRV64EmitterFixups.cpp
 *
 * Tests of the labels, the externals and the fixups of the typed RV64 emitter
 * (RV64Emitter::patch, isInRange, finish, and the error paths of the calls).
 *
 * The expected branch and jal words are assembled by the in-tree text assembler
 * (RiscvAssemblerStream), at the relative offset written in the text. The auipc
 * pair words are written out from the field layout of the unprivileged
 * specification (U-type, I-type) and, independently, the displacement the
 * processor forms from them (sign extended hi20 << 12, plus the signed lo12)
 * must be the offset that was patched.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/exceptions.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/data/string.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"

namespace {

// The outcome of a call: it returns, it throws RV64RangeError, or it throws another cException
enum Outcome { kOk = 0, kRange = 1, kOther = 2 };

uint g_checks = 0;
uint g_failed = 0;

void check(bool ok, const char* what)
{
    g_checks++;
    if (!ok)
    {
        g_failed++;
        printf("RV64Emitter fixups: %s\n", what);
    }
}

// The word at byte offset off, little endian
uint32 wordAt(const cBuffer& code, uint off)
{
    const uint8* p = code.getBuffer() + off;
    return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

void zeroCode(cBuffer& code, uint bytes)
{
    for (uint i = 0; i < bytes; i++)
        code.append((uint8)0);
}

// The word the text assembler gives for the text at address 0
bool assemble(const char* text, uint32& word)
{
    uint size = 0;
    XSTL_TRY
    {
        RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64, RiscvFeatureSet::all(),
                                                  cString(text), 0, false, word, size);
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    return size == 4;
}

// patch() with the outcome of the call
Outcome patchOutcome(cBuffer& code, uint offset, rv64::FixupKind kind, int64 d)
{
    XSTL_TRY
    {
        rv64::RV64Emitter::patch(code, offset, kind, d);
    }
    XSTL_CATCH(rv64::RV64RangeError&)
    {
        return kRange;
    }
    XSTL_CATCH(cException&)
    {
        return kOther;
    }
    return kOk;
}

// Field layouts of the unprivileged specification: U-type (imm20 at 31:12, rd at 11:7, opcode), I-type (imm12 at
// 31:20, rs1 at 19:15, funct3 at 14:12, rd at 11:7, opcode)
uint32 specU(uint32 opcode, uint32 rd, int64 imm20)
{
    return (((uint32)imm20 & 0xFFFFFu) << 12) | (rd << 7) | opcode;
}

uint32 specI(uint32 opcode, uint32 funct3, uint32 rd, uint32 rs1, int64 imm12)
{
    return (((uint32)imm12 & 0xFFFu) << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode;
}

const uint32 kAuipc = 0x17;
const uint32 kJalr = 0x67;
const uint32 kLoad = 0x03;
const uint32 kImm = 0x13;
const uint32 kRegT6 = 31;

// The displacement the processor forms from an auipc word and its second word: auipc adds hi20 << 12, sign extended
// from 32 bits, and the second word adds the signed lo12 (in bits 31:20 of the second word)
int64 processorDisplacement(uint32 auipcWord, uint32 secondWord)
{
    int64 hi = (int64)(auipcWord & 0xFFFFF000u);
    if ((hi & 0x80000000LL) != 0)
        hi -= 0x100000000LL;
    int64 lo = (int64)(secondWord >> 20);
    if ((lo & 0x800) != 0)
        lo -= 0x1000;
    return hi + lo;
}

// An auipc pair: the offset, the hi20 and lo12 the field must hold (hand computed: hi20 = (d + 0x800) >> 12 rounded
// down, lo12 = d - hi20 * 0x1000)
struct PairEdge {
    int64 d;
    int64 hi;
    int64 lo;
};

const PairEdge kPairFits[] = {
    { -2147485696LL, -524288, -2048 },     // -2^31 - 2048: the lowest fit
    { -2147483648LL, -524288, 0 },
    { -2050, -1, 2046 },                   // the lo12 carries into hi20
    { -2048, 0, -2048 },
    { -2, 0, -2 },
    { 0, 0, 0 },
    { 2046, 0, 2046 },
    { 2048, 1, -2048 },                    // lo12 = 0x800: hi20 = 1, lo12 = -2048
    { 4094, 1, -2 },
    { 2147481598LL, 524287, 2046 },        // 2^31 - 2050
    { 2147481599LL, 524287, 2047 },        // 2^31 - 2049: the highest fit (an odd distance is a data address)
    { 1, 0, 1 },
    { -2049, -1, 2047 },
};

// The offsets that do not fit: one past each end
const int64 kPairMisses[] = { -2147485697LL, -2147485698LL, 2147481600LL, 2147483646LL, 2147483648LL };

// The fits and misses of each field, in bytes from the first word
struct RangeCase {
    rv64::FixupKind kind;
    int64 d;
    bool fits;
};

const RangeCase kRanges[] = {
    { rv64::FIXUP_BRANCH12, -4096, true },
    { rv64::FIXUP_BRANCH12, -4094, true },
    { rv64::FIXUP_BRANCH12, 4094, true },
    { rv64::FIXUP_BRANCH12, -4098, false },
    { rv64::FIXUP_BRANCH12, 4096, false },
    { rv64::FIXUP_BRANCH12, -4095, false },
    { rv64::FIXUP_BRANCH12, 4095, false },
    { rv64::FIXUP_BRANCH12, 1, false },
    { rv64::FIXUP_JAL20, -1048576, true },
    { rv64::FIXUP_JAL20, 1048574, true },
    { rv64::FIXUP_JAL20, -1048578, false },
    { rv64::FIXUP_JAL20, 1048576, false },
    { rv64::FIXUP_JAL20, -1048575, false },
    { rv64::FIXUP_JAL20, 1048575, false },
    { rv64::FIXUP_PCREL_JALR, -2147485696LL, true },
    { rv64::FIXUP_PCREL_JALR, 2147481598LL, true },
    { rv64::FIXUP_PCREL_JALR, 1, false },
    { rv64::FIXUP_PCREL_JALR, 2147481599LL, false },
    { rv64::FIXUP_PCREL_JALR, -2049, false },
    { rv64::FIXUP_PCREL_JALR, -2147485698LL, false },
    { rv64::FIXUP_PCREL_JALR, 2147483646LL, false },
    { rv64::FIXUP_PCREL_LD, -2147485696LL, true },
    { rv64::FIXUP_PCREL_LD, 2147481598LL, true },
    { rv64::FIXUP_PCREL_LD, 2147483648LL, false },
    { rv64::FIXUP_PCREL_LD, 1, true },
    { rv64::FIXUP_PCREL_LD, 2147481600LL, false },
    { rv64::FIXUP_PCREL_ADDI, -2147485696LL, true },
    { rv64::FIXUP_PCREL_ADDI, 2147481598LL, true },
    { rv64::FIXUP_PCREL_ADDI, -2147485698LL, false },
    { rv64::FIXUP_PCREL_ADDI, 2147483646LL, false },
};

// Local branches: the label is bound at a word offset from the branch
Outcome branchToLabel(uint gapWords, bool backward, uint32& word)
{
    rv64::RV64Emitter e(RiscvFeatureSet::all());
    if (backward)
    {
        rv64::Label l = e.newLabel();
        e.bind(l);
        for (uint i = 0; i < gapWords; i++)
            e.nop();
        e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l);
    }
    else
    {
        rv64::Label l = e.newLabel();
        e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l);
        for (uint i = 0; i < gapWords; i++)
            e.nop();
        e.bind(l);
    }
    XSTL_TRY
    {
        e.finish();
    }
    XSTL_CATCH(rv64::RV64RangeError&)
    {
        return kRange;
    }
    XSTL_CATCH(cException&)
    {
        return kOther;
    }
    word = wordAt(e.getCode(), backward ? gapWords * 4 : 0);
    return kOk;
}

// Calls on an emitter that is finished (or a bound label): each returns the outcome of its call
Outcome afterFinish(int which)
{
    rv64::RV64Emitter e(RiscvFeatureSet::all());
    rv64::Label l = e.newLabel();
    e.bind(l);
    e.finish();
    XSTL_TRY
    {
        switch (which)
        {
        case 0: e.finish(); break;
        case 1: e.nop(); break;
        case 2: e.newLabel(); break;
        case 3: e.bind(e.newLabel()); break;
        case 4: e.addExternal("sym", rv64::FIXUP_JAL20); break;
        case 5: e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l); break;
        case 6: e.jumpExternal("sym", rv64::T6); break;
        }
    }
    XSTL_CATCH(cException&)
    {
        return kOther;
    }
    return kOk;
}

// Calls that must throw cException: each returns kOther when the call throws
Outcome operandCall(int which, uint32 reserved)
{
    rv64::RV64Emitter e(RiscvFeatureSet::all());
    e.setReservedRegisters(reserved);
    rv64::Label l = e.newLabel();
    e.bind(l);
    XSTL_TRY
    {
        switch (which)
        {
        case 0: e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::ZERO, l); break;
        case 1: e.jalr(rv64::RA, rv64::A0, 0); break;
        case 2: e.csr(rv64::CsrOp::RS, rv64::ZERO, 0x003, 10); break;
        case 3: e.lui(rv64::A0, 1); break;
        case 4: e.jal(rv64::T6, l); break;
        case 5: e.branch(rv64::BranchOp::BEQ, rv64::ZERO, rv64::ZERO, l); break;
        case 6: e.ecall(); break;
        case 7: e.jumpExternal("sym", rv64::ZERO); break;
        case 8: e.csr(rv64::CsrOp::RWI, rv64::ZERO, 0x003, 10); break;
        }
    }
    XSTL_CATCH(cException&)
    {
        return kOther;
    }
    return kOk;
}

// Argument errors of the immediate and field operands
Outcome badField(int which)
{
    rv64::RV64Emitter e(RiscvFeatureSet::all());
    XSTL_TRY
    {
        switch (which)
        {
        case 0: e.jalr(rv64::A0, rv64::A0, 2048); break;
        case 1: e.jalr(rv64::A0, rv64::A0, -2049); break;
        case 2: e.csr(rv64::CsrOp::RW, rv64::A0, 0x1000, 1); break;
        case 3: e.csr(rv64::CsrOp::RS, rv64::A0, 0xFFF, 32); break;
        case 4: e.lui(rv64::A0, 0x100000); break;
        case 5: e.auipc(rv64::A0, 0x100000); break;
        case 6: e.fence(16, 0); break;
        case 7: e.fence(0, 16); break;
        }
    }
    XSTL_CATCH(cException&)
    {
        return kOther;
    }
    return kOk;
}

class TestObjectTestRV64EmitterFixups : public cTestObject {
public:
    // isInRange at every edge of every kind: the field fits, or one step past does not
    void testIsInRange()
    {
        for (uint i = 0; i < sizeof(kRanges) / sizeof(kRanges[0]); i++)
            check(rv64::RV64Emitter::isInRange(kRanges[i].kind, kRanges[i].d) == kRanges[i].fits,
                  "isInRange disagrees with the field range");
    }

    // B-type: the word is the text assembler's word for the same offset, and the offsets outside (or odd) throw
    void testPatchBranch()
    {
        static const struct {
            int64 d;
            const char* text;
        } fits[] = {
            { -4096, "beq a0, a1, -4096" }, { -4094, "beq a0, a1, -4094" }, { -2, "beq a0, a1, -2" },
            { 0, "beq a0, a1, 0" },         { 2, "beq a0, a1, 2" },         { 4094, "beq a0, a1, 4094" },
        };
        uint32 base = 0;
        check(assemble("beq a0, a1, 0", base), "branch base word is assembled");
        for (uint i = 0; i < sizeof(fits) / sizeof(fits[0]); i++)
        {
            uint32 expected = 0;
            check(assemble(fits[i].text, expected), "branch reference is assembled");
            cBuffer code;
            code.append((uint8)base);
            code.append((uint8)(base >> 8));
            code.append((uint8)(base >> 16));
            code.append((uint8)(base >> 24));
            check(patchOutcome(code, 0, rv64::FIXUP_BRANCH12, fits[i].d) == kOk, "branch offset in range is patched");
            check(wordAt(code, 0) == expected, "branch patch equals the assembled branch");
        }
        static const int64 misses[] = { -4098, -4100, 4096, 4098, -4095, -1, 1, 4095 };
        for (uint i = 0; i < sizeof(misses) / sizeof(misses[0]); i++)
        {
            cBuffer code;
            zeroCode(code, 4);
            check(patchOutcome(code, 0, rv64::FIXUP_BRANCH12, misses[i]) == kRange,
                  "branch offset out of range (or odd) throws RV64RangeError");
            check(wordAt(code, 0) == 0, "a refused branch patch leaves the word as it was");
        }
    }

    // J-type: the same, with the one word jal
    void testPatchJal()
    {
        static const struct {
            int64 d;
            const char* text;
        } fits[] = {
            { -1048576, "jal ra, -1048576" }, { -1048574, "jal ra, -1048574" }, { -2, "jal ra, -2" },
            { 0, "jal ra, 0" },               { 2, "jal ra, 2" },               { 1048574, "jal ra, 1048574" },
        };
        uint32 base = 0;
        check(assemble("jal ra, 0", base), "jal base word is assembled");
        for (uint i = 0; i < sizeof(fits) / sizeof(fits[0]); i++)
        {
            uint32 expected = 0;
            check(assemble(fits[i].text, expected), "jal reference is assembled");
            cBuffer code;
            code.append((uint8)base);
            code.append((uint8)(base >> 8));
            code.append((uint8)(base >> 16));
            code.append((uint8)(base >> 24));
            check(patchOutcome(code, 0, rv64::FIXUP_JAL20, fits[i].d) == kOk, "jal offset in range is patched");
            check(wordAt(code, 0) == expected, "jal patch equals the assembled jal");
        }
        static const int64 misses[] = { -1048578, 1048576, -1048575, 1048575, 1 };
        for (uint i = 0; i < sizeof(misses) / sizeof(misses[0]); i++)
        {
            cBuffer code;
            zeroCode(code, 4);
            check(patchOutcome(code, 0, rv64::FIXUP_JAL20, misses[i]) == kRange,
                  "jal offset out of range (or odd) throws RV64RangeError");
        }
    }

    // The three auipc pairs: the words are the specification fields, and the processor displacement is the offset
    void testPatchPairs()
    {
        static const rv64::FixupKind kinds[] = { rv64::FIXUP_PCREL_JALR, rv64::FIXUP_PCREL_LD, rv64::FIXUP_PCREL_ADDI };
        for (uint k = 0; k < 3; k++)
        {
            // The words the emitter writes: auipc t6, then jalr zero / ld t6 / addi t6 with a zero field
            uint32 second = 0;
            if (kinds[k] == rv64::FIXUP_PCREL_JALR)
                second = specI(kJalr, 0, 0, kRegT6, 0);
            else if (kinds[k] == rv64::FIXUP_PCREL_LD)
                second = specI(kLoad, 3, kRegT6, kRegT6, 0);
            else
                second = specI(kImm, 0, kRegT6, kRegT6, 0);
            for (uint i = 0; i < sizeof(kPairFits) / sizeof(kPairFits[0]); i++)
            {
                cBuffer code;
                uint32 first = specU(kAuipc, kRegT6, 0);
                for (uint b = 0; b < 4; b++)
                    code.append((uint8)(first >> (8 * b)));
                for (uint b = 0; b < 4; b++)
                    code.append((uint8)(second >> (8 * b)));
                const PairEdge& edge = kPairFits[i];
                if (kinds[k] == rv64::FIXUP_PCREL_JALR && (edge.d & 1) != 0)
                {
                    // jalr drops bit 0 of its target: an odd distance is refused
                    cBuffer odd;
                    zeroCode(odd, 8);
                    check(patchOutcome(odd, 0, kinds[k], edge.d) == kRange, "jalr pair with an odd distance throws RV64RangeError");
                    continue;
                }
                check(patchOutcome(code, 0, kinds[k], edge.d) == kOk, "auipc pair in range is patched");
                check(wordAt(code, 0) == specU(kAuipc, kRegT6, edge.hi), "auipc pair: hi20 field");
                check(wordAt(code, 4) == specI(second & 0x7F, (second >> 12) & 7, (second >> 7) & 31, kRegT6,
                                               edge.lo),
                      "auipc pair: lo12 field");
                check(processorDisplacement(wordAt(code, 0), wordAt(code, 4)) == edge.d,
                      "auipc pair: the processor displacement is the patched offset");
            }
            for (uint i = 0; i < sizeof(kPairMisses) / sizeof(kPairMisses[0]); i++)
            {
                cBuffer code;
                zeroCode(code, 8);
                check(patchOutcome(code, 0, kinds[k], kPairMisses[i]) == kRange,
                      "auipc pair out of range throws RV64RangeError");
                check(wordAt(code, 0) == 0 && wordAt(code, 4) == 0, "a refused auipc pair leaves the words as they were");
            }
        }
    }

    // lo12 at or above 0x800 carries into hi20: the words are the assembler's auipc and addi
    void testHi20Carry()
    {
        struct {
            int64 d;
            const char* auipc;
            const char* addi;
        } cases[] = {
            { 2048, "auipc a0, 1", "addi a0, a0, -2048" },
            { -2050, "auipc a0, 1048575", "addi a0, a0, 2046" },
            { -2048, "auipc a0, 0", "addi a0, a0, -2048" },
            { 2046, "auipc a0, 0", "addi a0, a0, 2046" },
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            uint32 wantFirst = 0;
            uint32 wantSecond = 0;
            check(assemble(cases[i].auipc, wantFirst) && assemble(cases[i].addi, wantSecond),
                  "carry reference is assembled");
            uint32 base0 = 0;
            uint32 base1 = 0;
            check(assemble("auipc a0, 0", base0) && assemble("addi a0, a0, 0", base1), "carry base is assembled");
            cBuffer code;
            for (uint b = 0; b < 4; b++)
                code.append((uint8)(base0 >> (8 * b)));
            for (uint b = 0; b < 4; b++)
                code.append((uint8)(base1 >> (8 * b)));
            check(patchOutcome(code, 0, rv64::FIXUP_PCREL_ADDI, cases[i].d) == kOk, "carry pair is patched");
            check(wordAt(code, 0) == wantFirst, "carry: auipc word equals the assembled auipc");
            check(wordAt(code, 4) == wantSecond, "carry: addi word equals the assembled addi");
        }
    }

    // finish() resolves local branches at the edges: -4096 and 4092 fit, one word past throws RV64RangeError
    void testFinishLocalBranches()
    {
        uint32 word = 0;
        uint32 expected = 0;
        check(branchToLabel(1024, true, word) == kOk, "finish: backward branch of -4096 resolves");
        check(assemble("beq a0, a1, -4096", expected) && word == expected, "finish: backward branch word");
        check(branchToLabel(1025, true, word) == kRange, "finish: backward branch of -4100 throws RV64RangeError");

        check(branchToLabel(1022, false, word) == kOk, "finish: forward branch of 4092 resolves");
        check(assemble("beq a0, a1, 4092", expected) && word == expected, "finish: forward branch word");
        check(branchToLabel(1023, false, word) == kRange, "finish: forward branch of 4096 throws RV64RangeError");
    }

    // The error paths of labels and finish(): cException, not RV64RangeError
    void testFinishErrors()
    {
        {
            rv64::RV64Emitter e(RiscvFeatureSet::all());
            rv64::Label l = e.newLabel();
            e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l);
            Outcome outcome = kOk;
            XSTL_TRY
            {
                e.finish();
            }
            XSTL_CATCH(rv64::RV64RangeError&)
            {
                outcome = kRange;
            }
            XSTL_CATCH(cException&)
            {
                outcome = kOther;
            }
            check(outcome == kOther, "finish: an unbound label throws cException (not RV64RangeError)");
        }
        {
            rv64::RV64Emitter e(RiscvFeatureSet::all());
            rv64::Label l = e.newLabel();
            e.bind(l);
            Outcome outcome = kOk;
            XSTL_TRY
            {
                e.bind(l);
            }
            XSTL_CATCH(cException&)
            {
                outcome = kOther;
            }
            check(outcome == kOther, "bind: a second bind throws");
        }
        for (int which = 0; which <= 6; which++)
            check(afterFinish(which) == kOther, "a call after finish() throws");
        {
            rv64::RV64Emitter e(RiscvFeatureSet::all());
            e.finish();
            check(e.getOffset() == 0, "finish: no word written");
        }
    }

    // Externals: recorded in order with their offsets and kinds, the words left zero for the caller's patch
    void testExternals()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.jumpExternal("a", rv64::T6);
        e.loadExternal64(rv64::A0, "b");
        e.addressExternal(rv64::RA, "c");
        e.jumpExternalNear("d");
        e.finish();
        const cList<rv64::RV64Emitter::External>& ext = e.getExternals();
        check(ext.length() == 4, "externals: four references are recorded");
        if (ext.length() == 4)
        {
            cList<rv64::RV64Emitter::External>::iterator it = ext.begin();
            check((*it).m_name == cString("a") && (*it).m_offset == 0 && (*it).m_kind == rv64::FIXUP_PCREL_JALR,
                  "external a: offset 0, auipc + jalr");
            ++it;
            check((*it).m_name == cString("b") && (*it).m_offset == 8 && (*it).m_kind == rv64::FIXUP_PCREL_LD,
                  "external b: offset 8, auipc + ld");
            ++it;
            check((*it).m_name == cString("c") && (*it).m_offset == 16 && (*it).m_kind == rv64::FIXUP_PCREL_ADDI,
                  "external c: offset 16, auipc + addi");
            ++it;
            check((*it).m_name == cString("d") && (*it).m_offset == 24 && (*it).m_kind == rv64::FIXUP_JAL20,
                  "external d: offset 24, jal");
        }
        uint32 wantAuipc = 0;
        uint32 wantJalr = 0;
        check(assemble("auipc t6, 0", wantAuipc) && assemble("jalr zero, 0(t6)", wantJalr),
              "external words are assembled");
        check(wordAt(e.getCode(), 0) == wantAuipc && wordAt(e.getCode(), 4) == wantJalr,
              "jumpExternal: the zero-field words");
        check(wordAt(e.getCode(), 24) == 0x6F, "jumpExternalNear: jal x0 with a zero field");
    }

    // Register and immediate operands that are refused, and the register that is not
    void testOperandErrors()
    {
        const uint32 a0Reserved = 1u << 10;
        check(operandCall(0, a0Reserved) == kOther, "a reserved register is refused as a branch operand");
        check(operandCall(1, a0Reserved) == kOther, "a reserved register is refused as a jalr operand");
        check(operandCall(2, a0Reserved) == kOther, "a reserved register is refused as a csr source");
        check(operandCall(3, a0Reserved) == kOther, "a reserved register is refused as a lui destination");
        check(operandCall(4, 1u << 31) == kOther, "a reserved register is refused as a jal destination");
        check(operandCall(8, a0Reserved) == kOk, "a csr immediate is not a register: the reserved mask is not checked");
        check(operandCall(5, 0xFFFFFFFFu) == kOk, "x0 is never reserved (branch)");
        check(operandCall(6, 0xFFFFFFFFu) == kOk, "ecall has no register operand");
        check(operandCall(7, 0xFFFFFFFFu) == kOk, "x0 is never reserved (jumpExternal scratch)");
        for (int which = 0; which <= 7; which++)
            check(badField(which) == kOther, "a field operand out of its width throws");
        check(badField(0) == kOther && badField(1) == kOther, "jalr immediates are 12 bits signed");
        {
            // A refused call writes nothing
            rv64::RV64Emitter e(RiscvFeatureSet::all());
            e.setReservedRegisters(a0Reserved);
            XSTL_TRY
            {
                e.lui(rv64::A0, 1);
            }
            XSTL_CATCH(cException&)
            {
            }
            check(e.getOffset() == 0, "a refused call writes no word");
        }
    }

    // patch() refuses a misaligned place, a place past the end, a pair in one word, and a field that is not zero
    void testPatchMisuse()
    {
        cBuffer eight;
        zeroCode(eight, 8);
        check(patchOutcome(eight, 2, rv64::FIXUP_BRANCH12, 8) == kOther, "patch: a misaligned place throws");
        check(patchOutcome(eight, 8, rv64::FIXUP_BRANCH12, 8) == kOther, "patch: a place past the end throws");
        cBuffer four;
        zeroCode(four, 4);
        check(patchOutcome(four, 0, rv64::FIXUP_PCREL_LD, 8) == kOther, "patch: a pair needs eight bytes");
        cBuffer dirty;
        zeroCode(dirty, 4);
        dirty.getBuffer()[0] = 0xFF;
        dirty.getBuffer()[1] = 0xFF;
        dirty.getBuffer()[2] = 0xFF;
        dirty.getBuffer()[3] = 0xFF;
        check(patchOutcome(dirty, 0, rv64::FIXUP_JAL20, 8) == kOther, "patch: a field that is not zero throws");
    }

    virtual void test()
    {
        testIsInRange();
        testPatchBranch();
        testPatchJal();
        testPatchPairs();
        testHi20Carry();
        testFinishLocalBranches();
        testFinishErrors();
        testExternals();
        testOperandErrors();
        testPatchMisuse();
        printf("RV64Emitter fixups: checks %u, failed %u\n", (unsigned)g_checks, (unsigned)g_failed);
        TESTS_ASSERT(g_checks > 0);
        TESTS_ASSERT(g_failed == 0);
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64EmitterFixups g_globalTestRV64EmitterFixups;

} // anonymous namespace
