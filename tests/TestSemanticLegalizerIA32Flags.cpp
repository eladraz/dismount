/*
 * TestSemanticLegalizerIA32Flags.cpp
 *
 * Tests of the flags rule of the SemanticLegalizer for the flag recipes of
 * the IA-32 lifter (the shifts, the rotates and the multiplies), against the
 * SemanticInterpreter, which is the reference bit for bit (including the
 * flags the SDM leaves undefined).
 *
 *   Part 1  Recipe level. A one-instruction block OP_SET_FLAGS(recipe, mask,
 *           a, b, r) over the registers ebx, ecx, edx is expanded by
 *           expandFlags(copy, false) and both blocks run in the interpreter
 *           from the same registers and the same random flag values. Every
 *           register must be equal afterwards (the flags included). Widths
 *           8, 16, 32, 9, 17, 33, 48 and 64. At width 8 every (a, b) is
 *           tested with the result of the interpreter, and with random
 *           results. At the other widths the edges of a and of the count
 *           are tested, with the result of the interpreter and at random.
 *           The multiplies (no result) are run on the low and the high
 *           halves of real products, and on arbitrary pairs. The SDM rows
 *           are checked by hand.
 *   Part 2  Lifted rows. Each IA-32 row is lifted, its sub-registers are
 *           expanded, and its flags are expanded (fuse off and on). Both
 *           blocks run like the lifted one from 8 generated states: exits,
 *           registers and the memory window must be equal. The hand-checked
 *           rows give eax, edx and the flags of the SDM examples.
 *   Part 3  The conditional form (a condition on ZF with CF and SF as the
 *           false flags), for 50 pairs and both values of ZF.
 *   Part 4  The refusals: FLAGS_PREDICATE_TEST and FLAGS_NONE throw, and
 *           leave the block unchanged.
 *   Part 5  The live-out flags and the imprecise flags at faults.
 *           add eax,ebx + jz with liveOut ZF (imprecise): one flag write; with
 *           ALL_FLAGS: six. add eax,[esi] + jz with no live flag: one (the load is
 *           not a barrier of the flags after it). add [esi],eax + jz with no live
 *           flag: six with precise flags (the store keeps the writes before it),
 *           one without. Each is run from 8 states against the expansion of all
 *           flags: the exits, the registers, the memory window and the flags that
 *           are live out or read by the block must be equal.
 *   Part 6  The float compares: fcomi, fucomi, fcomip, comiss, comisd,
 *           ucomiss, ucomisd. The flags come from compares which raise
 *           nothing, plus one compare which carries the exception flags
 *           (ATTRIBUTE_FLOAT_EXCEPTIONS). Each row runs like the lifted one
 *           from 8 states with the x87 registers (any TOP, any tag), xmm0 and
 *           xmm1 at the NaN, signaling NaN, zero and infinity edges, and
 *           mxcsr / fpu_control with every exception masked. Every register
 *           must be equal (the flags, mxcsr and fpu_status included). The
 *           hand rows pin the SDM results: an unordered result sets ZF PF CF,
 *           comis* raises IE on any NaN and ucomis* only on an sNaN.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/semantics/Semantics.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"

using namespace ia32dis;

namespace {

// The registers of the one-instruction blocks: s0 = a, s1 = b, s2 = r. They
// are 128 bits wide (xmm, no parent), so that the operands of the widths
// above 32 (33, 48, 64) keep their high bits: a 32 bit register would
// truncate them on the store and hide the most significant bits
const uint kRegisterA = IA32_REG_XMM0;
const uint kRegisterB = IA32_REG_XMM1;
const uint kRegisterR = IA32_REG_XMM2;

// The 7 flags of the architecture, in the order of the flag registers
const uint32 kFlags[7] = {
    SemanticFlags::FLAG_CARRY, SemanticFlags::FLAG_PARITY,
    SemanticFlags::FLAG_ADJUST, SemanticFlags::FLAG_ZERO,
    SemanticFlags::FLAG_SIGN, SemanticFlags::FLAG_DIRECTION,
    SemanticFlags::FLAG_OVERFLOW
};

// The memory of the runs: none (the recipes use registers only)
class FlagsNoMemory : public SemanticMemory {
public:
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        return false;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        return false;
    }
};

// A deterministic generator (xorshift64), the same sequence for each run
class FlagsRandom {
public:
    FlagsRandom(uint64 seed) : m_state(seed ? seed : 1)
    {
    }

    uint64 next()
    {
        m_state ^= m_state << 13;
        m_state ^= m_state >> 7;
        m_state ^= m_state << 17;
        return m_state;
    }

private:
    uint64 m_state;
};

// The mask of a width: the low 'bits' bits
uint64 maskOfBits(uint bits)
{
    return (bits >= 64) ? ~0ull : ((1ull << bits) - 1);
}

// One recipe of the rule: the recipe, the interpreter's operation for its
// result (r = s2 is the result of the operation on a and b) and its mask
struct FlagsRecipeCase {
    SemanticOperation::FlagRecipe m_recipe;
    SemanticOperation::Operation m_operation;
    uint32 m_mask;
    bool m_rotate;
};

static const FlagsRecipeCase gRecipes[] = {
    { SemanticOperation::FLAGS_SHIFT_LEFT, SemanticOperation::OP_SHIFT_LEFT,
      SemanticFlags::FLAG_CARRY, false },
    { SemanticOperation::FLAGS_SHIFT_RIGHT_LOGICAL,
      SemanticOperation::OP_SHIFT_RIGHT_LOGICAL, SemanticFlags::FLAG_CARRY,
      false },
    { SemanticOperation::FLAGS_SHIFT_RIGHT_ARITHMETIC,
      SemanticOperation::OP_SHIFT_RIGHT_ARITHMETIC, SemanticFlags::FLAG_CARRY,
      false },
    { SemanticOperation::FLAGS_ROTATE_LEFT, SemanticOperation::OP_ROTATE_LEFT,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW, true },
    { SemanticOperation::FLAGS_ROTATE_RIGHT,
      SemanticOperation::OP_ROTATE_RIGHT,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW, true },
};

// The instructions of the shift and rotate recipes write the whole flags of
// the arithmetic, the direction flag is left alone (the mask of the lifter)
static const uint32 kShiftMask = SemanticFlags::FLAGS_ARITHMETIC |
                                 SemanticFlags::FLAG_DIRECTION;

// The multiplies write the carry and the overflow (the mask of the lifter)
static const uint32 kMultiplyMask = SemanticFlags::FLAG_CARRY |
                                    SemanticFlags::FLAG_OVERFLOW;

// The multiply recipes: the operation of the high half (the operands of the
// flags are the low half a and the high half b, s2 is empty)
struct FlagsMultiplyCase {
    SemanticOperation::FlagRecipe m_recipe;
    SemanticOperation::Operation m_highOperation;
};

static const FlagsMultiplyCase gMultiplies[] = {
    { SemanticOperation::FLAGS_MULTIPLY_UNSIGNED,
      SemanticOperation::OP_MULTIPLY_HIGH_UNSIGNED },
    { SemanticOperation::FLAGS_MULTIPLY_SIGNED,
      SemanticOperation::OP_MULTIPLY_HIGH_SIGNED },
};

// The widths of the recipe runs: the integer widths of the lifter, and the
// odd widths of the rotate through carry and of the double shifts
static const uint kWidths[] = { 8, 16, 32, 9, 17, 33, 48, 64 };

// The rows of the interpreter's own vectors and of the SDM examples: the
// recipe, the width, the operands (a: the low half for a multiply, b: the
// high half, the count of a shift), the result of a shift, the flags written
// (set). A multiply's row has no result
struct FlagsHandRow {
    SemanticOperation::FlagRecipe m_recipe;
    uint m_bits;
    uint64 m_a;
    uint64 m_count;
    uint64 m_r;
    uint32 m_flags;
};

static const FlagsHandRow gHandRows[] = {
    { SemanticOperation::FLAGS_SHIFT_LEFT, 8, 0x80, 1, 0x00,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW |
      SemanticFlags::FLAG_ZERO | SemanticFlags::FLAG_PARITY },
    { SemanticOperation::FLAGS_SHIFT_LEFT, 8, 0x01, 8, 0x00,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW |
      SemanticFlags::FLAG_ZERO | SemanticFlags::FLAG_PARITY },
    { SemanticOperation::FLAGS_SHIFT_LEFT, 8, 0x01, 9, 0x00,
      SemanticFlags::FLAG_ZERO | SemanticFlags::FLAG_PARITY },
    { SemanticOperation::FLAGS_SHIFT_RIGHT_LOGICAL, 8, 0x81, 1, 0x40,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    { SemanticOperation::FLAGS_SHIFT_RIGHT_ARITHMETIC, 8, 0x80, 31, 0xff,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_SIGN |
      SemanticFlags::FLAG_PARITY },
    { SemanticOperation::FLAGS_SHIFT_RIGHT_ARITHMETIC, 8, 0x80, 0, 0x80,
      SemanticFlags::FLAG_SIGN },
    { SemanticOperation::FLAGS_ROTATE_LEFT, 8, 0x80, 1, 0x01,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    { SemanticOperation::FLAGS_ROTATE_RIGHT, 8, 0x01, 1, 0x80,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    // rcl of 8 bits: the 9 bit value 0x100 (al = 0x80, CF = 0) rotated by 1
    { SemanticOperation::FLAGS_ROTATE_LEFT, 9, 0x100, 1, 0x001,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    // mul and imul (the low half a, the high half b): CF = OF = (b != the
    // sign of a, or b != 0 for mul)
    { SemanticOperation::FLAGS_MULTIPLY_UNSIGNED, 8, 0x00, 0x01, 0,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    { SemanticOperation::FLAGS_MULTIPLY_UNSIGNED, 8, 0xff, 0x00, 0, 0 },
    { SemanticOperation::FLAGS_MULTIPLY_SIGNED, 8, 0x80, 0x00, 0,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
    { SemanticOperation::FLAGS_MULTIPLY_SIGNED, 8, 0x01, 0x00, 0, 0 },
    { SemanticOperation::FLAGS_MULTIPLY_SIGNED, 32, 0x7ffffff9, 0x00000003, 0,
      SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_OVERFLOW },
};


// The general purpose registers of the lifted runs, and the bits of eflags
// of the 7 flags (kFlags order)
const uint kLiftedRegisters[8] = {
    IA32_REG_EAX, IA32_REG_ECX, IA32_REG_EDX, IA32_REG_EBX,
    IA32_REG_ESP, IA32_REG_EBP, IA32_REG_ESI, IA32_REG_EDI
};
const uint32 kEflagsBits[7] = { 0x001, 0x004, 0x010, 0x040, 0x080, 0x400, 0x800 };

// The memory of the lifted runs: 8 KiB at 0x200000, with a pattern. An
// address outside the window fails, in both runs alike
const uint64 kWindowBase = 0x200000;
const uint kWindowSize = 0x2000;

class FlagsWindowMemory : public SemanticMemory {
public:
    FlagsWindowMemory()
    {
        for (uint i = 0; i < kWindowSize; i++)
            m_bytes[i] = (uint8)(i * 37 + 11);
    }

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (!isInside(address, size))
            return false;
        memcpy(buffer, m_bytes + (address - kWindowBase), size);
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (!isInside(address, size))
            return false;
        memcpy(m_bytes + (address - kWindowBase), buffer, size);
        return true;
    }

    // The bytes of the window, to compare two runs
    const uint8* getBytes() const
    {
        return m_bytes;
    }

private:
    bool isInside(uint64 address, uint size) const
    {
        return (address >= kWindowBase) &&
               (address - kWindowBase + size <= kWindowSize);
    }

    uint8 m_bytes[kWindowSize];
};

// The start state of a lifted run: eax..edi and the 7 flags (eflags bits)
struct FlagsLiftedState {
    uint32 m_registers[8];
    uint32 m_eflags;
};

// The rows of the lifted tests: the bytes of the instruction at 0x401000, and
// of the instruction after it (a flag consumer) when it is not NULL
struct FlagsLiftedRow {
    const char* m_first;
    const char* m_second;
    const char* m_text;
};

static const FlagsLiftedRow gLiftedRows[] = {
    { "d1e0", NULL, "shl eax,1" },
    { "d3e8", NULL, "shr eax,cl" },
    { "c1f81f", NULL, "sar eax,0x1f" },
    { "d3c0", NULL, "rol eax,cl" },
    { "d1c8", NULL, "ror eax,1" },
    { "d3c8", NULL, "ror eax,cl" },
    { "d3db", NULL, "rcr ebx,cl" },
    { "d3d0", NULL, "rcl eax,cl" },
    { "0fafc3", NULL, "imul eax,ebx" },
    { "6bc307", NULL, "imul eax,ebx,7" },
    { "f7eb", NULL, "imul ebx" },
    { "f7e1", NULL, "mul ecx" },
    { "f726", NULL, "mul dword [esi]" },
    { "0fa5d8", NULL, "shld eax,ebx,cl" },
    { "c12605", NULL, "shl dword [esi],5" },
    { "d206", NULL, "rol byte [esi],cl" },
    { "66d32e", NULL, "shr word [esi],cl" },
    { "d03e", NULL, "sar byte [esi],1" },
    { "66d116", NULL, "rcl word [esi],1" },
    { "d21e", NULL, "rcr byte [esi],cl" },
    // The 8 and 16 bit register forms (after the sub-register rule)
    { "d2e0", NULL, "shl al,cl" },
    { "66d3eb", NULL, "shr bx,cl" },
    { "d0d8", NULL, "rcr al,1" },
    { "d2cc", NULL, "ror ah,cl" },
    { "66d3f8", NULL, "sar ax,cl" },
    { "66d3e0", NULL, "shl ax,cl" },
    { "d0f8", NULL, "sar al,1" },
    { "f6e9", NULL, "imul cl" },
    { "66f72e", NULL, "imul word [esi]" },
    { "660facd803", NULL, "shrd ax,bx,3" },
    { "d0d7", NULL, "rcl bh,1" },
    { "d3e0", "7210", "shl eax,cl ; jb $+0x12" },
    { "d1f8", "7010", "sar eax,1 ; jo $+0x12" },
    { "0fafc3", "7210", "imul eax,ebx ; jb $+0x12" },
    { "d3c8", "7110", "ror eax,cl ; jno $+0x12" },
    { "f7e1", "7210", "mul ecx ; jb $+0x12" },
};

// The float rows (Part 6): the compares which raise the exception flags
static const FlagsLiftedRow gFloatRows[] = {
    { "dbf1", NULL, "fcomi st1" },
    { "dbe9", NULL, "fucomi st1" },
    { "dff1", NULL, "fcomip st1" },
    { "0f2fc1", NULL, "comiss xmm0,xmm1" },
    { "660f2fc1", NULL, "comisd xmm0,xmm1" },
    { "0f2ec1", NULL, "ucomiss xmm0,xmm1" },
    { "660f2ec1", NULL, "ucomisd xmm0,xmm1" },
};

// A hand-checked row: the registers and eflags before, the eax and edx after,
// and the flags of 'flagMask' after (the value of each flag is in flagValue)
struct FlagsHandRowLifted {
    const char* m_hex;
    uint32 m_eax;
    uint32 m_ebx;
    uint32 m_ecx;
    uint32 m_edx;
    uint32 m_eflags;
    uint32 m_expectEax;
    uint32 m_expectEdx;
    uint32 m_flagMask;
    uint32 m_flagValue;
    const char* m_text;
};

// The SDM rows of the shifts and the multiplies, from the clear flags. The
// flags of the table are eflags bits (CF 0x1, PF 0x4, AF 0x10, ZF 0x40, SF
// 0x80, OF 0x800)
static const FlagsHandRowLifted gHandRowsLifted[] = {
    { "d3e0", 0x1234, 0, 0x20, 0, 0x8d7, 0x1234, 0, 0x8d5, 0x8d5,
      "shl eax,cl (count 0)" },
    { "d1e0", 0x80000000, 0, 0, 0, 0, 0, 0, 0x8d5, 0x845, "shl eax,1" },
    { "c1f81f", 0x80000000, 0, 0, 0, 0, 0xffffffff, 0, 0x885, 0x84,
      "sar eax,0x1f" },
    { "d1c8", 1, 0, 0, 0, 0, 0x80000000, 0, 0x801, 0x801, "ror eax,1" },
    { "6bc307", 0, 0x7fffffff, 0, 0, 0, 0x7ffffff9, 0, 0x801, 0x801,
      "imul eax,ebx,7" },
    { "f7e1", 0x10000, 0, 0x10000, 0, 0, 0, 1, 0x801, 0x801, "mul ecx" },
    { "d2e0", 1, 0, 8, 0, 0x202, 0, 0, 0x8d5, 0x845, "shl al,cl" },
};

// Lift the instruction of 'bytes' (exactly 'size' bytes) at 'address' into
// block. Return false if it doesn't decode, or it has another size
static bool liftInstruction(IA32SemanticLifter& lifter, const uint8* bytes,
                            uint size, uint64 address, SemanticBlock& block,
                            uint& opcodeSize)
{
    cBuffer buffer(bytes, size);
    cMemoryStream stream(buffer);
    StreamDisassemblerPtr disassembler =
        StreamDisassemblerFactory::disassemble(
                OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress(ProcessorAddress::PROCESSOR_32, address));
    OpcodePtr opcode = disassembler->next();
    if (opcode.getPointer() == NULL)
        return false;
    opcodeSize = opcode->getOpcodeSize();
    if (opcodeSize != size)
        return false;
    return lifter.lift(opcode, block);
}

// The hex digit of a character, or -1
static int flagsHexNibble(char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

// The bytes of a hex string (the spaces are skipped); the count is returned
static uint parseFlagsHex(const char* text, uint8* out, uint max)
{
    uint count = 0;
    int high = -1;
    for (const char* p = text; *p; p++)
    {
        const int v = flagsHexNibble(*p);
        if (v < 0)
            continue;
        if (high < 0)
        {
            high = v;
            continue;
        }
        if (count < max)
            out[count] = (uint8)((high << 4) | v);
        count++;
        high = -1;
    }
    return count;
}

// Lift the row: the first instruction at 0x401000, the second after it. The
// block falls through after the last one
static bool liftRow(const FlagsLiftedRow& row, SemanticBlock& block)
{
    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                              IA32SemanticLifter::SEGMENTS_FLAT);
    uint8 bytes[16];
    uint64 address = 0x401000;
    const uint firstSize = parseFlagsHex(row.m_first, bytes, sizeof(bytes));
    uint size = 0;
    if ((firstSize == 0) || (firstSize > sizeof(bytes)) ||
        !liftInstruction(lifter, bytes, firstSize, address, block, size))
        return false;
    address += size;
    if (row.m_second != NULL)
    {
        const uint secondSize = parseFlagsHex(row.m_second, bytes,
                                              sizeof(bytes));
        if ((secondSize == 0) || (secondSize > sizeof(bytes)) ||
            !liftInstruction(lifter, bytes, secondSize, address, block, size))
            return false;
        address += size;
    }
    block.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_32, address));
    return true;
}

// Set the registers and the flags of a run
static void applyLiftedState(SemanticInterpreter& interpreter,
                             const ArchitectureDescriptionPtr& architecture,
                             const FlagsLiftedState& state)
{
    for (uint i = 0; i < 8; i++)
        interpreter.setRegister(kLiftedRegisters[i],
                                SemanticValue(state.m_registers[i]));
    for (uint i = 0; i < 7; i++)
    {
        uint registerId;
        if (architecture->getFlagRegister(kFlags[i], registerId))
            interpreter.setRegister(registerId, SemanticValue(
                                    (state.m_eflags & kEflagsBits[i]) ? 1 : 0));
    }
}

// The eflags of the 7 flags of a run (the bits of kEflagsBits)
static uint32 eflagsOf(const ArchitectureDescriptionPtr& architecture,
                       const SemanticInterpreter& interpreter)
{
    uint32 eflags = 0;
    for (uint i = 0; i < 7; i++)
    {
        uint registerId;
        if (architecture->getFlagRegister(kFlags[i], registerId) &&
            (interpreter.getRegister(registerId).getBits(0, 1) != 0))
            eflags |= kEflagsBits[i];
    }
    return eflags;
}

// A generated state of the lifted runs (xorshift64): the general purpose
// registers from the edges half the time, esp at 0x100000, esi and edi in the
// window, the count in cl from the count edges half the time, and the flags
// CF PF AF ZF SF OF at random (DF clear)
static FlagsLiftedState generateState(FlagsRandom& random)
{
    static const uint32 kEdges[] = { 0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff,
        0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0xaabbccdd };
    static const uint32 kCountEdges[] = { 0, 1, 2, 7, 8, 9, 15, 16, 17, 31,
        32, 33, 0xff };
    FlagsLiftedState state;
    for (uint i = 0; i < 8; i++)
    {
        const uint64 value = random.next();
        if ((value & 1) != 0)
            state.m_registers[i] = kEdges[(value >> 8) %
                                          (sizeof(kEdges) / sizeof(kEdges[0]))];
        else
            state.m_registers[i] = (uint32)(value >> 16);
    }
    state.m_registers[4] = 0x100000;
    state.m_registers[6] = 0x200000 + (uint32)(random.next() & 0xfff);
    state.m_registers[7] = 0x200000 + (uint32)(random.next() & 0xfff);
    if ((random.next() & 1) != 0)
        state.m_registers[1] = (state.m_registers[1] & ~0xffu) |
            kCountEdges[(random.next() >> 4) %
                        (sizeof(kCountEdges) / sizeof(kCountEdges[0]))];
    state.m_eflags = (uint32)(random.next() & 0x8d5);
    return state;
}

// The float state of a Part 6 run (on top of the general state): the eight
// 80 bit x87 registers by physical number, the control, status (with TOP) and
// tag words, the low 64 bits of xmm0 and xmm1, and mxcsr
struct FlagsFloatState {
    uint64 m_significand[8];
    uint32 m_signExponent[8];
    uint32 m_control;
    uint32 m_status;
    uint32 m_tag;
    uint64 m_xmm[2];
    uint32 m_mxcsr;
};

// The double and single edges of the compares (the sign, zeros, one, the
// denormal, infinities, quiet and signaling NaNs)
static const uint64 kDoubleEdges[9] = {
    0, 0x8000000000000000ULL, 0x3FF0000000000000ULL, 0xBFF0000000000000ULL,
    1, 0x7FF0000000000000ULL, 0x7FF8000000000000ULL, 0x7FF4000000000001ULL,
    0xFFF8000000000000ULL };
static const uint32 kSingleEdges[9] = {
    0, 0x80000000, 0x3F800000, 0xBF800000, 1, 0x7F800000, 0x7FC00000,
    0x7FA00000, 0xFFC00000 };
// The 80 bit edges (sign and exponent, significand): the same classes
static const uint32 kExtendedSignExponents[9] = { 0x0000, 0x8000, 0x3FFF,
    0xBFFF, 0x0000, 0x7FFF, 0x7FFF, 0x7FFF, 0xFFFF };
static const uint64 kExtendedSignificands[9] = { 0, 0,
    0x8000000000000000ULL, 0x8000000000000000ULL, 1, 0x8000000000000000ULL,
    0xC000000000000000ULL, 0xA000000000000001ULL, 0xC000000000000000ULL };

// A generated float state: the x87 registers at random (edges half the time),
// TOP and the tags at random, the xmm low halves at the edges, mxcsr and the
// control word with every exception masked
static FlagsFloatState generateFloatState(FlagsRandom& random)
{
    FlagsFloatState state;
    for (uint i = 0; i < 8; i++)
    {
        const uint64 value = random.next();
        if ((value & 3) == 0)
        {
            const uint e = (uint)((value >> 8) % 9);
            state.m_signExponent[i] = kExtendedSignExponents[e];
            state.m_significand[i] = kExtendedSignificands[e];
        } else
        {
            state.m_signExponent[i] = (uint32)(((value >> 16) & 1) << 15) |
                                      (uint32)(0x3FF0 + ((value >> 20) & 0x1F));
            state.m_significand[i] = random.next() | 0x8000000000000000ULL;
        }
    }
    // TOP at random in bits 11-13, the status with C0..C3 at random
    const uint64 status = random.next();
    state.m_status = (uint32)((status & 7) << 11) |
                     (uint32)(((status >> 8) & 1) << 8) |
                     (uint32)(((status >> 9) & 1) << 9) |
                     (uint32)(((status >> 10) & 1) << 10) |
                     (uint32)(((status >> 11) & 1) << 14);
    state.m_tag = (uint32)(random.next() & 0xFF);
    state.m_control = 0x037F;
    state.m_mxcsr = 0x1F80;
    for (uint k = 0; k < 2; k++)
    {
        const uint64 value = random.next();
        uint64 low = kDoubleEdges[(value >> 8) % 9];
        if ((value & 1) != 0)
            low = (low & ~(uint64)0xFFFFFFFF) | kSingleEdges[(value >> 16) % 9];
        state.m_xmm[k] = ((value & 2) != 0) ? low : random.next();
    }
    return state;
}

// Put a float state into an interpreter
static void applyFloatState(SemanticInterpreter& interpreter,
                            const FlagsFloatState& state)
{
    interpreter.setRegister(IA32_REG_FPU_CONTROL, SemanticValue(state.m_control));
    interpreter.setRegister(IA32_REG_FPU_STATUS, SemanticValue(state.m_status));
    interpreter.setRegister(IA32_REG_FPU_TAG, SemanticValue(state.m_tag));
    for (uint i = 0; i < 8; i++)
    {
        SemanticValue value(state.m_significand[i]);
        value.setWord(1, state.m_signExponent[i]);
        interpreter.setRegister(IA32_REG_FPR0 + i, value);
    }
    interpreter.setRegister(IA32_REG_XMM0, SemanticValue(state.m_xmm[0]));
    interpreter.setRegister(IA32_REG_XMM1, SemanticValue(state.m_xmm[1]));
    interpreter.setRegister(IA32_REG_MXCSR, SemanticValue(state.m_mxcsr));
}

} // namespace

class TestObjectTestSemanticLegalizerIA32Flags : public cTestObject {
public:
    TestObjectTestSemanticLegalizerIA32Flags() : m_failures(0)
    {
    }

    // Report a mismatch of a case and count it
    void fail(const char* text, const char* message)
    {
        fprintf(stderr, "TestSemanticLegalizerIA32Flags: %s [%s]: %s\n", text,
                __FILE__, message);
        m_failures++;
    }

    // Build the one-instruction block OP_SET_FLAGS(recipe, mask) over the
    // registers a, b and r, of 'bits' bits (r is empty when hasResult is
    // false: the multiplies)
    static void buildBlock(SemanticBlock& block, uint bits,
                           SemanticOperation::FlagRecipe recipe, uint32 mask,
                           bool hasResult = true)
    {
        const SemanticType type = SemanticType::integer(bits);
        SemanticInstruction set(SemanticOperation::OP_SET_FLAGS, type,
                SemanticOperand(),
                SemanticOperand::registerOperand(kRegisterA, type),
                SemanticOperand::registerOperand(kRegisterB, type),
                hasResult ? SemanticOperand::registerOperand(kRegisterR, type) :
                            SemanticOperand());
        set.setFlags(recipe, mask);
        block.append(set);
    }

    // Run the original and the expansion from the same state: a, b, r and
    // the 7 flags (the flags of 'flagBits', bit i for kFlags[i]). Every
    // register must be equal, and the exits too. Return false on a mismatch
    bool compareRun(const char* text,
                    const ArchitectureDescriptionPtr& architecture,
                    SemanticBlock& original, SemanticBlock& rewritten,
                    uint64 a, uint64 b, uint64 r, uint flagBits)
    {
        FlagsNoMemory memory;
        FlagsNoMemory copyMemory;
        SemanticInterpreter interpreter(architecture, memory);
        SemanticInterpreter copyInterpreter(architecture, copyMemory);
        for (uint run = 0; run < 2; run++)
        {
            SemanticInterpreter& state = (run == 0) ? interpreter :
                                                      copyInterpreter;
            state.setRegister(kRegisterA, SemanticValue(a));
            state.setRegister(kRegisterB, SemanticValue(b));
            state.setRegister(kRegisterR, SemanticValue(r));
            for (uint i = 0; i < 7; i++)
            {
                uint registerId;
                if (architecture->getFlagRegister(kFlags[i], registerId))
                    state.setRegister(registerId, SemanticValue(
                                                  (flagBits >> i) & 1));
            }
        }
        const SemanticInterpreter::ExitReason reason = interpreter.run(original);
        const SemanticInterpreter::ExitReason copyReason =
                                                copyInterpreter.run(rewritten);
        if (reason != copyReason)
        {
            fail(text, "the exit of the expansion differs");
            return false;
        }
        const uint registers = architecture->getRegistersCount();
        for (uint id = 0; id < registers; id++)
        {
            if (interpreter.getRegister(id) != copyInterpreter.getRegister(id))
            {
                char message[128];
                snprintf(message, sizeof(message),
                         "register %s differs (a=%llx b=%llx r=%llx)",
                         architecture->getRegister(id).m_name,
                         (unsigned long long)a, (unsigned long long)b,
                         (unsigned long long)r);
                fail(text, message);
                return false;
            }
        }
        return true;
    }

    // The flags written by a run of 'block' (a copy of the state of the
    // flags is not kept: the run gives the value of each flag register)
    static uint32 flagsOf(const ArchitectureDescriptionPtr& architecture,
                          SemanticInterpreter& interpreter)
    {
        uint32 flags = 0;
        for (uint i = 0; i < 7; i++)
        {
            uint registerId;
            if (architecture->getFlagRegister(kFlags[i], registerId) &&
                (interpreter.getRegister(registerId).getBits(0, 1) != 0))
                flags |= kFlags[i];
        }
        return flags;
    }

    // The result of the operation of the recipe: the interpreter's own value
    static bool resultOf(const ArchitectureDescriptionPtr& architecture,
                         SemanticOperation::Operation operation, uint bits,
                         uint64 a, uint64 b, uint64 &r)
    {
        const SemanticType type = SemanticType::integer(bits);
        SemanticInstruction instruction(operation, type,
                SemanticOperand::registerOperand(kRegisterR, type),
                SemanticOperand::registerOperand(kRegisterA, type),
                SemanticOperand::registerOperand(kRegisterB, type));
        SemanticValue sources[2];
        sources[0] = SemanticValue(a);
        sources[1] = SemanticValue(b);
        SemanticValue result;
        FlagsNoMemory memory;
        SemanticInterpreter interpreter(architecture, memory);
        if (!interpreter.evaluate(instruction, sources, result))
            return false;
        r = result.getBits(0, bits);
        return true;
    }

    // Part 1: the recipe differential of one recipe, at one width and mask.
    // Return the number of runs
    uint testRecipe(const ArchitectureDescriptionPtr& architecture,
                    const FlagsRecipeCase& recipe, uint bits, uint32 mask,
                    FlagsRandom& random)
    {
        const char* text = "flags recipe";
        SemanticBlock original(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        buildBlock(original, bits, recipe.m_recipe, mask);
        SemanticBlock rewritten(original);
        SemanticLegalizer legalizer(architecture, architecture);
        legalizer.expandFlags(rewritten, false);
        if (hasFlagOperation(rewritten))
            fail(text, "an OP_SET_FLAGS is left");

        const uint64 wordMask = maskOfBits(bits);
        uint runs = 0;
        // The operands: a at each edge, the count at each edge (its value
        // reduced to 'bits' bits). The result is the interpreter's (the
        // shifted value), or random (the recipe must hold for any r)
        static const uint64 kCounts[] = { 0, 1, 2, 3, 7, 8, 9, 15, 16, 17, 31,
                                          32, 33, 63 };
        const uint64 aEdges[] = { 0, 1, 2, wordMask >> 1, 1ull << (bits - 1),
                                  wordMask, (1ull << (bits / 2)) - 1, 0x55 };
        const uint64 countsCount = sizeof(kCounts) / sizeof(kCounts[0]);
        const bool exhaustive = (bits == 8);
        const uint kRandomTuples = 4000 - 8 * 14;
        if (exhaustive)
        {
            // Every a, and every count (0..40 and 255)
            for (uint64 a = 0; a < 256; a++)
            {
                for (uint64 b = 0; b <= 255; b++)
                {
                    if ((b > 40) && (b != 255))
                        continue;
                    uint64 r = 0;
                    if (!resultOf(architecture, recipe.m_operation, bits, a,
                                  b, r))
                    {
                        fail(text, "the interpreter has no result");
                        return runs;
                    }
                    for (uint k = 0; k < 3; k++)
                    {
                        uint64 value = (k == 0) ? r : (random.next() & wordMask);
                        if (!compareRun(text, architecture, original, rewritten,
                                        a, b, value,
                                        (uint)(random.next() & 0x7f)))
                            return runs;
                        runs++;
                    }
                }
            }
            return runs;
        }
        // The edges of a against the edges of the count, then random tuples
        for (uint i = 0; i < 8; i++)
        {
            for (uint64 j = 0; j < countsCount; j++)
            {
                const uint64 a = aEdges[i] & wordMask;
                const uint64 b = kCounts[j] & wordMask;
                uint64 r = 0;
                if (!resultOf(architecture, recipe.m_operation, bits, a, b, r))
                {
                    fail(text, "the interpreter has no result");
                    return runs;
                }
                if (!compareRun(text, architecture, original, rewritten, a, b,
                                r, (uint)(random.next() & 0x7f)) ||
                    !compareRun(text, architecture, original, rewritten, a, b,
                                random.next() & wordMask,
                                (uint)(random.next() & 0x7f)))
                    return runs;
                runs += 2;
            }
        }
        // 4000 tuples per width in all: 8 edges x 14 counts (2 runs each)
        // and the rest at random
        for (uint n = 0; n < kRandomTuples; n++)
        {
            const uint64 a = random.next() & wordMask;
            const uint64 b = random.next() & wordMask;
            uint64 r = 0;
            if (!resultOf(architecture, recipe.m_operation, bits, a, b, r))
            {
                fail(text, "the interpreter has no result");
                return runs;
            }
            if (!compareRun(text, architecture, original, rewritten, a, b, r,
                            (uint)(random.next() & 0x7f)))
                return runs;
            runs++;
        }
        return runs;
    }

    // Part 1: every recipe of the shift and rotate group, at every width,
    // with the mask of the lifter (and the rotates with FC|FO)
    void testRecipes()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x1234567890abcdefull);
        uint runs = 0;
        for (uint r = 0; r < sizeof(gRecipes) / sizeof(gRecipes[0]); r++)
        {
            for (uint w = 0; w < sizeof(kWidths) / sizeof(kWidths[0]); w++)
            {
                runs += testRecipe(architecture, gRecipes[r], kWidths[w],
                                   kShiftMask, random);
                if (gRecipes[r].m_rotate)
                    runs += testRecipe(architecture, gRecipes[r], kWidths[w],
                                       gRecipes[r].m_mask, random);
            }
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "flags recipes part 1: %u runs, %u mismatches",
                 (unsigned)runs, (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 1, the multiplies: a and b are the low and the high halves of a
    // product of two factors (the interpreter's OP_MULTIPLY and the high half
    // operation), or any pair. Return the number of runs
    uint testMultiply(const ArchitectureDescriptionPtr& architecture,
                      const FlagsMultiplyCase& multiply, uint bits,
                      uint32 mask, FlagsRandom& random)
    {
        const char* text = "flags multiply";
        SemanticBlock original(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        buildBlock(original, bits, multiply.m_recipe, mask, false);
        SemanticBlock rewritten(original);
        SemanticLegalizer legalizer(architecture, architecture);
        legalizer.expandFlags(rewritten, false);
        if (hasFlagOperation(rewritten))
            fail(text, "an OP_SET_FLAGS is left");

        const uint64 wordMask = maskOfBits(bits);
        const uint64 edges[] = { 0, 1, 2, wordMask, wordMask >> 1,
                                 1ull << (bits - 1), (1ull << (bits / 2)) - 1,
                                 0x10, 0x0f, 0x11, 0x40 };
        const uint64 edgesCount = sizeof(edges) / sizeof(edges[0]);
        uint runs = 0;
        // The products of the factors: every pair at 8 bits, the edges and
        // random factors at the other widths
        const uint64 factors = (bits == 8) ? 256 : 0;
        const uint products = (bits == 8) ? 256 * 256 : 4000;
        for (uint n = 0; n < products; n++)
        {
            uint64 f1;
            uint64 f2;
            if (factors != 0)
            {
                f1 = n / 256;
                f2 = n % 256;
            } else if (n < edgesCount * edgesCount)
            {
                f1 = edges[n / edgesCount] & wordMask;
                f2 = edges[n % edgesCount] & wordMask;
            } else
            {
                f1 = random.next() & wordMask;
                f2 = random.next() & wordMask;
            }
            uint64 low = 0;
            uint64 high = 0;
            if (!resultOf(architecture, SemanticOperation::OP_MULTIPLY, bits,
                          f1, f2, low) ||
                !resultOf(architecture, multiply.m_highOperation, bits, f1, f2,
                          high))
            {
                fail(text, "the interpreter has no result");
                return runs;
            }
            if (!compareRun(text, architecture, original, rewritten, low, high,
                            0, (uint)(random.next() & 0x7f)))
                return runs;
            runs++;
        }
        // Arbitrary pairs, which no product gives (the flags must still hold)
        for (uint n = 0; n < 2000; n++)
        {
            if (!compareRun(text, architecture, original, rewritten,
                            random.next() & wordMask,
                            random.next() & wordMask, 0,
                            (uint)(random.next() & 0x7f)))
                return runs;
            runs++;
        }
        return runs;
    }

    // Part 1: the multiplies at 8, 16 and 32 bits, with the mask of the
    // lifter and the whole arithmetic mask
    void testMultiplies()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x0fedcba987654321ull);
        const uint widths[] = { 8, 16, 32 };
        uint runs = 0;
        for (uint m = 0; m < sizeof(gMultiplies) / sizeof(gMultiplies[0]); m++)
        {
            for (uint w = 0; w < sizeof(widths) / sizeof(widths[0]); w++)
            {
                runs += testMultiply(architecture, gMultiplies[m], widths[w],
                                     kMultiplyMask, random);
                runs += testMultiply(architecture, gMultiplies[m], widths[w],
                                     kShiftMask, random);
            }
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "flags multiplies part 1: %u runs, %u mismatches",
                 (unsigned)runs, (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 1, the hand-checked rows: the expansion alone, run from the flags
    // clear, must write exactly the flags of the row
    void testHandRows()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        for (uint i = 0; i < sizeof(gHandRows) / sizeof(gHandRows[0]); i++)
        {
            const FlagsHandRow& row = gHandRows[i];
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            const bool isMultiply =
                (row.m_recipe == SemanticOperation::FLAGS_MULTIPLY_UNSIGNED) ||
                (row.m_recipe == SemanticOperation::FLAGS_MULTIPLY_SIGNED);
            buildBlock(block, row.m_bits, row.m_recipe,
                       isMultiply ? kMultiplyMask : kShiftMask, !isMultiply);
            SemanticLegalizer legalizer(architecture, architecture);
            legalizer.expandFlags(block, false);

            FlagsNoMemory memory;
            SemanticInterpreter interpreter(architecture, memory);
            interpreter.setRegister(kRegisterA, SemanticValue(row.m_a));
            interpreter.setRegister(kRegisterB, SemanticValue(row.m_count));
            interpreter.setRegister(kRegisterR, SemanticValue(row.m_r));
            interpreter.run(block);
            const uint32 flags = flagsOf(architecture, interpreter);
            if (flags != row.m_flags)
                fail("hand row", "the flags of the row differ");
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Return true if the block has an OP_SET_FLAGS or an OP_TEST_FLAGS
    static bool hasFlagOperation(const SemanticBlock& block)
    {
        const cList<SemanticInstruction>& instructions = block.getInstructions();
        for (cList<SemanticInstruction>::iterator i = instructions.begin();
             i != instructions.end(); i++)
        {
            const SemanticOperation::Operation operation = (*i).getOperation();
            if ((operation == SemanticOperation::OP_SET_FLAGS) ||
                (operation == SemanticOperation::OP_TEST_FLAGS))
                return true;
        }
        return false;
    }

    // Run the lifted block and its rewrite from the same state, and compare
    // the exits, the registers, the trap and the memory window. Return false
    // on a mismatch
    bool compareLifted(const char* text,
                       const ArchitectureDescriptionPtr& architecture,
                       SemanticBlock& lifted, SemanticBlock& rewritten,
                       const FlagsLiftedState& state,
                       const FlagsFloatState* floats = NULL)
    {
        FlagsWindowMemory memory;
        FlagsWindowMemory copyMemory;
        SemanticInterpreter interpreter(architecture, memory);
        SemanticInterpreter copyInterpreter(architecture, copyMemory);
        applyLiftedState(interpreter, architecture, state);
        applyLiftedState(copyInterpreter, architecture, state);
        if (floats != NULL)
        {
            applyFloatState(interpreter, *floats);
            applyFloatState(copyInterpreter, *floats);
        }
        const SemanticInterpreter::ExitReason reason = interpreter.run(lifted);
        const SemanticInterpreter::ExitReason copyReason =
                                                copyInterpreter.run(rewritten);
        if ((reason != copyReason) ||
            (interpreter.getNextAddress() != copyInterpreter.getNextAddress()) ||
            (interpreter.getTrapKind() != copyInterpreter.getTrapKind()) ||
            (interpreter.getTrapNumber() != copyInterpreter.getTrapNumber()))
        {
            fail(text, "the exit of the expansion differs");
            return false;
        }
        const uint registers = architecture->getRegistersCount();
        for (uint id = 0; id < registers; id++)
        {
            if (interpreter.getRegister(id) != copyInterpreter.getRegister(id))
            {
                char message[128];
                snprintf(message, sizeof(message), "register %s differs",
                         architecture->getRegister(id).m_name);
                fail(text, message);
                return false;
            }
        }
        if (memcmp(memory.getBytes(), copyMemory.getBytes(), kWindowSize) != 0)
        {
            fail(text, "the memory differs");
            return false;
        }
        return true;
    }

    // Part 2: the lifted rows. Each row is lifted, its sub-registers are
    // expanded, and the flags are expanded with fuse = false and with fuse =
    // true; both blocks run like the lifted one from 8 generated states
    void testLiftedRows()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x2222333344445555ull);
        uint rows = 0;
        uint runs = 0;
        for (uint i = 0; i < sizeof(gLiftedRows) / sizeof(gLiftedRows[0]); i++)
        {
            const FlagsLiftedRow& row = gLiftedRows[i];
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftRow(row, lifted))
            {
                fail(row.m_text, "the row does not decode or lift");
                continue;
            }
            SemanticLegalizer legalizer(architecture, architecture);
            SemanticBlock sub(lifted);
            legalizer.expandSubRegisters(sub);
            SemanticBlock alone(sub);
            legalizer.expandFlags(alone, false);
            SemanticBlock fused(sub);
            legalizer.expandFlags(fused, true);
            if (hasFlagOperation(alone) || hasFlagOperation(fused))
                fail(row.m_text, "an OP_SET_FLAGS or OP_TEST_FLAGS is left");
            for (uint state = 0; state < 8; state++)
            {
                const FlagsLiftedState start = generateState(random);
                if (!compareLifted(row.m_text, architecture, lifted, alone,
                                   start) ||
                    !compareLifted(row.m_text, architecture, lifted, fused,
                                   start))
                    break;
                runs += 2;
            }
            rows++;
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "flags lifted rows: %u rows, %u runs, %u mismatches",
                 (unsigned)rows, (unsigned)runs,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(rows == sizeof(gLiftedRows) / sizeof(gLiftedRows[0]));
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 2, the hand-checked lifted rows: the flags-alone expansion, from
    // the row's setup, must give the row's registers and flags
    void testHandRowsLifted()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        for (uint i = 0; i < sizeof(gHandRowsLifted) / sizeof(gHandRowsLifted[0]); i++)
        {
            const FlagsHandRowLifted& row = gHandRowsLifted[i];
            FlagsLiftedRow lifting = { row.m_hex, NULL, row.m_text };
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftRow(lifting, lifted))
            {
                fail(row.m_text, "the row does not decode or lift");
                continue;
            }
            SemanticLegalizer legalizer(architecture, architecture);
            SemanticBlock sub(lifted);
            legalizer.expandSubRegisters(sub);
            legalizer.expandFlags(sub, false);

            FlagsLiftedState start;
            for (uint r = 0; r < 8; r++)
                start.m_registers[r] = 0;
            start.m_registers[0] = row.m_eax;
            start.m_registers[1] = row.m_ecx;
            start.m_registers[2] = row.m_edx;
            start.m_registers[3] = row.m_ebx;
            start.m_registers[4] = 0x100000;
            start.m_registers[6] = 0x200000;
            start.m_registers[7] = 0x200000;
            start.m_eflags = row.m_eflags;
            FlagsWindowMemory memory;
            SemanticInterpreter interpreter(architecture, memory);
            applyLiftedState(interpreter, architecture, start);
            interpreter.run(sub);
            if (interpreter.getRegister(IA32_REG_EAX).getBits(0, 32) !=
                row.m_expectEax)
                fail(row.m_text, "eax differs from the row");
            if (interpreter.getRegister(IA32_REG_EDX).getBits(0, 32) !=
                row.m_expectEdx)
                fail(row.m_text, "edx differs from the row");
            const uint32 flags = eflagsOf(architecture, interpreter) &
                                 row.m_flagMask;
            if (flags != (row.m_flagValue & row.m_flagMask))
                fail(row.m_text, "the flags differ from the row");
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 3: the conditional form. OP_SET_FLAGS(FLAGS_SHIFT_LEFT) under the
    // condition ZF = 1, with CF and SF as the false flags: when ZF is set, the
    // recipe's flags are written; when it is clear, only CF and SF are set.
    // Both initial values of ZF, for 50 (a, b) pairs
    void testConditionalRecipe()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x7777000011112222ull);
        const SemanticType type = SemanticType::integer(8);
        const uint zeroBit = 3;  // kFlags[3] is ZF
        uint cases = 0;
        for (uint pair = 0; pair < 50; pair++)
        {
            const uint64 a = random.next() & 0xff;
            const uint64 b = random.next() & 0xff;
            uint64 r = 0;
            if (!resultOf(architecture, SemanticOperation::OP_SHIFT_LEFT, 8, a,
                          b, r))
            {
                fail("conditional", "the interpreter has no result");
                continue;
            }
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            SemanticInstruction set(SemanticOperation::OP_SET_FLAGS, type,
                    SemanticOperand(),
                    SemanticOperand::registerOperand(kRegisterA, type),
                    SemanticOperand::registerOperand(kRegisterB, type),
                    SemanticOperand::registerOperand(kRegisterR, type));
            set.setFlags(SemanticOperation::FLAGS_SHIFT_LEFT, kShiftMask);
            set.setCondition(SemanticOperation::COND_EQUAL);
            set.setFalseFlags(SemanticFlags::FLAG_CARRY |
                              SemanticFlags::FLAG_SIGN);
            block.append(set);
            SemanticBlock rewritten(block);
            SemanticLegalizer legalizer(architecture, architecture);
            legalizer.expandFlags(rewritten, false);
            if (hasFlagOperation(rewritten))
                fail("conditional", "an OP_SET_FLAGS is left");

            for (uint zero = 0; zero < 2; zero++)
            {
                const uint flagBits = (uint)(random.next() & 0x77) |
                                      (zero << zeroBit);
                if (!compareRun("conditional", architecture, block, rewritten,
                                a, b, r, flagBits))
                    break;
                // The flags of the rewritten block, from this start
                FlagsNoMemory memory;
                SemanticInterpreter interpreter(architecture, memory);
                interpreter.setRegister(kRegisterA, SemanticValue(a));
                interpreter.setRegister(kRegisterB, SemanticValue(b));
                interpreter.setRegister(kRegisterR, SemanticValue(r));
                for (uint i = 0; i < 7; i++)
                {
                    uint registerId;
                    if (architecture->getFlagRegister(kFlags[i], registerId))
                        interpreter.setRegister(registerId, SemanticValue(
                                                  (flagBits >> i) & 1));
                }
                interpreter.run(rewritten);
                const uint32 flags = flagsOf(architecture, interpreter);
                if (zero == 0)
                {
                    // ZF clear: only the false flags, CF and SF, are set
                    if (flags != (SemanticFlags::FLAG_CARRY |
                                  SemanticFlags::FLAG_SIGN))
                        fail("conditional", "the false flags differ");
                }
                cases++;
            }
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "flags conditional: %u cases, %u mismatches", (unsigned)cases,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 6: the float compare rows, from float states. Both expansions
    // (fuse off and on) run like the lifted block; every register must agree
    void testFloatRows()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x6666777788889999ull);
        uint rows = 0;
        uint runs = 0;
        for (uint i = 0; i < sizeof(gFloatRows) / sizeof(gFloatRows[0]); i++)
        {
            const FlagsLiftedRow& row = gFloatRows[i];
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftRow(row, lifted))
            {
                fail(row.m_text, "the row does not decode or lift");
                continue;
            }
            SemanticLegalizer legalizer(architecture, architecture);
            SemanticBlock sub(lifted);
            legalizer.expandSubRegisters(sub);
            SemanticBlock alone(sub);
            legalizer.expandFlags(alone, false);
            SemanticBlock fused(sub);
            legalizer.expandFlags(fused, true);
            if (hasFlagOperation(alone) || hasFlagOperation(fused))
                fail(row.m_text, "an OP_SET_FLAGS or OP_TEST_FLAGS is left");
            for (uint state = 0; state < 8; state++)
            {
                const FlagsLiftedState start = generateState(random);
                const FlagsFloatState floats = generateFloatState(random);
                if (!compareLifted(row.m_text, architecture, lifted, alone,
                                   start, &floats) ||
                    !compareLifted(row.m_text, architecture, lifted, fused,
                                   start, &floats))
                    break;
                runs += 2;
            }
            rows++;
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "float compare rows: %u rows, %u runs, %u mismatches",
                 (unsigned)rows, (unsigned)runs,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(rows == sizeof(gFloatRows) / sizeof(gFloatRows[0]));
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 6, the hand-checked float rows. Run the expansion alone from the
    // row's float state: the flags (ZF PF CF OF SF AF), IE in mxcsr (bit 0)
    // and IE in fpu_status (bit 0) must be the SDM's
    void testFloatHandRows()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsFloatState base;
        memset(&base, 0, sizeof(base));
        base.m_control = 0x037F;
        base.m_mxcsr = 0x1F80;
        base.m_tag = 0xFF;
        // ST(0) = 1.0, ST(1) = 2.0 in physical 0 and 1, the rest 0
        for (uint i = 0; i < 8; i++)
            base.m_signExponent[i] = 0x3FFF;
        base.m_signExponent[1] = 0x4000;
        for (uint i = 0; i < 8; i++)
            base.m_significand[i] = 0x8000000000000000ULL;
        base.m_xmm[0] = 0x3FF0000000000000ULL;   // xmm0 = 1.0 (double)
        base.m_xmm[1] = 0x4000000000000000ULL;   // xmm1 = 2.0 (double)
        const uint64 qnan = 0x7FF8000000000000ULL;
        const uint64 snan = 0x7FF4000000000001ULL;
        const uint32 ZF = 0x40, PF = 0x4, CF = 0x1, IE = 0x1;
        struct Hand {
            const char* m_hex;
            const char* m_text;
            uint64 m_xmm1;
            uint32 m_flags;
            uint32 m_flagMask;
            uint32 m_mxcsrIE;
            uint32 m_statusIE;
        } hands[] = {
            // comisd: any NaN is invalid (IE in mxcsr); the unordered flags
            { "660f2fc1", "comisd xmm0,xmm1", qnan, ZF | PF | CF, 0x8d5, 1, 0 },
            { "660f2fc1", "comisd xmm0,xmm1 (less)", 0x4008000000000000ULL, CF, 0x8d5, 0, 0 },
            // ucomisd: only an sNaN raises IE
            { "660f2ec1", "ucomisd xmm0,xmm1 (qNaN)", qnan, ZF | PF | CF, 0x8d5, 0, 0 },
            { "660f2ec1", "ucomisd xmm0,xmm1 (sNaN)", snan, ZF | PF | CF, 0x8d5, 1, 0 },
            // comiss: the low 32 bits are the single operands
            { "0f2fc1", "comiss xmm0,xmm1 (0.0 < 2.0)", 0x40000000ULL, CF, 0x8d5, 0, 0 },
            // fcomi st1 is signaling, fucomi st1 quiet
            { "dbf1", "fcomi st1 (qNaN)", qnan, ZF | PF | CF, 0x8d5, 0, 1 },
            { "dbe9", "fucomi st1 (qNaN)", qnan, ZF | PF | CF, 0x8d5, 0, 0 },
            { "dbe9", "fucomi st1 (sNaN)", snan, ZF | PF | CF, 0x8d5, 0, 1 },
            { "dbf1", "fcomi st1 (1.0 < 2.0)", 0, CF, 0x8d5, 0, 0 },
        };
        for (uint h = 0; h < sizeof(hands) / sizeof(hands[0]); h++)
        {
            const Hand& hand = hands[h];
            FlagsLiftedRow lifting = { hand.m_hex, NULL, hand.m_text };
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftRow(lifting, lifted))
            {
                fail(hand.m_text, "the row does not decode or lift");
                continue;
            }
            SemanticLegalizer legalizer(architecture, architecture);
            legalizer.expandSubRegisters(lifted);
            legalizer.expandFlags(lifted, false);
            FlagsFloatState state = base;
            state.m_xmm[1] = hand.m_xmm1;
            if ((hand.m_hex[0] == 'd') && ((hand.m_xmm1 == qnan) ||
                                           (hand.m_xmm1 == snan)))
            {
                // The x87 row with a NaN: it is ST(1) (physical 1)
                state.m_significand[1] = (hand.m_xmm1 == qnan) ?
                    0xC000000000000000ULL : 0xA000000000000001ULL;
                state.m_signExponent[1] = 0x7FFF;
            }
            FlagsLiftedState general;
            memset(&general, 0, sizeof(general));
            general.m_registers[4] = 0x100000;
            general.m_registers[6] = 0x200000;
            general.m_registers[7] = 0x200000;
            FlagsWindowMemory memory;
            SemanticInterpreter interpreter(architecture, memory);
            applyLiftedState(interpreter, architecture, general);
            applyFloatState(interpreter, state);
            interpreter.run(lifted);
            const uint32 flags = eflagsOf(architecture, interpreter) &
                                 hand.m_flagMask;
            if (flags != (hand.m_flags & hand.m_flagMask))
                fail(hand.m_text, "the flags differ from the SDM");
            const uint32 mxcsr = (uint32)interpreter.getRegister(
                                    IA32_REG_MXCSR).getWord(0);
            if ((mxcsr & IE) != (hand.m_mxcsrIE ? IE : 0))
                fail(hand.m_text, "mxcsr IE differs from the SDM");
            const uint32 status = (uint32)interpreter.getRegister(
                                    IA32_REG_FPU_STATUS).getWord(0);
            if ((status & IE) != (hand.m_statusIE ? IE : 0))
                fail(hand.m_text, "fpu_status IE differs from the SDM");
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // Part 4, the refusals: FLAGS_PREDICATE_TEST and FLAGS_NONE throw. The
    // block is unchanged
    void testRefusals()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        static const SemanticOperation::FlagRecipe refused[] = {
            SemanticOperation::FLAGS_PREDICATE_TEST,
            SemanticOperation::FLAGS_NONE,
        };
        for (uint i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            buildBlock(block, 8, refused[i], kShiftMask);
            SemanticBlock before(block);
            SemanticLegalizer legalizer(architecture, architecture);
            bool isRefused = false;
            try
            {
                legalizer.expandFlags(block, false);
            } catch (cException&)
            {
                isRefused = true;
            }
            TESTS_ASSERT(isRefused);
            const cList<SemanticInstruction>& after = block.getInstructions();
            TESTS_ASSERT(after.length() == 1);
            TESTS_ASSERT((*after.begin()).getOperation() ==
                         SemanticOperation::OP_SET_FLAGS);
            TESTS_ASSERT(block.getTemporariesCount() ==
                         before.getTemporariesCount());
        }

        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // The flags (SemanticFlags::Flag bits) a condition of OP_TEST_FLAGS reads (the SDM rows
    // of SemanticOperation.h, COND_* over the flags of IA-32)
    static uint32 flagsOfCondition(SemanticOperation::Condition condition)
    {
        switch (condition)
        {
        case SemanticOperation::COND_EQUAL:
        case SemanticOperation::COND_NOT_EQUAL:
            return SemanticFlags::FLAG_ZERO;
        case SemanticOperation::COND_UNSIGNED_LESS:
        case SemanticOperation::COND_UNSIGNED_GREATER_EQUAL:
        case SemanticOperation::COND_CARRY:
        case SemanticOperation::COND_NOT_CARRY:
            return SemanticFlags::FLAG_CARRY;
        case SemanticOperation::COND_UNSIGNED_LESS_EQUAL:
        case SemanticOperation::COND_UNSIGNED_GREATER:
            return SemanticFlags::FLAG_CARRY | SemanticFlags::FLAG_ZERO;
        case SemanticOperation::COND_SIGNED_LESS:
        case SemanticOperation::COND_SIGNED_GREATER_EQUAL:
            return SemanticFlags::FLAG_SIGN | SemanticFlags::FLAG_OVERFLOW;
        case SemanticOperation::COND_SIGNED_LESS_EQUAL:
        case SemanticOperation::COND_SIGNED_GREATER:
            return SemanticFlags::FLAG_ZERO | SemanticFlags::FLAG_SIGN | SemanticFlags::FLAG_OVERFLOW;
        case SemanticOperation::COND_NEGATIVE:
        case SemanticOperation::COND_NOT_NEGATIVE:
            return SemanticFlags::FLAG_SIGN;
        case SemanticOperation::COND_OVERFLOW:
        case SemanticOperation::COND_NOT_OVERFLOW:
            return SemanticFlags::FLAG_OVERFLOW;
        case SemanticOperation::COND_PARITY_EVEN:
        case SemanticOperation::COND_PARITY_ODD:
            return SemanticFlags::FLAG_PARITY;
        case SemanticOperation::COND_ALWAYS:
        case SemanticOperation::COND_NEVER:
        case SemanticOperation::COND_NONE:
            return 0;
        default:
            return 0x7F;
        }
    }

    // The flag bit of an IA-32 flag register, or 0
    static uint32 flagBitOf(const ArchitectureDescriptionPtr& architecture, uint id)
    {
        for (uint i = 0; i < 7; i++)
        {
            uint registerId;
            if (architecture->getFlagRegister(kFlags[i], registerId) && registerId == id)
                return kFlags[i];
        }
        return 0;
    }

    // The flags that the block reads: its registers and the conditions of its OP_TEST_FLAGS
    static uint32 flagsReadBy(const ArchitectureDescriptionPtr& architecture,
                              const SemanticBlock& block)
    {
        uint32 read = 0;
        const cList<SemanticInstruction>& ops = block.getInstructions();
        for (auto it = ops.begin(); it != ops.end(); ++it)
        {
            const SemanticInstruction& op = *it;
            if (op.getOperation() == SemanticOperation::OP_TEST_FLAGS)
                read |= flagsOfCondition(op.getCondition());
            for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
                if (op.getSource(s).getKind() == SemanticOperand::KIND_REGISTER)
                    read |= flagBitOf(architecture, op.getSource(s).getIndex());
        }
        return read;
    }

    // The number of OP_MOVE writes of the flag registers in the block
    static uint countFlagWrites(const ArchitectureDescriptionPtr& architecture,
                                const SemanticBlock& block)
    {
        uint count = 0;
        const cList<SemanticInstruction>& ops = block.getInstructions();
        for (auto it = ops.begin(); it != ops.end(); ++it)
        {
            const SemanticInstruction& op = *it;
            if (op.getOperation() == SemanticOperation::OP_MOVE &&
                op.getDestination().getKind() == SemanticOperand::KIND_REGISTER &&
                flagBitOf(architecture, op.getDestination().getIndex()) != 0)
                count++;
        }
        return count;
    }

    // Run the lifted block and the rewrite from the same state. The exits, the memory window
    // and every register must be equal, except the flags that are neither in 'relevant' nor
    // dead. Return false on a mismatch
    bool compareLive(const char* text, const ArchitectureDescriptionPtr& architecture,
                     SemanticBlock& lifted, SemanticBlock& rewritten,
                     const FlagsLiftedState& state, uint32 relevant)
    {
        FlagsWindowMemory memory;
        FlagsWindowMemory copyMemory;
        SemanticInterpreter interpreter(architecture, memory);
        SemanticInterpreter copyInterpreter(architecture, copyMemory);
        applyLiftedState(interpreter, architecture, state);
        applyLiftedState(copyInterpreter, architecture, state);
        const SemanticInterpreter::ExitReason reason = interpreter.run(lifted);
        const SemanticInterpreter::ExitReason copyReason = copyInterpreter.run(rewritten);
        if ((reason != copyReason) ||
            (interpreter.getNextAddress() != copyInterpreter.getNextAddress()) ||
            (interpreter.getTrapKind() != copyInterpreter.getTrapKind()))
        {
            fail(text, "the exit of the rewrite differs");
            return false;
        }
        const uint registers = architecture->getRegistersCount();
        for (uint id = 0; id < registers; id++)
        {
            const uint32 flag = flagBitOf(architecture, id);
            if ((flag != 0) && ((relevant & flag) == 0))
                continue;
            if (interpreter.getRegister(id) != copyInterpreter.getRegister(id))
            {
                char message[128];
                snprintf(message, sizeof(message), "register %s differs",
                         architecture->getRegister(id).m_name);
                fail(text, message);
                return false;
            }
        }
        if (memcmp(memory.getBytes(), copyMemory.getBytes(), kWindowSize) != 0)
        {
            fail(text, "the memory differs");
            return false;
        }
        return true;
    }

    // Part 5: the live-out flags and the imprecise flags at a fault
    void testLiveOutFlags()
    {
        const uint failuresBefore = m_failures;
        ArchitectureDescriptionPtr architecture(
                new IA32Architecture(OpcodeSubsystems::DISASSEMBLER_INTEL_32));
        FlagsRandom random(0x5151515151515151ull);
        struct LiveCase {
            FlagsLiftedRow row;
            uint32 liveOut;
            bool precise;
            uint expected;
        };
        static const LiveCase cases[] = {
            { { "01d8", "7410", "add eax,ebx; jz" }, SemanticFlags::FLAG_ZERO, false, 1 },
            { { "01d8", "7410", "add eax,ebx; jz" }, SemanticLegalizer::ALL_FLAGS, true, 6 },
            { { "0306", "7410", "add eax,[esi]; jz" }, 0, true, 1 },
            { { "0106", "7410", "add [esi],eax; jz" }, 0, true, 6 },
            { { "0106", "7410", "add [esi],eax; jz" }, 0, false, 1 },
        };
        for (uint i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            const LiveCase& test = cases[i];
            SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            if (!liftRow(test.row, lifted))
            {
                fail(test.row.m_text, "the row does not decode or lift");
                continue;
            }
            SemanticLegalizer legalizer(architecture, architecture);
            legalizer.setPreciseFlagsAtFaults(test.precise);
            SemanticBlock sub(lifted);
            legalizer.expandSubRegisters(sub);
            SemanticBlock rewritten(sub);
            legalizer.expandFlags(rewritten, false, test.liveOut);
            if (countFlagWrites(architecture, rewritten) != test.expected)
                fail(test.row.m_text, "the number of the flag writes is not the expected one");
            if (hasFlagOperation(rewritten))
                fail(test.row.m_text, "an OP_SET_FLAGS or OP_TEST_FLAGS is left");

            // The flags that matter: the live out ones and the ones the block reads
            const uint32 relevant = test.liveOut | flagsReadBy(architecture, lifted);
            for (uint state = 0; state < 8; state++)
            {
                const FlagsLiftedState start = generateState(random);
                if (!compareLive(test.row.m_text, architecture, lifted, rewritten, start,
                                 relevant))
                    break;
            }
        }
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        testLiveOutFlags();
        testRecipes();
        testMultiplies();
        testHandRows();
        testLiftedRows();
        testHandRowsLifted();
        testConditionalRecipe();
        testFloatRows();
        testFloatHandRows();
        testRefusals();
        TESTS_ASSERT(m_failures == failuresBefore);
        cout << "SemanticLegalizer IA-32 flags tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    uint m_failures;
};

// Instance test object
TestObjectTestSemanticLegalizerIA32Flags g_globalTestSemanticLegalizerIA32Flags;
