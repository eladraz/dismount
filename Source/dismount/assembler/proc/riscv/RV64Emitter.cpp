/*
 * RV64Emitter.cpp
 *
 * Implementation file. The buffer, the feature set and the immediate
 * predicate of the typed RV64 emitter (see RV64Emitter.h). The instruction
 * methods are added by the groups of RV64Emitter*.cpp.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

namespace rv64 {

RV64Emitter::RV64Emitter(const RiscvFeatureSet& features) :
    m_features(features),
    m_reserved(0),
    m_reservedFp(0),
    m_finished(false)
{
    // The base of the emitter: RV64IMAFD with Zicsr and Zifencei. Always emitted, so always in the set
    m_features.add(RiscvFeatures::FEAT_I);
    m_features.add(RiscvFeatures::FEAT_M);
    m_features.add(RiscvFeatures::FEAT_ZMMUL);
    m_features.add(RiscvFeatures::FEAT_ZALRSC);
    m_features.add(RiscvFeatures::FEAT_ZAAMO);
    m_features.add(RiscvFeatures::FEAT_F);
    m_features.add(RiscvFeatures::FEAT_D);
    m_features.add(RiscvFeatures::FEAT_ZICSR);
    m_features.add(RiscvFeatures::FEAT_ZIFENCEI);
}

uint RV64Emitter::getOffset() const
{
    return (uint)m_code.getSize();
}

const cBuffer& RV64Emitter::getCode() const
{
    return m_code;
}

void RV64Emitter::emit(uint32 word)
{
    if (m_finished)
        XSTL_THROW(cException, XSTL_STRING("emit: called after finish()"));
    for (uint i = 0; i < 4; i++)
        m_code.append((uint8)(word >> (8 * i)));
}

bool RV64Emitter::hasFeature(RiscvFeatures::Feature feature) const
{
    return m_features.has(feature);
}

void RV64Emitter::setReservedRegisters(uint32 mask)
{
    m_reserved = mask;
}

void RV64Emitter::setReservedFpRegisters(uint32 mask)
{
    m_reservedFp = mask;
}

void RV64Emitter::checkFReg(FReg reg) const
{
    if (reg > F31)
        XSTL_THROW(cException, XSTL_STRING("register: the floating point register number is above 31"));
    if (m_reservedFp & (1u << (uint)reg))
        XSTL_THROW(cException, XSTL_STRING("register: a reserved floating point register is used"));
}

bool RV64Emitter::fitsImm12(int64 value)
{
    return value >= -2048 && value <= 2047;
}

namespace {

// The major opcodes (unprivileged specification, "RV32/64G Instruction Set Listings", opcode column)
const uint32 kOpLui     = 0x37;
const uint32 kOpAuipc   = 0x17;
const uint32 kOpJal     = 0x6F;
const uint32 kOpJalr    = 0x67;
const uint32 kOpBranch  = 0x63;
const uint32 kOpLoad    = 0x03;
const uint32 kOpImm     = 0x13;
const uint32 kOpMiscMem = 0x0F;
const uint32 kOpSystem  = 0x73;

uint32 rdField(Reg r)              { return (uint32)r << 7; }
uint32 funct3Field(uint32 f)       { return f << 12; }
uint32 rs1Field(Reg r)             { return (uint32)r << 15; }
uint32 rs2Field(Reg r)             { return (uint32)r << 20; }
uint32 immI(int64 imm12)           { return ((uint32)imm12 & 0xFFFu) << 20; }

// Throw cException with message when the object is finished (every emitting call and the label calls)
void requireOpen(bool finished, const character* message)
{
    if (finished)
        XSTL_THROW(cException, message);
}

// The word, read and written little endian
uint32 readWord(const uint8* p)
{
    return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

void writeWord(uint8* p, uint32 word)
{
    for (uint i = 0; i < 4; i++)
        p[i] = (uint8)(word >> (8 * i));
}

// The hi20 of an auipc pair: (d + 0x800) >> 12, with the shift rounding towards minus infinity
int64 pairHigh(int64 d)
{
    const int64 v = d + 0x800;
    int64 q = v / 0x1000;
    if (v % 0x1000 < 0)
        q--;
    return q;
}

// Each kind's field, in bytes of distance from the first word. Branch and jal targets are even and fit their
// signed field; an auipc pair fits when its signed hi20 does (the lo12 is then always signed 12 bits), and its
// target may be any byte (an address or a data slot)
bool fieldFits(FixupKind kind, int64 d)
{
    switch (kind)
    {
    case FIXUP_BRANCH12:
        if ((d & 1) != 0)
            return false;
        return d >= -4096 && d <= 4094;
    case FIXUP_JAL20:
        if ((d & 1) != 0)
            return false;
        return d >= -((int64)1 << 20) && d <= ((int64)1 << 20) - 2;
    case FIXUP_PCREL_JALR:
        // jalr drops bit 0 of its target, so an odd distance would jump elsewhere than the symbol
        if ((d & 1) != 0)
            return false;
        // fall through
    case FIXUP_PCREL_LD:
    case FIXUP_PCREL_ADDI:
    {
        const int64 hi = pairHigh(d);
        return hi >= -((int64)1 << 19) && hi < ((int64)1 << 19);
    }
    }
    return false;
}

// The bits a fixup fills in word w of its group (0 for the first word). Set in the emitted word: zero
uint32 fieldMask(FixupKind kind, uint w)
{
    switch (kind)
    {
    case FIXUP_BRANCH12: return 0xFE000F80u;        // imm[12] 31, imm[10:5] 30:25, imm[4:1] 11:8, imm[11] 7
    case FIXUP_JAL20:    return 0xFFFFF000u;        // imm[20] 31, imm[10:1] 30:21, imm[11] 20, imm[19:12] 19:12
    default:             return w == 0 ? 0xFFFFF000u : 0xFFF00000u;   // auipc imm20 at 31:12, lo12 at 31:20
    }
}

// The field bits of word w of a fixup for the distance d (which is in range)
uint32 fieldWord(FixupKind kind, int64 d, uint w)
{
    const uint32 u = (uint32)d;
    switch (kind)
    {
    case FIXUP_BRANCH12:
        return (((u >> 12) & 1) << 31) | (((u >> 5) & 0x3F) << 25) | (((u >> 1) & 0xF) << 8) | (((u >> 11) & 1) << 7);
    case FIXUP_JAL20:
        return (((u >> 20) & 1) << 31) | (((u >> 1) & 0x3FF) << 21) | (((u >> 11) & 1) << 20) | (((u >> 12) & 0xFF) << 12);
    default:
    {
        const int64 hi = pairHigh(d);
        if (w == 0)
            return (uint32)(hi & 0xFFFFF) << 12;
        return (uint32)((d - hi * 0x1000) & 0xFFF) << 20;
    }
    }
}

} // anonymous namespace

void RV64Emitter::fail(const character* message)
{
    XSTL_THROW(cException, message);
}

void RV64Emitter::putWord(uint32 word)
{
    emit(word);
}

void RV64Emitter::checkReg(Reg reg) const
{
    if (reg == ZERO)
        return;                                   // x0 is never reserved
    if (reg > T6)
        fail(XSTL_STRING("register: the register number is above 31"));
    if (m_reserved & (1u << (uint)reg))
        fail(XSTL_STRING("register: a reserved register is used"));
}

void RV64Emitter::requireFeature(RiscvFeatures::Feature feature, const character* operation) const
{
    if (!m_features.has(feature))
        fail(operation);
}

Label RV64Emitter::newLabel()
{
    requireOpen(m_finished, XSTL_STRING("newLabel: called after finish()"));
    Label label;
    label.m_id = m_labelOffsets.getSize();
    m_labelOffsets.append(-1);
    return label;
}

void RV64Emitter::bind(Label label)
{
    requireOpen(m_finished, XSTL_STRING("bind: called after finish()"));
    if (label.m_id >= m_labelOffsets.getSize())
        fail(XSTL_STRING("bind: the label was not created by newLabel"));
    if (m_labelOffsets[label.m_id] >= 0)
        fail(XSTL_STRING("bind: the label is bound already"));
    m_labelOffsets[label.m_id] = (int64)getOffset();
}

void RV64Emitter::useLabel(Label label, FixupKind kind)
{
    requireOpen(m_finished, XSTL_STRING("label use: called after finish()"));
    if (label.m_id >= m_labelOffsets.getSize())
        fail(XSTL_STRING("label use: the label was not created by newLabel"));
    LabelUse use;
    use.m_offset = getOffset();
    use.m_label = label.m_id;
    use.m_kind = kind;
    m_labelUses.append(use);
}

void RV64Emitter::addExternal(const cString& name, FixupKind kind)
{
    requireOpen(m_finished, XSTL_STRING("addExternal: called after finish()"));
    External external;
    external.m_name = name;
    external.m_offset = getOffset();
    external.m_kind = kind;
    m_externals.append(external);
}

// Once: a second call throws. Every label is checked before the first patch, so an unbound label leaves the code as
// it was emitted
void RV64Emitter::finish()
{
    requireOpen(m_finished, XSTL_STRING("finish: called twice"));
    m_finished = true;
    for (cList<LabelUse>::iterator it = m_labelUses.begin(); it != m_labelUses.end(); ++it)
        if (m_labelOffsets[(*it).m_label] < 0)
            fail(XSTL_STRING("finish: a branch uses a label that is never bound"));
    for (cList<LabelUse>::iterator it = m_labelUses.begin(); it != m_labelUses.end(); ++it)
    {
        const int64 target = m_labelOffsets[(*it).m_label];
        patch(m_code, (*it).m_offset, (*it).m_kind, target - (int64)(*it).m_offset);
    }
}

const cList<RV64Emitter::External>& RV64Emitter::getExternals() const
{
    return m_externals;
}

void RV64Emitter::patch(cBuffer& code, uint offset, FixupKind kind, int64 targetMinusPlace)
{
    const uint words = (kind == FIXUP_BRANCH12 || kind == FIXUP_JAL20) ? 1 : 2;
    if (offset > code.getSize() || code.getSize() - offset < words * 4)
        fail(XSTL_STRING("patch: the offset is outside the code"));
    if ((offset & 3) != 0)
        fail(XSTL_STRING("patch: the offset is not a word"));
    if (!isInRange(kind, targetMinusPlace))
        XSTL_THROW(RV64RangeError, XSTL_STRING("patch: the target is out of the range of the field"));
    uint8* p = code.getBuffer() + offset;
    for (uint w = 0; w < words; w++)
    {
        const uint32 word = readWord(p + 4 * w);
        if ((word & fieldMask(kind, w)) != 0)
            fail(XSTL_STRING("patch: the field of the word is not zero"));
        writeWord(p + 4 * w, word | fieldWord(kind, targetMinusPlace, w));
    }
}

bool RV64Emitter::isInRange(FixupKind kind, int64 targetMinusPlace)
{
    return fieldFits(kind, targetMinusPlace);
}

void RV64Emitter::branch(BranchOp op, Reg a, Reg b, Label target)
{
    checkReg(a);
    checkReg(b);
    useLabel(target, FIXUP_BRANCH12);
    putWord(kOpBranch | funct3Field((uint32)op) | rs1Field(a) | rs2Field(b));
}

void RV64Emitter::jal(Reg rd, Label target)
{
    checkReg(rd);
    useLabel(target, FIXUP_JAL20);
    putWord(kOpJal | rdField(rd));
}

void RV64Emitter::jalr(Reg rd, Reg rs, int64 imm12)
{
    checkReg(rd);
    checkReg(rs);
    if (!fitsImm12(imm12))
        fail(XSTL_STRING("jalr: the immediate does not fit 12 bits"));
    putWord(kOpJalr | rdField(rd) | rs1Field(rs) | immI(imm12));
}

void RV64Emitter::j(Label target)
{
    jal(ZERO, target);
}

void RV64Emitter::ret()
{
    jalr(ZERO, RA, 0);
}

void RV64Emitter::jumpExternal(const cString& symbol, Reg scratch)
{
    checkReg(scratch);
    addExternal(symbol, FIXUP_PCREL_JALR);
    putWord(kOpAuipc | rdField(scratch));
    putWord(kOpJalr | rs1Field(scratch));
}

void RV64Emitter::jumpExternalNear(const cString& symbol)
{
    addExternal(symbol, FIXUP_JAL20);
    putWord(kOpJal);
}

void RV64Emitter::loadExternal64(Reg rd, const cString& symbol)
{
    checkReg(rd);
    addExternal(symbol, FIXUP_PCREL_LD);
    putWord(kOpAuipc | rdField(rd));
    putWord(kOpLoad | rdField(rd) | funct3Field(3) | rs1Field(rd));
}

void RV64Emitter::addressExternal(Reg rd, const cString& symbol)
{
    checkReg(rd);
    addExternal(symbol, FIXUP_PCREL_ADDI);
    putWord(kOpAuipc | rdField(rd));
    putWord(kOpImm | rdField(rd) | rs1Field(rd));
}

void RV64Emitter::lui(Reg rd, uint32 imm20)
{
    checkReg(rd);
    if (imm20 > 0xFFFFF)
        fail(XSTL_STRING("lui: the immediate is above 20 bits"));
    putWord(kOpLui | rdField(rd) | (imm20 << 12));
}

void RV64Emitter::auipc(Reg rd, uint32 imm20)
{
    checkReg(rd);
    if (imm20 > 0xFFFFF)
        fail(XSTL_STRING("auipc: the immediate is above 20 bits"));
    putWord(kOpAuipc | rdField(rd) | (imm20 << 12));
}

void RV64Emitter::ecall()
{
    putWord(kOpSystem);
}

void RV64Emitter::ebreak()
{
    putWord(kOpSystem | ((uint32)1 << 20));
}

void RV64Emitter::fence(uint pred, uint succ)
{
    if (pred > 15 || succ > 15)
        fail(XSTL_STRING("fence: the pred and succ sets are 4 bits"));
    putWord(kOpMiscMem | ((uint32)pred << 24) | ((uint32)succ << 20));
}

void RV64Emitter::fenceI()
{
    putWord(kOpMiscMem | funct3Field(1));
}

void RV64Emitter::nop()
{
    putWord(kOpImm);
}

void RV64Emitter::csr(CsrOp op, Reg rd, uint csr, uint rsOrImm5)
{
    checkReg(rd);
    if (csr > 0xFFF)
        fail(XSTL_STRING("csr: the CSR number is 12 bits"));
    if (rsOrImm5 > 31)
        fail(XSTL_STRING("csr: the register or immediate is 5 bits"));
    if (op == CsrOp::RW || op == CsrOp::RS || op == CsrOp::RC)
        checkReg((Reg)rsOrImm5);
    putWord(kOpSystem | rdField(rd) | funct3Field((uint32)op) | ((uint32)rsOrImm5 << 15) | ((uint32)csr << 20));
}

} // namespace rv64
