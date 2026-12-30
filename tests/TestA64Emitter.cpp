/*
 * TestA64Emitter.cpp
 *
 * Tests of the typed AArch64 emitter (A64Emitter). The file runs the vector
 * tables (tests/arm/A64EmitterVectors*.inc: the call, the text in LLVM syntax,
 * the expected words from the text assembler and the decode-back check), and
 * holds the coverage table of every public method name: every method needs at
 * least one vector, except the ones that the group tests check on their own.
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
#include "dismount/proc/arm/ArmStreamDisassembler.h"
#include "dismount/DefaultOpcodeDataFormatter.h"
#include "xStl/stream/memoryStream.h"
#include "dismount/Opcode.h"
#include "dismount/StreamDisassembler.h"

#include "arm/A64EmitterVectors.h"
#include "arm/A64EmitterVectors.inc"

// Every method needs at least one vector, except the ones with dedicated tests
static const bool g_strictCoverage = true;

// Members that emit no word of their own: the constructor, and the helpers that TestA64EmitterCore.cpp and
// TestA64EmitterInteger.cpp check against independent oracles
static const char* const g_testedElsewhere[] = {
    "A64Emitter", "patch", "encodeBitmask", "canEncodeFpImm", "encodeFpImm8",
};

static bool isTestedElsewhere(const char* method)
{
    for (uint i = 0; i < sizeof(g_testedElsewhere) / sizeof(g_testedElsewhere[0]); i++)
        if (strcmp(g_testedElsewhere[i], method) == 0)
            return true;
    return false;
}

// The public methods of A64Emitter (the constructor included), one name each
static const char* const g_methodNames[] = {
    "A64Emitter", "getOffset", "getCode", "emit", "setReservedRegisters", "newLabel", "bind",
    "addExternal", "finish", "getExternals", "patch", "encodeBitmask", "canEncodeFpImm",
    "encodeFpImm8", "b", "bl", "bcond", "cbz", "cbnz", "tbz", "tbnz", "br", "blr", "ret",
    "bExternal", "adrp", "adr", "nop", "brk", "dmb", "dsb", "isb", "clrex", "mrsFpcr", "msrFpcr", "mrsFpsr",
    "msrFpsr", "mrsNzcv", "msrNzcv", "addImm", "subImm", "cmpImm", "cmnImm", "addReg", "subReg",
    "cmpReg", "cmnReg", "negReg", "addExt", "subExt", "logicReg", "movReg", "logicImm", "movz",
    "movn", "movk", "moveImmediate", "sbfm", "bfm", "ubfm", "lslImm", "lsrImm", "asrImm", "ubfx",
    "sbfx", "bfi", "bfxil", "sxtb", "sxth", "sxtw", "uxtb", "uxth", "extr", "shiftVar", "csel",
    "csinc", "csinv", "csneg", "cset", "csetm", "ccmpImm", "ccmpReg", "ccmnImm", "ccmnReg", "adc",
    "adcs", "sbc", "sbcs", "madd", "msub", "smaddl", "umaddl", "smulh", "umulh", "sdiv", "udiv",
    "rbit", "rev16", "rev", "rev32", "clz", "cls", "ldst", "ldstReg", "ldstFp", "ldstFpReg", "ldp",
    "stp", "ldpFp", "stpFp", "ldxr", "ldaxr", "stxr", "stlxr", "ldxp", "ldaxp", "stxp", "stlxp",
    "ldar", "stlr", "ldapr", "lseRmw", "cas", "casp", "fpArith", "fpUnary", "fpFused", "fcmp",
    "fcmpZero", "fccmp", "fcsel", "fmovToGp", "fmovFromGp", "fmovTop", "fmovImm", "fcvtPrecision",
    "fcvtToInt", "intToFp", "fcvtxn", "vLogic", "vNot", "vBitSelect", "vInsGeneral", "vInsElement",
    "vUmov", "vSmov", "vDupGeneral", "vDupElement", "vMovi", "vExt", "vAdd", "vSub", "vNeg",
    "vMinMax", "vCompare", "vCompareZero", "vFp", "vFpUnary", "vFpCompare", "vIntToFp", "vFpToInt",
    "vFcvtl", "vFcvtn", "vCnt", "vAddv", "vUaddlv",
};

// The number of vectors of a method
static uint countVectors(const char* method)
{
    uint count = 0;
    for (const A64Vector* v = g_a64Vectors; v->m_method != NULL; v++)
        if (strcmp(v->m_method, method) == 0)
            count++;
    return count;
}

class TestObjectTestA64Emitter : public cTestObject {
public:
    // Compile check: the enums and the static helpers are declared, the class is complete
    void testHeader()
    {
        const size_t size = sizeof(a64::A64Emitter);
        (void)size;
        a64::Label label = { 0 };
        (void)label;
        const a64::Width width = a64::Width::X;
        const a64::FixupKind kind = a64::FIXUP_BRANCH26;
        (void)width;
        (void)kind;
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
                printf("A64Emitter: no vector for %s\n", g_methodNames[i]);
                missing++;
            }
        }
        printf("A64Emitter methods: %u, without a vector: %u\n", (unsigned)count, (unsigned)missing);
        printf("A64Emitter vectors: %u\n", (unsigned)vectors);
        if (g_strictCoverage)
            TESTS_ASSERT(missing == 0);
    }

    // The text of the word at an address, as the stream disassembler prints it
    cString disassemble(uint32 word, uint64 address)
    {
        uint8 bytes[4] = { (uint8)word, (uint8)(word >> 8), (uint8)(word >> 16), (uint8)(word >> 24) };
        cBuffer data(bytes, 4);
        cMemoryStream stream(data);
        ArmStreamDisassembler disassembler(ArmInstructionSet::ARM_A64,
            BasicInputPtr(&stream, SMARTPTR_DESTRUCT_NONE), true,
            ProcessorAddress(ProcessorAddress::PROCESSOR_64, address), false, ArmFeatureSet::all());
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
    bool runVector(const A64Vector& v)
    {
        a64::A64Emitter emitter;
        cList<cString> texts, decoded;
        splitLines(v.m_text, texts);
        splitLines(v.m_decoded != NULL ? v.m_decoded : v.m_text, decoded);
        if (texts.length() != decoded.length())
        {
            cout << "A64Emitter " << v.m_method << " '" << v.m_text << "': the decoded text has another line count" << endl;
            return false;
        }
        XSTL_TRY
        {
            v.m_emit(emitter);
            emitter.finish();
        }
        XSTL_CATCH(cException& e)
        {
            cout << "A64Emitter " << v.m_method << " '" << v.m_text << "': threw " << e.getMessage() << endl;
            return false;
        }
        const cBuffer& code = emitter.getCode();
        if (code.getSize() != texts.length() * 4)
        {
            cout << "A64Emitter " << v.m_method << " '" << v.m_text << "': " << code.getSize()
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
                ArmAssemblerStream::assembleInstruction(ArmInstructionSet::ARM_A64, ArmFeatureSet::all(),
                                                        *t, i * 4, 0, expected, size);
            }
            XSTL_CATCH(cException&)
            {
                cout << "A64Emitter " << v.m_method << ": the text assembler rejects '" << *t << "'" << endl;
                isOk = false;
                continue;
            }
            if (word != expected)
            {
                cout << "A64Emitter " << v.m_method << " '" << *t << "': emitted " << HEXDWORD(word)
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
                cout << "A64Emitter " << v.m_method << ": " << HEXDWORD(word) << " decodes to '" << back
                     << "', expected '" << *d << "'" << endl;
                isOk = false;
            }
        }
        return isOk;
    }

    void testVectors()
    {
        uint run = 0, failed = 0;
        for (const A64Vector* v = g_a64Vectors; v->m_method != NULL; v++)
        {
            run++;
            if (!runVector(*v))
                failed++;
        }
        printf("A64Emitter vectors run: %u, failed: %u\n", (unsigned)run, (unsigned)failed);
        TESTS_ASSERT(failed == 0);
    }

    virtual void test()
    {
        testHeader();
        testVectors();
        testCoverage();
    }

    // Return the name of the module
    virtual cString getName() { return __FILE__; }
};

// Instance test object
TestObjectTestA64Emitter g_globalTestA64Emitter;
