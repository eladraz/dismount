#ifndef __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTER_H
#define __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTER_H

/*
 * A64Emitter.h
 *
 * The typed AArch64 emitter: each method writes one 32 bit little endian
 * instruction word. Encodings come from the Arm ARM (DDI 0487): chapter C6
 * (A64 base), C7 (SIMD and FP); a method's comment names the instruction and
 * the encoding. The text assembler (ArmAssemblerStream) is not used here.
 *
 * Registers: Reg 31 is SP or ZR by the instruction, as each comment says. The
 * base of a load/store and the Rn of an immediate add/sub or extended add/sub
 * are SP; every other 31 is ZR. SIMD/FP registers are plain numbers (uint).
 *
 * Errors: a method throws cException (the message names the operation) for an
 * unencodable operand, a reserved register, or a call after finish(). A method
 * returning bool writes nothing and returns false when the operand has no
 * encoding in that form (the comment says which).
 *
 * The enums are scoped (enum class) because the operation enums share
 * mnemonics (EOR, SMAX). Where an encoding field exists the value is the field.
 *
 * NOTE: This class is not thread-safe
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/data/string.h"
#include "xStl/data/sarray.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/exceptions.h"

namespace a64 {

enum Reg {
    X0,  X1,  X2,  X3,  X4,  X5,  X6,  X7,  X8,  X9,  X10, X11, X12, X13, X14, X15,
    X16, X17, X18, X19, X20, X21, X22, X23, X24, X25, X26, X27, X28, X29, X30,
    ZR = 31, SP = 31
};
enum class Width { W = 0, X = 1 };                       // sf
enum class Cond { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };   // cond field
enum class Shift { LSL, LSR, ASR, ROR };                 // shift field
enum class Extend { UXTB, UXTH, UXTW, UXTX, SXTB, SXTH, SXTW, SXTX };   // option (UXTX is LSL)
enum class FpType { S32 = 0, D64 = 1, H16 = 3 };        // ftype (H16: FEAT_FP16)
enum class MemSize { SZ8, SZ16, SZ32, SZ64, SZ128 };    // log2 of the bytes; SZ128 is Q (SIMD/FP only)
enum class Order { RELAXED = 0, RELEASE = 1, ACQUIRE = 2, ACQ_REL = 3 };   // value = A * 2 + R
enum class Barrier { ISHLD = 0x9, ISHST = 0xA, ISH = 0xB, SY = 0xF };       // CRm option
enum class VecArr { B8, B16, H4, H8, S2, S4, D1, D2 };  // lane size and Q
enum class MemOp { LOAD, STORE };
enum class Index { OFFSET, PRE, POST };
enum class RoundKind { N, A, P, M, Z };                 // nearest even, nearest away, +inf, -inf, zero
enum class LogicOp { AND, BIC, ORR, ORN, EOR, EON, ANDS, BICS };
enum class LseOp { ADD, CLR, EOR, SET, SMAX, SMIN, UMAX, UMIN, SWP };
enum class FpOp1 { FMOV, FABS, FNEG, FSQRT, FRINTN, FRINTP, FRINTM, FRINTZ, FRINTA, FRINTX, FRINTI };
enum class FpOp2 { FADD, FSUB, FMUL, FDIV, FMAX, FMIN, FMAXNM, FMINNM, FNMUL };
enum class FpOp3 { FMADD, FMSUB, FNMADD, FNMSUB };
enum class VSelectOp { BSL, BIT, BIF };                 // read the destination
enum class VMinMaxOp { SMIN, SMAX, UMIN, UMAX };
enum class VCmpOp { CMEQ, CMGE, CMGT, CMHI, CMHS, CMTST };
enum class VCmpZeroOp { CMEQ, CMGE, CMGT, CMLE, CMLT };
enum class VFpCmpOp { FCMEQ, FCMGE, FCMGT, FACGE, FACGT };

// The field of a fixup (see A64Emitter::patch): branch distance (words), ADR
// (bytes) or ADRP (pages) distance, or the low 12 bits of the target
enum FixupKind {
    FIXUP_BRANCH26,      // B, BL: imm26, +-128 MiB, target 4 aligned
    FIXUP_BRANCH19,      // B.cond, CBZ, CBNZ, LDR literal: imm19, +-1 MiB
    FIXUP_BRANCH14,      // TBZ, TBNZ: imm14, +-32 KiB
    FIXUP_ADR21,         // ADR: target - place, +-1 MiB
    FIXUP_ADRP21,        // ADRP: page(target) - page(place), +-4 GiB
    FIXUP_ADD_LO12,      // ADD (immediate): imm12 = target & 0xFFF
    FIXUP_LDST64_LO12    // LDR/STR 64 bit: imm12 = (target & 0xFFF) >> 3, target 8 aligned
};

// A local label: an index into the label table of one A64Emitter
struct Label {
    uint m_id;
};

class A64Emitter {
public:
    // A symbol reference: the word at m_offset waits for the address of m_name
    struct External {
        cString m_name;
        uint m_offset;
        FixupKind m_kind;
    };

    A64Emitter();
    uint getOffset() const;                  // bytes written so far
    const cBuffer& getCode() const;          // final after finish()
    void emit(uint32 word);                  // throws after finish()
    // bit n is Xn, bit 31 is SP. A reserved register given as an operand throws. ZR is never reserved
    void setReservedRegisters(uint32 mask);

    // ---- Labels, externals, fixups (A64Emitter.cpp) ----
    Label newLabel();
    void bind(Label label);                  // at getOffset(); throws when bound already
    // The next emitted word refers to name, at getOffset(); its field is zero
    void addExternal(const cString& name, FixupKind kind);
    // Resolve the local labels. Throws when a used label is unbound or a branch is out of range. Once: emit throws afterwards
    void finish();
    const cList<External>& getExternals() const;
    // Fill the field of the word at offset (zero field). Branches use target - place; ADR and ADRP use the place;
    // the LO12 kinds use the target. Throws when out of range or misaligned (branches: 4, LDST64: 8)
    static void patch(cBuffer& code, uint offset, FixupKind kind, uint64 placeAddress, uint64 targetAddress);

    // ---- Immediate encodings (static) ----
    // Logical immediate (C6 AND, ORR, EOR, ANDS immediate). fields is N << 12 | immr << 6 | imms. false (fields untouched):
    // not a bitmask; 0 and all-ones are not. Width::W: the value must be below 2^32
    static bool encodeBitmask(uint64 value, Width width, uint32& fields);
    // One of the 256 values of FMOV (scalar, immediate) (C7 FMOV immediate)
    static bool canEncodeFpImm(double value);
    // imm8 of value. false (imm8 untouched) when value is not one of them
    static bool encodeFpImm8(double value, uint8& imm8);

    // ---- Control flow and system (A64Emitter.cpp) ----
    // C6 B, BL, B.cond, CBZ, CBNZ, TBZ, TBNZ to a local label. Rt 31 is ZR. TBZ/TBNZ: bit 0..63 (throws otherwise)
    void b(Label target);
    void bl(Label target);
    void bcond(Cond cond, Label target);
    void cbz(Width width, Reg rt, Label target);
    void cbnz(Width width, Reg rt, Label target);
    void tbz(Reg rt, uint bit, Label target);
    void tbnz(Reg rt, uint bit, Label target);
    // C6 BR, BLR, RET. Rn 31 throws
    void br(Reg rn);
    void blr(Reg rn);
    void ret(Reg rn = X30);
    // To a symbol: B (FIXUP_BRANCH26) and ADRP (FIXUP_ADRP21). Rd 31 is ZR
    void bExternal(const cString& symbol);
    void adrp(Reg rd, const cString& symbol);
    // C6 ADR to a local label (FIXUP_ADR21). Rd 31 is ZR
    void adr(Reg rd, Label target);
    // C6 NOP, BRK #imm16, DMB and DSB (the CRm option), ISB (SY option), CLREX (#15: clears the exclusive monitor)
    void nop();
    void brk(uint16 imm);
    void dmb(Barrier domain);
    void dsb(Barrier domain);
    void isb();
    void clrex();
    // C6 MRS and MSR of FPCR, FPSR and NZCV. Rt 31 is ZR
    void mrsFpcr(Reg rt);
    void msrFpcr(Reg rt);
    void mrsFpsr(Reg rt);
    void msrFpsr(Reg rt);
    void mrsNzcv(Reg rt);
    void msrNzcv(Reg rt);

    // ---- Integer arithmetic and logic (A64EmitterInteger.cpp) ----
    // C6 ADD, SUB, ADDS, SUBS (immediate). imm12 is 0..4095, lsl12 shifts it by 12.
    // Rn 31 is SP. Rd 31 is SP without setFlags and ZR with it
    void addImm(Width width, Reg rd, Reg rn, uint imm12, bool lsl12 = false, bool setFlags = false);
    void subImm(Width width, Reg rd, Reg rn, uint imm12, bool lsl12 = false, bool setFlags = false);
    // C6 CMP, CMN (immediate): SUBS / ADDS with Rd ZR. Rn 31 is SP
    void cmpImm(Width width, Reg rn, uint imm12, bool lsl12 = false);
    void cmnImm(Width width, Reg rn, uint imm12, bool lsl12 = false);
    // C6 ADD, SUB, ADDS, SUBS (shifted register): all 31 are ZR. shift is LSL, LSR or ASR (ROR throws)
    void addReg(Width width, Reg rd, Reg rn, Reg rm, Shift shift = Shift::LSL, uint amount = 0, bool setFlags = false);
    void subReg(Width width, Reg rd, Reg rn, Reg rm, Shift shift = Shift::LSL, uint amount = 0, bool setFlags = false);
    // C6 CMP, CMN, NEG, NEGS (shifted register): all 31 are ZR
    void cmpReg(Width width, Reg rn, Reg rm, Shift shift = Shift::LSL, uint amount = 0);
    void cmnReg(Width width, Reg rn, Reg rm, Shift shift = Shift::LSL, uint amount = 0);
    void negReg(Width width, Reg rd, Reg rm, Shift shift = Shift::LSL, uint amount = 0, bool setFlags = false);
    // C6 ADD, SUB, ADDS, SUBS (extended register). Rn 31 is SP; Rd 31 is SP without setFlags, ZR with it; Rm 31 is ZR
    void addExt(Width width, Reg rd, Reg rn, Reg rm, Extend extend, uint amount, bool setFlags = false);
    void subExt(Width width, Reg rd, Reg rn, Reg rm, Extend extend, uint amount, bool setFlags = false);
    // C6 AND, ORR, EOR, BIC, ORN, EON, ANDS, BICS (shifted register): all 31 are ZR
    void logicReg(LogicOp op, Width width, Reg rd, Reg rn, Reg rm, Shift shift = Shift::LSL, uint amount = 0);
    // C6 MOV (register) is ORR with Rn ZR
    void movReg(Width width, Reg rd, Reg rm);
    // C6 AND, ORR, EOR, ANDS (immediate). Rd 31 is SP for AND/ORR/EOR and ZR for ANDS; Rn 31 is ZR. false (nothing
    // written) when value is not a bitmask. BIC, ORN, EON, BICS have no immediate form: throws
    bool logicImm(LogicOp op, Width width, Reg rd, Reg rn, uint64 value);
    // C6 MOVZ, MOVN, MOVK. shift is the bit offset: 0, 16, 32, 48 (only 0 and 16 for W). Rd 31 is ZR
    void movz(Width width, Reg rd, uint16 imm, uint shift);
    void movn(Width width, Reg rd, uint16 imm, uint shift);
    void movk(Width width, Reg rd, uint16 imm, uint shift);
    // Any value into rd (ZR throws): the shortest of MOVZ/MOVN/ORR-bitmask then MOVK. Width::W: value below 2^32
    void moveImmediate(Width width, Reg rd, uint64 value);

    // ---- Bitfield, conditional, multiply and divide (A64EmitterBits.cpp) ----
    // C6 SBFM, BFM, UBFM. Rd and Rn 31 are ZR. immr and imms are below the width (throws otherwise)
    void sbfm(Width width, Reg rd, Reg rn, uint immr, uint imms);
    void bfm(Width width, Reg rd, Reg rn, uint immr, uint imms);
    void ubfm(Width width, Reg rd, Reg rn, uint immr, uint imms);
    // C6 LSL, LSR, ASR (immediate) and UBFX, SBFX, BFI, BFXIL (aliases of the same encodings). lsb + bits <= width
    void lslImm(Width width, Reg rd, Reg rn, uint shift);
    void lsrImm(Width width, Reg rd, Reg rn, uint shift);
    void asrImm(Width width, Reg rd, Reg rn, uint shift);
    void ubfx(Width width, Reg rd, Reg rn, uint lsb, uint bits);
    void sbfx(Width width, Reg rd, Reg rn, uint lsb, uint bits);
    void bfi(Width width, Reg rd, Reg rn, uint lsb, uint bits);
    void bfxil(Width width, Reg rd, Reg rn, uint lsb, uint bits);
    // C6 SXTB, SXTH (Width picks W or X), SXTW (X only); UXTB, UXTH (always the W register). Rd and Rn 31 are ZR
    void sxtb(Width width, Reg rd, Reg rn);
    void sxth(Width width, Reg rd, Reg rn);
    void sxtw(Reg rd, Reg rn);
    void uxtb(Reg rd, Reg rn);
    void uxth(Reg rd, Reg rn);
    // C6 EXTR (lsb below the width), LSLV, LSRV, ASRV, RORV. All 31 are ZR
    void extr(Width width, Reg rd, Reg rn, Reg rm, uint lsb);
    void shiftVar(Shift shift, Width width, Reg rd, Reg rn, Reg rm);
    // C6 CSEL, CSINC, CSINV, CSNEG. All 31 are ZR
    void csel(Width width, Reg rd, Reg rn, Reg rm, Cond cond);
    void csinc(Width width, Reg rd, Reg rn, Reg rm, Cond cond);
    void csinv(Width width, Reg rd, Reg rn, Reg rm, Cond cond);
    void csneg(Width width, Reg rd, Reg rn, Reg rm, Cond cond);
    // C6 CSET, CSETM (the CSINC and CSINV aliases with ZR). cond AL throws
    void cset(Width width, Reg rd, Cond cond);
    void csetm(Width width, Reg rd, Cond cond);
    // C6 CCMP, CCMN (immediate, register). imm5 0..31, nzcv 0..15. All 31 are ZR
    void ccmpImm(Width width, Reg rn, uint imm5, uint nzcv, Cond cond);
    void ccmpReg(Width width, Reg rn, Reg rm, uint nzcv, Cond cond);
    void ccmnImm(Width width, Reg rn, uint imm5, uint nzcv, Cond cond);
    void ccmnReg(Width width, Reg rn, Reg rm, uint nzcv, Cond cond);
    // C6 ADC, ADCS, SBC, SBCS. All 31 are ZR
    void adc(Width width, Reg rd, Reg rn, Reg rm);
    void adcs(Width width, Reg rd, Reg rn, Reg rm);
    void sbc(Width width, Reg rd, Reg rn, Reg rm);
    void sbcs(Width width, Reg rd, Reg rn, Reg rm);
    // C6 MADD, MSUB. All 31 are ZR
    void madd(Width width, Reg rd, Reg rn, Reg rm, Reg ra);
    void msub(Width width, Reg rd, Reg rn, Reg rm, Reg ra);
    // C6 SMADDL, UMADDL: xd = xa +/- wn * wm (rd, ra are X; rn, rm are W numbers; 31 is ZR)
    void smaddl(Reg rd, Reg rn, Reg rm, Reg ra);
    void umaddl(Reg rd, Reg rn, Reg rm, Reg ra);
    // C6 SMULH, UMULH: high 64 bits of the product. 31 is ZR
    void smulh(Reg rd, Reg rn, Reg rm);
    void umulh(Reg rd, Reg rn, Reg rm);
    // C6 SDIV, UDIV. All 31 are ZR
    void sdiv(Width width, Reg rd, Reg rn, Reg rm);
    void udiv(Width width, Reg rd, Reg rn, Reg rm);
    // C6 RBIT, REV16, REV (W: 32 bit, X: 64 bit), REV32 (X only), CLZ, CLS. Rd and Rn 31 are ZR
    void rbit(Width width, Reg rd, Reg rn);
    void rev16(Width width, Reg rd, Reg rn);
    void rev(Width width, Reg rd, Reg rn);
    void rev32(Reg rd, Reg rn);
    void clz(Width width, Reg rd, Reg rn);
    void cls(Width width, Reg rd, Reg rn);

    // ---- Loads and stores, integer and FP/SIMD (A64EmitterMemory.cpp) ----
    // C6 LDR, LDUR, STR, STUR, LDRB/H/SB/SH, LDRSW, STRB/H. The scaled unsigned offset when it fits, else the unscaled
    // signed 9 bit form; false (nothing written) otherwise. SZ64 needs Width::X; signExtend loads into width (LDRSW:
    // SZ32 with Width::X); stores with signExtend throw. Rt 31 is ZR, base 31 is SP
    bool ldst(MemOp op, MemSize size, bool signExtend, Width width, Reg rt, Reg base, int64 offset);
    // C6 LDR, STR (register offset). extend is UXTW, SXTW, UXTX or SXTX (UXTX is LSL); scaled shifts the index by the size.
    // Index 31 is ZR, base 31 is SP
    void ldstReg(MemOp op, MemSize size, bool signExtend, Width width, Reg rt, Reg base, Reg index,
                 Extend extend = Extend::UXTX, bool scaled = false);
    // C6 LDR, STR (SIMD&FP, immediate); SZ8..SZ128 selects B..Q. false (nothing written) when the offset does not fit
    bool ldstFp(MemOp op, MemSize size, uint v, Reg base, int64 offset);
    // C6 LDR, STR (SIMD&FP, register offset), as ldstReg
    void ldstFpReg(MemOp op, MemSize size, uint v, Reg base, Reg index, Extend extend = Extend::UXTX, bool scaled = false);
    // C6 LDP, STP (W or X pairs). offset in bytes, a multiple of the register size, in -256..252 (W) or -512..504 (X).
    // Throws otherwise. Rt and Rt2 31 are ZR, base 31 is SP
    void ldp(Width width, Reg rt1, Reg rt2, Reg base, int offset, Index index);
    void stp(Width width, Reg rt1, Reg rt2, Reg base, int offset, Index index);
    // C6 LDP, STP (SIMD&FP pairs). size SZ32 (S), SZ64 (D), SZ128 (Q); offset a multiple of the size, 7 bit scaled
    void ldpFp(MemSize size, uint rt1, uint rt2, Reg base, int offset, Index index);
    void stpFp(MemSize size, uint rt1, uint rt2, Reg base, int offset, Index index);
    // C6 LDXR, LDAXR, STXR, STLXR. The single forms use W for SZ8..SZ32 and X for SZ64. The status of a store is a W
    // register (31 is ZR). Base 31 is SP
    void ldxr(MemSize size, Reg rt, Reg base);
    void ldaxr(MemSize size, Reg rt, Reg base);
    void stxr(MemSize size, Reg status, Reg rt, Reg base);
    void stlxr(MemSize size, Reg status, Reg rt, Reg base);
    // C6 LDXP, LDAXP, STXP, STLXP. width is the width of the pair elements
    void ldxp(Width width, Reg rt1, Reg rt2, Reg base);
    void ldaxp(Width width, Reg rt1, Reg rt2, Reg base);
    void stxp(Width width, Reg status, Reg rt1, Reg rt2, Reg base);
    void stlxp(Width width, Reg status, Reg rt1, Reg rt2, Reg base);
    // C6 LDAR, STLR, LDAPR (same register rule as ldxr). Base 31 is SP
    void ldar(MemSize size, Reg rt, Reg base);
    void stlr(MemSize size, Reg rt, Reg base);
    void ldapr(MemSize size, Reg rt, Reg base);

    // ---- Atomic memory operations (A64EmitterAtomic.cpp) ----
    // C6 LDADD, LDCLR, LDEOR, LDSET, LDSMAX, LDSMIN, LDUMAX, LDUMIN, SWP (LSE). rt gets the old value; rs is the operand.
    // size SZ8..SZ64 (SZ128 throws); 31 is ZR for rs and rt, base 31 is SP
    void lseRmw(LseOp op, MemSize size, Order order, Reg rs, Reg rt, Reg base);
    // C6 CAS: rs is compared and receives the old value; rt is the new value (31 is ZR); size SZ8..SZ64
    void cas(MemSize size, Order order, Reg rs, Reg rt, Reg base);
    // C6 CASP: rs and rt are the first registers of even pairs (odd throws). width is the register width
    void casp(Width width, Order order, Reg rs, Reg rt, Reg base);

    // ---- Scalar floating point (A64EmitterFloat.cpp) ----
    // C7 FADD, FSUB, FMUL, FDIV, FMAX, FMIN, FMAXNM, FMINNM, FNMUL
    void fpArith(FpOp2 op, FpType type, uint d, uint n, uint m);
    // C7 FMOV (register), FABS, FNEG, FSQRT, FRINTN/P/M/Z/A/X/I. FpType::H16 needs FEAT_FP16
    void fpUnary(FpOp1 op, FpType type, uint d, uint n);
    // C7 FMADD, FMSUB, FNMADD, FNMSUB
    void fpFused(FpOp3 op, FpType type, uint d, uint n, uint m, uint a);
    // C7 FCMP, FCMPE (register and zero). signaling selects FCMPE
    void fcmp(FpType type, uint n, uint m, bool signaling);
    void fcmpZero(FpType type, uint n, bool signaling);
    // C7 FCCMP, FCCMPE. nzcv 0..15
    void fccmp(FpType type, uint n, uint m, uint nzcv, Cond cond, bool signaling);
    // C7 FCSEL
    void fcsel(FpType type, uint d, uint n, uint m, Cond cond);
    // C7 FMOV (general): W with S32 or H16, X with D64 or H16; other pairs throw. rd and rn 31 are ZR
    void fmovToGp(Width width, FpType type, Reg rd, uint n);
    void fmovFromGp(Width width, FpType type, uint d, Reg rn);
    // C7 FMOV (general, top half): toVector true is FMOV Vd.D[1], xr; false is FMOV xr, Vv.D[1]. xr 31 is ZR
    void fmovTop(Reg xr, uint v, bool toVector);
    // C7 FMOV (immediate); imm8 is the encoding (encodeFpImm8). FpType::H16 needs FEAT_FP16
    void fmovImm(FpType type, uint d, uint8 imm8);
    // C7 FCVT (scalar). to and from must differ
    void fcvtPrecision(FpType to, FpType from, uint d, uint n);
    // C7 FCVTNS, FCVTAS, FCVTPS, FCVTMS, FCVTZS and the U forms. fbits 0 is the integer form; fbits 1..width is the
    // fixed point form, which exists for RoundKind::Z only (other rounding throws). Rd 31 is ZR
    void fcvtToInt(RoundKind round, bool isSigned, Width width, FpType type, Reg rd, uint n, uint fbits = 0);
    // C7 SCVTF, UCVTF (scalar); fbits as fcvtToInt. Rn 31 is ZR
    void intToFp(bool isSigned, Width width, FpType type, uint d, Reg rn, uint fbits = 0);
    // C7 FCVTXN (scalar): double to single, rounding to odd
    void fcvtxn(uint d, uint n);

    // ---- Advanced SIMD subset (A64EmitterSimd.cpp) ----
    // C7 AND, BIC, ORR, ORN, EOR (vector; q selects 128 bits). Other LogicOp values throw. MOV (vector) is ORR with n == m
    void vLogic(LogicOp op, bool q, uint d, uint n, uint m);
    // C7 NOT (vector, the MVN alias): bitwise complement of the whole vector
    void vNot(bool q, uint d, uint n);
    // C7 BSL, BIT, BIF (d is also an input)
    void vBitSelect(VSelectOp op, bool q, uint d, uint n, uint m);
    // C7 INS (general): lane of d from Wn (B/H/S lanes) or Xn (D lanes); the arrangement gives the lane size. rn 31 is ZR
    void vInsGeneral(VecArr lane, uint d, uint index, Reg rn);
    // C7 INS (element): lane dIndex of d from lane nIndex of n
    void vInsElement(VecArr lane, uint d, uint dIndex, uint n, uint nIndex);
    // C7 UMOV: B/H/S lanes into Wd, D lanes into Xd. rd 31 is ZR
    void vUmov(VecArr lane, Reg rd, uint n, uint index);
    // C7 SMOV: sign extended into width. An S lane needs Width::X; D lanes throw. rd 31 is ZR
    void vSmov(VecArr lane, Width width, Reg rd, uint n, uint index);
    // C7 DUP (general, from Rn; 31 is ZR) and DUP (element)
    void vDupGeneral(VecArr arr, uint d, Reg rn);
    void vDupElement(VecArr arr, uint d, uint n, uint index);
    // C7 MOVI. shift is the LSL count, msl selects the MSL form. Legal: B 0; H 0, 8; S 0, 8, 16, 24 (MSL 8, 16);
    // D 0 (each bit of imm8 selects one byte). Other combinations throw
    void vMovi(VecArr arr, uint d, uint8 imm8, uint shift = 0, bool msl = false);
    // C7 EXT. index is the byte offset: 0..15 for q, 0..7 otherwise
    void vExt(bool q, uint d, uint n, uint m, uint index);
    // C7 ADD, SUB, NEG (vector). D1 throws
    void vAdd(VecArr arr, uint d, uint n, uint m);
    void vSub(VecArr arr, uint d, uint n, uint m);
    void vNeg(VecArr arr, uint d, uint n);
    // C7 SMIN, SMAX, UMIN, UMAX (vector). D1 and D2 throw
    void vMinMax(VMinMaxOp op, VecArr arr, uint d, uint n, uint m);
    // C7 CMEQ, CMGE, CMGT, CMHI, CMHS, CMTST (register). D1 throws
    void vCompare(VCmpOp op, VecArr arr, uint d, uint n, uint m);
    // C7 CMEQ, CMGE, CMGT, CMLE, CMLT (zero). D1 throws
    void vCompareZero(VCmpZeroOp op, VecArr arr, uint d, uint n);
    // C7 FADD, FSUB, FMUL, FDIV, FMAX, FMIN, FMAXNM, FMINNM (vector). arr is S2, S4 or D2; FNMUL throws
    void vFp(FpOp2 op, VecArr arr, uint d, uint n, uint m);
    // C7 FABS, FNEG, FSQRT, FRINT* (vector). arr is S2, S4 or D2; FMOV throws
    void vFpUnary(FpOp1 op, VecArr arr, uint d, uint n);
    // C7 FCMEQ, FCMGE, FCMGT, FACGE, FACGT (vector). arr is S2, S4 or D2
    void vFpCompare(VFpCmpOp op, VecArr arr, uint d, uint n, uint m);
    // C7 SCVTF, UCVTF (vector). arr is S2, S4 or D2
    void vIntToFp(bool isSigned, VecArr arr, uint d, uint n);
    // C7 FCVTNS, FCVTAS, FCVTPS, FCVTMS, FCVTZS and the U forms (vector). arr is S2, S4 or D2
    void vFpToInt(RoundKind round, bool isSigned, VecArr arr, uint d, uint n);
    // C7 FCVTL, FCVTL2: dst S4 (reads H4, or H8 when upper) or D2 (reads S2, or S4 when upper)
    void vFcvtl(bool upper, VecArr dst, uint d, uint n);
    // C7 FCVTN, FCVTN2: src S4 (writes H4, or H8 when upper) or D2 (writes S2, or S4 when upper)
    void vFcvtn(bool upper, VecArr src, uint d, uint n);
    // C7 CNT (per byte population count): B8 or B16
    void vCnt(VecArr arr, uint d, uint n);
    // C7 ADDV (to the scalar B, H or S of d): B8, B16, H4, H8, S4
    void vAddv(VecArr arr, uint d, uint n);
    // C7 UADDLV (to the scalar H, S or D of d): B8/B16 to H, H4/H8 to S, S4 to D
    void vUaddlv(VecArr arr, uint d, uint n);

private:
    // A use of a local label, resolved by finish(): the word at m_offset refers to m_label with m_kind
    struct LabelUse {
        uint m_offset;
        uint m_label;
        FixupKind m_kind;
    };

    // Throw cException with message
    static void fail(const character* message);
    // Append one little endian word. Throws after finish()
    void putWord(uint32 word);
    // Throw when reg is reserved. asSp: the operand is read as SP (31 is then checked against bit 31). ZR is never checked
    void checkReg(Reg reg, bool asSp = false) const;
    // Record a use of label at getOffset(); the caller emits the word next
    void useLabel(Label label, FixupKind kind);

    cBuffer m_code;              // the words
    cArray<int64> m_labelOffsets; // by label id; -1 while unbound
    cList<LabelUse> m_labelUses;  // the local uses, resolved by finish()
    cList<External> m_externals;  // the symbol references
    uint32 m_reserved;           // bit n is Xn, bit 31 is SP
    bool m_finished;             // true after finish()
};

} // namespace a64

#endif // __TBA_DISMOUNT_ASSEMBLER_PROC_ARM_A64EMITTER_H
