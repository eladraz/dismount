/*
 * dismount_cli.cpp
 *
 * Line-oriented driver over libdismount for the IA-32 compatibility tests
 * (see TEST_PLAN.md) and the semantics tests (tests/semantics/TEST_PLAN.md).
 * Reads stdin, writes one record per input line to stdout.
 *
 *   dismount_cli asm [--bits 16|32|64] each line: one instruction (nasm syntax,
 *                                     ';' comments allowed)
 *                                     -> "OK <hex bytes>" | "ERR <message> [file]"
 *   dismount_cli dis [--bits 16|32|64] each line: hex bytes of one instruction
 *                                     -> "OK <len> <text>" |
 *                                        "INVALID <len> <text>" |
 *                                        "ERR <message>"
 *   dismount_cli run [--bits 16|32|64] each line: "<hex bytes of one instruction>
 *                                     ; eax=.. ecx=.. edx=.. ebx=.. esp=..
 *                                       ebp=.. esi=.. edi=.. eip=.. eflags=.."
 *                                     (hex numbers; more tokens select the
 *                                     segments, the x87 and SSE state and
 *                                     the memory; in 64 bit mode rax..r15, rip,
 *                                     fs_base, gs_base, xmm0..xmm15 and 64 bit
 *                                     addresses). Executes the instruction
 *                                     as the semantic IR of the lifter, see
 *                                     "State v2" in tests/semantics/TEST_PLAN.md
 *                                     -> "OK exit=<exit> undef=<eflags bits>
 *                                        fundef=<fsw bits> eax=.. ... eip=..
 *                                        eflags=.. cs=.. ... mem=.." |
 *                                        "ERR <message>"
 *   dismount_cli cpuinfo              host x86 feature flags (Linux names)
 *
 * A64 emitter: dismount_cli a64emit [--count]  the words of the A64Emitter
 *                                     vector tables, one line per instruction
 *                                     "<llvm text>\t<word hex>" (see
 *                                     runA64Emit and tests/arm/tools/a64_golden.py)
 * RV64 emitter: dismount_cli rv64emit [--count]  the same for the RV64Emitter
 *                                     vector tables (tests/riscv) with
 *                                     RiscvFeatureSet::all() (see runRv64Emit
 *                                     and tests/riscv/tools/rv64_golden.py)
 * ARM: --arch a32|t32|a64 (instead of --bits) selects the instruction set and
 * --mattr <llvm feature list> the features of the target (default: all of
 * them; "none" resets to the base, "+lse,-sve" adds and removes, see
 * ArmFeatureSet::parse). See tests/arm/TEST_PLAN.md:
 *   dismount_cli dis --arch a64       each line: [@<hex address> ]<hex word>
 *                                     (T32: the hex of the halfwords, "eb01 0002"
 *                                     or "eb010002", "1888" for 16 bits)
 *                                     -> "OK <size> <text>" | "INVALID <size>" |
 *                                        "ERR <message>"
 *   dismount_cli asm --arch a64       each line: [@<hex address> ]<instruction>
 *                                     -> "OK <hex bytes>" | "ERR <message>"
 *   dismount_cli run --arch a64       each line: "<hex bytes of the code> ; x0=.. sp=..
 *                                     pc=.. nzcv=.. v0=.. mem=.." (a32 / t32:
 *                                     r0..r12 sp lr pc apsr fpscr q0..q15).
 *                                     Executes the instructions as the IR of
 *                                     the lifter, see "The run protocol" in
 *                                     tests/arm/semantics/TEST_PLAN.md
 *                                     -> "OK exit=<exit> x0=.. ... mem=.." |
 *                                        "ERR <message>"
 *   dismount_cli features --arch a64  the support matrix, one line per feature:
 *                                     "<index> <name> <set> <support hex> <entries>"
 *   dismount_cli entries --arch a64   the encodings of the tables, one line per
 *                                     entry: "<mask hex> <value hex> <feature
 *                                     index> <flags hex> <size> <mnemonic>"
 *
 * RISC-V run: dismount_cli run --arch rv32|rv64 [--vlen <bits>]
 *                                     each line: "<hex bytes of the code> ; x1=.. x2=..
 *                                     pc=.. f0=.. fcsr=.. v0=.. vl=.. vtype=.. mem=.."
 *                                     Executes the instructions as the IR of the
 *                                     lifter, see "The run protocol" in
 *                                     tests/riscv/semantics/TEST_PLAN.md
 *                                     -> "OK exit=<exit> x1=.. ... pc=.. f0=.. ...
 *                                        fcsr=.. [vector state] mem=.." | "ERR <message>"
 *
 * A bad line never stops the process: every line is wrapped in try/catch.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/data/hash.h"
#include "xStl/except/exception.h"
#include "xStl/exceptions.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/stringerStream.h"

#include "dismount/Opcode.h"
#include "dismount/OpcodeSubsystems.h"
#include "dismount/InvalidOpcodeByte.h"
#include "dismount/DisassemblerEndOfStreamException.h"
#include "dismount/DisassemblerInvalidOpcodeException.h"
#include "dismount/StreamDisassembler.h"
#include "dismount/StreamDisassemblerFactory.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/proc/ia32/IA32eInstructionSet.h"
#include "dismount/proc/ia32/IA32Architecture.h"
#include "dismount/proc/ia32/AMD64Architecture.h"
#include "dismount/proc/ia32/IA32Semantics.h"
#include "dismount/semantics/Semantics.h"
#include "dismount/semantics/SemanticLegalizer.h"
#include "dismount/assembler/FirstPassBinary.h"
#include "dismount/assembler/StackInterface.h"
#include "dismount/assembler/proc/ia32/IA32Assembler.h"
#include "dismount/proc/arm/ArmInstructionSet.h"
#include "dismount/proc/arm/ArmFeatures.h"
#include "dismount/proc/arm/ArmEncodingTable.h"
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/assembler/proc/arm/ArmAssembler.h"
#include "dismount/proc/arm/ArmArchitecture.h"
#include "dismount/proc/arm/Arm64Architecture.h"
#include "dismount/proc/arm/ArmSemantics.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvEncodingTable.h"
#include "dismount/proc/riscv/RiscvNotation.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvOpcode.h"
#include "dismount/proc/riscv/RiscvArchitecture.h"
#include "dismount/proc/riscv/RiscvSemantics.h"
#include "dismount/proc/riscv/RiscvHelpers.h"

#include "cpufeatures.h"
#include "../arm/A64EmitterVectors.h"
#include "../arm/A64EmitterVectors.inc"
#include "../riscv/RV64EmitterVectors.h"
#include "../riscv/RV64EmitterVectors.inc"

#define MAX_LINE 8192

/////////////////////////////////////////////////////////////////////////////

// Minimal stack interface, same as tests/TestIA32AssemblerDisassembler.cpp
class CliStackInterface : public StackInterface {
public:
    CliStackInterface(FirstPassBinaryPtr& binary) :
        StackInterface(*binary, true, 4)
    {
    };
    RegisterAllocationTable gNull;
    virtual uint getStackType() { return 4; };
    virtual uint getRegisterSize() { return 4; };
    virtual RegisterAllocationTable& getRegistersTable() { return gNull; };
    virtual const RegisterAllocationTable& getRegistersTable()const { return gNull; };
    virtual StackLocation replaceRegisterToStackVariable(StackLocation source) { return source; };
};

// Returns the failure of an exception: its message and the source location
// (file name and line) where it was thrown. The location tells which CHECK of
// the library failed, because the CHECK macros of the release build do not
// carry a message.
static cString describeException(cException& e)
{
    cString where;
    e.whereExceptionOccurred(where);
    cSArray<char> ascii = where.getASCIIstring();
    // Keep the file name only: 'IA32Assembler.cpp:1124'
    const char* text = ascii.getBuffer();
    const char* name = text;
    for (const char* c = text; *c != 0; c++)
        if ((*c == '/') || (*c == '\\'))
            name = c + 1;

    const character* msg = e.getMessage();
    cString result(msg == NULL ? XSTL_STRING("CHECK failed") : msg);
    result += XSTL_STRING(" [");
    result += cString(name);
    result += XSTL_STRING("]");
    return result;
}

// Returns a message without line breaks, safe for a single output record
static cString sanitizeText(const cString& text)
{
    cString out(text);
    cSArray<char> ascii = out.getASCIIstring();
    cString result;
    for (uint i = 0; i + 1 < ascii.getSize(); i++)
    {
        char c = ascii[i];
        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        result += cString(c);
    }
    return result;
}

// Returns a message without line breaks, safe for a single output record
static cString sanitize(const character* msg)
{
    return sanitizeText(cString(msg == NULL ? XSTL_STRING("unknown error") : msg));
}

static void writeLine(const cString& text)
{
    cSArray<char> ascii = text.getASCIIstring();
    fwrite(ascii.getBuffer(), 1, ascii.getSize() - 1, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

// Strip the trailing line break and trim spaces (comments are handled by the
// assembler itself)
static void normalizeAsmLine(char* line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                       line[len - 1] == ' ' || line[len - 1] == '\t'))
        line[--len] = 0;
    char* start = line;
    while (*start == ' ' || *start == '\t')
        start++;
    if (start != line)
        memmove(line, start, strlen(start) + 1);
}

/////////////////////////////////////////////////////////////////////////////

// Assemble one instruction. Returns the hex string in 'hex' or throws.
static cString assembleLine(const char* text, IA32eInstructionSet::DisassemblerTypes mode)
{
    FirstPassBinaryPtr binary(new FirstPassBinary(OpcodeSubsystems::DISASSEMBLER_INTEL_32, false));
    binary->createNewBlockWithoutChange(0,
        StackInterfacePtr(new CliStackInterface(binary)));
    binary->changeBasicBlock(0);

    {
        // The IA32AssemblerStream is used directly (not via a temporary
        // cStringerStreamPtr) so that errors are raised by assemble() here
        // instead of being swallowed by the destructor.
        IA32AssemblerStream stream(*binary, mode);
        stream << text << endl;
        stream.assemble();
    }

    const cBuffer& data = binary->getCurrentBlockData();
    cString hex;
    static const char digits[] = "0123456789abcdef";
    for (uint i = 0; i < data.getSize(); i++)
    {
        uint8 b = data[i];
        hex += cString(digits[b >> 4]);
        hex += cString(digits[b & 0xf]);
    }
    return hex;
}

static int runAsm(IA32eInstructionSet::DisassemblerTypes mode)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        normalizeAsmLine(line);
        if (line[0] == 0)
        {
            writeLine(cString("ERR empty instruction"));
            continue;
        }
        XSTL_TRY
        {
            cString hex = assembleLine(line, mode);
            writeLine(cString("OK ") + hex);
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

/////////////////////////////////////////////////////////////////////////////

static int hexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Parses "66 0f 1a" (spaces optional). Returns false on malformed input.
static bool parseHex(const char* text, cBuffer& out)
{
    int nibbles[MAX_LINE];
    int count = 0;
    for (const char* p = text; *p; p++)
    {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            continue;
        int v = hexValue(*p);
        if (v < 0 || count >= MAX_LINE)
            return false;
        nibbles[count++] = v;
    }
    if (count == 0 || (count % 2) != 0)
        return false;
    out.changeSize(count / 2);
    for (int i = 0; i < count / 2; i++)
        out[i] = (uint8)((nibbles[2 * i] << 4) | nibbles[2 * i + 1]);
    return true;
}

static cString disassembleLine(const char* text, OpcodeSubsystems::DisassemblerType type,
                               bool& invalid)
{
    cBuffer bytes;
    if (!parseHex(text, bytes))
        XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);

    cMemoryStream stream(bytes);
    StreamDisassemblerPtr disassembler =
        StreamDisassemblerFactory::disassemble(type,
                                               BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE));
    OpcodePtr opcode = disassembler->next();
    DefaultOpcodeDataFormatter formatter(1);
    OpcodeFormatterPtr fr = disassembler->getOpcodeFormat(opcode, formatter);
    // Invalid-opcode objects: the fault-tolerant InvalidOpcodeByte, or a table
    // entry flagged FLOW_INVALID (its mnemonic is "***")
    invalid = (dynamic_cast<InvalidOpcodeByte*>(&*opcode) != NULL) ||
              ((opcode->getAlterProperty() & Opcode::FLOW_INVALID) != 0);

    cString result(cString(invalid ? "INVALID " : "OK ") +
                   cString((int32)opcode->getOpcodeSize()) + " " + fr->string());
    return result;
}

static int runDis(OpcodeSubsystems::DisassemblerType type)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            bool invalid = false;
            cString result = disassembleLine(line, type, invalid);
            writeLine(result);
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitize(e.getMessage()));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

/////////////////////////////////////////////////////////////////////////////

// The memory of the run command: unlimited, every byte that wasn't written is
// the memory pattern (see tests/semantics/TEST_PLAN.md), the bytes the line
// gives with mem= replace the pattern, and the bytes of the instruction
// replace both at its address. The written bytes are kept. The addresses are
// 32 bits in 16 and 32 bit mode (an access wraps around 4GB) and 64 bits in 64
// bit mode.
class PatternMemory : public SemanticMemory {
public:
    PatternMemory(const cBuffer& code, uint64 codeAddress, bool is64) :
        m_code(code),
        m_mask(is64 ? 0xFFFFFFFFFFFFFFFFULL : 0xFFFFFFFFULL),
        m_codeAddress(codeAddress & m_mask),
        m_digits(is64 ? 16 : 8)
    {
    }

    // Set a byte of the memory before the run (mem=, the GDT)
    void setInitial(uint64 address, uint8 value)
    {
        address &= m_mask;
        if (m_initial.hasKey(address))
            m_initial[address] = value;
        else
            m_initial.append(address, value);
    }

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            buffer[i] = getByte((address + i) & m_mask);
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
        {
            uint64 byteAddress = (address + i) & m_mask;
            if (m_written.hasKey(byteAddress))
                m_written[byteAddress] = buffer[i];
            else
                m_written.append(byteAddress, buffer[i]);
        }
        return true;
    }

    // Return the written bytes as "address:bytes" runs sorted by address, or
    // "-" if nothing was written
    cString getWrittenRuns() const
    {
        cList<uint64> keys = m_written.keys();
        cArray<uint64> addresses(keys.length());
        uint count = 0;
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
        {
            // Insertion sort
            uint position = count++;
            while ((position > 0) && (addresses[position - 1] > *i))
            {
                addresses[position] = addresses[position - 1];
                position--;
            }
            addresses[position] = *i;
        }
        if (count == 0)
            return cString("-");

        cString result;
        for (uint i = 0; i < count; i++)
        {
            // A new run, unless the byte follows the previous one
            if ((i == 0) || (addresses[i] != addresses[i - 1] + 1))
            {
                if (i != 0)
                    result += cString(",");
                result += hexString(addresses[i], m_digits) + cString(":");
            }
            result += hexString(m_written[addresses[i]], 2);
        }
        return result;
    }

    // Return 'digits' hexadecimal digits of 'value'
    static cString hexString(uint64 value, int digits)
    {
        char text[32];
        snprintf(text, sizeof(text), "%0*llx", digits,
                 (unsigned long long)value);
        return cString(text);
    }

private:
    // byte(A) = ((A * 2654435761) mod 2^32) >> 24
    uint8 getByte(uint64 address) const
    {
        if (m_written.hasKey(address))
            return m_written[address];
        if ((uint64)((address - m_codeAddress) & m_mask) < m_code.getSize())
            return m_code[(uint)((address - m_codeAddress) & m_mask)];
        if (m_initial.hasKey(address))
            return m_initial[address];
        return (uint8)((uint32)(address * 2654435761u) >> 24);
    }

    // The bytes of the instruction, at m_codeAddress
    cBuffer m_code;
    // The mask of the addresses
    uint64 m_mask;
    uint64 m_codeAddress;
    // The number of hexadecimal digits of an address
    int m_digits;
    // The initial bytes
    cHash<uint64, uint8> m_initial;
    // The written bytes
    cHash<uint64, uint8> m_written;
};

// The general purpose registers of the state of the run command, in the order
// of the protocol
static const struct {
    const char* m_name;
    uint m_register;
} gStateRegisters[] = {
    { "eax", ia32dis::IA32_REG_EAX }, { "ecx", ia32dis::IA32_REG_ECX },
    { "edx", ia32dis::IA32_REG_EDX }, { "ebx", ia32dis::IA32_REG_EBX },
    { "esp", ia32dis::IA32_REG_ESP }, { "ebp", ia32dis::IA32_REG_EBP },
    { "esi", ia32dis::IA32_REG_ESI }, { "edi", ia32dis::IA32_REG_EDI }
};
static const uint gStateRegistersCount = sizeof(gStateRegisters) /
                                         sizeof(gStateRegisters[0]);

// The same for the 64 bit mode
static const struct {
    const char* m_name;
    uint m_register;
} gStateRegisters64[] = {
    { "rax", ia32dis::AMD64_REG_RAX }, { "rcx", ia32dis::AMD64_REG_RCX },
    { "rdx", ia32dis::AMD64_REG_RDX }, { "rbx", ia32dis::AMD64_REG_RBX },
    { "rsp", ia32dis::AMD64_REG_RSP }, { "rbp", ia32dis::AMD64_REG_RBP },
    { "rsi", ia32dis::AMD64_REG_RSI }, { "rdi", ia32dis::AMD64_REG_RDI },
    { "r8", ia32dis::AMD64_REG_R8 }, { "r9", ia32dis::AMD64_REG_R9 },
    { "r10", ia32dis::AMD64_REG_R10 }, { "r11", ia32dis::AMD64_REG_R11 },
    { "r12", ia32dis::AMD64_REG_R12 }, { "r13", ia32dis::AMD64_REG_R13 },
    { "r14", ia32dis::AMD64_REG_R14 }, { "r15", ia32dis::AMD64_REG_R15 }
};
static const uint gStateRegisters64Count = sizeof(gStateRegisters64) /
                                           sizeof(gStateRegisters64[0]);

// The flag registers and their bits in EFLAGS
static const struct {
    uint m_register;
    uint m_bit;
} gStateFlags[] = {
    { ia32dis::IA32_REG_CF, 0 }, { ia32dis::IA32_REG_PF, 2 },
    { ia32dis::IA32_REG_AF, 4 }, { ia32dis::IA32_REG_ZF, 6 },
    { ia32dis::IA32_REG_SF, 7 }, { ia32dis::IA32_REG_IF, 9 },
    { ia32dis::IA32_REG_DF, 10 }, { ia32dis::IA32_REG_OF, 11 },
    { ia32dis::IA32_REG_AC, 18 }, { ia32dis::IA32_REG_ID, 21 }
};
static const uint gStateFlagsCount = sizeof(gStateFlags) / sizeof(gStateFlags[0]);

// The segment registers of the state, in the order of the protocol and of the
// ia32dis::IA32_REG_ES.. ids
static const char* const gStateSegments[] = {
    "es", "cs", "ss", "ds", "fs", "gs"
};
static const uint gStateSegmentsCount = sizeof(gStateSegments) /
                                        sizeof(gStateSegments[0]);

// The fixed GDT of the 32 bit mode ("State v2" in tests/semantics/TEST_PLAN.md),
// at the linear address GDT_ADDRESS. The selector is the index * 8
enum {
    GDT_ADDRESS = 0x000f0000,
    GDT_LIMIT = 0x4f
};
static const uint8 gGdt[] = {
    // 0x00 null
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    // 0x08 code 32 bit, DPL 0, base 0, limit 4G, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xcf, 0x00,
    // 0x10 data, DPL 0, base 0, limit 4G, read/write
    0xff, 0xff, 0x00, 0x00, 0x00, 0x92, 0xcf, 0x00,
    // 0x18 data, DPL 0, base 0x10000000, limit 4G, read/write, accessed
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x10,
    // 0x20 code 32 bit, DPL 0, base 0x2000, limit 4G, execute/read
    0xff, 0xff, 0x00, 0x20, 0x00, 0x9a, 0xcf, 0x00,
    // 0x28 code 16 bit, DPL 0, base 0, limit 0xffff, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0x00, 0x00,
    // 0x30 data, DPL 0, base 0, limit 4G, read only
    0xff, 0xff, 0x00, 0x00, 0x00, 0x90, 0xcf, 0x00,
    // 0x38 data, DPL 0, base 0, limit 4G, read/write, not present
    0xff, 0xff, 0x00, 0x00, 0x00, 0x12, 0xcf, 0x00,
    // 0x40 data, DPL 3, base 0x20000000, limit 4G, read/write
    0xff, 0xff, 0x00, 0x00, 0x00, 0xf2, 0xcf, 0x20,
    // 0x48 32 bit call gate, DPL 3, to 0x08:0x00003000
    0x00, 0x30, 0x08, 0x00, 0x00, 0xec, 0x00, 0x00
};
static const uint gGdtCount = sizeof(gGdt) / 8;

// The fixed GDT of the 64 bit mode, at the same address, see
// tests/semantics/TEST_PLAN.md. The descriptors of the long mode: L (bit 53)
// is the 0xa nibble of the flags, a 32 bit code segment has D (0xc)
enum {
    GDT64_LIMIT = 0x97
};
static const uint8 gGdt64[] = {
    // 0x00 null
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    // 0x08 code 64 bit, DPL 0, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xaf, 0x00,
    // 0x10 data, DPL 0, base 0, read/write
    0xff, 0xff, 0x00, 0x00, 0x00, 0x92, 0xcf, 0x00,
    // 0x18 data, DPL 0, base 0x10000000, read/write, accessed
    0xff, 0xff, 0x00, 0x00, 0x00, 0x93, 0xcf, 0x10,
    // 0x20 code 32 bit (compatibility mode), DPL 0, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xcf, 0x00,
    // 0x28 code 16 bit, DPL 0 (not lifted)
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0x00, 0x00,
    // 0x30 data, DPL 0, read only
    0xff, 0xff, 0x00, 0x00, 0x00, 0x90, 0xcf, 0x00,
    // 0x38 data, DPL 0, read/write, not present
    0xff, 0xff, 0x00, 0x00, 0x00, 0x12, 0xcf, 0x00,
    // 0x40 data, DPL 3, base 0x20000000, read/write
    0xff, 0xff, 0x00, 0x00, 0x00, 0xf2, 0xcf, 0x20,
    // 0x48 64 bit call gate, DPL 3 (16 bytes, not lifted)
    0x00, 0x30, 0x08, 0x00, 0x00, 0xec, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    // 0x58 code 64 bit, DPL 3
    0xff, 0xff, 0x00, 0x00, 0x00, 0xfa, 0xaf, 0x00,
    // 0x60 code 64 bit, conforming, DPL 0, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9e, 0xaf, 0x00,
    // 0x68 code with L and D (invalid)
    0xff, 0xff, 0x00, 0x00, 0x00, 0x9a, 0xef, 0x00,
    // 0x70 code 64 bit, execute only
    0xff, 0xff, 0x00, 0x00, 0x00, 0x98, 0xaf, 0x00,
    // 0x78 data, DPL 1, read/write
    0xff, 0xff, 0x00, 0x00, 0x00, 0xb2, 0xcf, 0x00,
    // 0x80 data, DPL 0, base 0x87654321, read/write
    0xff, 0xff, 0x21, 0x43, 0x65, 0x92, 0xcf, 0x87,
    // 0x88 code 64 bit, conforming, DPL 3, execute/read
    0xff, 0xff, 0x00, 0x00, 0x00, 0xfe, 0xaf, 0x00,
    // 0x90 code 32 bit, DPL 0, base 0x2000
    0xff, 0xff, 0x00, 0x20, 0x00, 0x9a, 0xcf, 0x00
};

// Return the base of the segment 'selector' of the initial state: selector *
// 16 in real mode; in protected mode 0 for a null selector, otherwise from the
// fixed GDT
static uint32 getSegmentBase(bool is16, uint32 selector)
{
    if (is16)
        return (selector & 0xFFFF) << 4;
    if ((selector & 0xFFFC) == 0)
        return 0;

    const uint index = (selector & 0xFFFF) >> 3;
    if (((selector & 4) != 0) || (index >= gGdtCount) ||
        ((gGdt[index * 8 + 5] & 0x10) == 0))
        XSTL_THROW(cException, XSTL_STRING("bad selector in the state"), 0);
    const uint8* descriptor = &gGdt[index * 8];
    return (uint32)descriptor[2] | ((uint32)descriptor[3] << 8) |
           ((uint32)descriptor[4] << 16) | ((uint32)descriptor[7] << 24);
}

// The bits of the x87 status word (C0-C3) that the instruction leaves
// undefined, in their fsw bit positions
static uint32 getFpuStatusUndefined(const OpcodeClassification& classification)
{
    return classification.getFloatStatusUndefined();
}

// The bit of EFLAGS of each semantic flag
static uint32 getEflagsBits(uint32 semanticFlags)
{
    static const struct {
        uint32 m_flag;
        uint32 m_bit;
    } flags[] = {
        { SemanticFlags::FLAG_CARRY,     0x001 }, { SemanticFlags::FLAG_PARITY,    0x004 },
        { SemanticFlags::FLAG_ADJUST,    0x010 }, { SemanticFlags::FLAG_ZERO,      0x040 },
        { SemanticFlags::FLAG_SIGN,      0x080 }, { SemanticFlags::FLAG_DIRECTION, 0x400 },
        { SemanticFlags::FLAG_OVERFLOW,  0x800 }
    };
    uint32 result = 0;
    for (uint i = 0; i < sizeof(flags) / sizeof(flags[0]); i++)
        if ((semanticFlags & flags[i].m_flag) != 0)
            result |= flags[i].m_bit;
    return result;
}

// The state of an input line, see parseState()
struct RunState {
    RunState(bool is64) :
        m_is64(is64),
        m_ip(0),
        m_eflags(2),
        m_fsBase(0),
        m_gsBase(0),
        m_kernelGsBase(0),
        m_fcw(0x37f),
        m_fsw(0),
        m_ftw(0),
        m_mxcsr(0x1f80)
    {
        memset(m_registers, 0, sizeof(m_registers));
        memset(m_segments, 0, sizeof(m_segments));
    }

    // 64 bit mode: the registers are rax..r15 and rip, otherwise eax..edi and
    // eip
    bool m_is64;
    uint64 m_registers[16];
    uint64 m_ip;
    uint32 m_eflags;
    // The selectors: es cs ss ds fs gs
    uint32 m_segments[6];
    // 64 bit mode: the bases of fs and gs, and the other gs base (swapgs)
    uint64 m_fsBase;
    uint64 m_gsBase;
    uint64 m_kernelGsBase;
    // The x87 control word, status word and abridged tag word
    uint32 m_fcw;
    uint32 m_fsw;
    uint32 m_ftw;
    // The physical x87 registers (80 bits) and the SSE state
    SemanticValue m_fpr[8];
    uint32 m_mxcsr;
    SemanticValue m_xmm[16];
    // mem=: the bytes written over the memory pattern before the run
    cHash<uint64, uint8> m_memory;
};

// Parses the hexadecimal number text[0..end) of up to 'bits' bits
static bool parseHexWide(const char* text, const char* end, uint bits,
                         SemanticValue& value)
{
    const uint digits = (uint)(end - text);
    if ((digits == 0) || (digits > bits / 4))
        return false;
    value = SemanticValue();
    for (uint i = 0; i < digits; i++)
    {
        const int nibble = hexValue(text[digits - 1 - i]);
        if (nibble < 0)
            return false;
        value.setBits(i * 4, 4, (uint64)nibble);
    }
    return true;
}

// Parses a number of up to 'bits' (at most 64) bits
static bool parseNumber(const char* text, const char* end, uint bits,
                        uint64& value)
{
    SemanticValue wide;
    if (!parseHexWide(text, end, bits, wide))
        return false;
    value = wide.getWord(0);
    return true;
}

// Parses a number of up to 32 bits
static bool parseWord(const char* text, const char* end, uint32& value)
{
    uint64 wide;
    if (!parseNumber(text, end, 32, wide))
        return false;
    value = (uint32)wide;
    return true;
}

// Parses mem=: "ADDR:HEX,ADDR:HEX" (or "-"), the bytes at the addresses
static bool parseMemory(const char* text, const char* end, RunState& state)
{
    if ((end - text == 1) && (*text == '-'))
        return true;
    const uint maxDigits = state.m_is64 ? 16 : 8;
    const uint64 mask = state.m_is64 ? 0xFFFFFFFFFFFFFFFFULL : 0xFFFFFFFFULL;
    const char* p = text;
    while (p < end)
    {
        uint64 address = 0;
        uint digits = 0;
        while ((p < end) && (hexValue(*p) >= 0))
        {
            address = address * 16 + (uint64)hexValue(*p);
            p++;
            digits++;
        }
        if ((digits == 0) || (digits > maxDigits) || (p >= end) || (*p != ':'))
            return false;
        p++;

        uint count = 0;
        while ((p + 1 < end) && (hexValue(p[0]) >= 0) && (hexValue(p[1]) >= 0))
        {
            const uint64 byteAddress = (address + count) & mask;
            const uint8 byte = (uint8)((hexValue(p[0]) << 4) | hexValue(p[1]));
            if (state.m_memory.hasKey(byteAddress))
                state.m_memory[byteAddress] = byte;
            else
                state.m_memory.append(byteAddress, byte);
            p += 2;
            count++;
        }
        if (count == 0)
            return false;
        if (p < end)
        {
            if ((*p != ',') || (p + 1 >= end))
                return false;
            p++;
        }
    }
    return true;
}

// Parses "eax=1 ecx=2 ... eip=1000 eflags=202 ds=18 fcw=37f r0=3fff8000...
// xmm1=... mem=1000:aabb" (hexadecimal numbers, see "State v2" in
// tests/semantics/TEST_PLAN.md). In 64 bit mode "rax=.. r15=.. rip=.. fs_base=
// gs_base= kernel_gs_base= xmm0..xmm15=" and 64 bit mem= addresses. A token
// which isn't there has its default (registers 0). Returns false on a
// malformed token.
static bool parseState(const char* text, RunState& state)
{
    const uint registersCount = state.m_is64 ? gStateRegisters64Count :
                                               gStateRegistersCount;
    const uint registerBits = state.m_is64 ? 64 : 32;
    const uint xmmCount = state.m_is64 ? 16 : 8;
    const char* p = text;
    while (*p != 0)
    {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        {
            p++;
            continue;
        }
        const char* tokenEnd = p;
        while ((*tokenEnd != 0) && (*tokenEnd != ' ') && (*tokenEnd != '\t') &&
               (*tokenEnd != '\n') && (*tokenEnd != '\r'))
            tokenEnd++;
        const char* equals = (const char*)memchr(p, '=', (size_t)(tokenEnd - p));
        if (equals == NULL)
            return false;
        cString name(cString(p).left((uint)(equals - p)));
        const char* value = equals + 1;

        bool found = false;
        bool ok = true;
        for (uint i = 0; i < registersCount; i++)
            if (name == (state.m_is64 ? gStateRegisters64[i].m_name :
                                        gStateRegisters[i].m_name))
            {
                ok = parseNumber(value, tokenEnd, registerBits,
                                 state.m_registers[i]);
                found = true;
            }
        for (uint i = 0; i < gStateSegmentsCount; i++)
            if (name == gStateSegments[i])
            {
                ok = parseWord(value, tokenEnd, state.m_segments[i]) &&
                     (state.m_segments[i] <= 0xFFFF);
                found = true;
            }
        for (uint i = 0; i < 8; i++)
        {
            if (name == (cString("r") + cString((int32)i)))
            {
                ok = parseHexWide(value, tokenEnd, 80, state.m_fpr[i]);
                found = true;
            }
        }
        for (uint i = 0; i < xmmCount; i++)
        {
            if (name == (cString("xmm") + cString((int32)i)))
            {
                ok = parseHexWide(value, tokenEnd, 128, state.m_xmm[i]);
                found = true;
            }
        }
        if (name == (state.m_is64 ? "rip" : "eip"))
        {
            ok = parseNumber(value, tokenEnd, registerBits, state.m_ip);
            found = true;
        } else if (name == "eflags")
        {
            ok = parseWord(value, tokenEnd, state.m_eflags);
            found = true;
        } else if (state.m_is64 && (name == "fs_base"))
        {
            ok = parseNumber(value, tokenEnd, 64, state.m_fsBase);
            found = true;
        } else if (state.m_is64 && (name == "gs_base"))
        {
            ok = parseNumber(value, tokenEnd, 64, state.m_gsBase);
            found = true;
        } else if (state.m_is64 && (name == "kernel_gs_base"))
        {
            ok = parseNumber(value, tokenEnd, 64, state.m_kernelGsBase);
            found = true;
        } else if (name == "fcw")
        {
            ok = parseWord(value, tokenEnd, state.m_fcw);
            found = true;
        } else if (name == "fsw")
        {
            ok = parseWord(value, tokenEnd, state.m_fsw);
            found = true;
        } else if (name == "ftw")
        {
            ok = parseWord(value, tokenEnd, state.m_ftw);
            found = true;
        } else if (name == "mxcsr")
        {
            ok = parseWord(value, tokenEnd, state.m_mxcsr);
            found = true;
        } else if (name == "mem")
        {
            ok = parseMemory(value, tokenEnd, state);
            found = true;
        }
        if (!found || !ok)
            return false;
        p = tokenEnd;
    }
    return true;
}

// Return the hexadecimal digits of the low 'bits' bits of 'value'
static cString wideHexString(const SemanticValue& value, uint bits)
{
    static const char digits[] = "0123456789abcdef";
    cString result;
    for (uint i = bits / 4; i > 0; i--)
        result += cString(digits[value.getBits((i - 1) * 4, 4)]);
    return result;
}

// Return the 'digits' hexadecimal digits of the register 'registerId'
static cString registerHex(const SemanticInterpreter& interpreter,
                           uint registerId, int digits)
{
    return PatternMemory::hexString(interpreter.getRegister(registerId).
                                    getWord(0), digits);
}

// Executes one instruction as the IR of the lifter from the state of the line
// ("<hex bytes> ; <state>"), and returns the result record
// The modes of --legalize: none, or the rule applied to a copy of the block
// before the run (the record of the copy is compared with the lifted one)
enum {
    LEGALIZE_NONE,
    LEGALIZE_SUBREGS,
    LEGALIZE_FLAGS,
    LEGALIZE_FUSED,
    LEGALIZE_ALL
};

// Run a block from a state, in a fresh memory and interpreter. Return the
// record of the run: the text after "OK " of a run without --legalize
static cString executeRecord(const SemanticBlock& block, const RunState& state,
                             const uint64* bases, const cBuffer& bytes,
                             OpcodeSubsystems::DisassemblerType type,
                             const SemanticLifter& lifter,
                             const OpcodePtr& opcode)
{
    const bool is16 = (type == OpcodeSubsystems::DISASSEMBLER_INTEL_16);
    const bool is64 = (type == OpcodeSubsystems::DISASSEMBLER_AMD_64);
    // The digits of the addresses and of the registers
    const int addressDigits = is64 ? 16 : 8;

    // The memory: the code is at cs_base + ip
    PatternMemory memory(bytes, bases[ia32dis::IA32_REG_CS - ia32dis::IA32_REG_ES] +
                                state.m_ip, is64);
    if (is64)
        for (uint i = 0; i < sizeof(gGdt64); i++)
            memory.setInitial(GDT_ADDRESS + i, gGdt64[i]);
    else if (!is16)
        for (uint i = 0; i < sizeof(gGdt); i++)
            memory.setInitial(GDT_ADDRESS + i, gGdt[i]);
    {
        cList<uint64> keys = state.m_memory.keys();
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
            memory.setInitial(*i, state.m_memory[*i]);
    }

    // Execute it from the state
    SemanticInterpreter interpreter(lifter.getArchitecture(), memory);
    if (is64)
    {
        for (uint i = 0; i < gStateRegisters64Count; i++)
            interpreter.setRegister(gStateRegisters64[i].m_register,
                                    SemanticValue(state.m_registers[i]));
        interpreter.setRegister(ia32dis::AMD64_REG_RIP, SemanticValue(state.m_ip));
        interpreter.setRegister(ia32dis::AMD64_REG_KERNEL_GS_BASE,
                                SemanticValue(state.m_kernelGsBase));
    }
    else
    {
        for (uint i = 0; i < gStateRegistersCount; i++)
            interpreter.setRegister(gStateRegisters[i].m_register,
                                    SemanticValue(state.m_registers[i]));
        interpreter.setRegister(ia32dis::IA32_REG_EIP, SemanticValue(state.m_ip));
    }
    for (uint i = 0; i < gStateFlagsCount; i++)
        interpreter.setRegister(gStateFlags[i].m_register,
                SemanticValue((state.m_eflags >> gStateFlags[i].m_bit) & 1));
    for (uint i = 0; i < gStateSegmentsCount; i++)
    {
        interpreter.setRegister(ia32dis::IA32_REG_ES + i,
                                SemanticValue(state.m_segments[i]));
        interpreter.setRegister(ia32dis::IA32_REG_ES_BASE + i,
                                SemanticValue(bases[i]));
    }
    interpreter.setRegister(ia32dis::IA32_REG_GDTR_BASE, SemanticValue(GDT_ADDRESS));
    interpreter.setRegister(ia32dis::IA32_REG_GDTR_LIMIT,
                            SemanticValue(is64 ? GDT64_LIMIT : GDT_LIMIT));
    interpreter.setRegister(ia32dis::IA32_REG_FPU_CONTROL, SemanticValue(state.m_fcw));
    interpreter.setRegister(ia32dis::IA32_REG_FPU_STATUS, SemanticValue(state.m_fsw));
    interpreter.setRegister(ia32dis::IA32_REG_FPU_TAG, SemanticValue(state.m_ftw));
    interpreter.setRegister(ia32dis::IA32_REG_MXCSR, SemanticValue(state.m_mxcsr));
    for (uint i = 0; i < 8; i++)
    {
        interpreter.setRegister(ia32dis::IA32_REG_FPR0 + i, state.m_fpr[i]);
        interpreter.setRegister(ia32dis::IA32_REG_XMM0 + i, state.m_xmm[i]);
    }
    if (is64)
        for (uint i = 8; i < 16; i++)
            interpreter.setRegister(ia32dis::AMD64_REG_XMM8 + (i - 8),
                                    state.m_xmm[i]);
    const SemanticInterpreter::ExitReason reason = interpreter.run(block);

    cString exitText;
    switch (reason)
    {
    case SemanticInterpreter::EXIT_BRANCH:
        exitText = "branch";
        break;
    case SemanticInterpreter::EXIT_FALL_THROUGH:
        exitText = "fall";
        break;
    case SemanticInterpreter::EXIT_TRAP:
        // A system call has no vector: the protocol numbers it 256
        exitText = cString("trap:") + cString((interpreter.getTrapKind() ==
                        SemanticOperation::TRAP_SYSTEM_CALL) ? 256 :
                        (int32)interpreter.getTrapNumber());
        break;
    case SemanticInterpreter::EXIT_MEMORY_FAULT:
        exitText = cString("fault:") +
                   PatternMemory::hexString(interpreter.getFaultAddress(),
                                            addressDigits);
        break;
    case SemanticInterpreter::EXIT_HELPER:
        exitText = cString("helper:") + cString((int32)interpreter.getHelperNumber());
        break;
    case SemanticInterpreter::EXIT_UNDEFINED:
        exitText = "undefined";
        break;
    default:
        XSTL_THROW(cException, XSTL_STRING("the block didn't finish"), 0);
    }

    // The flags the instruction leaves undefined
    const OpcodeClassification classification = lifter.classify(opcode);
    const uint32 undefined = getEflagsBits(classification.getFlagsUndefined());

    // EFLAGS from the flag registers, bit 1 is always set
    uint32 eflags = 2;
    for (uint i = 0; i < gStateFlagsCount; i++)
        if (interpreter.getRegister(gStateFlags[i].m_register).getBits(0, 1) != 0)
            eflags |= (uint32)1 << gStateFlags[i].m_bit;

    cString result = cString("exit=") + exitText + cString(" undef=") +
                     PatternMemory::hexString(undefined, 8) +
                     cString(" fundef=") +
                     PatternMemory::hexString(getFpuStatusUndefined(classification), 4);
    if (is64)
    {
        for (uint i = 0; i < gStateRegisters64Count; i++)
            result += cString(" ") + cString(gStateRegisters64[i].m_name) +
                      cString("=") + registerHex(interpreter,
                            gStateRegisters64[i].m_register, 16);
        result += cString(" rip=") + registerHex(interpreter,
                                            ia32dis::AMD64_REG_RIP, 16);
    }
    else
    {
        for (uint i = 0; i < gStateRegistersCount; i++)
            result += cString(" ") + cString(gStateRegisters[i].m_name) +
                      cString("=") + registerHex(interpreter,
                            gStateRegisters[i].m_register, 8);
        result += cString(" eip=") + registerHex(interpreter,
                                            ia32dis::IA32_REG_EIP, 8);
    }
    result += cString(" eflags=") + PatternMemory::hexString(eflags, 8);
    for (uint i = 0; i < gStateSegmentsCount; i++)
        result += cString(" ") + cString(gStateSegments[i]) + cString("=") +
                  registerHex(interpreter, ia32dis::IA32_REG_ES + i, 4);
    // The bases of the segments (Unicorn doesn't expose them: the driver
    // checks them against the selectors)
    for (uint i = 0; i < gStateSegmentsCount; i++)
        result += cString(" ") + cString(gStateSegments[i]) + cString("_base=") +
                  registerHex(interpreter, ia32dis::IA32_REG_ES_BASE + i,
                              addressDigits);
    if (is64)
        result += cString(" kernel_gs_base=") + registerHex(interpreter,
                                    ia32dis::AMD64_REG_KERNEL_GS_BASE, 16);
    result += cString(" fcw=") + registerHex(interpreter,
                                    ia32dis::IA32_REG_FPU_CONTROL, 4);
    result += cString(" fsw=") + registerHex(interpreter,
                                    ia32dis::IA32_REG_FPU_STATUS, 4);
    result += cString(" ftw=") + registerHex(interpreter,
                                    ia32dis::IA32_REG_FPU_TAG, 2);
    for (uint i = 0; i < 8; i++)
        result += cString(" r") + cString((int32)i) + cString("=") +
                  wideHexString(interpreter.getRegister(
                        ia32dis::IA32_REG_FPR0 + i), 80);
    result += cString(" mxcsr=") + registerHex(interpreter,
                                    ia32dis::IA32_REG_MXCSR, 8);
    for (uint i = 0; i < 8; i++)
        result += cString(" xmm") + cString((int32)i) + cString("=") +
                  wideHexString(interpreter.getRegister(
                        ia32dis::IA32_REG_XMM0 + i), 128);
    if (is64)
        for (uint i = 8; i < 16; i++)
            result += cString(" xmm") + cString((int32)i) + cString("=") +
                      wideHexString(interpreter.getRegister(
                            ia32dis::AMD64_REG_XMM8 + (i - 8)), 128);
    result += cString(" mem=") + memory.getWrittenRuns();
    return result;
}

// Apply the rule of --legalize to a block (the target is AMD64): the
// sub-register rule, then the flags rule (fused or not), or legalize()
static void legalizeBlock(SemanticBlock& block, const SemanticLifter& lifter,
                          int mode)
{
    SemanticLegalizer legalizer(lifter.getArchitecture(),
            ArchitectureDescriptionFactory::getArchitecture(
                                    OpcodeSubsystems::DISASSEMBLER_AMD_64));
    if (mode == LEGALIZE_ALL)
    {
        legalizer.legalize(block);
        return;
    }
    legalizer.expandSubRegisters(block);
    if (mode == LEGALIZE_FLAGS)
        legalizer.expandFlags(block, false);
    else if (mode == LEGALIZE_FUSED)
        legalizer.expandFlags(block, true);
}

static bool isHexDigit(char c)
{
    return ((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f')) ||
           ((c >= 'A') && (c <= 'F'));
}

// The text of a refusal on one line: every address ("0x" and its hex digits)
// is replaced by "@", so that the reasons of the runs can be counted
static cString refusalText(const character* message)
{
    cSArray<char> ascii = sanitize(message).getASCIIstring();
    const uint length = ascii.getSize() - 1;
    cString out;
    for (uint i = 0; i < length; i++)
    {
        if ((ascii[i] == '0') && (i + 2 < length) && (ascii[i + 1] == 'x') &&
            isHexDigit(ascii[i + 2]))
        {
            out += cString('@');
            i += 2;
            while ((i + 1 < length) && isHexDigit(ascii[i + 1]))
                i++;
        } else
        {
            out += cString(ascii[i]);
        }
    }
    return out;
}

static cString runLine(char* line, OpcodeSubsystems::DisassemblerType type,
                       const SemanticLifter& lifter, int legalizeMode)
{
    char* separator = strchr(line, ';');
    if (separator == NULL)
        XSTL_THROW(cException, XSTL_STRING("missing ';' before the state"), 0);
    *separator = 0;
    cBuffer bytes;
    if (!parseHex(line, bytes))
        XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);
    const bool is16 = (type == OpcodeSubsystems::DISASSEMBLER_INTEL_16);
    const bool is64 = (type == OpcodeSubsystems::DISASSEMBLER_AMD_64);
    RunState state(is64);
    if (!parseState(separator + 1, state))
        XSTL_THROW(cException, XSTL_STRING("bad state"), 0);

    // The bases of the segments. In 64 bit mode only fs and gs have a base
    uint64 bases[6];
    for (uint i = 0; i < gStateSegmentsCount; i++)
        bases[i] = is64 ? 0 : getSegmentBase(is16, state.m_segments[i]);
    if (is64)
    {
        bases[ia32dis::IA32_REG_FS - ia32dis::IA32_REG_ES] = state.m_fsBase;
        bases[ia32dis::IA32_REG_GS - ia32dis::IA32_REG_ES] = state.m_gsBase;
    }

    // Decode the instruction at cs:ip
    const ProcessorAddress address(is64 ? ProcessorAddress::PROCESSOR_64 :
                                   is16 ? ProcessorAddress::PROCESSOR_20 :
                                          ProcessorAddress::PROCESSOR_32,
                                   state.m_ip);
    cMemoryStream stream(bytes);
    StreamDisassemblerPtr disassembler = StreamDisassemblerFactory::disassemble(
            type, BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true, address);
    OpcodePtr opcode = disassembler->next();

    // Lift it
    SemanticBlock block(type);
    lifter.lift(opcode, block);
    block.setFallThroughAddress(address + opcode->getOpcodeSize());

    const cString lifted = executeRecord(block, state, bases, bytes, type,
                                         lifter, opcode);
    if (legalizeMode == LEGALIZE_NONE)
        return cString("OK ") + lifted;

    // The copy of the block, legalized, runs from the same state
    SemanticBlock legalized(block);
    try
    {
        legalizeBlock(legalized, lifter, legalizeMode);
    } catch (cException& e)
    {
        return cString("REFUSED ") + refusalText(e.getMessage());
    }
    // The lifted block ran: an exception of the legalized run only is a
    // difference (a legalizer defect), not an ERR line
    cString rewritten;
    XSTL_TRY
    {
        rewritten = executeRecord(legalized, state, bases, bytes, type,
                                  lifter, opcode);
    }
    XSTL_CATCH(cException& e)
    {
        rewritten = cString("exception ") + sanitizeText(describeException(e));
    }
    XSTL_CATCH_ALL
    {
        rewritten = cString("exception unknown");
    }
    if (lifted == rewritten)
        return cString("OK ") + lifted;
    return cString("DIFF lifted=") + lifted + cString(" legalized=") + rewritten;
}

static int runRun(OpcodeSubsystems::DisassemblerType type, int legalizeMode)
{
    // Every segment has a base: the states select them. The legalized runs
    // use the flat model of reforge (only fs and gs have a base)
    IA32SemanticLifter lifter(type, (legalizeMode == LEGALIZE_NONE) ?
                              IA32SemanticLifter::SEGMENTS_FULL :
                              IA32SemanticLifter::SEGMENTS_FLAT);
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            writeLine(runLine(line, type, lifter, legalizeMode));
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

/////////////////////////////////////////////////////////////////////////////

static int runCpuinfo()
{
    char buf[4096];
#if DM_CPU_X86
    if (dm_cpu_features(buf, sizeof(buf)) > 0)
        printf("%s\n", buf);
    else
        printf("none (no CPUID)\n");
#else
#  if defined(__aarch64__) || defined(_M_ARM64)
    const char* arch = "arm64";
#  elif defined(__arm__) || defined(_M_ARM)
    const char* arch = "arm";
#  else
    const char* arch = "unknown";
#  endif
    dm_cpu_features(buf, sizeof(buf));
    printf("none (non-x86 host: %s)\n", arch);
#endif
    return 0;
}


/////////////////////////////////////////////////////////////////////////////
// ARM: --arch a32|t32|a64

// Parses the optional "@<hex address> " prefix of a line. Moves 'text' after
// it. Returns the address, 0 if there is no prefix
static uint64 parseAddressPrefix(const char*& text)
{
    while (*text == ' ' || *text == '\t')
        text++;
    if (*text != '@')
        return 0;
    text++;
    uint64 address = 0;
    while (hexValue(*text) >= 0)
    {
        address = (address << 4) | (uint64)hexValue(*text);
        text++;
    }
    while (*text == ' ' || *text == '\t')
        text++;
    return address;
}

// Parses the hex of an instruction: the value of one A32 / A64 word, or the
// values of the T32 halfwords. Appends the little endian bytes to 'out'
static bool parseArmHex(const char* text, ArmInstructionSet::DisassemblerTypes type,
                        cBuffer& out)
{
    // The groups of hex digits, separated by blanks
    uint8 bytes[64];
    uint count = 0;
    while (*text != 0)
    {
        // (a ';' separates the instructions of a sequence, see runArmDis)
        while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' || *text == ';')
            text++;
        if (*text == 0)
            break;
        uint digits = 0;
        uint32 value = 0;
        while (hexValue(*text) >= 0)
        {
            value = (value << 4) | (uint32)hexValue(*text);
            digits++;
            text++;
        }
        if (((digits != 4) && (digits != 8)) || ((*text != 0) && (*text != ' ') &&
            (*text != '\t') && (*text != '\n') && (*text != '\r') && (*text != ';')))
            return false;
        if ((type != ArmInstructionSet::ARM_T32) && (digits != 8))
            return false;
        // A 32 bit group is a halfword pair in T32 (hw1 first), one word
        // otherwise
        if (digits == 8)
        {
            if (count + 4 > sizeof(bytes))
                return false;
            if (type == ArmInstructionSet::ARM_T32)
            {
                bytes[count++] = (uint8)(value >> 16);
                bytes[count++] = (uint8)(value >> 24);
                bytes[count++] = (uint8)(value);
                bytes[count++] = (uint8)(value >> 8);
            } else
            {
                bytes[count++] = (uint8)(value);
                bytes[count++] = (uint8)(value >> 8);
                bytes[count++] = (uint8)(value >> 16);
                bytes[count++] = (uint8)(value >> 24);
            }
        } else
        {
            if (count + 2 > sizeof(bytes))
                return false;
            bytes[count++] = (uint8)(value);
            bytes[count++] = (uint8)(value >> 8);
        }
    }
    if (count == 0)
        return false;
    out.changeSize(count);
    for (uint i = 0; i < count; i++)
        out[i] = bytes[i];
    return true;
}

static int runArmDis(ArmInstructionSet::DisassemblerTypes type, const ArmFeatureSet& features)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            const char* text = line;
            uint64 address = parseAddressPrefix(text);
            cBuffer bytes;
            if (!parseArmHex(text, type, bytes))
                XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);

            cMemoryStream stream(bytes);
            ArmStreamDisassembler disassembler(type,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                ProcessorAddress((type == ArmInstructionSet::ARM_A64) ?
                                    ProcessorAddress::PROCESSOR_64 :
                                    ProcessorAddress::PROCESSOR_32, address),
                false, features);
            XSTL_TRY
            {
                // A line is one instruction, or a sequence of them (T32: the
                // it state is kept over the sequence): the texts are joined
                // with " ; "
                cString texts;
                uint total = 0;
                bool isFirst = true;
                while (!disassembler.isEndOfStream())
                {
                    OpcodePtr opcode = disassembler.next();
                    DefaultOpcodeDataFormatter formatter(1);
                    OpcodeFormatterPtr fr = disassembler.getOpcodeFormat(opcode, formatter);
                    if (!isFirst)
                        texts += " ; ";
                    texts += fr->string();
                    total += opcode->getOpcodeSize();
                    isFirst = false;
                }
                writeLine(cString("OK ") + cString((int32)total) + " " + texts);
            }
            XSTL_CATCH(DisassemblerInvalidOpcodeException&)
            {
                writeLine(cString("INVALID ") + cString((int32)bytes.getSize()));
            }
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitize(e.getMessage()));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

static int runArmAsm(ArmInstructionSet::DisassemblerTypes type, const ArmFeatureSet& features)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        const char* text = line;
        uint64 address = parseAddressPrefix(text);
        char copy[MAX_LINE];
        strncpy(copy, text, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = 0;
        normalizeAsmLine(copy);
        if (copy[0] == 0)
        {
            writeLine(cString("ERR empty instruction"));
            continue;
        }
        XSTL_TRY
        {
            // A line is one instruction or a sequence of them separated by ';'
            // (T32: an it block, the it state is kept over the sequence). The
            // bytes of all of them are written
            cString hex;
            static const char digits[] = "0123456789abcdef";
            uint itState = 0;
            char* part = copy;
            for (;;)
            {
                char* end = (type == ArmInstructionSet::ARM_T32) ? strchr(part, ';') : NULL;
                if (end != NULL)
                    *end = 0;
                normalizeAsmLine(part);
                uint32 encoding = 0;
                uint size = 0;
                ArmAssemblerStream::assembleInstruction(type, features, cString(part),
                                                        address, itState, encoding, size);
                // The bytes in memory order
                for (uint i = 0; i < size; i++)
                {
                    uint8 b;
                    if (size == 2)
                        b = (uint8)(encoding >> (8 * i));
                    else if (type == ArmInstructionSet::ARM_T32)
                        b = (uint8)(encoding >> ((i < 2) ? (16 + 8 * i) : (8 * (i - 2))));
                    else
                        b = (uint8)(encoding >> (8 * i));
                    hex += cString(digits[b >> 4]);
                    hex += cString(digits[b & 0xf]);
                }
                address += size;
                // The it state of the next instruction: an it sets it (the
                // condition 1111 is 1110, as LLVM does), the others advance it
                if (type == ArmInstructionSet::ARM_T32)
                {
                    if ((size == 2) && ((encoding & 0xFF00) == 0xBF00) && ((encoding & 0xF) != 0))
                    {
                        itState = encoding & 0xFF;
                        if ((itState >> 4) == 15)
                            itState = (itState & 0x0F) | 0xE0;
                    } else if (itState != 0)
                    {
                        itState = ((itState & 7) == 0) ? 0 :
                                  ((itState & 0xE0) | ((itState << 1) & 0x1F));
                    }
                }
                if (end == NULL)
                    break;
                part = end + 1;
            }
            writeLine(cString("OK ") + hex);
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

// Calls 'callback' for each entry of the tables of an instruction set
static void forEachArmEntry(ArmInstructionSet::DisassemblerTypes type,
                            void (*callback)(const armdis::ArmEncodingEntry&, uint, void*),
                            void* context)
{
    for (uint size = 2; size <= 4; size += 2)
    {
        if ((size == 2) && (type != ArmInstructionSet::ARM_T32))
            continue;
        const armdis::ArmEncodingEntry* const* tables =
            ArmStreamDisassembler::getTables(type, size);
        for (; *tables != NULL; tables++)
            for (const armdis::ArmEncodingEntry* entry = *tables; entry->m_mnemonic != NULL; entry++)
                callback(*entry, size, context);
    }
}

static void countEntry(const armdis::ArmEncodingEntry& entry, uint, void* context)
{
    ((uint*)context)[entry.m_feature]++;
}

static void printEntry(const armdis::ArmEncodingEntry& entry, uint size, void*)
{
    char text[256];
    snprintf(text, sizeof(text), "%08x %08x %u %x %u %s", entry.m_mask, entry.m_value,
             (unsigned)entry.m_feature, (unsigned)entry.m_flags, (unsigned)size, entry.m_mnemonic);
    writeLine(cString(text));
}

static int runArmFeatures(ArmInstructionSet::DisassemblerTypes type)
{
    uint counts[ArmFeatures::FEATURES_COUNT];
    for (uint i = 0; i < ArmFeatures::FEATURES_COUNT; i++)
        counts[i] = 0;
    forEachArmEntry(type, countEntry, counts);
    for (uint i = 0; i < ArmFeatures::FEATURES_COUNT; i++)
    {
        ArmFeatures::Feature feature = (ArmFeatures::Feature)i;
        ArmInstructionSet::DisassemblerTypes set = ArmFeatures::getInstructionSet(feature);
        // Each set lists its own features (the T32 list has the A32 ones too)
        bool listed = (set == type) ||
                      ((type == ArmInstructionSet::ARM_T32) && (set == ArmInstructionSet::ARM_A32));
        if (!listed)
            continue;
        char text[256];
        snprintf(text, sizeof(text), "%u %s %s %x %u", (unsigned)i,
                 (ArmFeatures::getName(feature)[0] == 0) ? "-" : ArmFeatures::getName(feature),
                 (set == ArmInstructionSet::ARM_A64) ? "a64" :
                 (set == ArmInstructionSet::ARM_T32) ? "t32" : "a32",
                 (unsigned)ArmFeatures::getSupport(feature), (unsigned)counts[i]);
        writeLine(cString(text));
    }
    return 0;
}

static int runArmEntries(ArmInstructionSet::DisassemblerTypes type)
{
    forEachArmEntry(type, printEntry, NULL);
    return 0;
}

/////////////////////////////////////////////////////////////////////////////
// ARM: run --arch a32|t32|a64 (tests/arm/semantics/TEST_PLAN.md, "The run
// protocol")

// The memory of the ARM run command. The window is [base, base + 0x10000), its
// bytes are the pattern of tests/semantics unless the state sets them. The
// code region (A64: 3 pages of 16 KB around the page of the pc, A32 / T32: 3
// pages of 4 KB) reads as brk #0x1234 words (A64) or zeros, the bytes of the
// code at the pc, and brk #0x1235 right after them (A64); an access outside
// the window and the code region is a fault (the access returns false). The
// written bytes are kept, the ones of the code region are not reported.
class ArmRunMemory : public SemanticMemory {
public:
    ArmRunMemory(const cBuffer& code, uint64 pc, bool is64) :
        m_code(code),
        m_pc(pc),
        m_is64(is64),
        m_windowBase(is64 ? 0x10100000000ULL : 0x20000000ULL),
        m_regionBase(is64 ? ((pc & ~(uint64)0x3FFF) - 0x4000) :
                            ((pc & ~(uint64)0xFFF) - 0x1000)),
        m_regionSize(is64 ? 0xC000 : 0x3000)
    {
    }

    // Set a byte of the memory before the run (mem=)
    void setInitial(uint64 address, uint8 value)
    {
        if (m_initial.hasKey(address))
            m_initial[address] = value;
        else
            m_initial.append(address, value);
    }

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            if (!getByte(address + i, buffer[i]))
                return false;
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            if (!isValid(address + i))
                return false;
        for (uint i = 0; i < size; i++)
        {
            if (m_written.hasKey(address + i))
                m_written[address + i] = buffer[i];
            else
                m_written.append(address + i, buffer[i]);
        }
        return true;
    }

    // Return the written bytes of the window as "address:bytes" runs sorted
    // by address, or "-" if nothing was written
    cString getWrittenRuns() const
    {
        cList<uint64> keys = m_written.keys();
        cArray<uint64> addresses(keys.length());
        uint count = 0;
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
        {
            if (!isWindow(*i))
                continue;
            // Insertion sort
            uint position = count++;
            while ((position > 0) && (addresses[position - 1] > *i))
            {
                addresses[position] = addresses[position - 1];
                position--;
            }
            addresses[position] = *i;
        }
        if (count == 0)
            return cString("-");

        cString result;
        for (uint i = 0; i < count; i++)
        {
            if ((i == 0) || (addresses[i] != addresses[i - 1] + 1))
            {
                if (i != 0)
                    result += cString(",");
                result += PatternMemory::hexString(addresses[i], 1) +
                          cString(":");
            }
            result += PatternMemory::hexString(m_written[addresses[i]], 2);
        }
        return result;
    }

private:
    bool isWindow(uint64 address) const
    {
        return (address - m_windowBase) < 0x10000;
    }

    bool isRegion(uint64 address) const
    {
        return (address - m_regionBase) < m_regionSize;
    }

    bool isValid(uint64 address) const
    {
        return isWindow(address) || isRegion(address);
    }

    // Read a byte: false if it isn't memory
    bool getByte(uint64 address, uint8& value) const
    {
        if (m_written.hasKey(address))
        {
            value = m_written[address];
            return true;
        }
        if ((address - m_pc) < m_code.getSize())
        {
            value = m_code[(uint)(address - m_pc)];
            return true;
        }
        if (isWindow(address))
        {
            value = m_initial.hasKey(address) ? m_initial[address] :
                    (uint8)((uint32)(address * 2654435761u) >> 24);
            return true;
        }
        if (!isRegion(address))
            return false;
        if (!m_is64)
        {
            value = 0;
            return true;
        }
        // brk #0x1235 right after the code, brk #0x1234 elsewhere
        const uint64 end = m_pc + m_code.getSize();
        const uint32 word = ((address >= end) && (address < end + 4)) ?
                            0xd42246a0u : 0xd4224680u;
        value = (uint8)(word >> (8 * (address & 3)));
        return true;
    }

    cBuffer m_code;
    uint64 m_pc;
    bool m_is64;
    uint64 m_windowBase;
    uint64 m_regionBase;
    uint64 m_regionSize;
    cHash<uint64, uint8> m_initial;
    cHash<uint64, uint8> m_written;
};

// The state of an ARM input line (the tokens of the protocol)
struct ArmRunState {
    ArmRunState(bool is64) :
        m_is64(is64),
        m_sp(is64 ? 0x10100008000ULL : 0x20008000ULL),
        m_pc(is64 ? 0x10000001000ULL : 0x10000ULL),
        m_lr(0),
        m_nzcv(0),
        m_fpcr(0),
        m_fpsr(0),
        m_apsr(0),
        m_fpscr(0),
        m_isSve(false),
        m_isStreaming(false),
        m_isZa(false),
        m_vl(128),
        m_svl(512)
    {
        memset(m_x, 0, sizeof(m_x));
        for (uint i = 0; i < 32; i++)
            m_hasV[i] = false;
    }

    bool m_is64;
    // x0..x30, or r0..r12
    uint64 m_x[31];
    uint64 m_sp;
    uint64 m_pc;
    uint64 m_lr;
    uint32 m_nzcv;
    uint32 m_fpcr;
    uint32 m_fpsr;
    uint32 m_apsr;
    uint32 m_fpscr;
    // v0..v31 (A64) and q0..q15 (A32), and the SVE state
    SemanticValue m_v[32];
    bool m_hasV[32];
    SemanticValue m_z[32];
    SemanticValue m_p[16];
    SemanticValue m_ffr;
    SemanticValue m_za[64];
    SemanticValue m_zt0;
    bool m_isSve;
    bool m_isStreaming;
    bool m_isZa;
    uint m_vl;
    uint m_svl;
    cHash<uint64, uint8> m_memory;
};

// Return true if the token name text[0..end) is 'prefix' followed by a decimal
// number below 'limit'
static bool parseIndexedName(const char* text, const char* end,
                             const char* prefix, uint limit, uint& index)
{
    const size_t length = strlen(prefix);
    if (((size_t)(end - text) <= length) || (strncmp(text, prefix, length) != 0))
        return false;
    uint value = 0;
    for (const char* p = text + length; p < end; p++)
    {
        if ((*p < '0') || (*p > '9'))
            return false;
        value = value * 10 + (uint)(*p - '0');
        if (value >= limit)
            return false;
    }
    index = value;
    return true;
}

// Parses mem=: "ADDR:HEX,ADDR:HEX" (or "-")
static bool parseArmMemory(const char* text, const char* end, ArmRunState& state)
{
    if ((end - text == 1) && (*text == '-'))
        return true;
    const char* p = text;
    while (p < end)
    {
        uint64 address = 0;
        uint digits = 0;
        while ((p < end) && (hexValue(*p) >= 0))
        {
            address = address * 16 + (uint64)hexValue(*p);
            p++;
            digits++;
        }
        if ((digits == 0) || (digits > 16) || (p >= end) || (*p != ':'))
            return false;
        p++;
        uint count = 0;
        while ((p + 1 < end) && (hexValue(p[0]) >= 0) && (hexValue(p[1]) >= 0))
        {
            const uint8 byte = (uint8)((hexValue(p[0]) << 4) | hexValue(p[1]));
            if (state.m_memory.hasKey(address + count))
                state.m_memory[address + count] = byte;
            else
                state.m_memory.append(address + count, byte);
            p += 2;
            count++;
        }
        if (count == 0)
            return false;
        if (p < end)
        {
            if ((*p != ',') || (p + 1 >= end))
                return false;
            p++;
        }
    }
    return true;
}

// Parses "x0=1 sp=.. pc=.. nzcv=4 v0=.. mem=.." (A64) or "r0=1 sp=.. lr=..
// pc=.. apsr=.. q0=.. mem=.." (A32, T32). Returns false on a malformed token
static bool parseArmState(const char* text, ArmRunState& state)
{
    const char* p = text;
    while (*p != 0)
    {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        {
            p++;
            continue;
        }
        const char* tokenEnd = p;
        while ((*tokenEnd != 0) && (*tokenEnd != ' ') && (*tokenEnd != '\t') &&
               (*tokenEnd != '\n') && (*tokenEnd != '\r'))
            tokenEnd++;
        const char* equals = (const char*)memchr(p, '=', (size_t)(tokenEnd - p));
        if (equals == NULL)
            return false;
        const char* value = equals + 1;
        uint index = 0;
        bool ok = true;
        SemanticValue wide;
        if (state.m_is64 && parseIndexedName(p, equals, "x", 31, index))
            ok = parseNumber(value, tokenEnd, 64, state.m_x[index]);
        else if (!state.m_is64 && parseIndexedName(p, equals, "r", 13, index))
            ok = parseNumber(value, tokenEnd, 32, state.m_x[index]);
        else if (state.m_is64 && parseIndexedName(p, equals, "v", 32, index))
        {
            ok = parseHexWide(value, tokenEnd, 128, state.m_v[index]);
            state.m_hasV[index] = true;
        }
        else if (!state.m_is64 && parseIndexedName(p, equals, "q", 16, index))
            ok = parseHexWide(value, tokenEnd, 128, state.m_v[index]);
        else if (state.m_is64 && parseIndexedName(p, equals, "z", 32, index))
        {
            ok = parseHexWide(value, tokenEnd, 512, state.m_z[index]);
            state.m_isSve = true;
        }
        else if (state.m_is64 && parseIndexedName(p, equals, "p", 16, index))
            ok = parseHexWide(value, tokenEnd, 64, state.m_p[index]);
        else if (state.m_is64 && parseIndexedName(p, equals, "za", 64, index))
            ok = parseHexWide(value, tokenEnd, 512, state.m_za[index]);
        else
        {
            const cString name(cString(p).left((uint)(equals - p)));
            uint64 number = 0;
            if (name == "sp")
                ok = parseNumber(value, tokenEnd, 64, state.m_sp);
            else if (name == "pc")
                ok = parseNumber(value, tokenEnd, 64, state.m_pc);
            else if (!state.m_is64 && (name == "lr"))
                ok = parseNumber(value, tokenEnd, 32, state.m_lr);
            else if (state.m_is64 && (name == "nzcv"))
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_nzcv = (uint32)number;
            } else if (state.m_is64 && (name == "fpcr"))
                ok = parseWord(value, tokenEnd, state.m_fpcr);
            else if (state.m_is64 && (name == "fpsr"))
                ok = parseWord(value, tokenEnd, state.m_fpsr);
            else if (!state.m_is64 && (name == "apsr"))
                ok = parseWord(value, tokenEnd, state.m_apsr);
            else if (!state.m_is64 && (name == "fpscr"))
                ok = parseWord(value, tokenEnd, state.m_fpscr);
            else if (state.m_is64 && (name == "ffr"))
            {
                ok = parseHexWide(value, tokenEnd, 64, state.m_ffr);
            } else if (state.m_is64 && (name == "zt0"))
                ok = parseHexWide(value, tokenEnd, 512, state.m_zt0);
            else if (state.m_is64 && (name == "sve"))
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_isSve = state.m_isSve || (number != 0);
            } else if (state.m_is64 && (name == "sm"))
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_isStreaming = number != 0;
                state.m_isSve = state.m_isSve || state.m_isStreaming;
            } else if (state.m_is64 && (name == "za"))
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_isZa = number != 0;
            } else if (state.m_is64 && (name == "vl"))
            {
                ok = parseNumber(value, tokenEnd, 16, number);
                state.m_vl = (uint)number;
            } else if (state.m_is64 && (name == "svl"))
            {
                ok = parseNumber(value, tokenEnd, 16, number);
                state.m_svl = (uint)number;
            } else if (name == "mem")
                ok = parseArmMemory(value, tokenEnd, state);
            else
                ok = false;
        }
        if (!ok)
            return false;
        p = tokenEnd;
    }
    return true;
}

// The flag registers of the AArch32 apsr: bit, register
static const struct {
    uint m_register;
    uint m_bit;
} gArmApsrFlags[] = {
    { armdis::ARM_REG_N, 31 }, { armdis::ARM_REG_Z, 30 },
    { armdis::ARM_REG_C, 29 }, { armdis::ARM_REG_V, 28 },
    { armdis::ARM_REG_Q, 27 },
    { armdis::ARM_REG_GE0, 16 }, { armdis::ARM_REG_GE1, 17 },
    { armdis::ARM_REG_GE2, 18 }, { armdis::ARM_REG_GE3, 19 }
};

// Executes the instructions of a line of the ARM run protocol ("<hex bytes>
// ; <state>") as the IR of the lifter, and returns the result record
static cString runArmLine(char* line, ArmInstructionSet::DisassemblerTypes type)
{
    char* separator = strchr(line, ';');
    if (separator == NULL)
        XSTL_THROW(cException, XSTL_STRING("missing ';' before the state"), 0);
    *separator = 0;
    cBuffer bytes;
    if (!parseHex(line, bytes))
        XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);
    const bool is64 = type == ArmInstructionSet::ARM_A64;
    ArmRunState state(is64);
    if (!parseArmState(separator + 1, state))
        XSTL_THROW(cException, XSTL_STRING("bad state"), 0);
    if (state.m_isSve && ((state.m_vl < 128) || (state.m_vl > 512) ||
                          (state.m_svl < 128) || (state.m_svl > 512)))
        XSTL_THROW(cException, XSTL_STRING("bad vector length"), 0);

    const OpcodeSubsystems::DisassemblerType subsystem =
        is64 ? OpcodeSubsystems::DISASSEMBLER_ARM_64_LE :
        (type == ArmInstructionSet::ARM_T32) ?
            OpcodeSubsystems::DISASSEMBLER_THUMB_LE :
            OpcodeSubsystems::DISASSEMBLER_ARM_32_LE;
    // The description is the same for most of the lines: kept (building the
    // registers of a description costs more than running a block)
    static ArchitectureDescriptionPtr cachedArchitecture;
    static bool cachedIs64 = false;
    static uint cachedVl = 0;
    static uint cachedSvl = 0;
    if ((cachedArchitecture.getPointer() == NULL) || (cachedIs64 != is64) ||
        (is64 && ((cachedVl != state.m_vl) || (cachedSvl != state.m_svl))))
    {
        if (is64)
            cachedArchitecture = ArchitectureDescriptionPtr(
                            new Arm64Architecture(state.m_vl, state.m_svl));
        else
            cachedArchitecture = ArchitectureDescriptionPtr(new ArmArchitecture());
        cachedIs64 = is64;
        cachedVl = state.m_vl;
        cachedSvl = state.m_svl;
    }
    ArchitectureDescriptionPtr architecture = cachedArchitecture;
    ArmSemanticLifter lifter(subsystem, architecture);

    // Decode and lift the sequence at the pc
    const uint64 codeAddress = state.m_pc & ~(uint64)(is64 ? 3 : 1);
    cMemoryStream stream(bytes);
    ArmStreamDisassembler disassembler(type,
        BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
        ProcessorAddress(is64 ? ProcessorAddress::PROCESSOR_64 :
                                ProcessorAddress::PROCESSOR_32, codeAddress),
        false);
    SemanticBlock block(subsystem);
    while (!disassembler.isEndOfStream())
    {
        OpcodePtr opcode = disassembler.next();
        lifter.lift(opcode, block);
    }
    block.setFallThroughAddress(ProcessorAddress(is64 ?
        ProcessorAddress::PROCESSOR_64 : ProcessorAddress::PROCESSOR_32,
        codeAddress + bytes.getSize()));

    ArmRunMemory memory(bytes, codeAddress, is64);
    {
        cList<uint64> keys = state.m_memory.keys();
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
            memory.setInitial(*i, state.m_memory[*i]);
    }

    // Execute it from the state
    SemanticInterpreter interpreter(architecture, memory);
    if (is64)
    {
        using namespace armdis;
        for (uint i = 0; i < 31; i++)
            interpreter.setRegister(ARM64_REG_X0 + i, SemanticValue(state.m_x[i]));
        interpreter.setRegister(ARM64_REG_SP, SemanticValue(state.m_sp));
        interpreter.setRegister(ARM64_REG_PC, SemanticValue(codeAddress));
        interpreter.setRegister(ARM64_REG_N, SemanticValue((state.m_nzcv >> 3) & 1));
        interpreter.setRegister(ARM64_REG_Z, SemanticValue((state.m_nzcv >> 2) & 1));
        interpreter.setRegister(ARM64_REG_C, SemanticValue((state.m_nzcv >> 1) & 1));
        interpreter.setRegister(ARM64_REG_V, SemanticValue(state.m_nzcv & 1));
        interpreter.setRegister(ARM64_REG_FPCR, SemanticValue(state.m_fpcr));
        interpreter.setRegister(ARM64_REG_FPSR, SemanticValue(state.m_fpsr));
        interpreter.setRegister(ARM64_REG_SVCR, SemanticValue(
            (state.m_isStreaming ? 1 : 0) | (state.m_isZa ? 2 : 0)));
        for (uint i = 0; i < 32; i++)
        {
            // z is applied first, then v over its low 128 bits
            SemanticValue vector = state.m_z[i];
            if (state.m_hasV[i])
            {
                vector.setWord(0, state.m_v[i].getWord(0));
                vector.setWord(1, state.m_v[i].getWord(1));
            }
            interpreter.setRegister(ARM64_REG_Z0 + i, vector);
        }
        for (uint i = 0; i < 16; i++)
            interpreter.setRegister(ARM64_REG_P0 + i, state.m_p[i]);
        interpreter.setRegister(ARM64_REG_FFR, state.m_ffr);
        for (uint i = 0; i < 64; i++)
            interpreter.setRegister(ARM64_REG_ZA_ROW0 + i, state.m_za[i]);
        interpreter.setRegister(ARM64_REG_ZT0, state.m_zt0);
    }
    else
    {
        using namespace armdis;
        for (uint i = 0; i < 13; i++)
            interpreter.setRegister(ARM_REG_R0 + i, SemanticValue(state.m_x[i]));
        interpreter.setRegister(ARM_REG_SP, SemanticValue(state.m_sp));
        interpreter.setRegister(ARM_REG_LR, SemanticValue(state.m_lr));
        interpreter.setRegister(ARM_REG_PC, SemanticValue(codeAddress));
        for (uint i = 0; i < sizeof(gArmApsrFlags) / sizeof(gArmApsrFlags[0]); i++)
            interpreter.setRegister(gArmApsrFlags[i].m_register,
                SemanticValue((state.m_apsr >> gArmApsrFlags[i].m_bit) & 1));
        interpreter.setRegister(ARM_REG_T, SemanticValue(
                (type == ArmInstructionSet::ARM_T32) ? 1 : 0));
        interpreter.setRegister(ARM_REG_FPSCR, SemanticValue(state.m_fpscr));
        for (uint i = 0; i < 16; i++)
            interpreter.setRegister(ARM_REG_Q0 + i, state.m_v[i]);
    }
    const SemanticInterpreter::ExitReason reason = interpreter.run(block);

    cString exitText;
    switch (reason)
    {
    case SemanticInterpreter::EXIT_BRANCH:
        exitText = "branch";
        break;
    case SemanticInterpreter::EXIT_FALL_THROUGH:
        exitText = "fall";
        break;
    case SemanticInterpreter::EXIT_TRAP:
        switch (interpreter.getTrapKind())
        {
        case SemanticOperation::TRAP_SYSTEM_CALL:
            exitText = "trap:svc";
            break;
        case SemanticOperation::TRAP_BREAKPOINT:
            exitText = "trap:brk";
            break;
        case SemanticOperation::TRAP_UNDEFINED:
            exitText = "trap:undef";
            break;
        default:
            exitText = "trap:fault";
            break;
        }
        break;
    case SemanticInterpreter::EXIT_MEMORY_FAULT:
        exitText = "trap:fault";
        break;
    case SemanticInterpreter::EXIT_HELPER:
        exitText = cString("helper:") + cString((int32)interpreter.getHelperNumber());
        break;
    case SemanticInterpreter::EXIT_UNDEFINED:
        exitText = "undefined";
        break;
    default:
        XSTL_THROW(cException, XSTL_STRING("the block didn't finish"), 0);
    }

    cString result = cString("OK exit=") + exitText;
    const bool isFall = reason == SemanticInterpreter::EXIT_FALL_THROUGH;
    using namespace armdis;
    if (is64)
    {
        if (state.m_isSve)
            result += state.m_isStreaming ? cString(" sve=1 sm=1") : cString(" sve=1");
        if (state.m_isZa)
            result += " za=1";
        if (state.m_isSve)
            result += cString(" vl=") + PatternMemory::hexString(state.m_vl, 1) +
                      cString(" svl=") + PatternMemory::hexString(state.m_svl, 1);
        for (uint i = 0; i < 31; i++)
            result += cString(" x") + cString((int32)i) + cString("=") +
                      registerHex(interpreter, ARM64_REG_X0 + i, 16);
        result += cString(" sp=") + registerHex(interpreter, ARM64_REG_SP, 16);
        result += cString(" pc=") + registerHex(interpreter, ARM64_REG_PC, 16);
        uint nzcv = 0;
        if (interpreter.getRegister(ARM64_REG_N).getBits(0, 1) != 0) nzcv |= 8;
        if (interpreter.getRegister(ARM64_REG_Z).getBits(0, 1) != 0) nzcv |= 4;
        if (interpreter.getRegister(ARM64_REG_C).getBits(0, 1) != 0) nzcv |= 2;
        if (interpreter.getRegister(ARM64_REG_V).getBits(0, 1) != 0) nzcv |= 1;
        result += cString(" nzcv=") + PatternMemory::hexString(nzcv, 1);
        result += cString(" fpcr=") + registerHex(interpreter, ARM64_REG_FPCR, 8);
        result += cString(" fpsr=") + registerHex(interpreter, ARM64_REG_FPSR, 8);
        for (uint i = 0; i < 32; i++)
            result += cString(" v") + cString((int32)i) + cString("=") +
                      wideHexString(interpreter.getRegister(ARM64_REG_V0 + i), 128);
        if (state.m_isSve && isFall)
        {
            const uint vectorBits = state.m_isStreaming ? state.m_svl : state.m_vl;
            for (uint i = 0; i < 32; i++)
                result += cString(" z") + cString((int32)i) + cString("=") +
                          wideHexString(interpreter.getRegister(ARM64_REG_Z0 + i),
                                        vectorBits);
            for (uint i = 0; i < 16; i++)
                result += cString(" p") + cString((int32)i) + cString("=") +
                          wideHexString(interpreter.getRegister(ARM64_REG_P0 + i),
                                        (vectorBits / 32 == 0 ? 1 : vectorBits / 32) * 4);
            if (!state.m_isStreaming)
                result += cString(" ffr=") + wideHexString(
                    interpreter.getRegister(ARM64_REG_FFR),
                    (vectorBits / 32 == 0 ? 1 : vectorBits / 32) * 4);
            if (state.m_isZa)
            {
                for (uint i = 0; i < state.m_svl / 8; i++)
                    result += cString(" za") + cString((int32)i) + cString("=") +
                              wideHexString(interpreter.getRegister(
                                    ARM64_REG_ZA_ROW0 + i), state.m_svl);
                result += cString(" zt0=") + wideHexString(
                    interpreter.getRegister(ARM64_REG_ZT0), 512);
            }
        }
    } else
    {
        for (uint i = 0; i < 13; i++)
            result += cString(" r") + cString((int32)i) + cString("=") +
                      registerHex(interpreter, ARM_REG_R0 + i, 8);
        result += cString(" sp=") + registerHex(interpreter, ARM_REG_SP, 8);
        result += cString(" lr=") + registerHex(interpreter, ARM_REG_LR, 8);
        result += cString(" pc=") + registerHex(interpreter, ARM_REG_PC, 8);
        uint32 apsr = 0;
        for (uint i = 0; i < sizeof(gArmApsrFlags) / sizeof(gArmApsrFlags[0]); i++)
            if (interpreter.getRegister(gArmApsrFlags[i].m_register).getBits(0, 1) != 0)
                apsr |= (uint32)1 << gArmApsrFlags[i].m_bit;
        result += cString(" apsr=") + PatternMemory::hexString(apsr, 8);
        result += cString(" t=") + PatternMemory::hexString(
                    interpreter.getRegister(ARM_REG_T).getBits(0, 1), 1);
        result += cString(" fpscr=") + registerHex(interpreter, ARM_REG_FPSCR, 8);
        for (uint i = 0; i < 16; i++)
            result += cString(" q") + cString((int32)i) + cString("=") +
                      wideHexString(interpreter.getRegister(ARM_REG_Q0 + i), 128);
    }
    result += cString(" mem=") + memory.getWrittenRuns();
    return result;
}

static int runArmRun(ArmInstructionSet::DisassemblerTypes type)
{
    // (the state of SME has za: 64 rows of 128 digits, more than MAX_LINE)
    static char line[1 << 17];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            writeLine(runArmLine(line, type));
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(DisassemblerInvalidOpcodeException&)
        {
            // The bits are not an instruction of the tables: not lifted
            writeLine(cString("OK exit=undefined"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}


/////////////////////////////////////////////////////////////////////////////
// RISC-V: --arch rv32|rv64 [--mattr <list>] [--format no-aliases,numeric] [--no-rvc]
//
//   dis    each line: [@<hex address> ]<groups of 4 / 8 hex digits, the values
//          of the instructions as objdump prints them>
//          -> "OK <size> <text> [; <text>...]" | "INVALID <size>" | "ERR <message>"
//   sweep  each line: [@<hex address> ]<raw bytes in memory order>, decoded as a
//          linear sweep with the fault tolerance on
//          -> "OK <size>:<text> ; ..." ("1:<unknown>" for an invalid byte)
//   asm    each line: [@<hex address> ]<statement> -> "OK <hex bytes>" | "ERR <message>"
//   features / entries / set: the support matrix, the encodings, the features
//          of --mattr

// Parses the hex of an instruction: groups of 4 (a compressed instruction) or
// 8 (a 32 bit one) hex digits, each the value of the instruction as objdump
// prints it. Appends the little endian bytes to 'out'
static bool parseRiscvHex(const char* text, cBuffer& out)
{
    uint8 bytes[64];
    uint count = 0;
    while (*text != 0)
    {
        while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r')
            text++;
        if (*text == 0)
            break;
        uint digits = 0;
        uint32 value = 0;
        while (hexValue(*text) >= 0)
        {
            value = (value << 4) | (uint32)hexValue(*text);
            digits++;
            text++;
        }
        if (((digits != 4) && (digits != 8)) ||
            ((*text != 0) && (*text != ' ') && (*text != '\t') && (*text != '\n') && (*text != '\r')))
            return false;
        if (count + digits / 2 > sizeof(bytes))
            return false;
        for (uint i = 0; i < digits / 2; i++)
            bytes[count++] = (uint8)(value >> (8 * i));
    }
    if (count == 0)
        return false;
    out.changeSize(count);
    for (uint i = 0; i < count; i++)
        out[i] = bytes[i];
    return true;
}

// Parses contiguous hex bytes in memory order ("154537250900")
static bool parseRiscvBytes(const char* text, cBuffer& out)
{
    static uint8 bytes[1 << 16];
    uint count = 0;
    while (*text == ' ' || *text == '\t')
        text++;
    while (hexValue(text[0]) >= 0 && hexValue(text[1]) >= 0)
    {
        if (count >= sizeof(bytes))
            return false;
        bytes[count++] = (uint8)((hexValue(text[0]) << 4) | hexValue(text[1]));
        text += 2;
    }
    while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r')
        text++;
    if (*text != 0 || count == 0)
        return false;
    out.changeSize(count);
    for (uint i = 0; i < count; i++)
        out[i] = bytes[i];
    return true;
}

static ProcessorAddress riscvAddress(RiscvInstructionSet::DisassemblerTypes type, uint64 address)
{
    return ProcessorAddress((type == RiscvInstructionSet::RISCV_RV64) ?
                                ProcessorAddress::PROCESSOR_64 : ProcessorAddress::PROCESSOR_32,
                            address);
}

static int runRiscvDis(RiscvInstructionSet::DisassemblerTypes type, const RiscvFeatureSet& features,
                       int formatType)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            const char* text = line;
            uint64 address = parseAddressPrefix(text);
            cBuffer bytes;
            if (!parseRiscvHex(text, bytes))
                XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);

            cMemoryStream stream(bytes);
            RiscvStreamDisassembler disassembler(type,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                riscvAddress(type, address), false, features);
            XSTL_TRY
            {
                // The texts of a sequence are joined with " ; "
                cString texts;
                uint total = 0;
                bool isFirst = true;
                while (!disassembler.isEndOfStream())
                {
                    OpcodePtr opcode = disassembler.next();
                    DefaultOpcodeDataFormatter formatter(1);
                    OpcodeFormatterPtr fr = disassembler.getOpcodeFormat(opcode, formatter, formatType);
                    if (!isFirst)
                        texts += " ; ";
                    texts += fr->string();
                    total += opcode->getOpcodeSize();
                    isFirst = false;
                }
                writeLine(cString("OK ") + cString((int32)total) + " " + texts);
            }
            XSTL_CATCH(DisassemblerInvalidOpcodeException&)
            {
                writeLine(cString("INVALID ") + cString((int32)bytes.getSize()));
            }
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitize(e.getMessage()));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

static int runRiscvSweep(RiscvInstructionSet::DisassemblerTypes type, const RiscvFeatureSet& features,
                         int formatType)
{
    static char line[(1 << 17) + 64];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            const char* text = line;
            uint64 address = parseAddressPrefix(text);
            cBuffer bytes;
            if (!parseRiscvBytes(text, bytes))
                XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);

            cMemoryStream stream(bytes);
            RiscvStreamDisassembler disassembler(type,
                BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
                riscvAddress(type, address), true, features);
            cString texts;
            bool isFirst = true;
            XSTL_TRY
            {
                while (!disassembler.isEndOfStream())
                {
                    OpcodePtr opcode = disassembler.next();
                    DefaultOpcodeDataFormatter formatter(1);
                    OpcodeFormatterPtr fr = disassembler.getOpcodeFormat(opcode, formatter, formatType);
                    if (!isFirst)
                        texts += " ; ";
                    if (opcode->getType() == OpcodeSubsystems::DISASSEMBLER_INVALID_OPCODE)
                        texts += cString("1:<unknown>");
                    else
                        texts += cString((int32)opcode->getOpcodeSize()) + ":" + fr->string();
                    isFirst = false;
                }
            }
            XSTL_CATCH(DisassemblerEndOfStreamException&)
            {
                // (a truncated last instruction)
                if (!isFirst)
                    texts += " ; ";
                texts += cString("?:<truncated>");
            }
            writeLine(cString("OK ") + texts);
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitize(e.getMessage()));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

static int runRiscvAsm(RiscvInstructionSet::DisassemblerTypes type, const RiscvFeatureSet& features,
                       bool isCompressing)
{
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), stdin))
    {
        const char* text = line;
        parseAddressPrefix(text);
        char copy[MAX_LINE];
        strncpy(copy, text, sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = 0;
        normalizeAsmLine(copy);
        if (copy[0] == 0)
        {
            writeLine(cString("ERR empty instruction"));
            continue;
        }
        XSTL_TRY
        {
            FirstPassBinaryPtr binary(new FirstPassBinary(RiscvInstructionSet::toSubsystem(type), false));
            binary->createNewBlockWithoutChange(0, StackInterfacePtr(new CliStackInterface(binary)));
            binary->changeBasicBlock(0);
            {
                // (the stream is used directly so that errors are raised here)
                RiscvAssemblerStream stream(*binary, type, features);
                stream.setCompression(isCompressing);
                stream << copy << endl;
                stream.assemble();
            }
            const cBuffer& data = binary->getCurrentBlockData();
            cString hex;
            static const char digits[] = "0123456789abcdef";
            for (uint i = 0; i < data.getSize(); i++)
            {
                uint8 b = data[i];
                hex += cString(digits[b >> 4]);
                hex += cString(digits[b & 0xf]);
            }
            writeLine(cString("OK ") + hex);
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

// Calls 'callback' for each entry of the tables
static void forEachRiscvEntry(void (*callback)(const riscvdis::RiscvEncodingEntry&, uint, void*),
                              void* context)
{
    for (uint size = 2; size <= 4; size += 2)
    {
        const riscvdis::RiscvEncodingEntry* const* tables = RiscvStreamDisassembler::getTables(size);
        for (; *tables != NULL; tables++)
            for (const riscvdis::RiscvEncodingEntry* entry = *tables; entry->m_mnemonic != NULL; entry++)
                callback(*entry, size, context);
    }
}

static void countRiscvEntry(const riscvdis::RiscvEncodingEntry& entry, uint, void* context)
{
    ((uint*)context)[entry.m_feature]++;
}

static void printRiscvEntry(const riscvdis::RiscvEncodingEntry& entry, uint size, void*)
{
    char text[256];
    snprintf(text, sizeof(text), "%x %x %u %x %u %s", (unsigned int)entry.m_mask,
             (unsigned int)entry.m_value, (unsigned int)entry.m_feature,
             (unsigned int)entry.m_flags, (unsigned int)size, entry.m_mnemonic);
    writeLine(cString(text));
}

// "<index> <name> <profile status> <support hex> <entries>"
static int runRiscvFeatures()
{
    uint counts[RiscvFeatures::FEATURES_COUNT];
    for (uint i = 0; i < RiscvFeatures::FEATURES_COUNT; i++)
        counts[i] = 0;
    forEachRiscvEntry(countRiscvEntry, counts);
    for (uint i = 0; i < RiscvFeatures::FEATURES_COUNT; i++)
    {
        RiscvFeatures::Feature feature = (RiscvFeatures::Feature)i;
        char text[256];
        snprintf(text, sizeof(text), "%u %s %u %x %u", (unsigned int)i,
                 (RiscvFeatures::getName(feature)[0] == 0) ? "-" : RiscvFeatures::getName(feature),
                 (unsigned int)RiscvFeatures::getProfileStatus(feature),
                 (unsigned int)RiscvFeatures::getSupport(feature), (unsigned int)counts[i]);
        writeLine(cString(text));
    }
    return 0;
}

static int runRiscvEntries()
{
    forEachRiscvEntry(printRiscvEntry, NULL);
    return 0;
}

// The names of the features of the --mattr list
static int runRiscvSet(const RiscvFeatureSet& features)
{
    cString text;
    for (uint i = 0; i < RiscvFeatures::FEATURES_COUNT; i++)
        if (features.has((RiscvFeatures::Feature)i))
        {
            const char* name = RiscvFeatures::getName((RiscvFeatures::Feature)i);
            if (name[0] != 0)
                text += cString(name) + " ";
        }
    writeLine(text);
    return 0;
}

/////////////////////////////////////////////////////////////////////////////
// RISC-V: run --arch rv32|rv64 (tests/riscv/semantics/TEST_PLAN.md, "The run
// protocol")

// The memory of the RISC-V run command. The data window is [win, win + size)
// (the default is 0x80100000 and 0x10000), its bytes are the pattern of
// tests/semantics unless the state sets them. The code region (3 pages of
// 4 KB around the page of the pc) reads as the bytes of the code at the pc
// and zeros elsewhere; an access outside the window and the code region is a
// fault (the access returns false). The written bytes are kept, the ones of
// the code region are not reported.
class RiscvRunMemory : public SemanticMemory {
public:
    RiscvRunMemory(const cBuffer& code, uint64 pc, uint64 windowBase,
                   uint64 windowSize, bool isShadowStack = false) :
        m_code(code),
        m_pc(pc),
        m_windowBase(windowBase),
        m_windowSize(windowSize),
        m_regionBase((pc & ~(uint64)0xFFF) - 0x1000),
        m_regionSize(0x3000),
        m_isShadowStack(isShadowStack)
    {
    }

    // Set a byte of the memory before the run (mem=)
    void setInitial(uint64 address, uint8 value)
    {
        if (m_initial.hasKey(address))
            m_initial[address] = value;
        else
            m_initial.append(address, value);
    }

    virtual bool read(uint64 address, uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            if (!getByte(address + i, buffer[i]))
                return false;
        return true;
    }

    virtual bool write(uint64 address, const uint8* buffer, uint size)
    {
        for (uint i = 0; i < size; i++)
            if (!isWindow(address + i) && !isRegion(address + i))
                return false;
        for (uint i = 0; i < size; i++)
        {
            if (m_written.hasKey(address + i))
                m_written[address + i] = buffer[i];
            else
                m_written.append(address + i, buffer[i]);
        }
        return true;
    }

    // Return the written bytes of the window as "address:bytes" runs sorted
    // by address, or "-" if nothing was written
    cString getWrittenRuns(uint digits) const
    {
        cList<uint64> keys = m_written.keys();
        cArray<uint64> addresses(keys.length());
        uint count = 0;
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
        {
            if (!isWindow(*i))
                continue;
            // Insertion sort
            uint position = count++;
            while ((position > 0) && (addresses[position - 1] > *i))
            {
                addresses[position] = addresses[position - 1];
                position--;
            }
            addresses[position] = *i;
        }
        if (count == 0)
            return cString("-");

        cString result;
        for (uint i = 0; i < count; i++)
        {
            if ((i == 0) || (addresses[i] != addresses[i - 1] + 1))
            {
                if (i != 0)
                    result += cString(",");
                result += PatternMemory::hexString(addresses[i], digits) +
                          cString(":");
            }
            result += PatternMemory::hexString(m_written[addresses[i]], 2);
        }
        return result;
    }

private:
    // The shadow stack page of Zicfiss (the states of the CFI mode), which
    // reads as the data window does
    static const uint64 SHADOW_STACK_BASE = 0x80200000ULL;

    bool isWindow(uint64 address) const
    {
        return ((address - m_windowBase) < m_windowSize) ||
               (m_isShadowStack && ((address - SHADOW_STACK_BASE) < 0x1000));
    }

    bool isRegion(uint64 address) const
    {
        return (address - m_regionBase) < m_regionSize;
    }

    // Read a byte: false if it isn't memory
    bool getByte(uint64 address, uint8& value) const
    {
        if (m_written.hasKey(address))
        {
            value = m_written[address];
            return true;
        }
        if ((address - m_pc) < m_code.getSize())
        {
            value = m_code[(uint)(address - m_pc)];
            return true;
        }
        if (isWindow(address))
        {
            value = m_initial.hasKey(address) ? m_initial[address] :
                    (uint8)((uint32)(address * 2654435761u) >> 24);
            return true;
        }
        if (!isRegion(address))
            return false;
        value = 0;
        return true;
    }

    cBuffer m_code;
    uint64 m_pc;
    uint64 m_windowBase;
    uint64 m_windowSize;
    uint64 m_regionBase;
    uint64 m_regionSize;
    bool m_isShadowStack;
    cHash<uint64, uint8> m_initial;
    cHash<uint64, uint8> m_written;
};

// The state of a RISC-V input line (the tokens of the protocol)
struct RiscvRunState {
    RiscvRunState(bool is64) :
        m_is64(is64),
        m_pc(is64 ? 0x80001000ULL : 0x80001000ULL),
        m_fcsr(0),
        m_isVector(false),
        m_vlen(128),
        m_vl(0),
        m_vtype(0),
        m_vstart(0),
        m_vxrm(0),
        m_vxsat(0),
        m_ssp(0),
        m_elp(0),
        m_isCfi(false),
        m_reservedAddress(0),
        m_reservedSize(0),
        m_windowBase(0x80100000ULL),
        m_windowSize(0x10000)
    {
        memset(m_x, 0, sizeof(m_x));
        memset(m_f, 0, sizeof(m_f));
    }

    bool m_is64;
    // x0..x31 (x0 is not set)
    uint64 m_x[32];
    uint64 m_pc;
    uint64 m_f[32];
    uint32 m_fcsr;
    // The vector state: v0..v31 and the CSRs. Any of the tokens sets
    // m_isVector, which adds the vector state to the result
    bool m_isVector;
    uint m_vlen;
    SemanticValue m_v[32];
    uint64 m_vl;
    uint64 m_vtype;
    uint64 m_vstart;
    uint32 m_vxrm;
    uint32 m_vxsat;
    uint64 m_ssp;
    uint32 m_elp;
    // Zicfilp and Zicfiss are enabled: the line has the ssp or elp token
    bool m_isCfi;
    uint64 m_reservedAddress;
    uint64 m_reservedSize;
    uint64 m_windowBase;
    uint64 m_windowSize;
    cHash<uint64, uint8> m_memory;
};

// Parses mem=: "ADDR:HEX,ADDR:HEX" (or "-")
static bool parseRiscvMemory(const char* text, const char* end,
                             RiscvRunState& state)
{
    if ((end - text == 1) && (*text == '-'))
        return true;
    const char* p = text;
    while (p < end)
    {
        uint64 address = 0;
        uint digits = 0;
        while ((p < end) && (hexValue(*p) >= 0))
        {
            address = address * 16 + (uint64)hexValue(*p);
            p++;
            digits++;
        }
        if ((digits == 0) || (digits > 16) || (p >= end) || (*p != ':'))
            return false;
        p++;
        uint count = 0;
        while ((p + 1 < end) && (hexValue(p[0]) >= 0) && (hexValue(p[1]) >= 0))
        {
            const uint8 byte = (uint8)((hexValue(p[0]) << 4) | hexValue(p[1]));
            if (state.m_memory.hasKey(address + count))
                state.m_memory[address + count] = byte;
            else
                state.m_memory.append(address + count, byte);
            p += 2;
            count++;
        }
        if (count == 0)
            return false;
        if (p < end)
        {
            if ((*p != ',') || (p + 1 >= end))
                return false;
            p++;
        }
    }
    return true;
}

// Parses "ADDR:SIZE" (hexadecimal)
static bool parseRiscvPair(const char* text, const char* end, uint64& first,
                           uint64& second)
{
    const char* colon = (const char*)memchr(text, ':', (size_t)(end - text));
    if (colon == NULL)
        return false;
    return parseNumber(text, colon, 64, first) &&
           parseNumber(colon + 1, end, 64, second);
}

// Parses "x1=1 pc=.. f0=.. fcsr=.. v0=.. vl=.. vtype=.. mem=..". Returns
// false on a malformed token
static bool parseRiscvState(const char* text, RiscvRunState& state)
{
    const uint xlen = state.m_is64 ? 64 : 32;
    const char* p = text;
    while (*p != 0)
    {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        {
            p++;
            continue;
        }
        const char* tokenEnd = p;
        while ((*tokenEnd != 0) && (*tokenEnd != ' ') && (*tokenEnd != '\t') &&
               (*tokenEnd != '\n') && (*tokenEnd != '\r'))
            tokenEnd++;
        const char* equals = (const char*)memchr(p, '=', (size_t)(tokenEnd - p));
        if (equals == NULL)
            return false;
        const char* value = equals + 1;
        uint index = 0;
        bool ok = true;
        uint64 number = 0;
        if (parseIndexedName(p, equals, "x", 32, index) && (index != 0))
            ok = parseNumber(value, tokenEnd, xlen, state.m_x[index]);
        else if (parseIndexedName(p, equals, "f", 32, index))
            ok = parseNumber(value, tokenEnd, 64, state.m_f[index]);
        else if (parseIndexedName(p, equals, "v", 32, index))
        {
            ok = parseHexWide(value, tokenEnd, 512, state.m_v[index]);
            state.m_isVector = true;
        }
        else
        {
            const cString name(cString(p).left((uint)(equals - p)));
            if (name == "pc")
                ok = parseNumber(value, tokenEnd, xlen, state.m_pc);
            else if (name == "fcsr")
                ok = parseWord(value, tokenEnd, state.m_fcsr);
            else if (name == "vlen")
            {
                ok = parseNumber(value, tokenEnd, 16, number);
                state.m_vlen = (uint)number;
                state.m_isVector = true;
            } else if (name == "vl")
            {
                ok = parseNumber(value, tokenEnd, xlen, state.m_vl);
                state.m_isVector = true;
            } else if (name == "vtype")
            {
                ok = parseNumber(value, tokenEnd, xlen, state.m_vtype);
                state.m_isVector = true;
            } else if (name == "vstart")
            {
                ok = parseNumber(value, tokenEnd, xlen, state.m_vstart);
                state.m_isVector = true;
            } else if (name == "vxrm")
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_vxrm = (uint32)number & 3;
                state.m_isVector = true;
            } else if (name == "vxsat")
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_vxsat = (uint32)number & 1;
                state.m_isVector = true;
            } else if (name == "ssp")
            {
                ok = parseNumber(value, tokenEnd, xlen, state.m_ssp);
                state.m_isCfi = true;
            } else if (name == "elp")
            {
                ok = parseNumber(value, tokenEnd, 4, number);
                state.m_elp = (uint32)number & 1;
                state.m_isCfi = true;
            } else if (name == "reserved")
                ok = parseRiscvPair(value, tokenEnd, state.m_reservedAddress,
                                    state.m_reservedSize);
            else if (name == "win")
                ok = parseRiscvPair(value, tokenEnd, state.m_windowBase,
                                    state.m_windowSize);
            else if (name == "mem")
                ok = parseRiscvMemory(value, tokenEnd, state);
            else
                ok = false;
        }
        if (!ok)
            return false;
        p = tokenEnd;
    }
    return true;
}

// Executes the instructions of a line of the RISC-V run protocol ("<hex
// bytes> ; <state>") as the IR of the lifter, and returns the result record
static cString runRiscvLine(char* line,
                            RiscvInstructionSet::DisassemblerTypes type,
                            uint defaultVlen)
{
    char* separator = strchr(line, ';');
    if (separator == NULL)
        XSTL_THROW(cException, XSTL_STRING("missing ';' before the state"), 0);
    *separator = 0;
    cBuffer bytes;
    if (!parseHex(line, bytes))
        XSTL_THROW(cException, XSTL_STRING("bad hex input"), 0);
    const bool is64 = type == RiscvInstructionSet::RISCV_RV64;
    const uint xlen = is64 ? 64 : 32;
    const uint digits = xlen / 4;
    RiscvRunState state(is64);
    state.m_vlen = defaultVlen;
    if (!parseRiscvState(separator + 1, state))
        XSTL_THROW(cException, XSTL_STRING("bad state"), 0);
    if ((state.m_vlen < 128) || (state.m_vlen > 512) ||
        ((state.m_vlen & (state.m_vlen - 1)) != 0))
        XSTL_THROW(cException, XSTL_STRING("bad vector length"), 0);

    const OpcodeSubsystems::DisassemblerType subsystem =
                        RiscvInstructionSet::toSubsystem(type);
    // The description is the same for most of the lines: kept (building the
    // registers of a description costs more than running a block)
    static ArchitectureDescriptionPtr cachedArchitecture;
    static RiscvInstructionSet::DisassemblerTypes cachedType = type;
    static uint cachedVlen = 0;
    static bool cachedCfi = false;
    if ((cachedArchitecture.getPointer() == NULL) || (cachedType != type) ||
        (cachedVlen != state.m_vlen) || (cachedCfi != state.m_isCfi))
    {
        cachedArchitecture = ArchitectureDescriptionPtr(
                            new RiscvArchitecture(type, state.m_vlen,
                                                  state.m_isCfi));
        cachedType = type;
        cachedVlen = state.m_vlen;
        cachedCfi = state.m_isCfi;
    }
    ArchitectureDescriptionPtr architecture = cachedArchitecture;
    RiscvSemanticLifter lifter(subsystem, architecture);

    // Decode and lift the sequence at the pc
    const uint64 addressMask = is64 ? ~(uint64)0 : 0xFFFFFFFFULL;
    const uint64 codeAddress = state.m_pc & ~(uint64)1 & addressMask;
    SemanticBlock block(subsystem);
    uint offset = 0;
    while (offset < bytes.getSize())
    {
        if (offset + 2 > bytes.getSize())
            XSTL_THROW(cException, XSTL_STRING("truncated instruction"), 0);
        const uint16 parcel = (uint16)(bytes[offset] | (bytes[offset + 1] << 8));
        const uint size = RiscvInstructionSet::getInstructionSize(parcel);
        if ((size == 0) || (offset + size > bytes.getSize()))
            XSTL_THROW(cException, XSTL_STRING("truncated instruction"), 0);
        uint32 encoding = parcel;
        if (size == 4)
            encoding |= (uint32)bytes[offset + 2] << 16 |
                        (uint32)bytes[offset + 3] << 24;
        RiscvOpcodePtr decoded = RiscvStreamDisassembler::decode(type,
                encoding, size, (codeAddress + offset) & addressMask,
                RiscvFeatureSet::all());
        // The bits are not an instruction of the tables: not lifted
        if (decoded.getPointer() == NULL)
            return cString("OK exit=undefined");
        lifter.lift(OpcodePtr(decoded.getPointer(), SMARTPTR_DESTRUCT_NONE),
                    block);
        offset += size;
    }
    block.setFallThroughAddress(ProcessorAddress(is64 ?
        ProcessorAddress::PROCESSOR_64 : ProcessorAddress::PROCESSOR_32,
        (codeAddress + bytes.getSize()) & addressMask));

    RiscvRunMemory memory(bytes, codeAddress, state.m_windowBase,
                          state.m_windowSize, state.m_isCfi);
    {
        cList<uint64> keys = state.m_memory.keys();
        for (cList<uint64>::iterator i = keys.begin(); i != keys.end(); i++)
            memory.setInitial(*i, state.m_memory[*i]);
    }

    // Execute it from the state
    using namespace riscvdis;
    SemanticInterpreter interpreter(architecture, memory);
    for (uint i = 1; i < 32; i++)
        interpreter.setRegister(RISCV_REG_X0 + i, SemanticValue(state.m_x[i]));
    interpreter.setRegister(RISCV_REG_PC, SemanticValue(codeAddress));
    for (uint i = 0; i < 32; i++)
        interpreter.setRegister(RISCV_REG_F0 + i, SemanticValue(state.m_f[i]));
    interpreter.setRegister(RISCV_REG_FCSR, SemanticValue(state.m_fcsr & 0xFF));
    interpreter.setRegister(RISCV_REG_SSP, SemanticValue(state.m_ssp));
    interpreter.setRegister(RISCV_REG_ELP, SemanticValue(state.m_elp));
    interpreter.setRegister(RISCV_REG_RESERVATION_ADDRESS,
                            SemanticValue(state.m_reservedAddress));
    interpreter.setRegister(RISCV_REG_RESERVATION_SIZE,
                            SemanticValue(state.m_reservedSize));
    for (uint i = 0; i < 32; i++)
        interpreter.setRegister(RISCV_REG_V0 + i, state.m_v[i]);
    interpreter.setRegister(RISCV_REG_VL, SemanticValue(state.m_vl));
    interpreter.setRegister(RISCV_REG_VTYPE, SemanticValue(state.m_vtype));
    interpreter.setRegister(RISCV_REG_VSTART, SemanticValue(state.m_vstart));
    interpreter.setRegister(RISCV_REG_VCSR, SemanticValue(
                                state.m_vxsat | (state.m_vxrm << 1)));
    SemanticInterpreter::ExitReason reason = interpreter.run(block);
    // The helpers the reference implementation has (RiscvHelpers) are run
    // here; the others (the privileged instructions) are reported. The run
    // is a user mode run: a CSR the helper doesn't have is not accessible,
    // which is an illegal instruction
    bool isIllegalCsr = false;
    while (reason == SemanticInterpreter::EXIT_HELPER)
    {
        SemanticValue helperResult;
        if (!RiscvHelpers::execute(interpreter, xlen, helperResult))
        {
            isIllegalCsr = (interpreter.getHelperNumber() == riscvdis::RISCV_HELPER_READ_CSR) ||
                           (interpreter.getHelperNumber() == riscvdis::RISCV_HELPER_WRITE_CSR);
            break;
        }
        reason = interpreter.resume(helperResult);
    }

    cString exitText;
    switch (reason)
    {
    case SemanticInterpreter::EXIT_BRANCH:
        exitText = "branch";
        break;
    case SemanticInterpreter::EXIT_FALL_THROUGH:
        exitText = "fall";
        break;
    case SemanticInterpreter::EXIT_TRAP:
        switch (interpreter.getTrapKind())
        {
        case SemanticOperation::TRAP_SYSTEM_CALL:
            exitText = "trap:ecall";
            break;
        case SemanticOperation::TRAP_BREAKPOINT:
            exitText = "trap:ebreak";
            break;
        case SemanticOperation::TRAP_UNDEFINED:
            exitText = "trap:illegal";
            break;
        default:
            exitText = (interpreter.getTrapNumber() == RISCV_TRAP_SOFTWARE_CHECK) ?
                       "trap:swcheck" : "trap:fault";
            break;
        }
        break;
    case SemanticInterpreter::EXIT_MEMORY_FAULT:
        exitText = "trap:fault";
        break;
    case SemanticInterpreter::EXIT_HELPER:
        exitText = isIllegalCsr ? cString("trap:illegal") :
                   (cString("helper:") + cString((int32)interpreter.getHelperNumber()));
        break;
    case SemanticInterpreter::EXIT_UNDEFINED:
        exitText = "undefined";
        break;
    default:
        XSTL_THROW(cException, XSTL_STRING("the block didn't finish"), 0);
    }

    cString result = cString("OK exit=") + exitText;
    for (uint i = 1; i < 32; i++)
        result += cString(" x") + cString((int32)i) + cString("=") +
                  registerHex(interpreter, RISCV_REG_X0 + i, digits);
    result += cString(" pc=") + registerHex(interpreter, RISCV_REG_PC, digits);
    for (uint i = 0; i < 32; i++)
        result += cString(" f") + cString((int32)i) + cString("=") +
                  registerHex(interpreter, RISCV_REG_F0 + i, 16);
    result += cString(" fcsr=") + registerHex(interpreter, RISCV_REG_FCSR, 8);
    result += cString(" ssp=") + registerHex(interpreter, RISCV_REG_SSP, digits);
    result += cString(" elp=") + registerHex(interpreter, RISCV_REG_ELP, 1);
    result += cString(" reserved=") +
              registerHex(interpreter, RISCV_REG_RESERVATION_ADDRESS, digits) +
              cString(":") + PatternMemory::hexString(interpreter.getRegister(
                    RISCV_REG_RESERVATION_SIZE).getWord(0), 1);
    if (state.m_isVector)
    {
        result += cString(" vlen=") + PatternMemory::hexString(state.m_vlen, 1);
        result += cString(" vl=") + registerHex(interpreter, RISCV_REG_VL, digits);
        result += cString(" vtype=") + registerHex(interpreter, RISCV_REG_VTYPE,
                                                   digits);
        result += cString(" vstart=") + registerHex(interpreter,
                                                    RISCV_REG_VSTART, digits);
        const uint64 vcsr = interpreter.getRegister(RISCV_REG_VCSR).getWord(0);
        result += cString(" vxrm=") + PatternMemory::hexString((vcsr >> 1) & 3, 1);
        result += cString(" vxsat=") + PatternMemory::hexString(vcsr & 1, 1);
        for (uint i = 0; i < 32; i++)
            result += cString(" v") + cString((int32)i) + cString("=") +
                      wideHexString(interpreter.getRegister(RISCV_REG_V0 + i),
                                    state.m_vlen);
    }
    result += cString(" mem=") + memory.getWrittenRuns(digits);
    return result;
}

static int runRiscvRun(RiscvInstructionSet::DisassemblerTypes type,
                       uint vlen)
{
    // (the vector registers are 32 * 128 digits at most)
    static char line[1 << 17];
    while (fgets(line, sizeof(line), stdin))
    {
        XSTL_TRY
        {
            writeLine(runRiscvLine(line, type, vlen));
        }
        XSTL_CATCH(DisassemblerEndOfStreamException&)
        {
            writeLine(cString("ERR truncated instruction (end of stream)"));
        }
        XSTL_CATCH(DisassemblerInvalidOpcodeException&)
        {
            // The bits are not an instruction of the tables: not lifted
            writeLine(cString("OK exit=undefined"));
        }
        XSTL_CATCH(cException& e)
        {
            writeLine(cString("ERR ") + sanitizeText(describeException(e)));
        }
        XSTL_CATCH_ALL
        {
            writeLine(cString("ERR unknown exception"));
        }
    }
    return 0;
}

/////////////////////////////////////////////////////////////////////////////
// A64: a64emit [--count] runs every vector of the A64Emitter tables
// (tests/arm/A64EmitterVectors.inc) through emit() and finish(). For each
// line of a vector's text it prints "<llvm text>\t<word, 8 hex digits>" (the
// little-endian word as a 32 bit value), in table order, for the comparison
// with llvm-mc (tests/arm/tools/a64_golden.py). A vector whose emitter throws,
// or emits another number of bytes than its text has lines, prints
// "ERROR\t<method>\t<text>" (the lines of the text joined by " ; ") and the
// exit status is 1. --count prints only the number of lines (the ERROR lines
// then go to stderr).

static void writeEmitText(FILE* out, const cString& text)
{
    cSArray<char> ascii = text.getASCIIstring();
    fwrite(ascii.getBuffer(), 1, ascii.getSize() - 1, out);
}

static uint countEmitLines(const char* text)
{
    uint lines = 1;
    for (const char* p = text; *p != 0; p++)
        if (*p == '\n')
            lines++;
    return lines;
}

static int runA64Emit(bool countOnly)
{
    FILE* report = countOnly ? stderr : stdout;
    uint printed = 0;
    uint errors = 0;
    for (const A64Vector* v = g_a64Vectors; v->m_method != NULL; v++)
    {
        const uint lines = countEmitLines(v->m_text);
        a64::A64Emitter emitter;
        bool threw = false;
        cString failure;
        XSTL_TRY
        {
            v->m_emit(emitter);
            emitter.finish();
        }
        XSTL_CATCH(cException& e)
        {
            threw = true;
            failure = describeException(e);
        }
        const cBuffer& code = emitter.getCode();
        if (!threw && code.getSize() != lines * 4)
        {
            fprintf(stderr, "a64emit: %s '%s': %u bytes emitted, %u expected\n",
                    v->m_method, v->m_text, (unsigned)code.getSize(), (unsigned)(lines * 4));
            threw = true;
        }
        if (threw)
        {
            errors++;
            if (failure.length() != 0)
            {
                fprintf(stderr, "a64emit: %s '%s': ", v->m_method, v->m_text);
                writeEmitText(stderr, failure);
                fprintf(stderr, "\n");
            }
            fprintf(report, "ERROR\t%s\t", v->m_method);
            for (const char* p = v->m_text; *p != 0; p++)
            {
                if (*p == '\n')
                    fputs(" ; ", report);
                else
                    fputc(*p, report);
            }
            fprintf(report, "\n");
            continue;
        }
        const uint8* bytes = code.getBuffer();
        const char* start = v->m_text;
        for (uint i = 0; i < lines; i++)
        {
            const char* end = strchr(start, '\n');
            const size_t length = (end != NULL) ? (size_t)(end - start) : strlen(start);
            const uint8* b = bytes + i * 4;
            const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
            if (!countOnly)
                fprintf(stdout, "%.*s\t%08x\n", (int)length, start, (unsigned)word);
            printed++;
            if (end != NULL)
                start = end + 1;
        }
    }
    if (countOnly)
        printf("%u\n", (unsigned)printed);
    fflush(stdout);
    fflush(stderr);
    return (errors != 0) ? 1 : 0;
}

/////////////////////////////////////////////////////////////////////////////
// RV64: rv64emit [--count] runs every vector of the RV64Emitter tables
// (tests/riscv/RV64EmitterVectors.inc) through its method and finish(), with
// every extension (RiscvFeatureSet::all()). The output is as for a64emit: one
// "<llvm text>\t<word, 8 hex digits>" line per instruction line of a vector,
// for the comparison with llvm-mc (tests/riscv/tools/rv64_golden.py). A vector
// whose emitter throws, or emits another number of bytes than its text has
// lines, prints "ERROR\t<method>\t<text>" and the exit status is 1.

static int runRv64Emit(bool countOnly)
{
    FILE* report = countOnly ? stderr : stdout;
    uint printed = 0;
    uint errors = 0;
    for (const RV64Vector* v = g_rv64Vectors; v->m_method != NULL; v++)
    {
        const uint lines = countEmitLines(v->m_text);
        rv64::RV64Emitter emitter(RiscvFeatureSet::all());
        bool threw = false;
        cString failure;
        XSTL_TRY
        {
            v->m_emit(emitter);
            emitter.finish();
        }
        XSTL_CATCH(cException& e)
        {
            threw = true;
            failure = describeException(e);
        }
        const cBuffer& code = emitter.getCode();
        if (!threw && code.getSize() != lines * 4)
        {
            fprintf(stderr, "rv64emit: %s '%s': %u bytes emitted, %u expected\n",
                    v->m_method, v->m_text, (unsigned)code.getSize(), (unsigned)(lines * 4));
            threw = true;
        }
        if (threw)
        {
            errors++;
            if (failure.length() != 0)
            {
                fprintf(stderr, "rv64emit: %s '%s': ", v->m_method, v->m_text);
                writeEmitText(stderr, failure);
                fprintf(stderr, "\n");
            }
            fprintf(report, "ERROR\t%s\t", v->m_method);
            for (const char* p = v->m_text; *p != 0; p++)
            {
                if (*p == '\n')
                    fputs(" ; ", report);
                else
                    fputc(*p, report);
            }
            fprintf(report, "\n");
            continue;
        }
        const uint8* bytes = code.getBuffer();
        const char* start = v->m_text;
        for (uint i = 0; i < lines; i++)
        {
            const char* end = strchr(start, '\n');
            const size_t length = (end != NULL) ? (size_t)(end - start) : strlen(start);
            const uint8* b = bytes + i * 4;
            const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
            if (!countOnly)
                fprintf(stdout, "%.*s\t%08x\n", (int)length, start, (unsigned)word);
            printed++;
            if (end != NULL)
                start = end + 1;
        }
    }
    if (countOnly)
        printf("%u\n", (unsigned)printed);
    fflush(stdout);
    fflush(stderr);
    return (errors != 0) ? 1 : 0;
}

static void usage()
{
    fprintf(stderr, "usage: dismount_cli asm|dis|run [--bits 16|32|64] < input\n"
                    "       dismount_cli a64emit [--count]\n"
                    "       dismount_cli rv64emit [--count]\n"
                    "       dismount_cli asm|dis|run|features|entries --arch a32|t32|a64"
                    " [--mattr +feature,-feature] < input\n"
                    "       dismount_cli asm|dis|sweep|features|entries|set --arch rv32|rv64"
                    " [--mattr list] [--format no-aliases,numeric] [--no-rvc] < input\n"
                    "       dismount_cli run --bits 32 --legalize subregs|flags|fused|all < input\n"
                    "       dismount_cli run --arch rv32|rv64 [--vlen 128|256|512] < input\n"
                    "       dismount_cli cpuinfo\n");
}

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        usage();
        return 2;
    }

    IA32eInstructionSet::DisassemblerTypes asmMode = IA32eInstructionSet::INTEL_32;
    OpcodeSubsystems::DisassemblerType disType = OpcodeSubsystems::DISASSEMBLER_INTEL_32;
    bool isArm = false;
    ArmInstructionSet::DisassemblerTypes armType = ArmInstructionSet::ARM_A64;
    ArmFeatureSet armFeatures = ArmFeatureSet::all();
    bool isRiscv = false;
    RiscvInstructionSet::DisassemblerTypes riscvType = RiscvInstructionSet::RISCV_RV64;
    RiscvFeatureSet riscvFeatures = RiscvFeatureSet::all();
    int riscvFormat = 0;
    bool riscvCompress = true;
    uint riscvVlen = 128;
    int legalizeMode = LEGALIZE_NONE;
    bool emitCount = false;
    for (int i = 2; i < argc; i++)
    {
        if (strcmp(argv[i], "--arch") == 0 && i + 1 < argc &&
            (strcmp(argv[i + 1], "rv32") == 0 || strcmp(argv[i + 1], "rv64") == 0))
        {
            i++;
            isRiscv = true;
            riscvType = (strcmp(argv[i], "rv32") == 0) ? RiscvInstructionSet::RISCV_RV32 :
                                                         RiscvInstructionSet::RISCV_RV64;
        }
        else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc)
        {
            i++;
            if (strstr(argv[i], "no-aliases") != NULL)
                riscvFormat |= RiscvNotation::RISCV_FORMAT_NO_ALIASES;
            if (strstr(argv[i], "numeric") != NULL)
                riscvFormat |= RiscvNotation::RISCV_FORMAT_NUMERIC;
        }
        else if (strcmp(argv[i], "--vlen") == 0 && i + 1 < argc)
        {
            i++;
            riscvVlen = (uint)atoi(argv[i]);
        }
        else if (strcmp(argv[i], "--no-rvc") == 0)
        {
            riscvCompress = false;
        }
        else if (strcmp(argv[i], "--arch") == 0 && i + 1 < argc)
        {
            i++;
            isArm = true;
            if (strcmp(argv[i], "a32") == 0)
                armType = ArmInstructionSet::ARM_A32;
            else if (strcmp(argv[i], "t32") == 0)
                armType = ArmInstructionSet::ARM_T32;
            else if (strcmp(argv[i], "a64") == 0)
                armType = ArmInstructionSet::ARM_A64;
            else
            {
                usage();
                return 2;
            }
        }
        else if (strcmp(argv[i], "--mattr") == 0 && i + 1 < argc)
        {
            i++;
            if (isRiscv)
            {
                if (!riscvFeatures.parse(argv[i]))
                    fprintf(stderr, "warning: unknown feature in --mattr %s\n", argv[i]);
            }
            else if (!armFeatures.parse(argv[i]))
                fprintf(stderr, "warning: unknown feature in --mattr %s\n", argv[i]);
        }
        else if (strcmp(argv[i], "--count") == 0)
        {
            emitCount = true;
        }
        else if (strcmp(argv[i], "--legalize") == 0 && i + 1 < argc)
        {
            i++;
            if (strcmp(argv[i], "subregs") == 0)
                legalizeMode = LEGALIZE_SUBREGS;
            else if (strcmp(argv[i], "flags") == 0)
                legalizeMode = LEGALIZE_FLAGS;
            else if (strcmp(argv[i], "fused") == 0)
                legalizeMode = LEGALIZE_FUSED;
            else if (strcmp(argv[i], "all") == 0)
                legalizeMode = LEGALIZE_ALL;
            else
            {
                usage();
                return 2;
            }
        }
        else if (strcmp(argv[i], "--bits") == 0 && i + 1 < argc)
        {
            i++;
            if (strcmp(argv[i], "16") == 0)
            {
                asmMode = IA32eInstructionSet::INTEL_16;
                disType = OpcodeSubsystems::DISASSEMBLER_INTEL_16;
            }
            else if (strcmp(argv[i], "32") == 0)
            {
                asmMode = IA32eInstructionSet::INTEL_32;
                disType = OpcodeSubsystems::DISASSEMBLER_INTEL_32;
            }
            else if (strcmp(argv[i], "64") == 0)
            {
                asmMode = IA32eInstructionSet::AMD_64;
                disType = OpcodeSubsystems::DISASSEMBLER_AMD_64;
            }
            else
            {
                usage();
                return 2;
            }
        }
        else
        {
            usage();
            return 2;
        }
    }

    // --legalize is the IA-32 (--bits 32) run only
    if ((legalizeMode != LEGALIZE_NONE) &&
        ((strcmp(argv[1], "run") != 0) || isArm || isRiscv ||
         (disType != OpcodeSubsystems::DISASSEMBLER_INTEL_32)))
    {
        usage();
        return 2;
    }

    if (strcmp(argv[1], "a64emit") == 0)
        return runA64Emit(emitCount);
    if (strcmp(argv[1], "rv64emit") == 0)
        return runRv64Emit(emitCount);
    if (emitCount)
    {
        usage();
        return 2;
    }

    if (isRiscv)
    {
        if (strcmp(argv[1], "asm") == 0)
            return runRiscvAsm(riscvType, riscvFeatures, riscvCompress);
        if (strcmp(argv[1], "dis") == 0)
            return runRiscvDis(riscvType, riscvFeatures, riscvFormat);
        if (strcmp(argv[1], "sweep") == 0)
            return runRiscvSweep(riscvType, riscvFeatures, riscvFormat);
        if (strcmp(argv[1], "features") == 0)
            return runRiscvFeatures();
        if (strcmp(argv[1], "entries") == 0)
            return runRiscvEntries();
        if (strcmp(argv[1], "set") == 0)
            return runRiscvSet(riscvFeatures);
        if (strcmp(argv[1], "run") == 0)
            return runRiscvRun(riscvType, riscvVlen);
        usage();
        return 2;
    }

    if (isArm)
    {
        if (strcmp(argv[1], "asm") == 0)
            return runArmAsm(armType, armFeatures);
        if (strcmp(argv[1], "dis") == 0)
            return runArmDis(armType, armFeatures);
        if (strcmp(argv[1], "features") == 0)
            return runArmFeatures(armType);
        if (strcmp(argv[1], "entries") == 0)
            return runArmEntries(armType);
        if (strcmp(argv[1], "run") == 0)
            return runArmRun(armType);
        usage();
        return 2;
    }

    if (strcmp(argv[1], "asm") == 0)
        return runAsm(asmMode);
    if (strcmp(argv[1], "dis") == 0)
        return runDis(disType);
    if (strcmp(argv[1], "run") == 0)
        return runRun(disType, legalizeMode);
    if (strcmp(argv[1], "cpuinfo") == 0)
        return runCpuinfo();

    usage();
    return 2;
}
