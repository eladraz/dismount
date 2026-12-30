/*
 * TestA64EmitterCore.cpp
 *
 * Range, error and fixup tests of the core of the typed AArch64 emitter
 * (A64Emitter.cpp): the local label edges, the unbound and twice bound labels,
 * finish() being once, the externals, the reserved registers and every
 * FixupKind of A64Emitter::patch(). The expected words are either hand computed
 * from the field formulas or assembled by the in-tree text assembler
 * (ArmAssemblerStream), never read back from the emitter under test.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/data/datastream.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/assembler/proc/arm/A64Emitter.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"

namespace {

typedef void (*BranchEmit)(a64::A64Emitter& emitter, a64::Label target);

const uint64 kMiB = 1024ULL * 1024;
const uint64 kGiB4 = 4ULL * 1024 * 1024 * 1024;

void emitBcondEq(a64::A64Emitter& e, a64::Label l) { e.bcond(a64::Cond::EQ, l); }
void emitCbz(a64::A64Emitter& e, a64::Label l) { e.cbz(a64::Width::X, a64::X0, l); }
void emitCbnz(a64::A64Emitter& e, a64::Label l) { e.cbnz(a64::Width::W, a64::X7, l); }
void emitTbz(a64::A64Emitter& e, a64::Label l) { e.tbz(a64::X0, 0, l); }
void emitTbnz(a64::A64Emitter& e, a64::Label l) { e.tbnz(a64::X30, 63, l); }
void emitB(a64::A64Emitter& e, a64::Label l) { e.b(l); }

// The word of one text instruction at address, from the in-tree text assembler
uint32 assemble(const char* text, uint64 address)
{
    uint32 word = 0;
    uint size = 0;
    ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64, ArmFeatureSet::all(),
                                            cString(text), address, 0, word, size);
    return word;
}

uint32 readWord(const cBuffer& code, uint offset)
{
    const uint8* p = code.getBuffer() + offset;
    return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

// Patch the word base, at offset 0 of a fresh buffer. False when patch() throws
bool patchWord(uint32 base, a64::FixupKind kind, uint64 place, uint64 target, uint32& word)
{
    cBuffer code(4);
    for (uint i = 0; i < 4; i++)
        code[i] = (uint8)(base >> (8 * i));
    XSTL_TRY
    {
        a64::A64Emitter::patch(code, 0, kind, place, target);
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    word = readWord(code, 0);
    return true;
}

// True when finish() accepts the emitter
bool finishSucceeds(a64::A64Emitter& e)
{
    XSTL_TRY
    {
        e.finish();
    }
    XSTL_CATCH(cException&)
    {
        return false;
    }
    return true;
}

// Forward: the branch at byte 0 and its label at byte distance. Backward: the label at byte 0 and the
// branch at byte distance. True when finish() resolves the label
bool branchResolves(BranchEmit emit, uint64 distance, bool forward)
{
    a64::A64Emitter e;
    a64::Label l = e.newLabel();
    if (forward)
    {
        emit(e, l);
        while (e.getOffset() < distance)
            e.nop();
        e.bind(l);
    }
    else
    {
        e.bind(l);
        while (e.getOffset() < distance)
            e.nop();
        emit(e, l);
    }
    return finishSucceeds(e);
}

// True when the call throws cException
template <typename Call>
bool throwsCException(Call call)
{
    XSTL_TRY
    {
        call();
    }
    XSTL_CATCH(cException&)
    {
        return true;
    }
    return false;
}

} // anonymous namespace

class TestObjectTestA64EmitterCore : public cTestObject {
public:
    // The edges of the conditional branches (imm19, +-1 MiB, shared by B.cond, CBZ, CBNZ and LDR literal) and of
    // the test branches (imm14, +-32 KiB), forward and backward. Each edge is a finish() of a 1 MiB code buffer
    void testLabelRanges()
    {
        TESTS_ASSERT(branchResolves(emitBcondEq, kMiB - 4, true));
        TESTS_ASSERT(!branchResolves(emitBcondEq, kMiB, true));
        TESTS_ASSERT(branchResolves(emitBcondEq, kMiB, false));
        TESTS_ASSERT(!branchResolves(emitBcondEq, kMiB + 4, false));
        TESTS_ASSERT(branchResolves(emitCbz, kMiB - 4, true));
        TESTS_ASSERT(!branchResolves(emitCbz, kMiB, true));
        TESTS_ASSERT(branchResolves(emitCbnz, kMiB, false));
        TESTS_ASSERT(!branchResolves(emitCbnz, kMiB + 4, false));
        TESTS_ASSERT(branchResolves(emitTbz, 32764, true));
        TESTS_ASSERT(!branchResolves(emitTbz, 32768, true));
        TESTS_ASSERT(branchResolves(emitTbnz, 32768, false));
        TESTS_ASSERT(!branchResolves(emitTbnz, 32772, false));
        TESTS_ASSERT(branchResolves(emitB, 1024, true));
        TESTS_ASSERT(branchResolves(emitB, 1024, false));
    }

    // Labels: a use of a label that is never bound fails finish(); a label bound twice fails bind()
    void testLabels()
    {
        {
            a64::A64Emitter e;
            a64::Label l = e.newLabel();
            e.b(l);
            e.nop();
            TESTS_ASSERT(!finishSucceeds(e));
        }
        {
            a64::A64Emitter e;
            a64::Label l = e.newLabel();
            e.bind(l);
            e.nop();
            TESTS_ASSERT(throwsCException([&]() { e.bind(l); }));
        }
        {
            // A label that nothing uses needs no binding
            a64::A64Emitter e;
            e.newLabel();
            e.nop();
            TESTS_ASSERT(finishSucceeds(e));
            TESTS_ASSERT(e.getOffset() == 4);
        }
        {
            // A label of another emitter is not a label of this one
            a64::A64Emitter other;
            a64::Label foreign = other.newLabel();
            a64::A64Emitter e;
            TESTS_ASSERT(throwsCException([&]() { e.b(foreign); }));
        }
    }

    // finish() is once: emit, bind, addExternal and the branches throw after it, and a second finish throws
    void testFinishOnce()
    {
        a64::A64Emitter e;
        a64::Label l = e.newLabel();
        e.bind(l);
        e.b(l);
        TESTS_ASSERT(finishSucceeds(e));
        TESTS_ASSERT(!finishSucceeds(e));
        TESTS_ASSERT(throwsCException([&]() { e.nop(); }));
        TESTS_ASSERT(throwsCException([&]() { e.emit(0xD503201F); }));
        TESTS_ASSERT(throwsCException([&]() { e.bind(l); }));
        TESTS_ASSERT(throwsCException([&]() { e.bExternal(cString("sym")); }));
        // The words stay as they were: a branch to its own word has a zero field
        TESTS_ASSERT(e.getOffset() == 4);
        TESTS_ASSERT(readWord(e.getCode(), 0) == 0x14000000);
    }

    // An external is recorded at the offset of its word, in order, with its kind and name
    void testExternals()
    {
        a64::A64Emitter e;
        e.bExternal(cString("alpha"));
        e.adrp(a64::X3, cString("beta"));
        e.addExternal(cString("gamma"), a64::FIXUP_ADD_LO12);
        e.emit(0x91000000);
        e.nop();
        TESTS_ASSERT(finishSucceeds(e));
        const cList<a64::A64Emitter::External>& externals = e.getExternals();
        TESTS_ASSERT(externals.length() == 3);
        cList<a64::A64Emitter::External>::iterator it = externals.begin();
        TESTS_ASSERT((*it).m_name == cString("alpha"));
        TESTS_ASSERT((*it).m_offset == 0);
        TESTS_ASSERT((*it).m_kind == a64::FIXUP_BRANCH26);
        ++it;
        TESTS_ASSERT((*it).m_name == cString("beta"));
        TESTS_ASSERT((*it).m_offset == 4);
        TESTS_ASSERT((*it).m_kind == a64::FIXUP_ADRP21);
        ++it;
        TESTS_ASSERT((*it).m_name == cString("gamma"));
        TESTS_ASSERT((*it).m_offset == 8);
        TESTS_ASSERT((*it).m_kind == a64::FIXUP_ADD_LO12);
        // The words of the references keep their zero fields; finish() does not touch them
        TESTS_ASSERT(e.getCode().getSize() == 16);
        TESTS_ASSERT(readWord(e.getCode(), 0) == 0x14000000);
        TESTS_ASSERT(readWord(e.getCode(), 4) == 0x90000003);
        TESTS_ASSERT(readWord(e.getCode(), 8) == 0x91000000);
        TESTS_ASSERT(readWord(e.getCode(), 12) == 0xD503201F);
    }

    // The reserved mask: naming a reserved X register throws in every branch, address and system operand
    // of this group; the ZR operands never do, whatever is reserved
    void testReservedRegisters()
    {
        for (int k = 0; k < 10; k++)
        {
            a64::A64Emitter e;
            e.setReservedRegisters(1u << 18);
            a64::Label l = e.newLabel();
            e.bind(l);
            bool threw = false;
            XSTL_TRY
            {
                switch (k)
                {
                case 0: e.b(l); break;   // no register operand: never throws
                case 1: e.cbz(a64::Width::X, a64::X18, l); break;
                case 2: e.tbz(a64::X18, 0, l); break;
                case 3: e.br(a64::X18); break;
                case 4: e.blr(a64::X18); break;
                case 5: e.ret(a64::X18); break;
                case 6: e.adrp(a64::X18, cString("sym")); break;
                case 7: e.adr(a64::X18, l); break;
                case 8: e.mrsNzcv(a64::X18); break;
                case 9: e.msrFpcr(a64::X18); break;
                }
            }
            XSTL_CATCH(cException&)
            {
                threw = true;
            }
            TESTS_ASSERT(threw == (k != 0));
        }

        // Every X register reserved (bit 31 is not set): the ZR operands still encode
        a64::A64Emitter e;
        e.setReservedRegisters(0x7FFFFFFFu);
        a64::Label l = e.newLabel();
        e.bind(l);
        e.cbz(a64::Width::X, a64::ZR, l);
        e.tbnz(a64::ZR, 1, l);
        e.adr(a64::ZR, l);
        e.adrp(a64::ZR, cString("sym"));
        e.mrsFpsr(a64::ZR);
        e.msrNzcv(a64::ZR);
        TESTS_ASSERT(finishSucceeds(e));
        TESTS_ASSERT(e.getOffset() == 24);
    }

    // The SP bit (31) of the reserved mask does not reject the operands of this group, which have no SP operand
    void testReservedSpBit()
    {
        a64::A64Emitter e;
        e.setReservedRegisters(1u << 31);
        a64::Label l = e.newLabel();
        e.bind(l);
        e.cbnz(a64::Width::X, a64::ZR, l);
        e.mrsNzcv(a64::ZR);
        e.mrsNzcv(a64::X0);
        TESTS_ASSERT(finishSucceeds(e));
        TESTS_ASSERT(e.getOffset() == 12);
    }

    // Every FixupKind: hand-computed fields, and the text assembler where it expresses the same word
    void testPatchKinds()
    {
        uint32 word = 0;

        // B and BL: imm26 = (target - place) / 4, +-128 MiB, the target 4 aligned
        TESTS_ASSERT(patchWord(0x14000000, a64::FIXUP_BRANCH26, 0x1000, 0x1008, word) && word == 0x14000002);
        TESTS_ASSERT(word == assemble("b #8", 0x1000));
        TESTS_ASSERT(patchWord(0x94000000, a64::FIXUP_BRANCH26, 0x1000, 0x0FFC, word) && word == 0x97FFFFFF);
        TESTS_ASSERT(word == assemble("bl #-4", 0x1000));
        const uint64 mib128 = 128 * kMiB;
        TESTS_ASSERT(patchWord(0x14000000, a64::FIXUP_BRANCH26, 0x1000, 0x1000 + mib128 - 4, word) && word == 0x15FFFFFF);
        TESTS_ASSERT(!patchWord(0x14000000, a64::FIXUP_BRANCH26, 0x1000, 0x1000 + mib128, word));
        TESTS_ASSERT(patchWord(0x14000000, a64::FIXUP_BRANCH26, mib128, 0, word) && word == 0x16000000);
        TESTS_ASSERT(!patchWord(0x14000000, a64::FIXUP_BRANCH26, mib128 + 4, 0, word));
        TESTS_ASSERT(!patchWord(0x14000000, a64::FIXUP_BRANCH26, 0x1000, 0x1002, word));

        // B.cond, CBZ, CBNZ and LDR literal: imm19 at bit 5, +-1 MiB
        TESTS_ASSERT(patchWord(0x54000000, a64::FIXUP_BRANCH19, 0, 8, word) && word == 0x54000040);
        TESTS_ASSERT(word == assemble("b.eq #8", 0));
        TESTS_ASSERT(patchWord(0x54000001, a64::FIXUP_BRANCH19, 0x2000, 0x1FFC, word) && word == 0x54FFFFE1);
        TESTS_ASSERT(word == assemble("b.ne #-4", 0x2000));
        TESTS_ASSERT(patchWord(0x34000000, a64::FIXUP_BRANCH19, 0, kMiB - 4, word) && word == 0x347FFFE0);
        TESTS_ASSERT(!patchWord(0x34000000, a64::FIXUP_BRANCH19, 0, kMiB, word));
        TESTS_ASSERT(patchWord(0x35000000, a64::FIXUP_BRANCH19, kMiB, 0, word) && word == 0x35800000);
        TESTS_ASSERT(!patchWord(0x35000000, a64::FIXUP_BRANCH19, kMiB + 4, 0, word));
        TESTS_ASSERT(!patchWord(0x54000000, a64::FIXUP_BRANCH19, 0, 6, word));

        // TBZ and TBNZ: imm14 at bit 5, +-32 KiB
        TESTS_ASSERT(patchWord(0x36000000, a64::FIXUP_BRANCH14, 0, 32764, word) && word == 0x3603FFE0);
        TESTS_ASSERT(word == assemble("tbz w0, #0, #32764", 0));
        TESTS_ASSERT(!patchWord(0x36000000, a64::FIXUP_BRANCH14, 0, 32768, word));
        TESTS_ASSERT(patchWord(0x37000000, a64::FIXUP_BRANCH14, 32768, 0, word) && word == 0x37040000);
        TESTS_ASSERT(!patchWord(0x37000000, a64::FIXUP_BRANCH14, 32772, 0, word));

        // ADR: bytes, immlo at bits 30..29 and immhi at 23..5, +-1 MiB, not aligned
        TESTS_ASSERT(patchWord(0x10000000, a64::FIXUP_ADR21, 0x1000, 0x1001, word) && word == 0x30000000);
        TESTS_ASSERT(word == assemble("adr x0, #1", 0x1000));
        TESTS_ASSERT(patchWord(0x10000000, a64::FIXUP_ADR21, 0x1000, 0x1000 + kMiB - 1, word) && word == 0x707FFFE0);
        TESTS_ASSERT(!patchWord(0x10000000, a64::FIXUP_ADR21, 0x1000, 0x1000 + kMiB, word));
        TESTS_ASSERT(patchWord(0x10000000, a64::FIXUP_ADR21, kMiB, 0, word) && word == 0x10800000);
        TESTS_ASSERT(!patchWord(0x10000000, a64::FIXUP_ADR21, kMiB + 1, 0, word));

        // ADRP: the page distance, +-4 GiB (2^20 pages); the field does not depend on the offsets inside the pages
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x1234, 0x2000, word) && word == 0xB0000000);
        TESTS_ASSERT(word == assemble("adrp x0, #4096", 0x1234));
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x1234, 0x1000, word) && word == 0x90000000);
        // Across a page boundary, forward and backward (place 0x0FFF is page 0, target 0x1000 is page 1)
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x0FFF, 0x1000, word) && word == 0xB0000000);
        TESTS_ASSERT(word == assemble("adrp x0, #4096", 0x0FFF));
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x1000, 0x0FFF, word) && word == 0xF0FFFFE0);
        TESTS_ASSERT(word == assemble("adrp x0, #-4096", 0x1000));
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x1FFF, 0x2000, word) && word == 0xB0000000);
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0x2FFF, 0x0, word) && word == 0xD0FFFFE0);
        // The largest and the smallest page distances
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, 0, kGiB4 - 4096, word) && word == 0xF07FFFE0);
        TESTS_ASSERT(!patchWord(0x90000000, a64::FIXUP_ADRP21, 0, kGiB4, word));
        TESTS_ASSERT(patchWord(0x90000000, a64::FIXUP_ADRP21, kGiB4, 0, word) && word == 0x90800000);
        TESTS_ASSERT(!patchWord(0x90000000, a64::FIXUP_ADRP21, kGiB4 + 4096, 0, word));

        // ADD (immediate) takes the low 12 bits of the target; LDR and STR (64 bit) the low 12 bits / 8
        TESTS_ASSERT(patchWord(0x91000000, a64::FIXUP_ADD_LO12, 0, 0x12345, word) && word == 0x910D1400);
        TESTS_ASSERT(word == assemble("add x0, x0, #837", 0));
        TESTS_ASSERT(patchWord(0x91000000, a64::FIXUP_ADD_LO12, 0, 0xFFF, word) && word == 0x913FFC00);
        TESTS_ASSERT(patchWord(0xF9400000, a64::FIXUP_LDST64_LO12, 0, 0x12348, word) && word == 0xF941A400);
        TESTS_ASSERT(word == assemble("ldr x0, [x0, #840]", 0));
        TESTS_ASSERT(patchWord(0xF9400000, a64::FIXUP_LDST64_LO12, 0, 0xFF8, word) && word == 0xF947FC00);
        TESTS_ASSERT(!patchWord(0xF9400000, a64::FIXUP_LDST64_LO12, 0, 0x12344, word));
        TESTS_ASSERT(!patchWord(0xF9400000, a64::FIXUP_LDST64_LO12, 0, 0x12342, word));

        // The opcode bits stay; a word whose field is not zero throws
        TESTS_ASSERT(!patchWord(0x14000001, a64::FIXUP_BRANCH26, 0, 4, word));
        TESTS_ASSERT(patchWord(0x94000000, a64::FIXUP_BRANCH26, 0, 4, word) && word == 0x94000001);

        // An offset outside the code, or not on a word, throws
        cBuffer code(8);
        TESTS_ASSERT(throwsCException([&]() { a64::A64Emitter::patch(code, 6, a64::FIXUP_BRANCH26, 0, 4); }));
        TESTS_ASSERT(throwsCException([&]() { a64::A64Emitter::patch(code, 8, a64::FIXUP_BRANCH26, 0, 4); }));
        TESTS_ASSERT(throwsCException([&]() { a64::A64Emitter::patch(code, 2, a64::FIXUP_BRANCH26, 0, 4); }));
    }

    virtual void test()
    {
        testLabelRanges();
        testLabels();
        testFinishOnce();
        testExternals();
        testReservedRegisters();
        testReservedSpBit();
        testPatchKinds();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestA64EmitterCore g_globalTestA64EmitterCore;
