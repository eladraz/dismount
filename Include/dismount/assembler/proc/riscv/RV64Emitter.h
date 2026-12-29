#ifndef __TBA_DISMOUNT_ASSEMBLER_PROC_RISCV_RV64EMITTER_H
#define __TBA_DISMOUNT_ASSEMBLER_PROC_RISCV_RV64EMITTER_H

/*
 * RV64Emitter.h
 *
 * The typed RV64 emitter: each method writes one 32 bit little endian
 * instruction word. There are no compressed forms. Encodings come from the
 * RISC-V unprivileged specification, one formula per instruction format (R,
 * I, S, B, U, J); a method's comment names the instruction, the section of the
 * specification (by its title) and the features it needs. The text assembler
 * (RiscvAssemblerStream) is not used here.
 *
 * The base is RV64IMAFD with Zicsr and Zifencei, always emitted. The
 * extensions outside it (Zba, Zbb, Zbs, Zicond, Zacas, Zabha) are gated by the
 * RiscvFeatureSet given to the constructor: a method of an extension which is
 * not in the set throws, so an emitter without the extension cannot write its
 * word. hasFeature() reports the set, the base included.
 *
 * Registers: Reg (x0-x31) and FReg (f0-f31) are distinct types. A register
 * whose bit is set in the mask of setReservedRegisters() throws when it is an
 * operand.
 *
 * Errors: a method throws cException (the message names the operation) for an
 * operand outside its field, a reserved register, a feature outside the set,
 * or a call after finish(). finish() and patch() throw RV64RangeError when a
 * local branch or a fixup does not fit its field, so a caller can tell that
 * case apart and lower again with a longer form.
 *
 * The operation enums are scoped (enum class) because the mnemonics repeat
 * across them (ADD, AND, MIN...). Where an encoding field exists the value is
 * the field (funct3, the CSR number, the rounding mode, the fence bits).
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
#include "dismount/proc/riscv/RiscvFeatures.h"

namespace rv64 {

// The integer registers, by the ABI name. The number is the x register
enum Reg {
    ZERO = 0, RA, SP, GP, TP, T0, T1, T2, S0, S1, A0, A1, A2, A3, A4, A5, A6, A7,
    S2, S3, S4, S5, S6, S7, S8, S9, S10, S11, T3, T4, T5, T6
};
// The floating point registers. ft0-7 = f0-7, fs0-1 = f8-9, fa0-7 = f10-17, fs2-11 = f18-27, ft8-11 = f28-31
enum FReg {
    F0, F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12, F13, F14, F15,
    F16, F17, F18, F19, F20, F21, F22, F23, F24, F25, F26, F27, F28, F29, F30, F31
};
enum Rounding { RNE = 0, RTZ = 1, RDN = 2, RUP = 3, RMM = 4, DYN = 7 };   // the rm field
enum FpFormat { FMT_S = 0, FMT_D = 1 };                  // the fmt field (H needs Zfh: not declared)
enum Width    { WB, WH, WW, WD };                        // memory access: byte, half, word, double
enum Order    { RELAXED = 0, RELEASE = 1, ACQUIRE = 2, ACQ_REL = 3 };   // aq (bit 1) and rl (bit 0)
enum FenceSet { FS_W = 1, FS_R = 2, FS_O = 4, FS_I = 8 };              // the pred / succ fields

// The field of a fixup (see RV64Emitter::patch). The place is the first word of the reference
enum FixupKind {
    FIXUP_BRANCH12,      // B-type imm[12:1], +-4 KiB, local labels only, one word
    FIXUP_JAL20,         // J-type imm[20:1], +-1 MiB, one word
    FIXUP_PCREL_JALR,    // auipc rd,hi20; jalr x0,lo12(rd): 8 bytes, +-2 GiB, even distance (jalr clears bit 0)
    FIXUP_PCREL_LD,      // auipc rd,hi20; ld rd,lo12(rd): 8 bytes, +-2 GiB
    FIXUP_PCREL_ADDI     // auipc rd,hi20; addi rd,rd,lo12: 8 bytes, +-2 GiB (an address)
};

// A local label: an index into the label table of one RV64Emitter
struct Label {
    uint m_id;
};

// The operations of the encodings (the value is the funct3 field where one exists)
enum class BranchOp { BEQ = 0, BNE = 1, BLT = 4, BGE = 5, BLTU = 6, BGEU = 7 };
enum class CsrOp { RW = 1, RS = 2, RC = 3, RWI = 5, RSI = 6, RCI = 7 };
enum class ImmOp { ADDI = 0, SLTI = 2, SLTIU = 3, XORI = 4, ORI = 6, ANDI = 7 };
enum class ShiftOp { SLLI, SRLI, SRAI };                   // SRLI and SRAI differ in bit 30
enum class ImmOpW { ADDIW, SLLIW, SRLIW, SRAIW };
enum class RegOp { ADD, SUB, SLL, SLT, SLTU, XOR, SRL, SRA, OR, AND, MUL, MULH, MULHSU, MULHU, DIV, DIVU, REM, REMU };
enum class RegOpW { ADDW, SUBW, SLLW, SRLW, SRAW, MULW, DIVW, DIVUW, REMW, REMUW };
enum class LogicNegOp { ANDN, ORN, XNOR };
enum class CountOp { CLZ, CTZ, CPOP };
enum class MinMaxOp { MIN, MINU, MAX, MAXU };
enum class AmoOp { SWAP, ADD, XOR, AND, OR, MIN, MAX, MINU, MAXU };
enum class FpOp2 { FADD, FSUB, FMUL, FDIV };
enum class SgnjOp { J, JN, JX };
enum class FmaOp { FMADD, FMSUB, FNMSUB, FNMADD };
enum class FCmpOp { FEQ, FLT, FLE };
enum class IntKind { W, WU, L, LU };                       // the integer type of a conversion: 32 / 64 bit, signed / unsigned

// Thrown by finish() and patch() when a local branch or a fixup is out of its range
class RV64RangeError : public cException {
public:
    RV64RangeError(char* file, uint32 line, const character* message) : cException(file, line, message, 0) {};
};

class RV64Emitter {
public:
    // A symbol reference: the word at m_offset waits for the address of m_name
    struct External {
        cString m_name;
        uint m_offset;
        FixupKind m_kind;
    };

    // The base RV64IMAFD with Zicsr and Zifencei is added to the features. Zba and Zbb (and the other extensions
    // of this file) are present only when the set has them
    explicit RV64Emitter(const RiscvFeatureSet& features);
    uint getOffset() const;                  // bytes written so far
    const cBuffer& getCode() const;          // final after finish()
    void emit(uint32 word);                  // one word as it is. Throws after finish()
    // True when the feature is in the set (the base is always in it)
    bool hasFeature(RiscvFeatures::Feature feature) const;
    // Bit n is xn. A reserved register given as an operand throws. x0 is never checked
    void setReservedRegisters(uint32 mask);
    // Bit n is fn. A reserved floating point register given as an operand throws. Base
    void setReservedFpRegisters(uint32 mask);

    // ---- Labels, externals, fixups (RE1) ----
    Label newLabel();
    void bind(Label label);                  // at getOffset(); throws when bound already
    // The next word (FIXUP_JAL20) or the next two words refer to name, from getOffset(); their fields are zero
    void addExternal(const cString& name, FixupKind kind);
    // Resolve the local labels. Throws when a used label is unbound, or RV64RangeError when a branch is out of range.
    // Once: emit throws afterwards
    void finish();
    const cList<External>& getExternals() const;
    // Fill the field of the word group at offset (the field is zero). targetMinusPlace is the target minus the address
    // of the first word. Throws RV64RangeError when out of range, cException when the place is misaligned
    static void patch(cBuffer& code, uint offset, FixupKind kind, int64 targetMinusPlace);
    // True when targetMinusPlace fits the field of kind
    static bool isInRange(FixupKind kind, int64 targetMinusPlace);

    // ---- Control flow and system (RE1) ----
    // Unprivileged spec, RV64I "Control Transfer Instructions": B-type to a local label. beqz, bnez, bltz and bgez
    // are this method with x0 as b. Base
    void branch(BranchOp op, Reg a, Reg b, Label target);
    // J-type JAL and I-type JALR, with the alias j (jal x0) and ret (jalr x0, ra, 0). Base
    void jal(Reg rd, Label target);
    void jalr(Reg rd, Reg rs, int64 imm12);  // throws when imm12 does not fit
    void j(Label target);
    void ret();
    // A symbol: auipc scratch + jalr x0 (FIXUP_PCREL_JALR); jal x0 (FIXUP_JAL20). Base
    void jumpExternal(const cString& symbol, Reg scratch);
    void jumpExternalNear(const cString& symbol);
    // A symbol: auipc rd + ld rd (FIXUP_PCREL_LD); auipc rd + addi rd (FIXUP_PCREL_ADDI). Base
    void loadExternal64(Reg rd, const cString& symbol);
    void addressExternal(Reg rd, const cString& symbol);
    // U-type LUI and AUIPC; imm20 is the upper field (throws above 20 bits). Base
    void lui(Reg rd, uint32 imm20);
    void auipc(Reg rd, uint32 imm20);
    // Unprivileged spec, "System Instructions": ECALL and EBREAK. Base
    void ecall();
    void ebreak();
    // Unprivileged spec, "Memory Ordering" (FENCE): pred and succ are FenceSet bits. Base
    void fence(uint pred, uint succ);
    // Zifencei FENCE.I
    void fenceI();
    // ADDI x0, x0, 0 (the canonical nop). Base
    void nop();
    // Zicsr CSRRW, CSRRS, CSRRC and the immediate forms; rsOrImm5 is a register or a 5 bit immediate. The CSR
    // numbers name the FP control: frm 0x002, fflags 0x001, fcsr 0x003 (the frrm / fsrm / frflags / fsflags aliases
    // are these with x0). Base (F for the FP CSRs)
    void csr(CsrOp op, Reg rd, uint csr, uint rsOrImm5);

    // ---- Integer (RE2) ----
    // Unprivileged spec, RV64I "Integer Register-Immediate Instructions": throws when imm12 is not fitsImm12. Base
    void opImm(ImmOp op, Reg d, Reg s, int64 imm12);
    // The shift amount is 6 bits (shamt[5] set for RV64). Base
    void shiftImm(ShiftOp op, Reg d, Reg s, uint shamt6);
    // The 32 bit immediate forms; the result is sign extended. The shift amount is 5 bits for the W forms. Base
    void opImmW(ImmOpW op, Reg d, Reg s, int64 imm);
    // Unprivileged spec, RV64I "Integer Register-Register Operations" and M "Multiplication and Division". The M
    // operations need M (or Zmmul for the multiplies). Base
    void op(RegOp op, Reg d, Reg a, Reg b);
    // The W forms of RV64I and M: 32 bit operation, sign extended result. Base
    void opW(RegOpW op, Reg d, Reg a, Reg b);
    // Unprivileged spec, RV64I "Load and Store": width WB..WD and isUnsigned for the loads. Base
    void load(Width width, bool isUnsigned, Reg d, Reg base, int64 imm12);
    void store(Width width, Reg s, Reg base, int64 imm12);
    // True when the value is a 12 bit signed immediate
    static bool fitsImm12(int64 value);
    // Pseudo instructions of the spec, one word each: mv (addi), not (xori -1), neg (sub from x0), seqz (sltiu 1),
    // snez (sltu from x0), sext.w (addiw 0)
    void mv(Reg d, Reg s);
    void notOp(Reg d, Reg s);
    void neg(Reg d, Reg s);
    void seqz(Reg d, Reg s);
    void snez(Reg d, Reg s);
    void sextW(Reg d, Reg s);
    void zextW(Reg d, Reg s);                 // zext.w: add.uw with Zba (one word), else slli + srli 32 (two words)
    // The shortest sequence of words for value into d. A scratch register other than ZERO allows the split form
    // (at most six words for any 64 bit value). Base; Zbb adds the rotation forms
    void moveImmediate(Reg d, uint64 value, Reg scratch = ZERO);
    // The byte length moveImmediate writes for value with these features and scratch (never throws)
    static uint moveImmediateLength(uint64 value, const RiscvFeatureSet& features, bool withScratch);

    // ---- Zba and Zbb (RE3): throw without the feature ----
    // Zba SH1ADD, SH2ADD, SH3ADD (n = 1..3), or SH1ADD.UW, SH2ADD.UW, SH3ADD.UW when uw is set. Other n throws. Zba
    void shiftAdd(uint n, bool uw, Reg d, Reg a, Reg b);
    void addUw(Reg d, Reg a, Reg b);
    // Zba SLLI.UW: the shift amount is 6 bits. Zba
    void slliUw(Reg d, Reg a, uint shamt6);
    // Zbb ANDN, ORN, XNOR. Zbb
    void logicNeg(LogicNegOp op, Reg d, Reg a, Reg b);
    // Zbb CLZ, CTZ, CPOP; w selects the 32 bit forms (CLZW, CTZW, CPOPW). Zbb
    void count(CountOp op, bool w, Reg d, Reg s);
    // Zbb MIN, MINU, MAX, MAXU. Zbb
    void minMax(MinMaxOp op, Reg d, Reg a, Reg b);
    // Zbb ROL and ROR (left selects ROL); w selects ROLW and RORW. Zbb
    void rotate(bool left, bool w, Reg d, Reg a, Reg b);
    // Zbb RORI (64 bit) or RORIW (32 bit); shamt6 is 6 bits (5 for the W form). Zbb
    void rotateImm(bool w, Reg d, Reg s, uint shamt);
    // Zbb SEXT.B, SEXT.H, ZEXT.H, REV8 (64 bit byte reverse), ORC.B. Zbb
    void sextB(Reg d, Reg s);
    void sextH(Reg d, Reg s);
    void zextH(Reg d, Reg s);
    void rev8(Reg d, Reg s);
    void orcB(Reg d, Reg s);

    // ---- Atomics (RE4): Zalrsc and Zaamo, the base A extension ----
    // Unprivileged spec, "A" extension: LR and SC of width WW or WD only (WB and WH throw). Order gives aq and rl.
    // The lowering takes LR with RELAXED, ACQUIRE or ACQ_REL, and SC with RELAXED, RELEASE or ACQ_REL. The encoder
    // accepts every Order, as llvm-mc does.
    // Zalrsc
    void lr(Width width, Order order, Reg d, Reg addr);
    void sc(Width width, Order order, Reg status, Reg src, Reg addr);
    // AMO SWAP, ADD, XOR, AND, OR, MIN, MAX, MINU, MAXU of width WW or WD. d receives the old value (sign extended
    // for WW). Width WB and WH need Zabha: amo() throws for them without it. Zaamo (WB, WH: Zabha)
    void amo(AmoOp op, Width width, Order order, Reg d, Reg addr, Reg src);

    // ---- Floating point (RE5): F and D, in the base ----
    // Unprivileged spec, "F" and "D" extensions: FLW/FLD and FSW/FSD. Base (F or D by the format)
    void fload(FpFormat fmt, FReg d, Reg base, int64 imm12);
    void fstore(FpFormat fmt, FReg src, Reg base, int64 imm12);
    // FADD, FSUB, FMUL, FDIV with a rounding mode (DYN uses frm). Base
    void fop(FpOp2 op, FpFormat fmt, FReg d, FReg a, FReg b, Rounding rm);
    // FSQRT. Base
    void fsqrt(FpFormat fmt, FReg d, FReg a, Rounding rm);
    // FSGNJ, FSGNJN, FSGNJX: with the aliases fmv (J with a == b), fneg (JN), fabs (JX). Base
    void fsgnj(SgnjOp op, FpFormat fmt, FReg d, FReg a, FReg b);
    // FMIN and FMAX (minimumNumber / maximumNumber). Base
    void fminMax(bool isMax, FpFormat fmt, FReg d, FReg a, FReg b);
    // FMADD, FMSUB, FNMSUB, FNMADD (one rounding). Base
    void fma(FmaOp op, FpFormat fmt, FReg d, FReg a, FReg b, FReg c, Rounding rm);
    // FEQ, FLT, FLE to an integer register. Base
    void fcmp(FCmpOp op, FpFormat fmt, Reg d, FReg a, FReg b);
    // FCLASS to an integer register. Base
    void fclass(FpFormat fmt, Reg d, FReg a);
    // FCVT.W/WU/L/LU from a float (the rounding mode is rm). Base
    void fcvtToInt(FpFormat fmt, IntKind kind, Reg d, FReg a, Rounding rm);
    // FCVT from an integer register to a float. Base
    void fcvtFromInt(FpFormat fmt, IntKind kind, FReg d, Reg a, Rounding rm);
    // FCVT.S.D (narrowing) and FCVT.D.S (widening). Base
    void fcvtSD(FReg d, FReg a, Rounding rm);
    void fcvtDS(FReg d, FReg a);
    // FMV.X.W, FMV.X.D (fmt selects) and FMV.W.X, FMV.D.X. Base
    void fmvToInt(FpFormat fmt, Reg d, FReg a);
    void fmvFromInt(FpFormat fmt, FReg d, Reg a);

    // ---- Extensions the test hardware lacks: not natively verified ----
    // The encoders of this section are checked by llvm-mc and by lift-back only (the test machine lacks these
    // extensions). Each one throws without its feature. Every native suite also runs base-only.

    // Zbs BCLR, BEXT, BINV, BSET (register) and the immediate forms (bit is 6 bits). Zbs
    void bclr(Reg d, Reg a, Reg b);
    void bclri(Reg d, Reg s, uint bit6);
    void bext(Reg d, Reg a, Reg b);
    void bexti(Reg d, Reg s, uint bit6);
    void binv(Reg d, Reg a, Reg b);
    void binvi(Reg d, Reg s, uint bit6);
    void bset(Reg d, Reg a, Reg b);
    void bseti(Reg d, Reg s, uint bit6);

    // Zicond CZERO.EQZ (d = cond == 0 ? 0 : value) and CZERO.NEZ (d = cond != 0 ? 0 : value). Zicond
    void czeroEqz(Reg d, Reg value, Reg cond);
    void czeroNez(Reg d, Reg value, Reg cond);

    // Zacas AMOCAS.W and AMOCAS.D (width WW or WD) need Zacas. Zabha AMOCAS.B and AMOCAS.H (width WB or WH) need
    // Zacas and Zabha. rd holds the expected value and receives the old value; src is the new value
    void amocas(Width width, Order order, Reg rd, Reg addr, Reg src);

    // Zabha byte and halfword AMOs are amo() with width WB or WH (see above): amo() throws for them without Zabha.
    // The AMOs of width WB or WH are the Zabha encodings, so there is no separate method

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
    // Throw when reg is reserved, or when the operation needs the feature and it is not in the set
    void checkReg(Reg reg) const;
    // Throw when reg is a reserved floating point register
    void checkFReg(FReg reg) const;
    void requireFeature(RiscvFeatures::Feature feature, const character* operation) const;
    // Record a use of label at getOffset(); the caller emits the word next
    void useLabel(Label label, FixupKind kind);

    RiscvFeatureSet m_features;   // the set, the base included
    cBuffer m_code;               // the words
    cArray<int64> m_labelOffsets; // by label id; -1 while unbound
    cList<LabelUse> m_labelUses;  // the local uses, resolved by finish()
    cList<External> m_externals;  // the symbol references
    uint32 m_reserved;            // bit n is xn
    uint32 m_reservedFp;          // bit n is fn
    bool m_finished;              // true after finish()
};

} // namespace rv64

#endif // __TBA_DISMOUNT_ASSEMBLER_PROC_RISCV_RV64EMITTER_H
