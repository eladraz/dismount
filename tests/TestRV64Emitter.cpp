/*
 * TestRV64Emitter.cpp
 *
 * Tests of the typed RV64 emitter (RV64Emitter). This file is the skeleton:
 * it holds the table of every public method name of RV64Emitter, the members
 * which are tested by other files, and the checks that exist before any
 * method is implemented. The vector tables and the group tests are added with
 * the groups of the emitter.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include <stdio.h>
#include <string.h>
#include "xStl/types.h"
#include "xStl/os/os.h"
#include "xStl/data/datastream.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/exceptions.h"
#include "xStl/../../tests/tests.h"

#include "xStl/data/list.h"
#include "xStl/stream/memoryStream.h"
#include "xStl/stream/ioStream.h"

#include "dismount/assembler/proc/riscv/RV64Emitter.h"
#include "dismount/assembler/proc/riscv/RiscvAssembler.h"
#include "dismount/proc/riscv/RiscvFeatures.h"
#include "dismount/proc/riscv/RiscvInstructionSet.h"
#include "dismount/proc/riscv/RiscvStreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"

#include "riscv/RV64EmitterVectors.h"
#include "riscv/RV64EmitterVectors.inc"

// Every method needs at least one vector, except the ones with dedicated tests
static const bool g_strictCoverage = true;

// Members with no word of their own, or whose words are checked by the group tests that own them (the constructor,
// the buffer, labels, externals, the features, the immediate predicates)
static const char* const g_testedElsewhere[] = {
    "RV64Emitter", "getOffset", "getCode", "emit", "hasFeature", "setReservedRegisters", "newLabel", "bind", "addExternal",
    "finish", "getExternals", "patch", "isInRange", "fitsImm12", "moveImmediateLength",
};

// The public methods of RV64Emitter (the constructor included), one name each
static const char* const g_methodNames[] = {
    "RV64Emitter", "getOffset", "getCode", "emit", "hasFeature", "setReservedRegisters",
    "newLabel", "bind", "addExternal", "finish", "getExternals", "patch", "isInRange",
    "branch", "jal", "jalr", "j", "ret", "jumpExternal", "jumpExternalNear", "loadExternal64", "addressExternal",
    "lui", "auipc", "ecall", "ebreak", "fence", "fenceI", "nop", "csr",
    "opImm", "shiftImm", "opImmW", "op", "opW", "load", "store", "fitsImm12", "mv", "notOp", "neg", "seqz",
    "snez", "sextW", "zextW", "moveImmediate", "moveImmediateLength",
    "shiftAdd", "addUw", "slliUw", "logicNeg", "count", "minMax", "rotate", "rotateImm", "sextB", "sextH",
    "zextH", "rev8", "orcB",
    "lr", "sc", "amo",
    "fload", "fstore", "fop", "fsqrt", "fsgnj", "fminMax", "fma", "fcmp", "fclass", "fcvtToInt", "fcvtFromInt",
    "fcvtSD", "fcvtDS", "fmvToInt", "fmvFromInt",
    "bclr", "bclri", "bext", "bexti", "binv", "binvi", "bset", "bseti",
    "czeroEqz", "czeroNez",
    "amocas",
};

// The number of vectors of a method
static uint countVectors(const char* method)
{
    uint count = 0;
    for (const RV64Vector* v = g_rv64Vectors; v->m_method != NULL; v++)
        if (strcmp(v->m_method, method) == 0)
            count++;
    return count;
}

static bool isTestedElsewhere(const char* method)
{
    for (uint i = 0; i < sizeof(g_testedElsewhere) / sizeof(g_testedElsewhere[0]); i++)
        if (strcmp(g_testedElsewhere[i], method) == 0)
            return true;
    return false;
}

class TestObjectTestRV64Emitter : public cTestObject {
public:
    // Compile check: the typed error, the enums of the registers and the fixups are declared and complete
    void testHeader()
    {
        const size_t size = sizeof(rv64::RV64Emitter);
        const size_t errorSize = sizeof(rv64::RV64RangeError);
        (void)size;
        (void)errorSize;
        rv64::Label label = { 0 };
        (void)label;
        const rv64::Reg reg = rv64::T6;
        const rv64::FReg freg = rv64::F31;
        const rv64::FixupKind kind = rv64::FIXUP_PCREL_ADDI;
        const rv64::Width width = rv64::WD;
        (void)reg;
        (void)freg;
        (void)kind;
        (void)width;
    }

    // The table of method names is filled, and the members tested elsewhere are a part of it
    void testMethodTable()
    {
        const uint count = (uint)(sizeof(g_methodNames) / sizeof(g_methodNames[0]));
        const uint elsewhere = (uint)(sizeof(g_testedElsewhere) / sizeof(g_testedElsewhere[0]));
        printf("RV64Emitter methods: %u, tested elsewhere: %u\n", (unsigned)count, (unsigned)elsewhere);
        TESTS_ASSERT(count > 0);
        TESTS_ASSERT(elsewhere > 0);
    }

    // The base is always in the set. Zba and Zbb follow the set given to the constructor
    void testFeatures()
    {
        rv64::RV64Emitter all(RiscvFeatureSet::all());
        TESTS_ASSERT(all.hasFeature(RiscvFeatures::FEAT_ZBA));
        TESTS_ASSERT(all.hasFeature(RiscvFeatures::FEAT_ZBB));

        rv64::RV64Emitter base{ RiscvFeatureSet() };
        TESTS_ASSERT(!base.hasFeature(RiscvFeatures::FEAT_ZBA));
        TESTS_ASSERT(!base.hasFeature(RiscvFeatures::FEAT_ZBB));
        TESTS_ASSERT(base.hasFeature(RiscvFeatures::FEAT_M));
        TESTS_ASSERT(base.hasFeature(RiscvFeatures::FEAT_D));
        TESTS_ASSERT(base.getOffset() == 0);
    }

    // Count the vectors and the methods without one. Strict: every method needs a vector
    void testCoverage()
    {
        const uint count = (uint)(sizeof(g_methodNames) / sizeof(g_methodNames[0]));
        uint vectors = 0;
        uint missing = 0;
        for (uint i = 0; i < count; i++)
        {
            const uint n = countVectors(g_methodNames[i]);
            vectors += n;
            if (n == 0 && !isTestedElsewhere(g_methodNames[i]))
            {
                printf("RV64Emitter: no vector for %s\n", g_methodNames[i]);
                missing++;
            }
        }
        printf("RV64Emitter methods: %u, without a vector: %u\n", (unsigned)count, (unsigned)missing);
        printf("RV64Emitter vectors: %u\n", (unsigned)vectors);
        if (g_strictCoverage)
            TESTS_ASSERT(missing == 0);
    }

    // The text of the word at an address, as the stream disassembler prints it
    cString disassemble(uint32 word, uint64 address)
    {
        uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
        cBuffer data(bytes, 4);
        cMemoryStream stream(data);
        RiscvStreamDisassembler disassembler(RiscvInstructionSet::RISCV_RV64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, RiscvFeatureSet::all());
        OpcodePtr opcode = disassembler.next();
        DefaultOpcodeDataFormatter formatter(1);
        OpcodeFormatterPtr formatted = disassembler.getOpcodeFormat(opcode, formatter);
        return formatted->string();
    }

    // Split a text on '\n' into lines
    static void splitLines(const char* text, cList<cString>& lines)
    {
        // cString(ptr, n) takes a page size as its second argument, so the line is built a character at a time
        cString line;
        for (const char* p = text;; p++)
        {
            if (*p == '\n' || *p == 0)
            {
                lines.append(line);
                line = cString();
            }
            else
                line += (character)*p;
            if (*p == 0)
                break;
        }
    }

    // Run one vector. Returns false (and prints why) when it differs
    bool runVector(const RV64Vector& v)
    {
        rv64::RV64Emitter emitter(RiscvFeatureSet::all());
        cList<cString> texts, decoded;
        splitLines(v.m_text, texts);
        splitLines(v.m_decoded != NULL ? v.m_decoded : v.m_text, decoded);
        if (texts.length() != decoded.length())
        {
            cout << "RV64Emitter " << v.m_method << " '" << v.m_text << "': the decoded text has another line count" << endl;
            return false;
        }
        XSTL_TRY
        {
            v.m_emit(emitter);
            emitter.finish();
        }
        XSTL_CATCH(cException& e)
        {
            cout << "RV64Emitter " << v.m_method << " '" << v.m_text << "': threw " << e.getMessage() << endl;
            return false;
        }
        const cBuffer& code = emitter.getCode();
        if (code.getSize() != texts.length() * 4)
        {
            cout << "RV64Emitter " << v.m_method << " '" << v.m_text << "': " << code.getSize()
                 << " bytes emitted, " << texts.length() * 4 << " expected" << endl;
            return false;
        }
        bool isOk = true;
        cList<cString>::iterator t = texts.begin();
        cList<cString>::iterator d = decoded.begin();
        for (uint i = 0; i < texts.length(); i++, ++t, ++d)
        {
            const uint8* b = code.getBuffer() + i * 4;
            const uint32 word = (uint32)b[0] | ((uint32)b[1] << 8) | ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
            uint32 expected = 0;
            uint size = 0;
            XSTL_TRY
            {
                RiscvAssemblerStream::assembleInstruction(RiscvInstructionSet::RISCV_RV64, RiscvFeatureSet::all(),
                                                          *t, i * 4, false, expected, size);
            }
            XSTL_CATCH(cException&)
            {
                cout << "RV64Emitter " << v.m_method << ": the text assembler rejects '" << *t << "'" << endl;
                isOk = false;
                continue;
            }
            if (word != expected)
            {
                cout << "RV64Emitter " << v.m_method << " '" << *t << "': emitted " << HEXDWORD(word)
                     << ", assembler " << HEXDWORD(expected) << endl;
                isOk = false;
                continue;
            }
            cString back;
            XSTL_TRY
            {
                back = disassemble(word, i * 4);
            }
            XSTL_CATCH(cException&)
            {
                back = cString("(invalid)");
            }
            if (!(back == *d))
            {
                cout << "RV64Emitter " << v.m_method << ": " << HEXDWORD(word) << " decodes to '" << back
                     << "', expected '" << *d << "'" << endl;
                isOk = false;
            }
        }
        return isOk;
    }

    void testVectors()
    {
        uint run = 0, failed = 0;
        for (const RV64Vector* v = g_rv64Vectors; v->m_method != NULL; v++)
        {
            run++;
            if (!runVector(*v))
                failed++;
        }
        printf("RV64Emitter vectors: %u run, %u failed\n", (unsigned)run, (unsigned)failed);
        TESTS_ASSERT(failed == 0);
    }

    // emit() writes one word as it is, little endian, and refuses after finish()
    void testEmit()
    {
        rv64::RV64Emitter e(RiscvFeatureSet::all());
        e.emit(0x02a00513);
        e.emit(0x00008067);
        TESTS_ASSERT(e.getOffset() == 8);
        const uint8* b = e.getCode().getBuffer();
        TESTS_ASSERT(b[0] == 0x13 && b[1] == 0x05 && b[2] == 0xa0 && b[3] == 0x02);
        TESTS_ASSERT(b[4] == 0x67 && b[5] == 0x80 && b[6] == 0x00 && b[7] == 0x00);
        e.finish();
        bool threw = false;
        XSTL_TRY
        {
            e.emit(0x13);
        }
        XSTL_CATCH(cException&)
        {
            threw = true;
        }
        TESTS_ASSERT(threw);
        TESTS_ASSERT(e.getOffset() == 8);
    }

    virtual void test()
    {
        testHeader();
        testEmit();
        testMethodTable();
        testFeatures();
        testVectors();
        testCoverage();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestRV64Emitter g_globalTestRV64Emitter;
