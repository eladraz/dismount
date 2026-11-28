/*
 * TestSemanticLegalizerIA32SubRegisters.cpp
 *
 * Tests of the sub-register rule of the SemanticLegalizer on the IA-32 guest
 * (sub-registers): a write of al, ah or ax keeps the rest of its parent, so it is an
 * insert into the parent (parent = (parent & ~(m << o)) | (zext(v) << o)).
 *
 * Each row is one IA-32 instruction. Its bytes are checked by decoding them
 * (at eip = 0x401000) and comparing the text with the row text. The block is
 * lifted with SEGMENTS_FLAT (as reforge does), copied, and the copy is
 * rewritten by expandSubRegisters(). Both blocks run in the SemanticInterpreter
 * from the same states: the row's own setup, then six generated states. The
 * exit reason, the next address, the trap, every register and the written
 * memory must be equal. The hand-checked rows also pin the reference: their
 * expected state is asserted on the rewritten block's run.
 *
 * x87: the x87 status fields of odd widths (fpu_top, 3 bits at offset 11;
 * fpu_c0..3, 1 bit) and the tag byte are rewritten too. Each x87 row runs on
 * eight generated x87 states (random TOP, random tag subset, the x87 edge
 * values, cw 0x027F or 0x037F) and the hand checks pin fld1, fnstsw and fincstp.
 *
 * Refusals: an MMX register (a 64 bit field of an 80 bit parent) is refused,
 * and the block the rule was given is unchanged.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
// After the precompiled header: MSVC ignores everything above it
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/hash.h"
#include "xStl/data/list.h"
#include "xStl/data/sarray.h"
#include "xStl/exceptions.h"
#include "xStl/stream/ioStream.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/../../tests/tests.h"

#include "dismount/Opcode.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/semantics/SemanticBlock.h"
#include "dismount/semantics/SemanticInstruction.h"
#include "dismount/semantics/SemanticOperand.h"
#include "dismount/semantics/SemanticType.h"
#include "dismount/semantics/SemanticInterpreter.h"
#include "dismount/semantics/SemanticLegalizer.h"

using namespace ia32dis;

namespace {

// The address of the rows, and the bytes of the row memory
const uint64 ROW_ADDRESS = 0x401000;
const uint64 DATA_ADDRESS = 0x200000;
const uint PRESET_SIZE = 0x1100;

// One row: the bytes (dismount_cli asm --bits 32), the text dismount_cli dis
// prints (trailing blanks left out), the start state of a hand-checked row and
// the state after the rewritten block (both "" when there is none). A state is
// "name=value" tokens: the 32 bit registers (eax..edi), and the flags CF PF AF
// ZF SF DF OF as 0 or 1. The flags and registers which a row doesn't list are
// not checked.
struct IA32SubRegisterRow {
    const char* m_hex;
    const char* m_text;
    const char* m_setup;
    const char* m_expected;
};

const IA32SubRegisterRow gRows[] = {
    { "b012", "mov al, 12h", "eax=aabbccdd", "eax=aabbcc12" },
    { "b434", "mov ah, 34h", "eax=aabbccdd", "eax=aabb34dd" },
    { "66b87856", "mov ax, 5678h", "eax=aabbccdd", "eax=aabb5678" },
    { "88c7", "mov bh, al", "eax=000000ee ebx=11223344", "ebx=1122ee44" },
    { "88e0", "mov al, ah", "", "" },
    { "86e0", "xchg ah, al", "eax=12345678", "eax=12347856" },
    { "80c401", "add ah, 01h", "eax=1234ff00", "eax=12340000 CF=1 ZF=1" },
    { "6640", "inc ax", "eax=1234ffff", "eax=12340000 ZF=1" },
    { "0f92c0", "setb al", "", "" },
    { "0f95c4", "setnz ah", "", "" },
    { "0fb6c4", "movzx eax, ah", "eax=1234abcd", "eax=000000ab" },
    { "f6e3", "mul bl", "eax=aabbcc10 ebx=10", "eax=aabb0100" },
    { "f6f3", "div bl", "", "" },
    { "9f", "lahf", "eax=0 CF=1 PF=1 AF=1 ZF=1 SF=1", "eax=0000d700" },
    { "9e", "sahf", "", "" },
    { "6698", "cbw", "eax=12345680", "eax=1234ff80" },
    { "6699", "cwd", "", "" },
    { "d7", "xlatb", "", "" },
    { "668b06", "mov ax, word ptr [esi]", "", "" },
    { "ac", "lodsb", "", "" },
    { "d2e4", "shl ah, cl", "", "" },
    { "6693", "xchg ax, bx", "", "" },
    { "6658", "pop ax", "", "" },
    { "6650", "push ax", "", "" },
    { "0fb0d5", "cmpxchg ch, dl", "", "" },
    { "8a7601", "mov dh, byte ptr [esi + 01h]", "", "" },
    { "8826", "mov byte ptr [esi], ah", "", "" },
    { "f6dd", "neg ch", "", "" },
    { "666bc303", "imul ax, bx, 03h", "", "" },
    { "28f2", "sub dl, dh", "", "" },
    { "664b", "dec bx", "", "" },
    { "66c1c004", "rol ax, 04h", "", "" },
    { "d0d7", "rcl bh, 1", "", "" },
    { "d2fe", "sar dh, cl", "", "" },
    { "d40a", "aam 0Ah", "", "" },
    { "d50a", "aad 0Ah", "", "" },
    { "27", "daa", "", "" },
    { "0fc0dc", "xadd ah, bl", "", "" },
    { "660fbcc3", "bsf ax, bx", "", "" },
    { "660f42c3", "cmovb ax, bx", "", "" },
    { "f6e9", "imul cl", "", "" },
    { "66f7f9", "idiv cx", "", "" },
};

// The x87 rows: the x87 fields of the status word and the tag byte
struct IA32X87Row {
    const char* m_hex;
    const char* m_text;
};

const IA32X87Row gX87Rows[] = {
    { "d9e8", "fld1" },
    { "ddd8", "fstp st0" },
    { "d9c9", "fxch st1" },
    { "d9f7", "fincstp" },
    { "d9f6", "fdecstp" },
    { "dfe0", "fnstsw ax" },
        { "d8d1", "fcom st1" },
    { "dbe3", "fninit" },
    { "dde1", "fucom st1" },
};

const char* const kGprNames[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp",
                                   "esi", "edi" };
const char* const kFlagNames[7] = { "CF", "PF", "AF", "ZF", "SF", "DF", "OF" };

// The edge values of a general register (half the generated states)
const uint32 kEdges[13] = { 0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000,
                            0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
                            0xaabbccdd };

// The start state of a run. The registers are indexed by the register ids
// IA32_REG_EAX.. (the order of kGprNames), the flags by IA32_REG_CF..
struct IA32TestState {
    uint32 m_gpr[8];
    uint m_flags[7];
    bool m_hasPreset;
    uint8 m_preset[PRESET_SIZE];
    // The x87 state (m_hasX87): the control word, the status word with TOP,
    // the abridged tag, and the eight 80 bit registers by physical number
    bool m_hasX87;
    uint32 m_control;
    uint32 m_status;
    uint32 m_tag;
    uint64 m_significand[8];
    uint32 m_signExponent[8];

    IA32TestState() : m_hasPreset(false), m_hasX87(false), m_control(0x037F),
                      m_status(0), m_tag(0)
    {
        memset(m_gpr, 0, sizeof(m_gpr));
        memset(m_flags, 0, sizeof(m_flags));
        memset(m_preset, 0, sizeof(m_preset));
        memset(m_significand, 0, sizeof(m_significand));
        memset(m_signExponent, 0, sizeof(m_signExponent));
        m_gpr[4] = 0x00100000;   // esp
        m_gpr[6] = (uint32)DATA_ADDRESS;   // esi
        m_gpr[7] = (uint32)DATA_ADDRESS;   // edi
    }
};

// The memory of a run: every address is accessible, zero unless written
class IA32TestMemory : public SemanticMemory {
public:
    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            buffer[i] = getByte(address + i);
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            set(address + i, buffer[i]);
        return true;
    }

    uint8 getByte(uint64 address) const
    {
        return m_bytes.hasKey(address) ? m_bytes[address] : 0;
    }

    void set(uint64 address, uint8 value)
    {
        if (m_bytes.hasKey(address))
            m_bytes[address] = value;
        else
            m_bytes.append(address, value);
    }

    cList<uint64> getAddresses() const
    {
        return m_bytes.keys();
    }

private:
    cHash<uint64, uint8> m_bytes;
};

// The value of a hexadecimal digit string (no prefix, up to 16 digits)
uint64 parseHexValue(const char* text)
{
    uint64 value = 0;
    for (const char* p = text; *p != 0; p++)
    {
        const char c = *p;
        uint digit = 0;
        if ((c >= '0') && (c <= '9'))
            digit = (uint)(c - '0');
        else if ((c >= 'a') && (c <= 'f'))
            digit = (uint)(c - 'a' + 10);
        else if ((c >= 'A') && (c <= 'F'))
            digit = (uint)(c - 'A' + 10);
        else
            break;
        value = (value << 4) | digit;
    }
    return value;
}

// Return the bit of an IA-32 flag register, or the 32 bit general register
// index, of a name. Return false for an unknown name
bool findGpr(const char* name, uint& index)
{
    for (uint i = 0; i < 8; i++)
    {
        if (strcmp(name, kGprNames[i]) == 0)
        {
            index = i;
            return true;
        }
    }
    return false;
}

bool findFlag(const char* name, uint& index)
{
    for (uint i = 0; i < 7; i++)
    {
        if (strcmp(name, kFlagNames[i]) == 0)
        {
            index = i;
            return true;
        }
    }
    return false;
}

// Apply the "name=value" tokens of a setup to the state. Return false for a
// token which is not a register or a flag
bool parseSetup(const char* setup, IA32TestState& state)
{
    char buffer[256];
    strncpy(buffer, setup, sizeof(buffer) - 1);
    buffer[sizeof(buffer) - 1] = 0;
    bool isKnown = true;
    for (char* token = strtok(buffer, " "); token != NULL;
         token = strtok(NULL, " "))
    {
        char* equals = strchr(token, '=');
        if (equals == NULL)
            return false;
        *equals = 0;
        const uint64 value = parseHexValue(equals + 1);
        uint index = 0;
        if (findGpr(token, index))
            state.m_gpr[index] = (uint32)value;
        else if (findFlag(token, index))
            state.m_flags[index] = (uint)value;
        else
            isKnown = false;
    }
    return isKnown;
}

// The generated state k of a row: the GPRs from the edge values or at random,
// esp fixed, esi and edi in the data area, the flags at random (DF = 0), and
// the data area at random
void generateState(uint64 seed, IA32TestState& state)
{
    uint64 s = seed;
    // xorshift64 (the seed is never 0: it is the crc of the row plus k, plus 1)
    for (uint i = 0; i < 4; i++)
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
    }
    for (uint i = 0; i < 8; i++)
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        if (i == 4)
            continue;   // esp
        if (i == 6 || i == 7)
        {
            state.m_gpr[i] = (uint32)(DATA_ADDRESS + (s & 0xfff));
            continue;
        }
        if ((s & 1) != 0)
            state.m_gpr[i] = kEdges[(s >> 8) % 13];
        else
            state.m_gpr[i] = (uint32)(s >> 16);
    }
    for (uint i = 0; i < 7; i++)
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        state.m_flags[i] = (i == 5) ? 0 : (uint)((s >> 20) & 1);   // DF = 0
    }
    state.m_hasPreset = true;
    for (uint i = 0; i < PRESET_SIZE; i++)
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        state.m_preset[i] = (uint8)(s >> 24);
    }
}

// The next value of an xorshift64 generator (the state is never 0)
uint64 nextRandom(uint64& s)
{
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

// A generated x87 state of a row: the general state of generateState() and
// the x87 part. The edge values are the ones of the x87 rule (zeros, ones,
// denormal, max, infinities, quiet and signaling NaNs); the control word is
// 0x027F or 0x037F (all exceptions masked), the status word has TOP and
// C0..C3 at random with no exception flag, and the tag is a random subset
void generateX87State(uint64 seed, IA32TestState& state)
{
    generateState(seed, state);
    uint64 s = seed * 0x9e3779b97f4a7c15ULL + 0x2545f4914f6cdd1dULL;
    if (s == 0)
        s = 1;
    nextRandom(s);
    nextRandom(s);
    // The edge pairs (sign and exponent, significand)
    const uint32 signExponents[9] = { 0x0000, 0x8000, 0x3FFF, 0xBFFF, 0x0000,
                                      0x7FFE, 0x7FFF, 0x7FFF, 0x7FFF };
    const uint64 significands[9] = { 0, 0, 0x8000000000000000ULL,
                                    0x8000000000000000ULL, 1,
                                    0xFFFFFFFFFFFFFFFFULL, 0x8000000000000000ULL,
                                    0xC000000000000000ULL,
                                    0xA000000000000001ULL };
    state.m_hasX87 = true;
    state.m_control = ((nextRandom(s) & 1) != 0) ? 0x027F : 0x037F;
    {
        // C0..C3 (bits 8, 9, 10, 14) and TOP (bits 11-13) at random
        const uint64 r = nextRandom(s);
        state.m_status = (uint32)(((r >> 0) & 1) << 8) |
                         (uint32)(((r >> 1) & 1) << 9) |
                         (uint32)(((r >> 2) & 1) << 10) |
                         (uint32)(((r >> 3) & 1) << 14) |
                         (uint32)(((r >> 4) & 7) << 11);
    }
    state.m_tag = (uint32)(nextRandom(s) & 0xFF);
    for (uint i = 0; i < 8; i++)
    {
        const uint64 r = nextRandom(s);
        if ((r & 3) == 0)
        {
            const uint e = (uint)((r >> 8) % 9);
            state.m_signExponent[i] = signExponents[e];
            state.m_significand[i] = significands[e];
        } else
        {
            // A normal: the exponent near 1, the significand with its top bit
            state.m_signExponent[i] = (uint32)(((r >> 16) & 1) << 15) |
                                      (uint32)(0x3FF0 + ((r >> 20) & 0x1F));
            state.m_significand[i] = nextRandom(s) | 0x8000000000000000ULL;
        }
    }
}

// Put the start state into an interpreter
void applyState(SemanticInterpreter& interpreter, const IA32TestState& state)
{
    for (uint i = 0; i < 8; i++)
        interpreter.setRegister(IA32_REG_EAX + i, SemanticValue(state.m_gpr[i]));
    for (uint i = 0; i < 7; i++)
        interpreter.setRegister(IA32_REG_CF + i, SemanticValue(state.m_flags[i]));
    interpreter.setRegister(IA32_REG_EIP, SemanticValue(ROW_ADDRESS));
    if (!state.m_hasX87)
        return;
    interpreter.setRegister(IA32_REG_FPU_CONTROL, SemanticValue(state.m_control));
    interpreter.setRegister(IA32_REG_FPU_STATUS, SemanticValue(state.m_status));
    interpreter.setRegister(IA32_REG_FPU_TAG, SemanticValue(state.m_tag));
    for (uint i = 0; i < 8; i++)
    {
        SemanticValue value(state.m_significand[i]);
        value.setWord(1, state.m_signExponent[i]);
        interpreter.setRegister(IA32_REG_FPR0 + i, value);
    }
}

// Set the preset data of a state in a memory
void applyPreset(IA32TestMemory& memory, const IA32TestState& state)
{
    if (!state.m_hasPreset)
        return;
    for (uint i = 0; i < PRESET_SIZE; i++)
        memory.set(DATA_ADDRESS + i, state.m_preset[i]);
}

// Return true if two memories hold the same bytes (zero when unwritten)
bool sameMemory(const IA32TestMemory& a, const IA32TestMemory& b)
{
    const cList<uint64> keysA = a.getAddresses();
    for (cList<uint64>::iterator k = keysA.begin(); k != keysA.end(); k++)
    {
        if (a.getByte(*k) != b.getByte(*k))
            return false;
    }
    const cList<uint64> keysB = b.getAddresses();
    for (cList<uint64>::iterator k = keysB.begin(); k != keysB.end(); k++)
    {
        if (a.getByte(*k) != b.getByte(*k))
            return false;
    }
    return true;
}

// Return true if every register (the full ones, the sub-registers, the flags
// and the x87 and vector ones) holds the same words in both interpreters
bool sameRegisters(SemanticInterpreter& a, SemanticInterpreter& b)
{
    for (uint r = 0; r <= IA32_REG_DR7; r++)
    {
        const SemanticValue va = a.getRegister(r);
        const SemanticValue vb = b.getRegister(r);
        for (uint w = 0; w < SemanticValue::WORDS_COUNT; w++)
        {
            if (va.getWord(w) != vb.getWord(w))
                return false;
        }
    }
    return true;
}

// Return true if an operand of the instruction is an IA-32 sub-register
// (the rule removes all of them)
bool isSubRegisterOperand(const ArchitectureDescription& architecture,
                          const SemanticOperand& operand)
{
    if (operand.getKind() != SemanticOperand::KIND_REGISTER)
        return false;
    if ((operand.getIndex() < IA32_REG_AX) ||
        (operand.getIndex() > IA32_REG_BH))
        return false;
    return architecture.getRegister(operand.getIndex()).m_parent !=
           ArchitectureRegister::NO_PARENT;
}

// Return true if the block has a sub-register operand
bool hasSubRegister(const ArchitectureDescription& architecture,
                    const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        if (isSubRegisterOperand(architecture, (*i).getDestination()))
            return true;
        for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
        {
            if (isSubRegisterOperand(architecture, (*i).getSource(s)))
                return true;
        }
    }
    return false;
}

// Return true if the block has an OP_OR into a general register: the insert
// of a sub-register write which keeps its parent
bool hasInsert(const ArchitectureDescription& architecture,
               const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        const SemanticOperand& destination = (*i).getDestination();
        if (((*i).getOperation() == SemanticOperation::OP_OR) &&
            (destination.getKind() == SemanticOperand::KIND_REGISTER) &&
            (architecture.getRegister(destination.getIndex()).m_file ==
             ArchitectureRegister::FILE_GENERAL))
            return true;
    }
    return false;
}

// Return true if a source of the block is an 8 bit sub-register at offset 8
// (ah, ch, dh, bh)
bool readsOffset8(const ArchitectureDescription& architecture,
                  const SemanticBlock& block)
{
    const cList<SemanticInstruction>& instructions = block.getInstructions();
    for (cList<SemanticInstruction>::iterator i = instructions.begin();
         i != instructions.end(); i++)
    {
        for (uint s = 0; s < SemanticInstruction::MAX_SOURCES; s++)
        {
            const SemanticOperand& source = (*i).getSource(s);
            if (source.getKind() != SemanticOperand::KIND_REGISTER)
                continue;
            const ArchitectureRegister& reg =
                                architecture.getRegister(source.getIndex());
            if ((reg.m_parent != ArchitectureRegister::NO_PARENT) &&
                (reg.m_bitOffset == 8))
                return true;
        }
    }
    return false;
}

// The operations and the temporaries of a block: a refused rewrite leaves
// them as they were
bool sameBlock(const SemanticBlock& a, const SemanticBlock& b)
{
    const cList<SemanticInstruction>& ia = a.getInstructions();
    const cList<SemanticInstruction>& ib = b.getInstructions();
    if (ia.length() != ib.length())
        return false;
    for (cList<SemanticInstruction>::iterator x = ia.begin(), y = ib.begin();
         x != ia.end(); x++, y++)
    {
        if (((*x).getOperation() != (*y).getOperation()) ||
            !((*x).getDestination() == (*y).getDestination()))
            return false;
    }
    return (a.getGuestInstructions().length() ==
            b.getGuestInstructions().length()) &&
           (a.getTemporariesCount() == b.getTemporariesCount());
}

// Return the crc32 of a text (the seed of the generated states)
uint32 crc32Of(const char* text)
{
    uint32 crc = 0xffffffff;
    for (const char* p = text; *p != 0; p++)
    {
        crc ^= (uint8)*p;
        for (uint bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
    }
    return ~crc;
}

// The address of the rows, as a ProcessorAddress
ProcessorAddress rowAddress()
{
    return ProcessorAddress(ProcessorAddress::PROCESSOR_32, ROW_ADDRESS);
}

// Return true if the (wide) text of an exception or a string contains 'what'
bool containsText(const character* text, const char* what)
{
    const cString copy(text == NULL ? XSTL_STRING("") : text);
    cSArray<char> ascii = copy.getASCIIstring();
    return strstr(ascii.getBuffer(), what) != NULL;
}

// Copy the text of a formatter without its trailing blanks
void trimmedCopy(const char* text, char* out, uint size)
{
    strncpy(out, text, size - 1);
    out[size - 1] = 0;
    size_t length = strlen(out);
    while ((length > 0) && (out[length - 1] == ' '))
        out[--length] = 0;
}

// Decode a row's bytes (at ROW_ADDRESS) and return the text of the opcode
// and the opcode itself. Return false if the bytes don't decode to the row
bool decodeRow(const char* hex, const char* text, OpcodePtr& opcode,
               uint& size)
{
    cBuffer bytes(strlen(hex) / 2);
    for (uint i = 0; i < bytes.getSize(); i++)
    {
        char pair[3] = { hex[2 * i], hex[2 * i + 1], 0 };
        bytes[i] = (uint8)parseHexValue(pair);
    }
    cMemoryStream stream(bytes);
    const ProcessorAddress address = rowAddress();
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            OpcodeSubsystems::DISASSEMBLER_INTEL_32,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true, address);
    opcode = disassembler->next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr fr = disassembler->getOpcodeFormat(opcode, formatter);
    const cString formatted = fr->string();
    cSArray<char> ascii = formatted.getASCIIstring();
    char actual[128];
    char expected[128];
    trimmedCopy(ascii.getBuffer(), actual, sizeof(actual));
    trimmedCopy(text, expected, sizeof(expected));
    size = opcode->getOpcodeSize();
    return (strcmp(actual, expected) == 0) && (size == bytes.getSize());
}

} // namespace

class TestObjectTestSemanticLegalizerIA32SubRegisters : public cTestObject {
public:
    TestObjectTestSemanticLegalizerIA32SubRegisters() : m_failures(0)
    {
    }

    // Report a mismatch of a row and count it
    void fail(const char* text, const char* message)
    {
        fprintf(stderr, "TestSemanticLegalizerIA32SubRegisters: %s [%s]: %s\n",
                text, __FILE__, message);
        m_failures++;
    }

    // Check the expected state of a hand-checked row: "name=value" tokens of
    // the interpreter's registers and flags
    void checkExpected(SemanticInterpreter& interpreter, const char* expected,
                       const char* text)
    {
        char buffer[256];
        strncpy(buffer, expected, sizeof(buffer) - 1);
        buffer[sizeof(buffer) - 1] = 0;
        for (char* token = strtok(buffer, " "); token != NULL;
             token = strtok(NULL, " "))
        {
            char* equals = strchr(token, '=');
            if (equals == NULL)
            {
                fail(text, "bad expected token");
                return;
            }
            *equals = 0;
            const uint64 value = parseHexValue(equals + 1);
            uint index = 0;
            uint id = 0;
            if (findGpr(token, index))
                id = IA32_REG_EAX + index;
            else if (findFlag(token, index))
                id = IA32_REG_CF + index;
            else
            {
                fail(text, "unknown expected register");
                return;
            }
            if (interpreter.getRegister(id).getWord(0) != value)
                fail(text, "the rewritten block gives the wrong state");
        }
    }

    // Run the block and its rewrite from one state and compare them. When
    // expected is not NULL, the rewrite's run is checked against it
    void runPair(const ArchitectureDescriptionPtr& architecture,
                 const SemanticBlock& block, const SemanticBlock& copy,
                 const IA32TestState& state, const char* text,
                 const char* expected)
    {
        IA32TestMemory memoryA;
        IA32TestMemory memoryB;
        applyPreset(memoryA, state);
        applyPreset(memoryB, state);
        SemanticInterpreter a(architecture, memoryA);
        SemanticInterpreter b(architecture, memoryB);
        applyState(a, state);
        applyState(b, state);
        const SemanticInterpreter::ExitReason reasonA = a.run(block);
        const SemanticInterpreter::ExitReason reasonB = b.run(copy);
        if (reasonA != reasonB)
            fail(text, "the exit reason differs");
        else if (a.getNextAddress() != b.getNextAddress())
            fail(text, "the next address differs");
        else if (a.getTrapNumber() != b.getTrapNumber())
            fail(text, "the trap number differs");
        else if (!sameRegisters(a, b))
            fail(text, "a register differs");
        else if (!sameMemory(memoryA, memoryB))
            fail(text, "the written memory differs");
        else if ((expected != NULL) && (expected[0] != 0))
            checkExpected(b, expected, text);
    }

    // The sub-register rule on every row: the bytes decode to the row text,
    // the rewrite leaves no sub-register operand, and both blocks agree on
    // seven states (the row's own, then six generated)
    void testRows(uint& rows, uint& states, uint& inserts, uint& offset8)
    {
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        const ArchitectureDescriptionPtr architecture = lifter.getArchitecture();
        SemanticLegalizer legalizer(architecture, architecture);
        const uint rowsCount = sizeof(gRows) / sizeof(gRows[0]);
        for (uint r = 0; r < rowsCount; r++)
        {
            const IA32SubRegisterRow& row = gRows[r];
            OpcodePtr opcode;
            uint size = 0;
            if (!decodeRow(row.m_hex, row.m_text, opcode, size))
            {
                fail(row.m_text, "the bytes do not decode to the row text");
                continue;
            }

            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            lifter.lift(opcode, block);
            block.setFallThroughAddress(rowAddress() + size);
            SemanticBlock copy(block);
            try
            {
                legalizer.expandSubRegisters(copy);
            } catch (cException&)
            {
                fail(row.m_text, "expandSubRegisters() refused the row");
                continue;
            }
            if (hasSubRegister(*architecture, copy))
                fail(row.m_text, "a sub-register operand is left");
            if (hasInsert(*architecture, copy))
                inserts++;
            if (readsOffset8(*architecture, block))
                offset8++;

            IA32TestState rowState;
            if (!parseSetup(row.m_setup, rowState))
                fail(row.m_text, "bad setup");
            runPair(architecture, block, copy, rowState, row.m_text,
                    row.m_expected);
            states++;
            const uint32 seed = crc32Of(row.m_text);
            for (uint k = 0; k < 6; k++)
            {
                IA32TestState generated;
                generateState((uint64)seed + k + 1, generated);
                runPair(architecture, block, copy, generated, row.m_text, NULL);
                states++;
            }
            rows++;
        }
    }

    // The x87 rows: the rule on the x87 fields, from eight generated x87
    // states each, then the hand checks of fld1, fnstsw and fincstp
    void testX87Rows(uint& rows, uint& states)
    {
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        const ArchitectureDescriptionPtr architecture = lifter.getArchitecture();
        SemanticLegalizer legalizer(architecture, architecture);
        const uint rowsCount = sizeof(gX87Rows) / sizeof(gX87Rows[0]);
        for (uint r = 0; r < rowsCount; r++)
        {
            const IA32X87Row& row = gX87Rows[r];
            OpcodePtr opcode;
            uint size = 0;
            if (!decodeRow(row.m_hex, row.m_text, opcode, size))
            {
                fail(row.m_text, "the bytes do not decode to the row text");
                continue;
            }
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            lifter.lift(opcode, block);
            block.setFallThroughAddress(rowAddress() + size);
            SemanticBlock copy(block);
            try
            {
                legalizer.expandSubRegisters(copy);
                legalizer.widenNarrowValues(copy);
            } catch (cException&)
            {
                fail(row.m_text, "the x87 rule refused the row");
                continue;
            }
            if (hasSubRegister(*architecture, copy))
                fail(row.m_text, "a sub-register operand is left");
            const uint32 seed = crc32Of(row.m_text);
            for (uint k = 0; k < 8; k++)
            {
                IA32TestState generated;
                generateX87State((uint64)seed + k + 1, generated);
                runPair(architecture, block, copy, generated, row.m_text, NULL);
                states++;
            }
            rows++;
        }
        checkX87Hand(architecture, legalizer);
    }

    // The hand-checked x87 rows, on the rewritten block: fld1 from TOP 0 with
    // an empty stack (TOP 7, tag bit 7, ST(0) = 1.0 in physical 7), fnstsw
    // ax with the status 0x3800 (ax = 0x3800), and fincstp from TOP 7 (TOP 0)
    void checkX87Hand(const ArchitectureDescriptionPtr& architecture,
                      SemanticLegalizer& legalizer)
    {
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        struct Hand {
            const char* m_hex;
            const char* m_text;
            uint m_top;
            uint m_tag;
            uint m_status;
        } hands[3] = {
            { "d9e8", "fld1", 0, 0, 0 },
            { "dfe0", "fnstsw ax", 7, 0, 0x3800 },
            { "d9f7", "fincstp", 7, 0, 0 },
        };
        for (uint h = 0; h < 3; h++)
        {
            OpcodePtr opcode;
            uint size = 0;
            if (!decodeRow(hands[h].m_hex, hands[h].m_text, opcode, size))
            {
                fail(hands[h].m_text, "the bytes do not decode to the row text");
                continue;
            }
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            lifter.lift(opcode, block);
            block.setFallThroughAddress(rowAddress() + size);
            legalizer.expandSubRegisters(block);
            legalizer.widenNarrowValues(block);

            IA32TestState state;
            state.m_hasX87 = true;
            state.m_control = 0x037F;
            state.m_status = (uint32)(hands[h].m_top << 11) | hands[h].m_status;
            state.m_tag = hands[h].m_tag;
            IA32TestMemory memory;
            SemanticInterpreter b(architecture, memory);
            applyState(b, state);
            b.run(block);
            const uint top = (uint)((b.getRegister(IA32_REG_FPU_STATUS).getWord(0) >> 11) & 7);
            const uint tag = (uint)b.getRegister(IA32_REG_FPU_TAG).getWord(0);
            const uint status = (uint)b.getRegister(IA32_REG_FPU_STATUS).getWord(0);
            const uint64 ax = b.getRegister(IA32_REG_EAX).getWord(0) & 0xFFFF;
            if (h == 0)
            {
                // fld1: TOP 7, tag bit 7 valid, ST(0) = 3FFF:8000000000000000
                if (top != 7)
                    fail(hands[h].m_text, "fld1 does not set TOP = 7");
                if (tag != 0x80)
                    fail(hands[h].m_text, "fld1 does not set the tag bit of fpr7");
                if (b.getRegister(IA32_REG_FPR0 + 7).getWord(0) != 0x8000000000000000ULL ||
                    (b.getRegister(IA32_REG_FPR0 + 7).getWord(1) & 0xFFFF) != 0x3FFF)
                    fail(hands[h].m_text, "fld1 does not write 1.0 to fpr7");
            } else if (h == 1)
            {
                if (ax != 0x3800)
                    fail(hands[h].m_text, "fnstsw ax does not give ax = 0x3800");
            } else
            {
                if (top != 0)
                    fail(hands[h].m_text, "fincstp from TOP 7 does not give TOP 0");
                if ((status & 0x3800) != 0)
                    fail(hands[h].m_text, "fincstp leaves TOP in the status word");
            }
        }
    }

    // A refused rewrite throws, and the block it was given is unchanged
    void testRefusals()
    {
        IA32SemanticLifter lifter(OpcodeSubsystems::DISASSEMBLER_INTEL_32,
                                  IA32SemanticLifter::SEGMENTS_FLAT);
        const ArchitectureDescriptionPtr architecture = lifter.getArchitecture();
        SemanticLegalizer legalizer(architecture, architecture);

        // A 64 bit write of mm0 (a field of an 80 bit parent) is refused
        {
            SemanticBlock block(OpcodeSubsystems::DISASSEMBLER_INTEL_32);
            block.append(SemanticInstruction(SemanticOperation::OP_MOVE,
                    SemanticType::integer(64),
                    SemanticOperand::registerOperand(IA32_REG_MM0,
                                                     SemanticType::integer(64)),
                    SemanticOperand::immediate(1, SemanticType::integer(64))));
            const SemanticBlock before(block);
            bool isRefused = false;
            try
            {
                legalizer.expandSubRegisters(block);
            } catch (cException& e)
            {
                isRefused = true;
                if (!containsText(e.getMessage(), "mm0"))
                    fail("mm0", "the refusal does not name mm0");
            }
            if (!isRefused)
                fail("mm0", "mm0 was not refused");
            if (!sameBlock(block, before))
                fail("mm0", "the refused block was changed");
        }
    }

    virtual void test()
    {
        const uint failuresBefore = m_failures;
        uint rows = 0;
        uint states = 0;
        uint inserts = 0;
        uint offset8 = 0;
        testRows(rows, states, inserts, offset8);
        uint x87Rows = 0;
        uint x87States = 0;
        testX87Rows(x87Rows, x87States);
        testRefusals();

        char summary[256];
        snprintf(summary, sizeof(summary),
                 "IA-32 sub-register rows: %u rows, %u states, %u with an "
                 "insert, %u reading at offset 8, %u mismatches",
                 (unsigned)rows, (unsigned)states, (unsigned)inserts,
                 (unsigned)offset8, (unsigned)(m_failures - failuresBefore));
        cout << summary << endl;
        snprintf(summary, sizeof(summary),
                 "IA-32 x87 sub-register rows: %u rows, %u states",
                 (unsigned)x87Rows, (unsigned)x87States);
        cout << summary << endl;
        TESTS_ASSERT(x87Rows == sizeof(gX87Rows) / sizeof(gX87Rows[0]));
        TESTS_ASSERT(rows >= kFloorRows);
        TESTS_ASSERT(inserts >= kFloorInserts);
        TESTS_ASSERT(offset8 >= kFloorOffset8);
        TESTS_ASSERT(m_failures == failuresBefore);
        cout << "SemanticLegalizer IA-32 sub-register tests passed" << endl;
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }

private:
    // The floors of the rows (measured: 42 rows, 38 with an insert, 14 reading
    // at offset 8)
    static const uint kFloorRows = 40;
    static const uint kFloorInserts = 20;
    static const uint kFloorOffset8 = 6;

    uint m_failures;
};

// Instance test object
TestObjectTestSemanticLegalizerIA32SubRegisters g_globalTestSemanticLegalizerIA32SubRegisters;
