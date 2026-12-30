/*
 * TestSemanticLoweringX87.cpp
 *
 * The x87 lowering of the IA-32 guest, run natively, against the
 * interpreter. Each row is one IA-32 instruction: it is lifted, legalized for
 * the AMD64 target (SemanticLegalizer::legalize) and lowered, and the code runs
 * on the host from the same state that the lifted block runs from in the
 * SemanticInterpreter. Each row is also run as one guest instruction
 * (runGuestInstruction): the state and the exit must be those of run().
 * The compared state:
 *
 *   - the eight general registers (the low 32 bits) and the flags;
 *   - fpr0..7 bytes 0-9 of the valid registers only (the tag bit set; an empty
 *     register may hold anything);
 *   - TOP, C0..C3, the exception flags and SF (fpu_status bits 0-6, 8-10, 11-14
 *     without ES and B), fpu_control and the abridged tag;
 *   - the low 32 bits of mxcsr and the low qword of xmm0..7;
 *   - the 64 KiB of the guest memory (guest address = offset in the buffer);
 *   - the next address. An EXIT_HELPER of the interpreter (the transcendental
 *     functions, which the runtime does) is checked by its exit and its
 *     next address only.
 *
 * The rows:
 *   Section 1: the 80-bit movements, the register file, TOP.
 *   Section 3: the f80 arithmetic, the conversions, the compares, the
 *                      classify and the scale.
 *   Section 5: the corpora, read at run time from the directory of this
 *                      file: tests/semantics/corpus/x87_edge.asm (a line with an
 *                      @x87: annotation runs from that state, with 4 sets of
 *                      random integer registers) and tests/ia32/corpus/x87.asm
 *                      (12 generated states). A line which doesn't assemble with
 *                      dismount's assembler is not a row. The annotation is the
 *                      one of tests/semantics/x87states.py; parseAnnotation()
 *                      lists the tokens it reads, and any other token refuses
 *                      the row.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#if defined(__linux__) && defined(__x86_64__)
#include <sys/mman.h>
#define X87_TEST_NATIVE 1
#endif
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/OpcodeSubsystems.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/AssemblingFactory.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticOperation.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/ArchitectureDescription.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/semantics/SemanticLowering.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLifter.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/AMD64Lowering.h"

using namespace ia32dis;

#ifdef X87_TEST_NATIVE

namespace {

// The guest memory: 64 KiB at guest address 0 (the corpus uses absolute
// addresses such as [0x2000]); the lowered code reaches it through the bias in
// r14 (host address = guest address + r14)
const uint32 MEMORY_SIZE = 0x10000;
const uint64 ROW_ADDRESS = 0x401000;
// The state of the native code: the general registers at 0x1000 + 8 * id,
// fpr0..7 at 0x2000 + 16 * i, xmm0..7 at 0x3000 + 16 * i, the temporaries at
// 0x4000 + 16 * n
const uint32 STATE_SIZE = 0x8000;

// The guest state layout of the test (see AMD64Lowering.h)
class X87RegisterMap : public SemanticRegisterMap {
public:
    virtual bool getTargetRegister(uint, uint&) const { return false; }
    virtual uint getStateOffset(uint guestRegister) const
    {
        if ((guestRegister >= IA32_REG_FPR0) && (guestRegister <= IA32_REG_FPR7))
            return 0x2000 + (guestRegister - IA32_REG_FPR0) * 16;
        if ((guestRegister >= IA32_REG_XMM0) && (guestRegister <= IA32_REG_XMM7))
            return 0x3000 + (guestRegister - IA32_REG_XMM0) * 16;
        return 0x1000 + guestRegister * 8;
    }
    virtual uint getStateRegister() const { return ia32dis::AMD64_REG_R15; }
    virtual uint getTemporaryOffset(uint temporary) const
    {
        return 0x4000 + temporary * 16;
    }
    virtual uint getMemoryBaseRegister() const { return ia32dis::AMD64_REG_R14; }
    virtual uint getProgramCounterOffset() const { return 0x100; }
    virtual uint getExitReasonOffset() const { return 0x110; }
};

// The memory of the interpreter and of the native code (the same contents)
class X87Memory : public SemanticMemory {
public:
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        if (address + size > MEMORY_SIZE)
            return false;
        memcpy(buffer, &m_bytes[address], size);
        return true;
    }
    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        if (address + size > MEMORY_SIZE)
            return false;
        memcpy(&m_bytes[address], buffer, size);
        return true;
    }
    uint8 m_bytes[MEMORY_SIZE];
};

typedef void (*X87NativeFunction)(uint8* state, uint8* bias);

// The pseudo random numbers (xorshift64)
uint64 nextRandom(uint64& s)
{
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

// The hash of a name (FNV-1a): the seed of the generated states of a row
uint64 hashOf(const char* text)
{
    uint64 h = 1469598103934665603ULL;
    for (const char* p = text; *p != 0; p++)
        h = (h ^ (uint8)*p) * 1099511628211ULL;
    return h;
}

// An 80 bit value: the significand and the sign and exponent word
struct X80Value {
    uint64 m_significand;
    uint32 m_signExponent;
};

// The start state of a run
struct X87State {
    uint32 m_gpr[8];       // eax..edi
    uint m_flags[7];       // CF PF AF ZF SF DF OF
    uint32 m_control;
    uint32 m_status;       // TOP and C0..C3 (no exception flags)
    uint32 m_tag;
    uint64 m_significand[8];
    uint32 m_signExponent[8];
    uint64 m_xmm[8];       // the low qwords
    uint64 m_xmmHigh[8];   // the high qwords
    uint32 m_mxcsr;
};

// The x87 control words: every exception masked, the rounding and precision
const uint32 kControls[5] = { 0x027F, 0x037F, 0x0E7F, 0x0C7F, 0x007F };

// The x87 edge values (sign and exponent, significand): zeros, one, denormal,
// max, infinities, quiet and signaling NaNs, a pseudo-denormal, an unnormal
// and a pseudo-infinity
const uint32 kEdgeSignExponents[11] = { 0x0000, 0x8000, 0x3FFF, 0xBFFF, 0x0000,
                                        0x7FFE, 0x7FFF, 0x7FFF, 0x7FFF,
                                        0x3FFF, 0x7FFF };
const uint64 kEdgeSignificands[11] = { 0, 0, 0x8000000000000000ULL,
                                       0x8000000000000000ULL, 1,
                                       0xFFFFFFFFFFFFFFFFULL,
                                       0x8000000000000000ULL,
                                       0xC000000000000000ULL,
                                       0xA000000000000001ULL,
                                       1, 0x4000000000000000ULL };

// The eflags bits of the 7 flags (CF PF AF ZF SF DF OF)
const uint32 kEflagsBits[7] = { 0x001, 0x004, 0x010, 0x040, 0x080, 0x400, 0x800 };

// A generated state of a row: the general registers and the flags at random
// (esi and edi in the guest memory), the x87 registers at the edges half the
// time, the control word, TOP and the tags at random, the xmm low qwords at
// random, mxcsr with every exception masked
X87State generateState(uint64 seed)
{
    uint64 s = seed * 0x9e3779b97f4a7c15ULL + 0x2545f4914f6cdd1dULL;
    if (s == 0)
        s = 1;
    nextRandom(s);
    X87State state;
    for (uint i = 0; i < 8; i++)
    {
        const uint64 r = nextRandom(s);
        if ((r & 1) != 0)
            state.m_gpr[i] = (uint32)(r >> 16);
        else
            state.m_gpr[i] = (uint32)((r >> 8) % 3 == 0 ? 0 : (r >> 16) & 0xFF);
    }
    state.m_gpr[4] = 0x100000;   // esp
    state.m_gpr[6] = 0x4000 + (uint32)((nextRandom(s) & 0xFFF) & ~(uint64)7);
    state.m_gpr[7] = 0x4000 + (uint32)((nextRandom(s) & 0xFFF) & ~(uint64)7);
    for (uint i = 0; i < 7; i++)
        state.m_flags[i] = (uint)((nextRandom(s) >> 20) & 1);
    state.m_flags[5] = 0;        // DF
    state.m_control = kControls[nextRandom(s) % 5];
    const uint64 status = nextRandom(s);
    state.m_status = (uint32)(((status >> 0) & 1) << 8) |
                     (uint32)(((status >> 1) & 1) << 9) |
                     (uint32)(((status >> 2) & 1) << 10) |
                     (uint32)(((status >> 3) & 1) << 14) |
                     (uint32)(((status >> 4) & 7) << 11);
    state.m_tag = (uint32)(nextRandom(s) & 0xFF);
    for (uint i = 0; i < 8; i++)
    {
        const uint64 r = nextRandom(s);
        if ((r & 3) == 0)
        {
            const uint e = (uint)((r >> 8) % 11);
            state.m_signExponent[i] = kEdgeSignExponents[e];
            state.m_significand[i] = kEdgeSignificands[e];
        } else
        {
            state.m_signExponent[i] = (uint32)(((r >> 16) & 1) << 15) |
                                      (uint32)(0x3FF0 + ((r >> 20) & 0x1F));
            state.m_significand[i] = nextRandom(s) | 0x8000000000000000ULL;
        }
    }
    for (uint i = 0; i < 8; i++)
    {
        state.m_xmm[i] = nextRandom(s);
        state.m_xmmHigh[i] = nextRandom(s);
    }
    state.m_mxcsr = 0x1F80;
    return state;
}

// Put the state into an interpreter
void applyInterpreter(SemanticInterpreter& interpreter, const X87State& state)
{
    for (uint i = 0; i < 8; i++)
        interpreter.setRegister(IA32_REG_EAX + i, SemanticValue(state.m_gpr[i]));
    for (uint i = 0; i < 7; i++)
        interpreter.setRegister(IA32_REG_CF + i, SemanticValue(state.m_flags[i]));
    interpreter.setRegister(IA32_REG_FPU_CONTROL, SemanticValue(state.m_control));
    interpreter.setRegister(IA32_REG_FPU_STATUS, SemanticValue(state.m_status));
    interpreter.setRegister(IA32_REG_FPU_TAG, SemanticValue(state.m_tag));
    interpreter.setRegister(IA32_REG_MXCSR, SemanticValue(state.m_mxcsr));
    for (uint i = 0; i < 8; i++)
    {
        SemanticValue value(state.m_significand[i]);
        value.setWord(1, state.m_signExponent[i]);
        interpreter.setRegister(IA32_REG_FPR0 + i, value);
        SemanticValue xmm(state.m_xmm[i]);
        xmm.setWord(1, state.m_xmmHigh[i]);
        interpreter.setRegister(IA32_REG_XMM0 + i, xmm);
    }
}

// Put the state into the native state block
void applyNative(uint8* memory, const X87State& state)
{
    X87RegisterMap map;
    for (uint i = 0; i < 8; i++)
        *(uint64*)(memory + map.getStateOffset(IA32_REG_EAX + i)) = state.m_gpr[i];
    for (uint i = 0; i < 7; i++)
        *(uint64*)(memory + map.getStateOffset(IA32_REG_CF + i)) = state.m_flags[i];
    *(uint64*)(memory + map.getStateOffset(IA32_REG_FPU_CONTROL)) = state.m_control;
    *(uint64*)(memory + map.getStateOffset(IA32_REG_FPU_STATUS)) = state.m_status;
    *(uint64*)(memory + map.getStateOffset(IA32_REG_FPU_TAG)) = state.m_tag;
    *(uint64*)(memory + map.getStateOffset(IA32_REG_MXCSR)) = state.m_mxcsr;
    for (uint i = 0; i < 8; i++)
    {
        uint8* slot = memory + map.getStateOffset(IA32_REG_FPR0 + i);
        *(uint64*)slot = state.m_significand[i];
        *(uint64*)(slot + 8) = state.m_signExponent[i];
        *(uint64*)(memory + map.getStateOffset(IA32_REG_XMM0 + i)) = state.m_xmm[i];
        *(uint64*)(memory + map.getStateOffset(IA32_REG_XMM0 + i) + 8) = state.m_xmmHigh[i];
    }
}

// ----------------------------------------------------------------------
// The directed states of the corpus: the @x87: annotation of x87states.py
// ----------------------------------------------------------------------

// The state of an annotation: the tokens which are set (the others are
// random, or the default of the Python parser)
struct X87Directed {
    bool m_hasFcw;
    uint32 m_fcw;
    uint32 m_fsw;
    uint32 m_top;
    uint32 m_stack;
    bool m_hasTags;
    uint32 m_tags;
    bool m_hasMxcsr;
    uint32 m_mxcsr;
    bool m_hasEflags;
    uint32 m_eflags;
    bool m_hasGpr[8];
    uint32 m_gpr[8];
    bool m_hasSt[8];
    X80Value m_st[8];
    bool m_hasR[8];
    X80Value m_r[8];
    bool m_hasXmm[8];
    uint64 m_xmm[8];
    uint64 m_xmmHigh[8];
    // The bytes of the m= and mem= tokens: the guest address and the byte
    uint m_writes;
    uint32 m_writeAddress[2048];
    uint8 m_writeByte[2048];
};

// The names of the x87 values (x87states.py, X80_NAMES): the sign and exponent
// word, the significand
struct X80Name {
    const char* m_name;
    uint32 m_signExponent;
    uint64 m_significand;
};

const X80Name kX80Names[] = {
    { "zero", 0x0000, 0x0000000000000000ULL },
    { "one", 0x3fff, 0x8000000000000000ULL },
    { "two", 0x4000, 0x8000000000000000ULL },
    { "three", 0x4000, 0xc000000000000000ULL },
    { "half", 0x3ffe, 0x8000000000000000ULL },
    { "ten", 0x4002, 0xa000000000000000ULL },
    { "inf", 0x7fff, 0x8000000000000000ULL },
    { "nan", 0x7fff, 0xc000000000000001ULL },
    { "snan", 0x7fff, 0xa000000000000000ULL },
    { "indefinite", 0xffff, 0xc000000000000000ULL },
    { "denormal", 0x0000, 0x4000000000000000ULL },
    { "pseudo-denormal", 0x0000, 0x8000000000000001ULL },
    { "unnormal", 0x3fff, 0x4000000000000000ULL },
    { "pseudo-inf", 0x7fff, 0x0000000000000000ULL },
    { "pseudo-nan", 0x7fff, 0x4000000000000000ULL },
    { "max", 0x7ffe, 0xffffffffffffffffULL },
    { "min", 0x0001, 0x8000000000000000ULL },
    { "tiny", 0x0000, 0x0000000000000001ULL },
};

// Return true if the text is a name of kX80Names, and its value
bool findX80Name(const char* text, X80Value& value)
{
    for (uint i = 0; i < sizeof(kX80Names) / sizeof(kX80Names[0]); i++)
    {
        if (strcmp(text, kX80Names[i].m_name) == 0)
        {
            value.m_signExponent = kX80Names[i].m_signExponent;
            value.m_significand = kX80Names[i].m_significand;
            return true;
        }
    }
    return false;
}

// Parse a hexadecimal number of up to 32 digits into a 128 bit value (hi, lo)
bool parseHex128(const char* text, uint64& hi, uint64& lo)
{
    hi = 0;
    lo = 0;
    if (*text == 0)
        return false;
    for (const char* p = text; *p != 0; p++)
    {
        const char c = *p;
        uint digit;
        if ((c >= '0') && (c <= '9'))
            digit = (uint)(c - '0');
        else if ((c >= 'a') && (c <= 'f'))
            digit = (uint)(c - 'a' + 10);
        else if ((c >= 'A') && (c <= 'F'))
            digit = (uint)(c - 'A' + 10);
        else
            return false;
        hi = (hi << 4) | (lo >> 60);
        lo = (lo << 4) | digit;
    }
    return true;
}

// The 80 bit register of a double (x87states.py float_to_x80: exact)
X80Value doubleToX80(double d)
{
    X80Value value;
    value.m_signExponent = 0;
    value.m_significand = 0;
    if (d != d)
    {
        findX80Name("nan", value);
        return value;
    }
    const uint32 sign = (d < 0 || (d == 0 && 1.0 / d < 0)) ? 0x8000 : 0;
    if ((d > 1.7976931348623157e308) || (d < -1.7976931348623157e308))
    {
        findX80Name("inf", value);
        value.m_signExponent |= sign;
        return value;
    }
    value.m_signExponent = sign;
    if (d == 0)
        return value;
    int exponent = 0;
    const double mantissa = frexp(fabs(d), &exponent);   // [0.5, 1)
    value.m_significand = (uint64)ldexp(mantissa, 64);
    value.m_signExponent = sign | (uint32)(exponent - 1 + 16383);
    return value;
}

// The 80 bit register of an integer (x87states.py fraction_to_x80)
X80Value integerToX80(int64 n)
{
    X80Value value;
    value.m_signExponent = 0;
    value.m_significand = 0;
    if (n == 0)
        return value;
    const uint64 magnitude = (n < 0) ? (uint64)(-(n + 1)) + 1 : (uint64)n;
    uint bit = 63;
    while (((magnitude >> bit) & 1) == 0)
        bit--;
    value.m_significand = magnitude << (63 - bit);
    value.m_signExponent = (n < 0 ? 0x8000 : 0) | (uint32)(bit + 16383);
    return value;
}

// The 80 bit register of a text (x87states.py parse_x80): a name, 'f:' a
// float, 'i:' an integer, or a hexadecimal number; a leading '-' is the sign
bool parseX80(const char* text, X80Value& value)
{
    if (text[0] == '-')
    {
        const char* rest = text + 1;
        if ((strncmp(rest, "f:", 2) == 0) || (strncmp(rest, "i:", 2) == 0) ||
            findX80Name(rest, value))
        {
            X80Value inner;
            if (!parseX80(rest, inner))
                return false;
            value = inner;
            value.m_signExponent ^= 0x8000;
            return true;
        }
        // a hexadecimal number: the 80 bit value | (1 << 79)
        uint64 hi = 0, lo = 0;
        if (!parseHex128(rest, hi, lo) || (hi >> 16) != 0)
            return false;
        value.m_significand = lo;
        value.m_signExponent = (uint32)hi | 0x8000;
        return true;
    }
    if (findX80Name(text, value))
        return true;
    if (strncmp(text, "f:", 2) == 0)
    {
        char* end = NULL;
        const double d = strtod(text + 2, &end);
        if ((end == text + 2) || (*end != 0))
            return false;
        value = doubleToX80(d);
        return true;
    }
    if (strncmp(text, "i:", 2) == 0)
    {
        char* end = NULL;
        const long long n = strtoll(text + 2, &end, 0);
        if ((end == text + 2) || (*end != 0))
            return false;
        value = integerToX80((int64)n);
        return true;
    }
    uint64 hi = 0, lo = 0;
    if (!parseHex128(text, hi, lo) || (hi >> 16) != 0)
        return false;
    value.m_significand = lo;
    value.m_signExponent = (uint32)hi;
    return true;
}

// The bit pattern of an f32 or f64 (x87states.py narrow): the names and the
// floats of the Python parser, else a hexadecimal pattern
bool parseNarrow(const char* text, uint bits, uint64& pattern)
{
    const bool isSingle = (bits == 32);
    uint64 sign = 0;
    const char* p = text;
    // A leading '-' is the sign of a name ("-1.5" is a float with its sign)
    if ((p[0] == '-') && !((p[1] >= '0') && (p[1] <= '9')))
    {
        sign = 1;
        p++;
    }
    uint64 v = 0;
    if (strcmp(p, "snan") == 0)
        v = isSingle ? 0x7fa00000ULL : 0x7ff4000000000000ULL;
    else if (strcmp(p, "denormal") == 0)
        v = 1;
    else if (strcmp(p, "max") == 0)
        v = isSingle ? 0x7f7fffffULL : 0x7fefffffffffffffULL;
    else if (strcmp(p, "min") == 0)
        v = isSingle ? 0x00800000ULL : 0x0010000000000000ULL;
    else if (strcmp(p, "nan") == 0)
        v = isSingle ? 0x7fc00000ULL : 0x7ff8000000000000ULL;
    else
    {
        static const char* const names[] = { "zero", "one", "two", "three",
                                             "half", "ten", "inf" };
        static const double values[] = { 0.0, 1.0, 2.0, 3.0, 0.5, 10.0,
                                         HUGE_VAL };
        double d = 0;
        bool isNumber = false;
        for (uint i = 0; i < 7; i++)
        {
            if (strcmp(p, names[i]) == 0)
            {
                d = values[i];
                isNumber = true;
            }
        }
        if (!isNumber)
        {
            const char* number = (strncmp(p, "f:", 2) == 0) ? p + 2 : p;
            char* end = NULL;
            d = strtod(number, &end);
            if ((end == number) || (*end != 0))
            {
                // a hexadecimal pattern
                uint64 hi = 0;
                if (!parseHex128(p, hi, v) || (hi != 0))
                    return false;
                pattern = v | (sign << (bits - 1));
                return true;
            }
        }
        if (isSingle)
        {
            const float f = (float)d;
            uint32 w;
            memcpy(&w, &f, sizeof(w));
            v = w;
        } else
        {
            memcpy(&v, &d, sizeof(v));
        }
    }
    pattern = v | (sign << (bits - 1));
    return true;
}

// Add a byte to the writes of the directed state
bool addWrite(X87Directed& d, uint32 address, uint8 byte)
{
    if (d.m_writes >= sizeof(d.m_writeAddress) / sizeof(d.m_writeAddress[0]))
        return false;
    d.m_writeAddress[d.m_writes] = address;
    d.m_writeByte[d.m_writes] = byte;
    d.m_writes++;
    return true;
}

// The absolute address of the memory operand of a line: [0x...]
bool effectiveAddress(const char* text, uint32& address)
{
    const char* open = strchr(text, '[');
    if (open == NULL)
        return false;
    const char* p = open + 1;
    while (*p == ' ')
        p++;
    if (!((p[0] == '0') && (p[1] == 'x')))
        return false;
    char* end = NULL;
    address = (uint32)strtoul(p, &end, 16);
    while ((end != NULL) && (*end == ' '))
        end++;
    return (end != NULL) && (*end == ']');
}

// The bytes of an m= value (x87states.py parse_memory_spec), written at the
// absolute address of the line
bool parseMemorySpec(const char* spec, const char* text, X87Directed& d)
{
    const char* colon = strchr(spec, ':');
    if (colon == NULL)
        return false;
    uint32 address = 0;
    if (!effectiveAddress(text, address))
        return false;
    const size_t kindLength = (size_t)(colon - spec);
    const char* value = colon + 1;
    uint size = 0;
    uint8 bytes[512];
    memset(bytes, 0, sizeof(bytes));
    if ((kindLength == 3) && (strncmp(spec, "f32", 3) == 0))
    {
        uint64 pattern = 0;
        if (!parseNarrow(value, 32, pattern))
            return false;
        size = 4;
        for (uint i = 0; i < 4; i++)
            bytes[i] = (uint8)(pattern >> (8 * i));
    } else if ((kindLength == 3) && (strncmp(spec, "f64", 3) == 0))
    {
        uint64 pattern = 0;
        if (!parseNarrow(value, 64, pattern))
            return false;
        size = 8;
        for (uint i = 0; i < 8; i++)
            bytes[i] = (uint8)(pattern >> (8 * i));
    } else if ((kindLength == 3) && (strncmp(spec, "x80", 3) == 0))
    {
        X80Value x;
        if (!parseX80(value, x))
            return false;
        size = 10;
        for (uint i = 0; i < 8; i++)
            bytes[i] = (uint8)(x.m_significand >> (8 * i));
        bytes[8] = (uint8)x.m_signExponent;
        bytes[9] = (uint8)(x.m_signExponent >> 8);
    } else if ((kindLength == 3) && ((strncmp(spec, "i16", 3) == 0) ||
                                     (strncmp(spec, "i32", 3) == 0) ||
                                     (strncmp(spec, "i64", 3) == 0)))
    {
        const uint bits = (uint)atoi(spec + 1);
        char* end = NULL;
        const uint64 n = (uint64)strtoll(value, &end, 0);
        if ((end == value) || (*end != 0))
            return false;
        size = bits / 8;
        for (uint i = 0; i < size; i++)
            bytes[i] = (uint8)(n >> (8 * i));
    } else if ((kindLength == 3) && (strncmp(spec, "bcd", 3) == 0))
    {
        // 18 decimal digits, read as the hexadecimal digits of the value
        char* end = NULL;
        const long long n = strtoll(value, &end, 0);
        if ((end == value) || (*end != 0))
            return false;
        const unsigned long long magnitude = (n < 0) ? (unsigned long long)(-n) :
                                                       (unsigned long long)n;
        char digits[32];
        snprintf(digits, sizeof(digits), "%018llu", magnitude);
        uint64 hi = 0, lo = 0;
        if (!parseHex128(digits, hi, lo))
            return false;
        size = 10;
        for (uint i = 0; i < 8; i++)
            bytes[i] = (uint8)(lo >> (8 * i));
        bytes[8] = (uint8)hi;
        bytes[9] = (n < 0) ? 0x80 : 0;
    } else if ((kindLength == 3) && (strncmp(spec, "raw", 3) == 0))
    {
        // hexadecimal bytes, little endian
        for (const char* p = value; (p[0] != 0) && (p[1] != 0); p += 2)
        {
            char pair[3] = { p[0], p[1], 0 };
            char* end = NULL;
            const long byte = strtol(pair, &end, 16);
            if ((end != pair + 2) || (size >= sizeof(bytes)))
                return false;
            bytes[size++] = (uint8)byte;
        }
    } else
    {
        return false;
    }
    for (uint i = 0; i < size; i++)
    {
        if (!addWrite(d, address + i, bytes[i]))
            return false;
    }
    return true;
}

// Parse an annotation (the text after '@x87:') of an instruction. The tokens
// are the Python parser's: fcw, fsw, mxcsr (hexadecimal), top and stack
// (decimal), tags (hexadecimal, the abridged tag), tag (a label, ignored), st0
// to st7 and r0 to r7 (80 bit values), xmm0 to xmm7 (the low 64 bits), m=
// (a memory value at the line's absolute address), mem=ADDR:HEX,.. (raw bytes),
// eax..edi and eflags (hexadecimal). A token of any other form refuses the row
bool parseAnnotation(const char* annotation, const char* text, X87Directed& d,
                     const char** reason)
{
    memset(&d, 0, sizeof(d));
    d.m_fcw = 0x37F;
    char buffer[512];
    strncpy(buffer, annotation, sizeof(buffer) - 1);
    buffer[sizeof(buffer) - 1] = 0;
    static const char* const gprNames[8] = { "eax", "ecx", "edx", "ebx", "esp",
                                             "ebp", "esi", "edi" };
    for (char* token = strtok(buffer, " \t\r\n"); token != NULL;
         token = strtok(NULL, " \t\r\n"))
    {
        char* equals = strchr(token, '=');
        if (equals == NULL)
        {
            *reason = "a token without a value";
            return false;
        }
        *equals = 0;
        const char* key = token;
        const char* value = equals + 1;
        char* end = NULL;
        if (strcmp(key, "tag") == 0)
            continue;
        if (strcmp(key, "fcw") == 0)
        {
            d.m_hasFcw = true;
            d.m_fcw = (uint32)strtoul(value, &end, 16);
        } else if (strcmp(key, "fsw") == 0)
        {
            d.m_fsw = (uint32)strtoul(value, &end, 16);
        } else if (strcmp(key, "mxcsr") == 0)
        {
            d.m_hasMxcsr = true;
            d.m_mxcsr = (uint32)strtoul(value, &end, 16);
        } else if (strcmp(key, "top") == 0)
        {
            d.m_top = (uint32)strtoul(value, &end, 10);
        } else if (strcmp(key, "stack") == 0)
        {
            d.m_stack = (uint32)strtoul(value, &end, 10);
        } else if (strcmp(key, "tags") == 0)
        {
            d.m_hasTags = true;
            d.m_tags = (uint32)strtoul(value, &end, 16);
        } else if (strcmp(key, "eflags") == 0)
        {
            d.m_hasEflags = true;
            d.m_eflags = (uint32)strtoul(value, &end, 16);
        } else if ((strlen(key) == 3) && (strncmp(key, "st", 2) == 0) &&
                   (key[2] >= '0') && (key[2] <= '7'))
        {
            const uint i = (uint)(key[2] - '0');
            if (!parseX80(value, d.m_st[i]))
            {
                *reason = "an st value the parser does not read";
                return false;
            }
            d.m_hasSt[i] = true;
        } else if ((strlen(key) == 2) && (key[0] == 'r') &&
                   (key[1] >= '0') && (key[1] <= '7'))
        {
            const uint i = (uint)(key[1] - '0');
            if (!parseX80(value, d.m_r[i]))
            {
                *reason = "an r value the parser does not read";
                return false;
            }
            d.m_hasR[i] = true;
        } else if ((strlen(key) == 4) && (strncmp(key, "xmm", 3) == 0) &&
                   (key[3] >= '0') && (key[3] <= '7'))
        {
            const uint i = (uint)(key[3] - '0');
            if (!parseHex128(value, d.m_xmmHigh[i], d.m_xmm[i]))
            {
                *reason = "an xmm value the parser does not read";
                return false;
            }
            d.m_hasXmm[i] = true;
        } else if (strcmp(key, "m") == 0)
        {
            // (the value of a line without a memory operand is ignored)
            if ((strchr(text, '[') != NULL) && !parseMemorySpec(value, text, d))
            {
                *reason = "an m= value the parser does not read";
                return false;
            }
        } else if (strcmp(key, "mem") == 0)
        {
            // ADDR:HEX,ADDR:HEX: the runs of raw bytes
            const char* p = value;
            while (*p != 0)
            {
                char* colonEnd = NULL;
                const uint32 address = (uint32)strtoul(p, &colonEnd, 16);
                if ((colonEnd == p) || (*colonEnd != ':'))
                {
                    *reason = "a mem= run the parser does not read";
                    return false;
                }
                p = colonEnd + 1;
                uint32 offset = 0;
                while ((p[0] != 0) && (p[0] != ','))
                {
                    if ((p[1] == 0) || (p[1] == ','))
                    {
                        *reason = "a mem= byte with one digit";
                        return false;
                    }
                    char pair[3] = { p[0], p[1], 0 };
                    if (!addWrite(d, address + offset,
                                  (uint8)strtoul(pair, NULL, 16)))
                    {
                        *reason = "too many mem= bytes";
                        return false;
                    }
                    offset++;
                    p += 2;
                }
                if (*p == ',')
                    p++;
            }
        } else
        {
            bool isGpr = false;
            for (uint i = 0; i < 8; i++)
            {
                if (strcmp(key, gprNames[i]) == 0)
                {
                    d.m_hasGpr[i] = true;
                    d.m_gpr[i] = (uint32)strtoul(value, &end, 16);
                    isGpr = true;
                }
            }
            if (!isGpr)
            {
                *reason = "an unknown annotation token";
                return false;
            }
        }
    }
    return true;
}

// ----------------------------------------------------------------------
// The native harness
// ----------------------------------------------------------------------

// The stack of the first pass binary, which the assembler doesn't use
class X87AsmStack : public StackInterface {
public:
    X87AsmStack(FirstPassBinaryPtr& binary, uint size) :
        StackInterface(*binary, true, size) {}
    RegisterAllocationTable gNull;
    virtual uint getStackType() { return 4; }
    virtual uint getRegisterSize() { return 4; }
    virtual RegisterAllocationTable& getRegistersTable() { return gNull; }
    virtual const RegisterAllocationTable& getRegistersTable() const { return gNull; }
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; }
};

// Assemble one IA-32 instruction (dismount's assembler, 32 bits). Return false
// if it doesn't assemble
bool assembleInstruction(const char* text, cBuffer& bytes)
{
    try
    {
        FirstPassBinaryPtr binary(new FirstPassBinary(
                            OpcodeSubsystems::DISASSEMBLER_INTEL_32, false));
        binary->createNewBlockWithoutChange(0,
                StackInterfacePtr(new X87AsmStack(binary, 4)));
        binary->changeBasicBlock(0);
        AssemblerInterfacePtr assembler = AssemblingFactory::generateAssembler(
                            binary, OpcodeSubsystems::DISASSEMBLER_INTEL_32);
        cStringerStreamPtr stream = assembler->getAssembler();
        *stream << cString(text);
        IA32AssemblerStream* assembly =
                    dynamic_cast<IA32AssemblerStream*>(stream.getPointer());
        if (assembly == NULL)
            return false;
        assembly->assemble();
        const cBuffer& data = binary->getCurrentBlockData();
        if (data.getSize() == 0)
            return false;
        bytes = cBuffer(data.getSize());
        for (uint i = 0; i < data.getSize(); i++)
            bytes[i] = data[i];
        return true;
    } catch (cException&)
    {
        return false;
    }
}

// Lower a legalized block with the entry and exit stubs around it, resolve the
// labels, and return the code. Return false for an unresolved label
bool buildNative(const SemanticBlock& block, cBuffer& code)
{
    // push rbx, rbp, r12..r15; mov r15, rdi; mov r14, rsi
    const uint8 prologue[] = { 0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
                               0x41, 0x57, 0x49, 0x89, 0xFF, 0x49, 0x89, 0xF6 };
    // pop r15, r14, r13, r12, rbp, rbx; ret
    const uint8 epilogue[] = { 0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C,
                               0x5D, 0x5B, 0xC3 };
    // mov rax, imm64; mov [r15+0x100], rax; mov qword [r15+0x110], 0x1000;
    // jmp rel32 (the exit): 33 bytes
    const uint stubSize = 33;

    AMD64Lowering lowering;
    X87RegisterMap registerMap;
    AMD64Lowering::LoweredBlock lowered;
    lowering.lowerBlock(block, registerMap, lowered);

    // The labels the code refers to, other than the exit
    cList<cString> wanted;
    const cList<AMD64Lowering::LabelDependency>& dependencies = lowered.m_dependencies;
    for (cList<AMD64Lowering::LabelDependency>::iterator d = dependencies.begin();
         d != dependencies.end(); d++)
    {
        if ((*d).m_name == AMD64Lowering::getExitLabel())
            continue;
        bool isKnown = false;
        for (cList<cString>::iterator w = wanted.begin(); w != wanted.end(); w++)
            isKnown = isKnown || (*w == (*d).m_name);
        if (!isKnown)
            wanted.append((*d).m_name);
    }

    const uint codeBase = sizeof(prologue);
    const uint stubBase = codeBase + lowered.m_code.getSize();
    const uint exitBase = stubBase + stubSize * wanted.length();
    const uint total = exitBase + sizeof(epilogue);
    code = cBuffer(total);
    for (uint i = 0; i < total; i++)
        code[i] = 0xCC;
    for (uint i = 0; i < sizeof(prologue); i++)
        code[i] = prologue[i];
    for (uint i = 0; i < lowered.m_code.getSize(); i++)
        code[codeBase + i] = lowered.m_code[i];
    for (uint i = 0; i < sizeof(epilogue); i++)
        code[exitBase + i] = epilogue[i];

    // The stubs, and their addresses by name
    cList<cString> names;
    cList<uint> positions;
    uint at = stubBase;
    for (cList<cString>::iterator w = wanted.begin(); w != wanted.end(); w++, at += stubSize)
    {
        names.append(*w);
        positions.append(at);
        cSArray<char> label = (*w).getASCIIstring();
        const uint64 address = strtoull(label.getBuffer() + 2, NULL, 16);
        uint8* stub = code.getBuffer() + at;
        stub[0] = 0x48; stub[1] = 0xB8;                 // mov rax, imm64
        for (uint b = 0; b < 8; b++)
            stub[2 + b] = (uint8)(address >> (8 * b));
        const uint8 store[] = { 0x49, 0x89, 0x87, 0x00, 0x01, 0x00, 0x00 };
        memcpy(stub + 10, store, sizeof(store));       // mov [r15+0x100], rax
        const uint8 reason[] = { 0x49, 0xC7, 0x87, 0x10, 0x01, 0x00, 0x00,
                                 0x00, 0x10, 0x00, 0x00 };
        memcpy(stub + 17, reason, sizeof(reason));     // mov qword [r15+0x110], 0x1000
        stub[28] = 0xE9;                               // jmp exitBase
        const int32 relative = (int32)(exitBase - (at + 28 + 5));
        for (uint b = 0; b < 4; b++)
            stub[29 + b] = (uint8)(relative >> (8 * b));
    }

    // The rel32 fields of the code
    const cList<AMD64Lowering::LabelDependency>& list = lowered.m_dependencies;
    for (cList<AMD64Lowering::LabelDependency>::iterator d = list.begin();
         d != list.end(); d++)
    {
        uint target = exitBase;
        if (!((*d).m_name == AMD64Lowering::getExitLabel()))
        {
            bool isFound = false;
            cList<uint>::iterator p = positions.begin();
            for (cList<cString>::iterator n = names.begin(); n != names.end(); n++, p++)
            {
                if (*n == (*d).m_name)
                {
                    target = *p;
                    isFound = true;
                }
            }
            if (!isFound)
                return false;
        }
        const uint fieldAt = codeBase + (*d).m_offset;
        const int32 relative = (int32)(target - (fieldAt + 4));
        for (uint b = 0; b < 4; b++)
            code[fieldAt + b] = (uint8)(relative >> (8 * b));
    }
    return true;
}

// Return true if the interpreter and the state block agree on the compared
// state (see the header). 'message' names the first difference
bool sameX87State(SemanticInterpreter& interpreter, const uint8* native,
                  char* message, uint size)
{
    X87RegisterMap map;
    for (uint i = 0; i < 8; i++)
    {
        const uint32 n = *(const uint32*)(native + map.getStateOffset(IA32_REG_EAX + i));
        const uint32 e = (uint32)interpreter.getRegister(IA32_REG_EAX + i).getWord(0);
        if (n != e)
        {
            snprintf(message, size, "register %u differs: native %08x, interpreter %08x",
                     (unsigned)i, (unsigned)n, (unsigned)e);
            return false;
        }
    }
    for (uint i = 0; i < 7; i++)
    {
        const uint n = native[map.getStateOffset(IA32_REG_CF + i)] & 1;
        const uint e = (uint)interpreter.getRegister(IA32_REG_CF + i).getBits(0, 1);
        if (n != e)
        {
            snprintf(message, size, "flag %u differs", (unsigned)i);
            return false;
        }
    }
    const uint64 status = *(const uint64*)(native + map.getStateOffset(IA32_REG_FPU_STATUS));
    const uint64 statusE = interpreter.getRegister(IA32_REG_FPU_STATUS).getWord(0);
    // TOP, C0..C3, and the exception flags and SF (ES and B are derived)
    const uint64 mask = 0x7F7F;
    if ((status & mask) != (statusE & mask))
    {
        snprintf(message, size, "fpu_status differs: native %04x, interpreter %04x",
                 (unsigned)status, (unsigned)statusE);
        return false;
    }
    const uint64 tag = *(const uint64*)(native + map.getStateOffset(IA32_REG_FPU_TAG)) & 0xFF;
    const uint64 tagE = interpreter.getRegister(IA32_REG_FPU_TAG).getWord(0) & 0xFF;
    if (tag != tagE)
    {
        snprintf(message, size, "fpu_tag differs: native %02x, interpreter %02x",
                 (unsigned)tag, (unsigned)tagE);
        return false;
    }
    const uint64 control = *(const uint64*)(native + map.getStateOffset(IA32_REG_FPU_CONTROL)) & 0xFFFF;
    const uint64 controlE = interpreter.getRegister(IA32_REG_FPU_CONTROL).getWord(0) & 0xFFFF;
    if (control != controlE)
    {
        snprintf(message, size, "fpu_control differs");
        return false;
    }
    const uint64 mxcsr = *(const uint64*)(native + map.getStateOffset(IA32_REG_MXCSR)) & 0xFFFFFFFF;
    const uint64 mxcsrE = interpreter.getRegister(IA32_REG_MXCSR).getWord(0) & 0xFFFFFFFF;
    if (mxcsr != mxcsrE)
    {
        snprintf(message, size, "mxcsr differs: native %08x, interpreter %08x",
                 (unsigned)mxcsr, (unsigned)mxcsrE);
        return false;
    }
    // The valid registers only: bytes 0-9 of each
    for (uint i = 0; i < 8; i++)
    {
        if ((tagE & ((uint64)1 << i)) == 0)
            continue;
        const uint8* slot = native + map.getStateOffset(IA32_REG_FPR0 + i);
        const SemanticValue value = interpreter.getRegister(IA32_REG_FPR0 + i);
        if (*(const uint64*)slot != value.getWord(0) ||
            (*(const uint16*)(slot + 8) != (uint16)value.getWord(1)))
        {
            snprintf(message, size, "fpr%u differs", (unsigned)i);
            return false;
        }
    }
    for (uint i = 0; i < 8; i++)
    {
        const uint64* n = (const uint64*)(native + map.getStateOffset(IA32_REG_XMM0 + i));
        const SemanticValue x = interpreter.getRegister(IA32_REG_XMM0 + i);
        if ((n[0] != x.getWord(0)) || (n[1] != x.getWord(1)))
        {
            snprintf(message, size, "xmm%u differs", (unsigned)i);
            return false;
        }
    }
    return true;
}

// The counts of the runs: the native checks (rows times states), the runs the
// interpreter faults on (skipped), and the helper exits
struct X87Counts {
    uint m_checks;
    uint m_skipped;
    uint m_helperExits;
};

// The directed state of a trial: the x87 part of the Python parser (the other
// registers are the generated ones), and the memory writes
void applyDirected(const X87Directed& d, X87State& state, uint8* interpreted,
                   uint8* native)
{
    const uint32 top = d.m_top & 7;
    state.m_control = d.m_hasFcw ? d.m_fcw : 0x37F;
    state.m_status = (d.m_fsw & ~(uint32)0x3800) | (top << 11);
    uint32 tags = 0;
    if (d.m_hasTags)
        tags = d.m_tags;
    else
        for (uint i = 0; i < d.m_stack; i++)
            tags |= 1u << ((top + i) & 7);
    // every register is zero unless it is given (the registers r0..r7 are the
    // physical ones; ST(i) is at (top + i) mod 8 and makes its tag valid)
    for (uint i = 0; i < 8; i++)
    {
        state.m_significand[i] = 0;
        state.m_signExponent[i] = 0;
    }
    for (uint i = 0; i < 8; i++)
    {
        if (d.m_hasR[i])
        {
            state.m_significand[i] = d.m_r[i].m_significand;
            state.m_signExponent[i] = d.m_r[i].m_signExponent;
        }
    }
    for (uint i = 0; i < 8; i++)
    {
        if (!d.m_hasSt[i])
            continue;
        state.m_significand[(top + i) & 7] = d.m_st[i].m_significand;
        state.m_signExponent[(top + i) & 7] = d.m_st[i].m_signExponent;
        tags |= 1u << ((top + i) & 7);
    }
    state.m_tag = tags;
    for (uint i = 0; i < 8; i++)
    {
        if (d.m_hasGpr[i])
            state.m_gpr[i] = d.m_gpr[i];
        if (d.m_hasXmm[i])
        {
            state.m_xmm[i] = d.m_xmm[i];
            state.m_xmmHigh[i] = d.m_xmmHigh[i];
        }
    }
    if (d.m_hasEflags)
    {
        for (uint i = 0; i < 7; i++)
            state.m_flags[i] = (d.m_eflags & kEflagsBits[i]) ? 1 : 0;
    }
    state.m_mxcsr = d.m_hasMxcsr ? d.m_mxcsr : 0x1F80;
    for (uint w = 0; w < d.m_writes; w++)
    {
        interpreted[d.m_writeAddress[w] & (MEMORY_SIZE - 1)] = d.m_writeByte[w];
        native[d.m_writeAddress[w] & (MEMORY_SIZE - 1)] = d.m_writeByte[w];
    }
}

// The pattern of the guest memory of a trial
void fillPattern(uint8* memory, uint trial)
{
    for (uint i = 0; i < MEMORY_SIZE; i++)
        memory[i] = (uint8)(i * 131 + trial * 7 + 3);
}

// The native result of the last trial of a row (the hand checks of the
// values): the state block, the guest memory and the exit
struct X87Observed {
    bool m_ran;
    uint64 m_reason;
    uint64 m_pc;
    uint8 m_state[STATE_SIZE];
    uint8 m_memory[MEMORY_SIZE];
};

// The host control words the native code is called with: the lowered code
// sets its own and restores the caller's (the SysV control word is
// callee-saved), whatever its rounding and precision
const uint16 kHostControls[3] = { 0x027F, 0x0F7F, 0x007F };

// Run the native code with the host control word 'control'. Return false if
// the code doesn't restore it or leaves a value on the host x87 stack
bool runNativeIsolated(X87NativeFunction function, uint8* state, uint8* bias,
                       uint16 control)
{
    __asm__ volatile("fldcw %0" : : "m"(control));
    function(state, bias);
    uint16 after = 0;
    uint8 environment[28];
    __asm__ volatile("fnstcw %0" : "=m"(after));
    __asm__ volatile("fnstenv %0" : "=m"(environment));
    const uint16 standard = 0x037F;
    __asm__ volatile("fldcw %0" : : "m"(standard));
    // the 32 bit environment: the tag word at offset 8 (11 = empty)
    const uint16 tags = (uint16)(environment[8] | (environment[9] << 8));
    return (after == control) && (tags == 0xFFFF);
}

// Lift, legalize and lower one instruction, run the lowered code and the
// lifted block from 'trials' states, and compare them. A directed row runs
// from its annotation, the others from generated states. Return false on a
// difference (it is named on stderr). With 'observed' the native result of
// the last trial is kept; without 'compare' only the exit of the interpreter
// is looked at (an unmasked exception, which the lowering doesn't reproduce)
bool runRow(const char* name, const cBuffer& bytes, const X87Directed* directed,
            uint trials, X87Counts& counts, X87Observed* observed = NULL,
            bool compare = true)
{
    IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                              IA32SemanticLifter::SEGMENTS_FLAT);
    const ArchitectureDescriptionPtr architecture = lifter.getArchitecture();
    ArchitectureDescriptionPtr target(new AMD64Architecture());

    // The instruction at ROW_ADDRESS: it must decode to its own size
    cMemoryStream stream(bytes);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_32, ROW_ADDRESS));
    OpcodePtr opcode = disassembler->next();
    if ((opcode.getPointer() == NULL) || (opcode->getOpcodeSize() != bytes.getSize()))
    {
        fprintf(stderr, "TestSemanticLoweringX87: %s: the bytes do not decode\n", name);
        return false;
    }
    SemanticBlock lifted(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
    if (!lifter.lift(opcode, lifted))
    {
        fprintf(stderr, "TestSemanticLoweringX87: %s: the instruction does not lift\n", name);
        return false;
    }
    lifted.setFallThroughAddress(ProcessorAddress(
            ProcessorAddress::PROCESSOR_32, ROW_ADDRESS + bytes.getSize()));
    SemanticBlock legal(lifted);
    SemanticLegalizer legalizer(architecture, target);
    try
    {
        legalizer.legalize(legal);
    } catch (cException& e)
    {
        cString copy(e.getMessage());
        cSArray<char> ascii = copy.getASCIIstring();
        fprintf(stderr, "TestSemanticLoweringX87: %s: %s\n", name, ascii.getBuffer());
        return false;
    }
    cBuffer code;
    if (!buildNative(legal, code))
    {
        fprintf(stderr, "TestSemanticLoweringX87: %s: an unresolved label\n", name);
        return false;
    }
    void* memory = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
    {
        counts.m_skipped++;
        return true;
    }
    for (uint i = 0; i < code.getSize(); i++)
        ((uint8*)memory)[i] = code[i];
    X87NativeFunction function = reinterpret_cast<X87NativeFunction>(memory);

    static uint8 pattern[MEMORY_SIZE];
    static X87Memory interpreted;
    static X87Memory chained;
    static X87Memory native;
    uint8* stateBlock = new uint8[STATE_SIZE];
    bool isOk = true;
    const uint64 seed = hashOf(name);
    for (uint trial = 0; isOk && (trial < trials); trial++)
    {
        X87State state = generateState(seed + trial + 1);
        fillPattern(pattern, trial);
        memcpy(interpreted.m_bytes, pattern, MEMORY_SIZE);
        memcpy(native.m_bytes, pattern, MEMORY_SIZE);
        if (directed != NULL)
            applyDirected(*directed, state, interpreted.m_bytes, native.m_bytes);
        memcpy(chained.m_bytes, interpreted.m_bytes, MEMORY_SIZE);
        SemanticInterpreter interpreter(architecture, interpreted);
        applyInterpreter(interpreter, state);
        const SemanticInterpreter::ExitReason reason = interpreter.run(lifted);
        // The same instruction as the one guest instruction of the block
        // (runGuestInstruction) must end in the same state and exit
        SemanticInterpreter chainedInterpreter(architecture, chained);
        applyInterpreter(chainedInterpreter, state);
        const SemanticInterpreter::ExitReason chainedReason =
                            chainedInterpreter.runGuestInstruction(lifted, 0);
        bool isChainedSame = (chainedReason == reason) &&
            (chainedInterpreter.getNextAddress() == interpreter.getNextAddress()) &&
            (memcmp(chained.m_bytes, interpreted.m_bytes, MEMORY_SIZE) == 0);
        for (uint r = 0; isChainedSame && (r < architecture->getRegistersCount()); r++)
            isChainedSame = (chainedInterpreter.getRegister(r) ==
                             interpreter.getRegister(r));
        if (!isChainedSame)
        {
            fprintf(stderr, "TestSemanticLoweringX87: %s: runGuestInstruction differs from run\n", name);
            isOk = false;
            break;
        }
        if ((reason == SemanticInterpreter::EXIT_MEMORY_FAULT) ||
            (reason == SemanticInterpreter::EXIT_UNDEFINED))
        {
            counts.m_skipped++;
            continue;
        }
        memset(stateBlock, 0, STATE_SIZE);
        applyNative(stateBlock, state);
        if (!runNativeIsolated(function, stateBlock, native.m_bytes,
                               kHostControls[trial % 3]))
        {
            fprintf(stderr, "TestSemanticLoweringX87: %s: the host x87 state is "
                    "not restored\n", name);
            isOk = false;
        }
        counts.m_checks++;
        const uint64 nativeReason = *(uint64*)(stateBlock + 0x110);
        const uint64 nativePc = *(uint64*)(stateBlock + 0x100);
        if (observed != NULL)
        {
            observed->m_ran = true;
            observed->m_reason = nativeReason;
            observed->m_pc = nativePc;
            memcpy(observed->m_state, stateBlock, STATE_SIZE);
            memcpy(observed->m_memory, native.m_bytes, MEMORY_SIZE);
        }
        if (!compare)
            continue;
        if (reason == SemanticInterpreter::EXIT_HELPER)
        {
            // The helper runs in the runtime: the exit, the helper
            // number and the resume address (the next guest instruction) are
            // the check. The interpreter's next address is the instruction
            counts.m_helperExits++;
            const uint64 resume = ROW_ADDRESS + bytes.getSize();
            if (((nativeReason & 0xFF) != AMD64Lowering::EXIT_HELPER) ||
                (((nativeReason >> AMD64Lowering::EXIT_HELPER_NUMBER_SHIFT) & 0xFFFF) !=
                 interpreter.getHelperNumber()) ||
                (nativePc != resume))
            {
                fprintf(stderr, "TestSemanticLoweringX87: %s: the helper exit differs\n", name);
                isOk = false;
            }
            continue;
        }
        char message[200];
        if (!sameX87State(interpreter, stateBlock, message, sizeof(message)))
        {
            fprintf(stderr, "TestSemanticLoweringX87: %s: %s\n", name, message);
            isOk = false;
        } else if (memcmp(interpreted.m_bytes, native.m_bytes, MEMORY_SIZE) != 0)
        {
            fprintf(stderr, "TestSemanticLoweringX87: %s: the memory differs\n", name);
            isOk = false;
        } else if (nativePc != interpreter.getNextAddress())
        {
            fprintf(stderr, "TestSemanticLoweringX87: %s: the next address differs\n", name);
            isOk = false;
        }
    }
    delete[] stateBlock;
    munmap(memory, 0x10000);
    return isOk;
}

// The hand rows (the sections 1 and 3): the bytes and the text
struct X87LowerRow {
    const char* m_hex;
    const char* m_text;
};

const X87LowerRow gMovementRows[] = {
    { "db2e", "fld tword [esi]" },
    { "db3e", "fstp tword [esi]" },
    { "d9e8", "fld1" },
    { "d9ee", "fldz" },
    { "d9c0", "fld st0" },
    { "d9c9", "fxch st1" },
    { "ddd8", "fstp st0" },
    { "d9f7", "fincstp" },
    { "d9f6", "fdecstp" },
};

const X87LowerRow gArithmeticRows[] = {
    { "d8c1", "fadd st0, st1" },
    { "d8e1", "fsub st0, st1" },
    { "d8f1", "fdiv st0, st1" },
    { "d8c9", "fmul st0, st1" },
    { "dec1", "faddp st1, st0" },
    { "dee9", "fsubp st1, st0" },
    { "def9", "fdivp st1, st0" },
    { "dec9", "fmulp st1, st0" },
    { "d9fa", "fsqrt" },
    { "d9e0", "fchs" },
    { "d9e1", "fabs" },
    { "d9fc", "frndint" },
    { "d9fd", "fscale" },
    { "d9f4", "fxtract" },
    { "d906", "fld dword [esi]" },
    { "dd06", "fld qword [esi]" },
    { "d91e", "fstp dword [esi]" },
    { "dd1e", "fstp qword [esi]" },
    { "df06", "fild word [esi]" },
    { "db06", "fild dword [esi]" },
    { "df2e", "fild qword [esi]" },
    { "df1e", "fistp word [esi]" },
    { "db1e", "fistp dword [esi]" },
    { "df3e", "fistp qword [esi]" },
    { "d9e5", "fxam" },
    { "dbd1", "fcmovnbe st0, st1" },
    { "dbe9", "fucomi st1" },
    { "dbf1", "fcomi st1" },
    { "dfe9", "fucomip st1" },
    { "dff1", "fcomip st1" },
};

// The hand rows of known values (the SDM results, not only the agreement with
// the interpreter): a directed state, then one native value. The status bits
// in m_statusMask must be m_status after the row
enum X87ValueKind {
    VALUE_FPR,       // physical register m_where = m_signExponent:m_value
    VALUE_MEMORY,    // m_bytes bytes at guest m_where = m_value, m_signExponent
    VALUE_FLAGS,     // CF PF ZF = bits 0, 1, 2 of m_value
    VALUE_MF         // the #MF exit at the instruction (an unmasked exception)
};

struct X87ValueRow {
    const char* m_hex;
    const char* m_text;
    const char* m_annotation;
    X87ValueKind m_kind;
    uint32 m_where;
    uint32 m_bytes;
    uint16 m_signExponent;
    uint64 m_value;
    uint32 m_statusMask;
    uint32 m_status;
};

const X87ValueRow gValueRows[] = {
    // a - b is st1 op st0 in the right order: 3 - 1 = 2
    { "d8e1", "fsub st0, st1 (3 - 1)", "st0=f:3.0 st1=f:1.0 stack=2 top=0",
      VALUE_FPR, 0, 10, 0x4000, 0x8000000000000000ULL, 0x3F, 0x00 },
    // fscale truncates ST(1) toward zero: -1.5 scales by -1 (not floor's -2)
    { "d9fd", "fscale (3, -1.5)", "st0=f:3.0 st1=f:-1.5 stack=2 top=0",
      VALUE_FPR, 0, 10, 0x3FFF, 0xC000000000000000ULL, 0x3F, 0x00 },
    { "d9fd", "fscale (3, -2.9)", "st0=f:3.0 st1=f:-2.9 stack=2 top=0",
      VALUE_FPR, 0, 10, 0x3FFE, 0xC000000000000000ULL, 0x3F, 0x00 },
    { "d9fd", "fscale (3, -0.5)", "st0=f:3.0 st1=f:-0.5 stack=2 top=0",
      VALUE_FPR, 0, 10, 0x4000, 0xC000000000000000ULL, 0x3F, 0x00 },
    { "d9fd", "fscale (3, 2.9)", "st0=f:3.0 st1=f:2.9 stack=2 top=0",
      VALUE_FPR, 0, 10, 0x4002, 0xC000000000000000ULL, 0x3F, 0x00 },
    // 1 + 2^-63: exact at PC 64, rounded to 1 at PC 53 (inexact)
    { "d8c1", "fadd st0, st1 (PC 64)", "st0=one st1=3fc08000000000000000 stack=2 top=0 fcw=37f",
      VALUE_FPR, 0, 10, 0x3FFF, 0x8000000000000001ULL, 0x3F, 0x00 },
    { "d8c1", "fadd st0, st1 (PC 53)", "st0=one st1=3fc08000000000000000 stack=2 top=0 fcw=27f",
      VALUE_FPR, 0, 10, 0x3FFF, 0x8000000000000000ULL, 0x3F, 0x20 },
    // fistp: the guest RC, the integer indefinite on overflow (IE)
    { "db1e", "fistp dword [esi] (2.5, nearest)", "st0=f:2.5 stack=1 top=0 esi=2000 fcw=37f",
      VALUE_MEMORY, 0x2000, 4, 0, 2, 0x3F, 0x20 },
    { "db1e", "fistp dword [esi] (2.5, up)", "st0=f:2.5 stack=1 top=0 esi=2000 fcw=b7f",
      VALUE_MEMORY, 0x2000, 4, 0, 3, 0x3F, 0x20 },
    { "db1e", "fistp dword [esi] (-2.5, down)", "st0=f:-2.5 stack=1 top=0 esi=2000 fcw=77f",
      VALUE_MEMORY, 0x2000, 4, 0, 0xFFFFFFFDULL, 0x3F, 0x20 },
    { "db1e", "fistp dword [esi] (-2.5, zero)", "st0=f:-2.5 stack=1 top=0 esi=2000 fcw=f7f",
      VALUE_MEMORY, 0x2000, 4, 0, 0xFFFFFFFEULL, 0x3F, 0x20 },
    { "db1e", "fistp dword [esi] (1e10)", "st0=f:1e10 stack=1 top=0 esi=2000 fcw=37f",
      VALUE_MEMORY, 0x2000, 4, 0, 0x80000000ULL, 0x01, 0x01 },
    { "df1e", "fistp word [esi] (40000)", "st0=f:40000.0 stack=1 top=0 esi=2000 fcw=37f",
      VALUE_MEMORY, 0x2000, 2, 0, 0x8000, 0x01, 0x01 },
    { "df1e", "fistp word [esi] (nan)", "st0=nan stack=1 top=0 esi=2000 fcw=37f",
      VALUE_MEMORY, 0x2000, 2, 0, 0x8000, 0x01, 0x01 },
    // fcomi / fucomi: unordered is ZF PF CF; fcomi raises IE on any NaN,
    // fucomi on an sNaN only
    { "dbf1", "fcomi st1 (1, nan)", "st0=one st1=nan stack=2 top=0",
      VALUE_FLAGS, 0, 0, 0, 7, 0x01, 0x01 },
    { "dbe9", "fucomi st1 (1, nan)", "st0=one st1=nan stack=2 top=0",
      VALUE_FLAGS, 0, 0, 0, 7, 0x01, 0x00 },
    { "dbe9", "fucomi st1 (1, snan)", "st0=one st1=snan stack=2 top=0",
      VALUE_FLAGS, 0, 0, 0, 7, 0x01, 0x01 },
    { "dbf1", "fcomi st1 (1, 2)", "st0=one st1=two stack=2 top=0",
      VALUE_FLAGS, 0, 0, 0, 1, 0x3F, 0x00 },
    { "dbf1", "fcomi st1 (2, 2)", "st0=two st1=two stack=2 top=0",
      VALUE_FLAGS, 0, 0, 0, 4, 0x3F, 0x00 },
    // fsqrt of -1: the indefinite, IE
    { "d9fa", "fsqrt (-1)", "st0=-one stack=1 top=0",
      VALUE_FPR, 0, 10, 0xFFFF, 0xC000000000000000ULL, 0x01, 0x01 },
    // fxtract of 0: ST(1) = -inf, ZE
    { "d9f4", "fxtract (0)", "st0=zero stack=1 top=0",
      VALUE_FPR, 0, 10, 0xFFFF, 0x8000000000000000ULL, 0x04, 0x04 },
    // fstp m80 of a pseudo-denormal: the bits, exactly
    { "db3e", "fstp tword [esi] (pseudo-denormal)", "st0=pseudo-denormal stack=1 top=0 esi=2000",
      VALUE_MEMORY, 0x2000, 10, 0x0000, 0x8000000000000001ULL, 0x00, 0x00 },
    // fild of the largest qword: exact in the 64 bit significand
    { "df2e", "fild qword [esi] (2^63 - 1)", "mem=2000:ffffffffffffff7f esi=2000 stack=0 top=0",
      VALUE_FPR, 7, 10, 0x403D, 0xFFFFFFFFFFFFFFFEULL, 0x3F, 0x00 },
    // fld1 into a full stack: the stack overflow is IE and SF, C1 = 1
    { "d9e8", "fld1 (overflow)", "stack=8 top=0 st0=one",
      VALUE_FPR, 7, 10, 0xFFFF, 0xC000000000000000ULL, 0x241, 0x241 },
    // an unmasked invalid: the #MF exit at the instruction
    { "d9fa", "fsqrt (-1, IM unmasked)", "st0=-one stack=1 top=0 fcw=37e",
      VALUE_MF, 0, 0, 0, 0, 0, 0 },
};

// Open a corpus file of tests/. The directory of this file comes first: CMake
// compiles with absolute paths. Autotools compiles in tests/ with a bare file
// name, so the corpus is then looked up from the working directory: the root
// of the repository ("tests/"), then tests/ itself.
FILE* openCorpusFile(const char* relative)
{
    char path[512];
    const char* file = __FILE__;
    const char* slash = strrchr(file, '/');
    if (slash != NULL)
    {
        const size_t directory = (size_t)(slash - file) + 1;
        if (directory + strlen(relative) + 1 <= sizeof(path))
        {
            memcpy(path, file, directory);
            strcpy(path + directory, relative);
            FILE* f = fopen(path, "r");
            if (f != NULL)
                return f;
        }
    }
    static const char* const prefixes[] = { "tests/", "" };
    for (uint i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
    {
        if (strlen(prefixes[i]) + strlen(relative) + 1 > sizeof(path))
            continue;
        strcpy(path, prefixes[i]);
        strcat(path, relative);
        FILE* f = fopen(path, "r");
        if (f != NULL)
            return f;
    }
    return NULL;
}

// The lines of a corpus file of tests/
bool readCorpusLines(const char* relative, cList<cString>& lines)
{
    FILE* f = openCorpusFile(relative);
    if (f == NULL)
        return false;
    char buffer[1024];
    while (fgets(buffer, sizeof(buffer), f) != NULL)
        lines.append(cString(buffer));
    fclose(f);
    return true;
}

// The totals of the corpus runs
struct X87CorpusTotals {
    uint m_rows;
    uint m_directed;
    uint m_unmasked;
    uint m_asmErrors;
    uint m_refused;
    uint m_mismatches;
    X87Counts m_counts;
    cList<cString> m_mnemonics;
};

// One line of a corpus: the instruction (the text before ';') and, when it has
// one, its @x87: annotation. A line which is not an instruction is ignored
void runCorpusLine(const char* line, uint trials, X87CorpusTotals& totals)
{
    const char* p = line;
    while ((*p == ' ') || (*p == '\t'))
        p++;
    if ((*p == 0) || (*p == ';') || (*p == '\n') || (strncmp(p, "bits", 4) == 0))
        return;
    char instruction[256];
    size_t length = 0;
    while ((p[length] != 0) && (p[length] != ';') && (p[length] != '\n') &&
           (length < sizeof(instruction) - 1))
    {
        instruction[length] = p[length];
        length++;
    }
    instruction[length] = 0;
    while ((length > 0) && (instruction[length - 1] == ' '))
        instruction[--length] = 0;
    if (length == 0)
        return;
    cBuffer bytes;
    if (!assembleInstruction(instruction, bytes))
    {
        totals.m_asmErrors++;
        return;
    }
    X87Directed directed;
    const X87Directed* pointer = NULL;
    const char* annotation = strstr(p, "@x87:");
    if (annotation != NULL)
    {
        const char* reason = NULL;
        if (!parseAnnotation(annotation + 5, instruction, directed, &reason))
        {
            totals.m_refused++;
            fprintf(stderr, "TestSemanticLoweringX87: %s: %s\n", instruction, reason);
            return;
        }
        // An unmasked exception is the #MF exit (the
        // differential tests skip the unmasked states)
        if ((directed.m_fcw & 0x3F) != 0x3F)
        {
            totals.m_unmasked++;
            return;
        }
        pointer = &directed;
        totals.m_directed++;
        trials = 4;
    }
    // The mnemonic: the first word of the instruction
    char mnemonic[32];
    size_t m = 0;
    while ((instruction[m] != 0) && (instruction[m] != ' ') && (m < sizeof(mnemonic) - 1))
    {
        mnemonic[m] = instruction[m];
        m++;
    }
    mnemonic[m] = 0;
    bool known = false;
    for (cList<cString>::iterator k = totals.m_mnemonics.begin();
         k != totals.m_mnemonics.end(); k++)
        known = known || (*k == cString(mnemonic));
    if (!known)
        totals.m_mnemonics.append(cString(mnemonic));
    totals.m_rows++;
    if (!runRow(instruction, bytes, pointer, trials, totals.m_counts))
        totals.m_mismatches++;
}

} // namespace

class TestObjectTestSemanticLoweringX87 : public cTestObject {
public:
    TestObjectTestSemanticLoweringX87() : m_failures(0)
    {
    }

    // The hand rows: the bytes and the text of each, 12 states
    void testRows(const X87LowerRow* rows, uint count, const char* title)
    {
        const uint failuresBefore = m_failures;
        X87Counts counts = { 0, 0, 0 };
        for (uint i = 0; i < count; i++)
        {
            cBuffer bytes;
            const char* hex = rows[i].m_hex;
            bytes = cBuffer(strlen(hex) / 2);
            for (uint b = 0; b < bytes.getSize(); b++)
            {
                char pair[3] = { hex[2 * b], hex[2 * b + 1], 0 };
                bytes[b] = (uint8)strtoul(pair, NULL, 16);
            }
            if (!runRow(rows[i].m_text, bytes, NULL, 12, counts))
                m_failures++;
        }
        char summary[256];
        snprintf(summary, sizeof(summary),
                 "%s: %u rows, %u native checks, %u helper exits, %u skipped, "
                 "%u mismatches", title, (unsigned)count,
                 (unsigned)counts.m_checks, (unsigned)counts.m_helperExits,
                 (unsigned)counts.m_skipped,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // The hand rows of known values: each runs against the interpreter (the
    // #MF row excepted) and its native result is the SDM's
    void testValues()
    {
        const uint failuresBefore = m_failures;
        X87RegisterMap map;
        static X87Observed observed;
        X87Counts counts = { 0, 0, 0 };
        const uint count = sizeof(gValueRows) / sizeof(gValueRows[0]);
        for (uint i = 0; i < count; i++)
        {
            const X87ValueRow& row = gValueRows[i];
            cBuffer bytes(strlen(row.m_hex) / 2);
            for (uint b = 0; b < bytes.getSize(); b++)
            {
                char pair[3] = { row.m_hex[2 * b], row.m_hex[2 * b + 1], 0 };
                bytes[b] = (uint8)strtoul(pair, NULL, 16);
            }
            static X87Directed directed;
            const char* reason = NULL;
            if (!parseAnnotation(row.m_annotation, row.m_text, directed, &reason))
            {
                fprintf(stderr, "TestSemanticLoweringX87: %s: %s\n", row.m_text, reason);
                m_failures++;
                continue;
            }
            observed.m_ran = false;
            const bool isTrap = (row.m_kind == VALUE_MF);
            if (!runRow(row.m_text, bytes, &directed, 4, counts, &observed, !isTrap) ||
                !observed.m_ran)
            {
                fprintf(stderr, "TestSemanticLoweringX87: %s: the row did not run\n",
                        row.m_text);
                m_failures++;
                continue;
            }
            const uint8* state = observed.m_state;
            bool isOk = true;
            switch (row.m_kind)
            {
            case VALUE_FPR:
            {
                const uint8* slot = state + map.getStateOffset(IA32_REG_FPR0 + row.m_where);
                isOk = (*(const uint64*)slot == row.m_value) &&
                       (*(const uint16*)(slot + 8) == row.m_signExponent);
                break;
            }
            case VALUE_MEMORY:
            {
                uint8 expected[10];
                for (uint b = 0; b < 8; b++)
                    expected[b] = (uint8)(row.m_value >> (8 * b));
                expected[8] = (uint8)row.m_signExponent;
                expected[9] = (uint8)(row.m_signExponent >> 8);
                isOk = memcmp(observed.m_memory + row.m_where, expected, row.m_bytes) == 0;
                break;
            }
            case VALUE_FLAGS:
            {
                const uint cf = state[map.getStateOffset(IA32_REG_CF)] & 1;
                const uint pf = state[map.getStateOffset(IA32_REG_PF)] & 1;
                const uint zf = state[map.getStateOffset(IA32_REG_ZF)] & 1;
                isOk = ((cf | (pf << 1) | (zf << 2)) == row.m_value);
                break;
            }
            case VALUE_MF:
            {
                const uint64 expected = (uint64)AMD64Lowering::EXIT_TRAP |
                    ((uint64)SemanticOperation::TRAP_FAULT << AMD64Lowering::EXIT_TRAP_KIND_SHIFT) |
                    ((uint64)16 << AMD64Lowering::EXIT_TRAP_NUMBER_SHIFT);
                isOk = (observed.m_reason == expected) && (observed.m_pc == ROW_ADDRESS);
                break;
            }
            }
            const uint32 status = *(const uint32*)(state +
                                    map.getStateOffset(IA32_REG_FPU_STATUS));
            if ((status & row.m_statusMask) != row.m_status)
                isOk = false;
            if (!isOk)
            {
                fprintf(stderr, "TestSemanticLoweringX87: %s: not the SDM value "
                        "(status %04x)\n", row.m_text, (unsigned)status);
                m_failures++;
            }
        }
        char summary[200];
        snprintf(summary, sizeof(summary),
                 "x87 lowering values: %u rows, %u native checks, %u mismatches",
                 (unsigned)count, (unsigned)counts.m_checks,
                 (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    // The two corpora: every line that assembles is a row. The directed lines
    // run from their annotation (4 sets of random integer registers), the
    // others from 12 generated states
    void testCorpus()
    {
        const uint failuresBefore = m_failures;
        X87CorpusTotals totals;
        totals.m_rows = 0;
        totals.m_directed = 0;
        totals.m_asmErrors = 0;
        totals.m_refused = 0;
        totals.m_unmasked = 0;
        totals.m_mismatches = 0;
        totals.m_counts.m_checks = 0;
        totals.m_counts.m_skipped = 0;
        totals.m_counts.m_helperExits = 0;
        cList<cString> edge;
        TESTS_ASSERT(readCorpusLines("semantics/corpus/x87_edge.asm", edge));
        for (cList<cString>::iterator l = edge.begin(); l != edge.end(); l++)
        {
            cString line = *l;
            cSArray<char> text = line.getASCIIstring();
            runCorpusLine(text.getBuffer(), 4, totals);
        }
        const uint edgeRows = totals.m_rows;
        cList<cString> ia32;
        TESTS_ASSERT(readCorpusLines("ia32/corpus/x87.asm", ia32));
        for (cList<cString>::iterator l = ia32.begin(); l != ia32.end(); l++)
        {
            cString line = *l;
            cSArray<char> text = line.getASCIIstring();
            runCorpusLine(text.getBuffer(), 12, totals);
        }
        char summary[400];
        snprintf(summary, sizeof(summary),
                 "x87 lowering corpus: %u rows (%u from x87_edge, %u directed, "
                 "%u unmasked not run), %u native checks, %u helper exits, %u "
                 "mnemonics, %u asm errors, %u refused, %u skipped (faults), "
                 "%u mismatches",
                 (unsigned)totals.m_rows, (unsigned)edgeRows,
                 (unsigned)totals.m_directed, (unsigned)totals.m_unmasked,
                 (unsigned)totals.m_counts.m_checks,
                 (unsigned)totals.m_counts.m_helperExits,
                 (unsigned)totals.m_mnemonics.length(),
                 (unsigned)totals.m_asmErrors, (unsigned)totals.m_refused,
                 (unsigned)totals.m_counts.m_skipped,
                 (unsigned)totals.m_mismatches);
        cout << summary << endl;
        m_failures += totals.m_mismatches + totals.m_refused;
        TESTS_ASSERT(totals.m_counts.m_checks >= kFloorChecks);
        TESTS_ASSERT(totals.m_mnemonics.length() >= kFloorMnemonics);
        TESTS_ASSERT(m_failures == failuresBefore);
    }

    virtual void test()
    {
        testRows(gMovementRows, sizeof(gMovementRows) / sizeof(gMovementRows[0]),
                 "x87 lowering movements");
        testRows(gArithmeticRows, sizeof(gArithmeticRows) / sizeof(gArithmeticRows[0]),
                 "x87 lowering arithmetic");
        testValues();
        testCorpus();
        cout << "SemanticLowering x87 tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The floors of the corpus run: the checks (rows times states) and the
    // distinct mnemonics
    static const uint kFloorChecks = 2000;
    static const uint kFloorMnemonics = 40;

    uint m_failures;
};

// Instance test object
TestObjectTestSemanticLoweringX87 g_globalTestSemanticLoweringX87;

#else // X87_TEST_NATIVE

// The native harness needs a host with executable memory (Linux x86-64)
class TestObjectTestSemanticLoweringX87 : public cTestObject {
public:
    virtual void test()
    {
        cout << "SemanticLowering x87 tests: skipped (needs Linux x86-64)" << endl;
    }
    virtual cString getName() { return __FILE__; }
};

TestObjectTestSemanticLoweringX87 g_globalTestSemanticLoweringX87;

#endif // X87_TEST_NATIVE
