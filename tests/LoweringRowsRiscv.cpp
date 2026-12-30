/*
 * LoweringRowsRiscv.cpp
 *
 * The RISC-V rows of the differential tests of the lowerings (see
 * LoweringRowsRiscv.h): the mnemonic set, the row tables (call, atomic, fused
 * and module rows), the helpers of the row source and the driver of the rows
 * (considerAllRiscv).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "LoweringRowsRiscv.h"
#include "riscv/RiscvSemanticRows64.inc"

namespace loweringdiff {
namespace riscvrows {

// The rows of call and tail: two instructions each (auipc and jalr through
// the same register), which the row table doesn't have as one row
const RiscvRow CALL_ROWS[] = {
    // call symbol: auipc ra,0x1; jalr ra,0x10(ra)
    { "97100000e7800001", "call symbol", "", "" },
    // tail symbol: auipc t1,0x1; jalr zero,0x10(t1)
    { "1713000067000301", "tail symbol", "", "" },
};

// The load-reserved and store-conditional rows with every aq/rl suffix.
// The rows of the table have their bases outside the window's safe range
// (the setup base must be 0x800 bytes inside the window), so these use a base
// of 0x80102400. A pair is an lr then an sc to the same address: the sc
// stores and writes 0; a lone sc has no reservation and writes 1. The
// expected text is empty (the interpreter is the oracle)
// The fused multiply-add rows: fmadd, fmsub, fnmsub and fnmadd of
// double and single, with the dynamic and the nearest even rounding; the
// setups are the cancellation (the fused product differs from the unfused),
// the NaN and the signed zeros. The expected text is empty (the interpreter)
const RiscvRow FUSED_ROWS[] = {
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=3ff0000000000001 f2=3fefffffffffffff f3=bff0000000000000", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=7ff0000000000001 f2=3ff0000000000000 f3=7ff8000000000002", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=0000000000000000 f2=7ff0000000000000 f3=7ff8000000000005", "" },
    { "43f5201a", "fmadd.d fa0, ft1, ft2, ft3", "f1=0000000000000000 f2=7ff0000000000000 f3=7ff0000000000001", "" },
    { "4385201a", "fmadd.d fa0, ft1, ft2, ft3, rne", "f1=3ff0000000000001 f2=3fefffffffffffff f3=bff0000000000000", "" },
    { "47f5201a", "fmsub.d fa0, ft1, ft2, ft3", "f1=7ff8000000000001 f2=3ff0000000000000 f3=7ff0000000000001", "" },
    { "4bf5201a", "fnmsub.d fa0, ft1, ft2, ft3", "f1=fff8000000000001 f2=0000000000000000 f3=3ff0000000000000", "" },
    { "4ff5201a", "fnmadd.d fa0, ft1, ft2, ft3", "f1=7ff8000000000001 f2=7ff0000000000002 f3=3ff0000000000000", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=7f800001 f2=3f800000 f3=7fc00002", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=3f800001 f2=3f7fffff f3=bf800000", "" },
    { "43f52018", "fmadd.s fa0, ft1, ft2, ft3", "f1=00000000 f2=7f800000 f3=7f800001", "" },
};

const RiscvRow ATOMIC_ROWS[] = {
    { "2fa50510", "lr.w a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c518", "sc.w a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50510afa6c518", "lr.w a0, (a1) ; sc.w a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50510afa6c5182fa7c518", "lr.w a0, (a1) ; sc.w a3, a2, (a1) ; sc.w a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50514", "lr.w.aq a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51c", "sc.w.aq a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50514afa6c51c", "lr.w.aq a0, (a1) ; sc.w.aq a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50514afa6c51c2fa7c51c", "lr.w.aq a0, (a1) ; sc.w.aq a3, a2, (a1) ; sc.w.aq a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50512", "lr.w.rl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51a", "sc.w.rl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50512afa6c51a", "lr.w.rl a0, (a1) ; sc.w.rl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50512afa6c51a2fa7c51a", "lr.w.rl a0, (a1) ; sc.w.rl a3, a2, (a1) ; sc.w.rl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fa50516", "lr.w.aqrl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fa5c51e", "sc.w.aqrl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fa50516afa6c51e", "lr.w.aqrl a0, (a1) ; sc.w.aqrl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fa50516afa6c51e2fa7c51e", "lr.w.aqrl a0, (a1) ; sc.w.aqrl a3, a2, (a1) ; sc.w.aqrl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50510", "lr.d a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c518", "sc.d a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50510afb6c518", "lr.d a0, (a1) ; sc.d a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50510afb6c5182fb7c518", "lr.d a0, (a1) ; sc.d a3, a2, (a1) ; sc.d a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50514", "lr.d.aq a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51c", "sc.d.aq a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50514afb6c51c", "lr.d.aq a0, (a1) ; sc.d.aq a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50514afb6c51c2fb7c51c", "lr.d.aq a0, (a1) ; sc.d.aq a3, a2, (a1) ; sc.d.aq a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50512", "lr.d.rl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51a", "sc.d.rl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50512afb6c51a", "lr.d.rl a0, (a1) ; sc.d.rl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50512afb6c51a2fb7c51a", "lr.d.rl a0, (a1) ; sc.d.rl a3, a2, (a1) ; sc.d.rl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
    { "2fb50516", "lr.d.aqrl a0, (a1)", "x11=80102400 x10=68d874e7cf418bc3", "" },
    { "2fb5c51e", "sc.d.aqrl a0, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=90ba", "" },
    { "2fb50516afb6c51e", "lr.d.aqrl a0, (a1) ; sc.d.aqrl a3, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=dd8fd7d584e129cd x13=2a", "" },
    { "2fb50516afb6c51e2fb7c51e", "lr.d.aqrl a0, (a1) ; sc.d.aqrl a3, a2, (a1) ; sc.d.aqrl a4, a2, (a1)", "x11=80102400 x12=5e526f88c3a1d20b x10=ef7c x13=fffffffffffffffe x14=2a", "" },
};
// The mnemonics of the test: the 95 of the Lua 5.4.7 RV64GC census (the
// assembly mnemonics, call and tail included), the 4 mnemonics of
// a private test program, and the base instructions of pseudo-instructions
const char* const MNEMONICS[] = {
    // Lua 5.4.7 (95)
    "add", "addi", "addiw", "addw", "and", "andi", "auipc", "beq", "beqz",
    "bge", "bgeu", "bgez", "bgtz", "blez", "blt", "bltu", "bltz", "bne",
    "bnez", "call", "div", "divu", "fadd.d", "fclass.d", "fcvt.d.l",
    "fcvt.d.lu", "fcvt.d.s", "fcvt.d.w", "fcvt.l.d", "fcvt.s.d", "fdiv.d",
    "feq.d", "fld", "fle.d", "flt.d", "flw", "fmul.d", "fmv.d", "fmv.d.x",
    "fmv.x.d", "fneg.d", "fsd", "fsub.d", "fsw", "j", "jalr", "jr", "lb",
    "lbu", "ld", "lh", "lhu", "li", "lui", "lw", "lwu", "mul", "mulhu", "mv",
    "neg", "negw", "not", "or", "ori", "rem", "remu", "remuw", "remw", "ret",
    "sb", "sd", "seqz", "sext.w", "sgtz", "sh", "sll", "slli", "slliw",
    "sllw", "slt", "slti", "sltiu", "sltu", "snez", "sra", "srai", "sraiw",
    "srl", "srli", "srliw", "sub", "subw", "sw", "tail", "xor", "xori",
    // A private test program (4)
    "fcvt.lu.d", "fcvt.w.d", "mulh", "mulw",
    // The base instructions of the pseudo-instructions (fmv.d, fneg.d)
    "fsgnj.d", "fsgnjn.d",
    // The load-reserved and store-conditional forms with every aq/rl
    // suffix, the RV64 floating point minimum and maximum (IEEE 754-2019
    // minimumNumber/maximumNumber), the sign injection of the abs pseudo-
    // instruction and the fences
    "lr.w", "lr.w.aq", "lr.w.rl", "lr.w.aqrl",
    "lr.d", "lr.d.aq", "lr.d.rl", "lr.d.aqrl",
    "sc.w", "sc.w.aq", "sc.w.rl", "sc.w.aqrl",
    "sc.d", "sc.d.aq", "sc.d.rl", "sc.d.aqrl",
    "fmin.s", "fmin.d", "fmax.s", "fmax.d",
    "fsgnjx.d", "fence",
    // The fused multiply-add and its negated forms (FMA3 on the host)
    "fmadd.d", "fmadd.s", "fmsub.d", "fnmadd.d", "fnmsub.d",
    // The atomic memory operations of 8, 16, 32 and 64 bits with every
    // aq/rl suffix (the amo* read-modify-write and the Zacas amocas, which
    // are lowered by AMD64LoweringAtomic.cpp). amocas.q (128 bits) is not
    // in the set: the lowering refuses a 128 bit compare-exchange (rbx)
    "amoswap.w", "amoswap.w.aq", "amoswap.w.rl", "amoswap.w.aqrl",
    "amoswap.d", "amoswap.d.aq", "amoswap.d.rl", "amoswap.d.aqrl",
    "amoswap.b", "amoswap.b.aq", "amoswap.b.rl", "amoswap.b.aqrl",
    "amoswap.h", "amoswap.h.aq", "amoswap.h.rl", "amoswap.h.aqrl", "amoadd.w",
    "amoadd.w.aq", "amoadd.w.rl", "amoadd.w.aqrl", "amoadd.d", "amoadd.d.aq",
    "amoadd.d.rl", "amoadd.d.aqrl", "amoadd.b", "amoadd.b.aq", "amoadd.b.rl",
    "amoadd.b.aqrl", "amoadd.h", "amoadd.h.aq", "amoadd.h.rl",
    "amoadd.h.aqrl", "amoxor.w", "amoxor.w.aq", "amoxor.w.rl",
    "amoxor.w.aqrl", "amoxor.d", "amoxor.d.aq", "amoxor.d.rl",
    "amoxor.d.aqrl", "amoxor.b", "amoxor.b.aq", "amoxor.b.rl",
    "amoxor.b.aqrl", "amoxor.h", "amoxor.h.aq", "amoxor.h.rl",
    "amoxor.h.aqrl", "amoand.w", "amoand.w.aq", "amoand.w.rl",
    "amoand.w.aqrl", "amoand.d", "amoand.d.aq", "amoand.d.rl",
    "amoand.d.aqrl", "amoand.b", "amoand.b.aq", "amoand.b.rl",
    "amoand.b.aqrl", "amoand.h", "amoand.h.aq", "amoand.h.rl",
    "amoand.h.aqrl", "amoor.w", "amoor.w.aq", "amoor.w.rl", "amoor.w.aqrl",
    "amoor.d", "amoor.d.aq", "amoor.d.rl", "amoor.d.aqrl", "amoor.b",
    "amoor.b.aq", "amoor.b.rl", "amoor.b.aqrl", "amoor.h", "amoor.h.aq",
    "amoor.h.rl", "amoor.h.aqrl", "amomin.w", "amomin.w.aq", "amomin.w.rl",
    "amomin.w.aqrl", "amomin.d", "amomin.d.aq", "amomin.d.rl",
    "amomin.d.aqrl", "amomin.b", "amomin.b.aq", "amomin.b.rl",
    "amomin.b.aqrl", "amomin.h", "amomin.h.aq", "amomin.h.rl",
    "amomin.h.aqrl", "amomax.w", "amomax.w.aq", "amomax.w.rl",
    "amomax.w.aqrl", "amomax.d", "amomax.d.aq", "amomax.d.rl",
    "amomax.d.aqrl", "amomax.b", "amomax.b.aq", "amomax.b.rl",
    "amomax.b.aqrl", "amomax.h", "amomax.h.aq", "amomax.h.rl",
    "amomax.h.aqrl", "amominu.w", "amominu.w.aq", "amominu.w.rl",
    "amominu.w.aqrl", "amominu.d", "amominu.d.aq", "amominu.d.rl",
    "amominu.d.aqrl", "amominu.b", "amominu.b.aq", "amominu.b.rl",
    "amominu.b.aqrl", "amominu.h", "amominu.h.aq", "amominu.h.rl",
    "amominu.h.aqrl", "amomaxu.w", "amomaxu.w.aq", "amomaxu.w.rl",
    "amomaxu.w.aqrl", "amomaxu.d", "amomaxu.d.aq", "amomaxu.d.rl",
    "amomaxu.d.aqrl", "amomaxu.b", "amomaxu.b.aq", "amomaxu.b.rl",
    "amomaxu.b.aqrl", "amomaxu.h", "amomaxu.h.aq", "amomaxu.h.rl",
    "amomaxu.h.aqrl", "amocas.w", "amocas.d", "amocas.b", "amocas.b.aq",
    "amocas.b.rl", "amocas.b.aqrl", "amocas.h", "amocas.h.aq", "amocas.h.rl",
    "amocas.h.aqrl"
};
const uint MNEMONIC_COUNT = sizeof(MNEMONICS) / sizeof(MNEMONICS[0]);

// The mnemonics of the RV64I base instructions: the 230 rows of the AMD64 suite's
// RV64I pass (gRv64iMnemonics). The system and fence instructions are left out
// (they lower to traps and orderings), and so are the pseudo-instructions (they
// are the same encodings as the base instructions)
const char* const RV64I_MNEMONICS[] = {
    "add", "sub", "and", "or", "xor", "addi", "andi", "ori", "xori",
    "addw", "subw", "addiw",
    "sll", "srl", "sra", "slli", "srli", "srai",
    "sllw", "srlw", "sraw", "slliw", "srliw", "sraiw",
    "slt", "sltu", "slti", "sltiu",
    "lui", "auipc",
    "lb", "lh", "lw", "ld", "lbu", "lhu", "lwu",
    "sb", "sh", "sw", "sd",
    "beq", "bne", "blt", "bge", "bltu", "bgeu",
    "jal", "jalr"
};
const uint RV64I_MNEMONIC_COUNT = sizeof(RV64I_MNEMONICS) / sizeof(RV64I_MNEMONICS[0]);

// The rows of the module mode that compute with the pc of the module and
// address memory with it. Their memory window is placed at the module address
// of the first auipc plus 0x1000 (windowBase()), so the loads and the stores
// reach it at every base. The expected text is empty (the interpreter is the
// oracle)
const RiscvRow MODULE_ROWS[] = {
    // auipc a0,1; ld a1,0x100(a0): a load from the pc relative address
    { "1715000083350510", "auipc a0, 0x1 ; ld a1, 0x100(a0)", "", "" },
    // auipc a0,1; auipc a2,1; sd a2,0x100(a0): a pc stored in memory
    { "17150000171600002330c510", "auipc a0, 0x1 ; auipc a2, 0x1 ; sd a2, 0x100(a0)", "", "" },
    // the same, then the pc is loaded back and jumps through the register
    { "17150000171600002330c5108335051067800500", "auipc a0, 0x1 ; auipc a2, 0x1 ; sd a2, 0x100(a0) ; ld a1, 0x100(a0) ; jr a1", "", "" },
    // auipc a0,1; addi a0,a0,0x10: the lla form
    { "1715000013050501", "auipc a0, 0x1 ; addi a0, a0, 0x10", "", "" },
    // auipc a0,1; sub a1,a0,a2: a pc minus an absolute value
    { "17150000b305c540", "auipc a0, 0x1 ; sub a1, a0, a2", "", "" },
    // auipc a0,1; sltu a1,a0,a2: the compare of a pc
    { "17150000b335c500", "auipc a0, 0x1 ; sltu a1, a0, a2", "", "" },
    // auipc a0,1; andi a1,a0,0x7f: the logic of a pc (the low bits of the address)
    { "171500009375f507", "auipc a0, 0x1 ; andi a1, a0, 0x7f", "", "" },
    // auipc a0,1; xori a1,a0,-1; or a2,a1,a0: the complement and the or of a pc
    { "171500009345f5ff33e6a500", "auipc a0, 0x1 ; xori a1, a0, -1 ; or a2, a1, a0", "", "" },
    // auipc a0,1; slli a1,a0,56; srai a1,a1,56: the low byte of a pc, sign extended
    { "171500009315850393d58543", "auipc a0, 0x1 ; slli a1, a0, 56 ; srai a1, a1, 56", "", "" },
    // auipc a0,1; sb/sh/sw a0,0x100(a0); lbu a1,0x100(a0): the sub-word stores of a pc
    { "171500002300a5102310a5102320a51083450510", "auipc a0, 0x1 ; sb a0, 0x100(a0) ; sh a0, 0x100(a0) ; sw a0, 0x100(a0) ; lbu a1, 0x100(a0)", "", "" },
    // auipc a0,1; addiw a1,a0,0; slli/srli a2,a0,32: the 32 bit truncation and extensions of a pc
    { "171500009b0505001316050213560602", "auipc a0, 0x1 ; addiw a1, a0, 0 ; slli a2, a0, 32 ; srli a2, a2, 32", "", "" },
    // auipc a0,1; auipc a2,1; sll a1,a0,a2: a pc shifted by a pc (the count is a runtime value)
    { "1715000017160000b315c500", "auipc a0, 0x1 ; auipc a2, 0x1 ; sll a1, a0, a2", "", "" },
    // auipc a0,1; auipc a2,1; srl a1,a2,a0: a pc shifted right by a pc
    { "1715000017160000b355a600", "auipc a0, 0x1 ; auipc a2, 0x1 ; srl a1, a2, a0", "", "" },
};

// The value of a hex digit, or -1
int hexDigit(char c)
{
    if ((c >= '0') && (c <= '9'))
        return c - '0';
    if ((c >= 'a') && (c <= 'f'))
        return c - 'a' + 10;
    if ((c >= 'A') && (c <= 'F'))
        return c - 'A' + 10;
    return -1;
}

// The value of the hex digits of [text, end) (up to 16 digits)
uint64 parseHex64(const char* text, const char* end)
{
    uint64 value = 0;
    for (const char* p = text; p < end; p++)
        value = (value << 4) | (uint64)hexDigit(*p);
    return value;
}
// The setup of a row, parsed from its text ("x10=ffff mem=80100100:0a0b")
// Parse the setup text of a row. Return false on a key the parser doesn't know
bool parseSetup(const char* text, RowSetup& setup, int rebase, uint64 delta)
{
    memset(&setup, 0, sizeof(setup));
    setup.m_unknown = "";
    const char* p = text;
    while (*p != 0)
    {
        while (*p == ' ')
            p++;
        if (*p == 0)
            break;
        const char* end = p;
        while ((*end != 0) && (*end != ' '))
            end++;
        const char* equals = p;
        while ((equals < end) && (*equals != '='))
            equals++;
        const uint nameLength = (uint)(equals - p);
        const char* value = (equals < end) ? equals + 1 : end;
        unsigned int index = 0;
        if ((equals == end) && (nameLength == 3) && (strncmp(p, "cfi", 3) == 0))
            setup.m_cfi = true;
        else if ((equals == end))
        {
            setup.m_unknown = "a token without '='";
            return false;
        }
        else if ((nameLength == 3) && (strncmp(p, "mem", 3) == 0))
        {
            // addr:bytes[,addr:bytes...]
            const char* q = value;
            while (q < end)
            {
                uint64 address = 0;
                while ((q < end) && (*q != ':'))
                {
                    address = (address << 4) | (uint64)hexDigit(*q);
                    q++;
                }
                if (q == end)
                    break;
                q++;
                address += delta;
                while ((q < end) && (*q != ','))
                {
                    const uint64 byte = ((uint64)hexDigit(q[0]) << 4) |
                                        (uint64)hexDigit(q[1]);
                    if ((address < WINDOW_BASE) ||
                        (address - WINDOW_BASE >= WINDOW_SIZE))
                        setup.m_memOutside = true;
                    else
                    {
                        setup.m_mem[address - WINDOW_BASE] = (uint8)byte;
                        setup.m_hasMem[address - WINDOW_BASE] = true;
                    }
                    address++;
                    q += 2;
                }
                if (q < end)
                    q++;
            }
        }
        else if ((nameLength >= 2) && (p[0] == 'x') &&
                 (sscanf(p + 1, "%u", &index) == 1) && (index >= 1) && (index < 32))
        {
            setup.m_hasX[index] = true;
            setup.m_x[index] = parseHex64(value, end) +
                               ((int)index == rebase ? delta : 0);
        }
        else if ((nameLength >= 2) && (p[0] == 'f') &&
                 (sscanf(p + 1, "%u", &index) == 1) && (index < 32))
        {
            setup.m_hasF[index] = true;
            setup.m_f[index] = parseHex64(value, end);
        }
        else if (((nameLength == 4) && (strncmp(p, "fcsr", 4) == 0)) ||
                 ((nameLength == 2) && (strncmp(p, "pc", 2) == 0)))
        {
            // fcsr is 0 for every case (see the header); pc is ROW_ADDRESS
        }
        else if (((nameLength == 3) && (strncmp(p, "ssp", 3) == 0)) ||
                 ((nameLength == 3) && (strncmp(p, "elp", 3) == 0)) ||
                 ((nameLength == 3) && (strncmp(p, "cfi", 3) == 0)))
        {
            setup.m_cfi = true;
        }
        else
        {
            setup.m_unknown = "an unknown setup key";
            return false;
        }
        p = end;
    }
    return true;
}
// The ABI name of a register ("a0", "sp", "fp"...) or its number ("x10"), or -1
int abiRegister(const char* name, uint length)
{
    static const char* const ABI[32] = {
        "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0",
        "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5",
        "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
    };
    for (int i = 0; i < 32; i++)
    {
        if ((strlen(ABI[i]) == length) && (strncmp(ABI[i], name, length) == 0))
            return i;
    }
    if ((length == 2) && (strncmp(name, "fp", 2) == 0))
        return 8;
    unsigned int index = 0;
    if ((length >= 2) && (name[0] == 'x') && (sscanf(name + 1, "%u", &index) == 1) &&
        (index < 32))
        return (int)index;
    return -1;
}

// The base register of the memory operand of a text ("ld a0, 8(a1)" is a1),
// or -1 when the text has no memory operand
// The mask of the registers which address memory in the row text: the
// registers of the "(reg)" operands (an atomic row may address through a
// second register; the setup of that one is in the window, its random cases
// are not)
uint32 addressMask(const char* text)
{
    uint32 mask = 0;
    for (const char* open = strchr(text, '('); open != NULL; open = strchr(open + 1, '('))
    {
        const char* close = strchr(open, ')');
        if (close == NULL)
            break;
        const int index = abiRegister(open + 1, (uint)(close - open - 1));
        if (index > 0)
            mask |= (uint32)1 << index;
    }
    return mask;
}

int memoryBase(const char* text)
{
    const char* open = strchr(text, '(');
    const char* close = (open != NULL) ? strchr(open, ')') : NULL;
    if (close == NULL)
        return -1;
    return abiRegister(open + 1, (uint)(close - open - 1));
}

// The position of a name in MNEMONICS, or -1
int mnemonicIndex(const char* name, uint length)
{
    for (uint i = 0; i < MNEMONIC_COUNT; i++)
    {
        if ((strlen(MNEMONICS[i]) == length) && (strncmp(MNEMONICS[i], name, length) == 0))
            return (int)i;
    }
    return -1;
}

// The mnemonic a row is counted under, or -1. The text's mnemonic is taken
// as it is, or without its "c." (a compressed row counts under its expansion:
// c.ldsp and c.lwsp under ld and lw, c.addi16sp and c.addi4spn under addi)
int rowMnemonic(const char* text)
{
    uint length = 0;
    while ((text[length] != 0) && (text[length] != ' '))
        length++;
    int index = mnemonicIndex(text, length);
    if (index >= 0)
        return index;
    if ((length > 2) && (text[0] == 'c') && (text[1] == '.'))
    {
        const char* name = text + 2;
        uint stripped = length - 2;
        if ((stripped >= 4) && (strncmp(name, "addi", 4) == 0))
            return mnemonicIndex("addi", 4);
        index = mnemonicIndex(name, stripped);
        if ((index < 0) && (stripped > 2) && (strncmp(name + stripped - 2, "sp", 2) == 0))
            index = mnemonicIndex(name, stripped - 2);
        return index;
    }
    return -1;
}
// The exit a row takes at its last instruction

// The instruction words of a row: the bytes of the row, read as instructions
// (a 2 byte instruction when the low bits are not 11)

RowWords splitWords(const char* code)
{
    RowWords out;
    out.m_count = 0;
    out.m_total = 0;
    // (four words of at most four bytes: the rows of three words exist)
    uint8 bytes[16];
    const uint length = (uint)(strlen(code) / 2);
    for (uint i = 0; i < length && i < 16; i++)
        bytes[i] = (uint8)((hexDigit(code[2 * i]) << 4) | hexDigit(code[2 * i + 1]));
    uint offset = 0;
    while (offset < length && out.m_count < 4)
    {
        const uint size = ((bytes[offset] & 3) == 3) ? 4 : 2;
        uint32 word = 0;
        for (uint b = 0; b < size; b++)
            word |= (uint32)bytes[offset + b] << (8 * b);
        out.m_words[out.m_count] = word;
        out.m_sizes[out.m_count] = size;
        out.m_count++;
        offset += size;
    }
    out.m_total = offset;
    return out;
}

// The exit of the last instruction of a row: a jalr is a call when it links
// (rd is not zero), a return when it is jalr zero, 0(ra|t0), else a branch;
// a compressed c.jalr and c.jr are the same with rd = ra and rd = zero. Every
// other instruction exits to a label (a fall through or a constant target)
RowExit lastExit(const RowWords& words)
{
    const uint last = words.m_count - 1;
    const uint32 w = words.m_words[last];
    if ((words.m_sizes[last] == 4) && ((w & 0x7F) == 0x67))
    {
        const uint rd = (w >> 7) & 31;
        const uint rs1 = (w >> 15) & 31;
        const uint imm = w >> 20;
        if (rd != 0)
            return EXIT_INDIRECT_CALL;
        if (((rs1 == 1) || (rs1 == 5)) && (imm == 0))
            return EXIT_INDIRECT_RETURN;
        return EXIT_INDIRECT_BRANCH;
    }
    if ((words.m_sizes[last] == 2) && ((w & 3) == 2) && (((w >> 13) & 7) == 4))
    {
        const uint rs1 = (w >> 7) & 31;
        const uint rs2 = (w >> 2) & 31;
        if ((rs2 == 0) && (rs1 != 0))
        {
            if ((w >> 12) & 1)
                return EXIT_INDIRECT_CALL;
            if ((rs1 == 1) || (rs1 == 5))
                return EXIT_INDIRECT_RETURN;
            return EXIT_INDIRECT_BRANCH;
        }
    }
    return EXIT_LABEL;
}
// Is the row a memory access: a load or store (4 byte: opcodes 03, 07, 23,
// 27; 2 byte: the loads and stores of quadrants 0 and 2)
bool isMemoryRow(const RowWords& words)
{
    const uint last = words.m_count - 1;
    const uint32 w = words.m_words[last];
    if (words.m_sizes[last] == 4)
    {
        const uint op = w & 0x7F;
        // The AMO opcode (lr, sc and the amos) addresses rs1 as well
        return (op == 0x03) || (op == 0x07) || (op == 0x23) || (op == 0x27) || (op == 0x2F);
    }
    const uint quadrant = w & 3;
    const uint funct3 = (w >> 13) & 7;
    if (quadrant == 0)
        return (funct3 == 4) || ((funct3 >= 1) && (funct3 <= 3)) ||
               ((funct3 >= 5) && (funct3 <= 7));
    if (quadrant == 2)
        return ((funct3 >= 1) && (funct3 <= 3)) || ((funct3 >= 5) && (funct3 <= 7));
    return false;
}

// Is the instruction a floating point operation with the dynamic rounding
// mode (rm = 7 in the instruction): it reads frm, through fcsr in the lift
bool isDynamicRounding(const RowWords& words)
{
    for (uint i = 0; i < words.m_count; i++)
    {
        const uint32 w = words.m_words[i];
        if ((words.m_sizes[i] == 4) && ((w & 0x7F) == 0x53) && (((w >> 12) & 7) == 7))
            return true;
    }
    return false;
}

// Is the row a floating point operation with a static rounding mode (a rm
// field other than the dynamic 7): the rounding of the instruction is fixed
bool hasStaticRounding(const RowWords& words)
{
    for (uint i = 0; i < words.m_count; i++)
    {
        const uint32 w = words.m_words[i];
        // OP-FP (0x53) and the fused multiply-adds (R4 type: fmadd 0x43,
        // fmsub 0x47, fnmsub 0x4B, fnmadd 0x4F), rm in bits 14:12
        const uint opcode = w & 0x7F;
        const bool isFloatOp = (opcode == 0x53) || (opcode == 0x43) ||
                               (opcode == 0x47) || (opcode == 0x4B) ||
                               (opcode == 0x4F);
        if ((words.m_sizes[i] == 4) && isFloatOp && (((w >> 12) & 7) != 7))
            return true;
    }
    return false;
}
// ----------------------------------------------------------------------
// lr / sc as a compare and swap. Sequences of the atomic instructions
// run through the interpreter (the oracle) and the lowered code, and their
// outputs are compared. The retry loop does the same for every attempt. The
// stress runs two host threads on the lowered code only
// ----------------------------------------------------------------------

// The words of a row: the bytes of the row, with rm = 0 for the RNE variant
RowWords rowWords(const loweringdiff::RowDesc& row)
{
    const RiscvRow& data = *static_cast<const RiscvRow*>(row.m_data);
    RowWords words = splitWords(data.m_code);
    if (row.m_variant == VARIANT_RNE)
    {
        // rm = 7 (dynamic) becomes rm = 0 (RNE) in every FP instruction
        for (uint i = 0; i < words.m_count; i++)
        {
            if ((words.m_sizes[i] == 4) && ((words.m_words[i] & 0x7F) == 0x53) &&
                (((words.m_words[i] >> 12) & 7) == 7))
                words.m_words[i] &= ~(uint32)(7u << 12);
        }
    }
    return words;
}

// The rows of the table, each under its mnemonic (rows of a compressed form
// count under their expansion), and the rows of the dynamic rounding mode also
// as RNE copies
void considerRow(loweringdiff::LoweringSuite& suite, const RiscvRow& row)
{
    const int index = rowMnemonic(row.m_text);
    if (index < 0)
        return;
    loweringdiff::RowDesc desc;
    desc.m_text = row.m_text;
    desc.m_index = (uint)index;
    desc.m_variant = VARIANT_NORMAL;
    desc.m_data = &row;
    suite.runRow(desc);
    // A dynamic rounding row also runs as a copy with its rm field set to 0
    // (RNE): the interpreter reads frm = 0 (fcsr is 0), so the copy is the same
    // instruction with the rounding the lowering implements
    if (isDynamicRounding(splitWords(row.m_code)))
    {
        desc.m_variant = VARIANT_RNE;
        suite.runRow(desc);
    }
}

// A row of MODULE_ROWS (module mode only)
void considerModuleRow(loweringdiff::LoweringSuite& suite, const RiscvRow& row)
{
    const int index = rowMnemonic(row.m_text);
    if (index < 0)
        return;
    loweringdiff::RowDesc desc;
    desc.m_text = row.m_text;
    desc.m_index = (uint)index;
    desc.m_variant = VARIANT_MODULE;
    desc.m_data = &row;
    suite.runRow(desc);
}


// The rows of the suite (the base rows, the calls, the atomics, the fused and,
// for the module suite, the module rows). Shared with TestA64LoweringRiscv.cpp
void considerAllRiscv(loweringdiff::LoweringSuite& suite, bool isModule)
{
    // The rows of the table of the mnemonic set
    // (the table ends with a { NULL, NULL, NULL, NULL } sentinel)
    static const RiscvRow rows[] = { RISCV64_SEMANTIC_ROWS };
    for (uint i = 0; (i < sizeof(rows) / sizeof(rows[0])) && (rows[i].m_text != NULL); i++)
        considerRow(suite, rows[i]);
    for (uint i = 0; i < sizeof(CALL_ROWS) / sizeof(CALL_ROWS[0]); i++)
        considerRow(suite, CALL_ROWS[i]);
    for (uint i = 0; i < sizeof(ATOMIC_ROWS) / sizeof(ATOMIC_ROWS[0]); i++)
        considerRow(suite, ATOMIC_ROWS[i]);
    for (uint i = 0; i < sizeof(FUSED_ROWS) / sizeof(FUSED_ROWS[0]); i++)
        considerRow(suite, FUSED_ROWS[i]);
    if (isModule)
    {
        for (uint i = 0; i < sizeof(MODULE_ROWS) / sizeof(MODULE_ROWS[0]); i++)
            considerModuleRow(suite, MODULE_ROWS[i]);
    }
}

// The position of a name in RV64I_MNEMONICS, or -1
static int rv64iMnemonicIndex(const char* name, uint length)
{
    for (uint i = 0; i < RV64I_MNEMONIC_COUNT; i++)
    {
        if ((strlen(RV64I_MNEMONICS[i]) == length) &&
            (strncmp(RV64I_MNEMONICS[i], name, length) == 0))
            return (int)i;
    }
    return -1;
}

// The RV64I rows: the 4 byte rows (8 hex digits of code) whose mnemonic is in
// RV64I_MNEMONICS. The same selection as the AMD64 suite's RV64I rows
void considerRv64iRows(loweringdiff::LoweringSuite& suite)
{
    static const RiscvRow rows[] = { RISCV64_SEMANTIC_ROWS };
    for (uint i = 0; (i < sizeof(rows) / sizeof(rows[0])) && (rows[i].m_text != NULL); i++)
    {
        if (strlen(rows[i].m_code) != 8)
            continue;
        uint length = 0;
        while ((rows[i].m_text[length] != 0) && (rows[i].m_text[length] != ' '))
            length++;
        const int index = rv64iMnemonicIndex(rows[i].m_text, length);
        if (index < 0)
            continue;
        loweringdiff::RowDesc desc;
        desc.m_text = rows[i].m_text;
        desc.m_index = (uint)index;
        desc.m_variant = VARIANT_NORMAL;
        desc.m_data = &rows[i];
        suite.runRow(desc);
    }
}

} // namespace riscvrows
} // namespace loweringdiff
