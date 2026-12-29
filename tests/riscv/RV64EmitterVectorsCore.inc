/*
 * RV64EmitterVectorsCore.inc
 *
 * The rows of RV64Emitter vectors for control flow, system, labels and external references (see
 * RV64EmitterVectors.h): lines of RV64V(...) / RV64VD(...), each ending with a comma
 */
RV64VD("branch", "beq a0, a1, 8\nnop\nnop", "beq a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nbeq ra, t6, -4", "nop\nbeq ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BEQ, rv64::RA, rv64::T6, l)),
RV64VD("branch", "beq t6, ra, 12\nnop\nnop", "beq t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BEQ, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "beq zero, a1, 8\nnop\nnop", "beq zero, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BEQ, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "beq a0, zero, 8\nnop\nnop", "beqz a0, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bne a0, a1, 8\nnop\nnop", "bne a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BNE, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nbne ra, t6, -4", "nop\nbne ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BNE, rv64::RA, rv64::T6, l)),
RV64VD("branch", "bne t6, ra, 12\nnop\nnop", "bne t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BNE, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "bne zero, a1, 8\nnop\nnop", "bne zero, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BNE, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bne a0, zero, 8\nnop\nnop", "bnez a0, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BNE, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "blt a0, a1, 8\nnop\nnop", "blt a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLT, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nblt ra, t6, -4", "nop\nblt ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BLT, rv64::RA, rv64::T6, l)),
RV64VD("branch", "blt t6, ra, 12\nnop\nnop", "blt t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLT, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "blt zero, a1, 8\nnop\nnop", "bgtz a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLT, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "blt a0, zero, 8\nnop\nnop", "bltz a0, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLT, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bge a0, a1, 8\nnop\nnop", "bge a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGE, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nbge ra, t6, -4", "nop\nbge ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BGE, rv64::RA, rv64::T6, l)),
RV64VD("branch", "bge t6, ra, 12\nnop\nnop", "bge t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGE, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "bge zero, a1, 8\nnop\nnop", "blez a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGE, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bge a0, zero, 8\nnop\nnop", "bgez a0, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGE, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bltu a0, a1, 8\nnop\nnop", "bltu a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLTU, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nbltu ra, t6, -4", "nop\nbltu ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BLTU, rv64::RA, rv64::T6, l)),
RV64VD("branch", "bltu t6, ra, 12\nnop\nnop", "bltu t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLTU, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "bltu zero, a1, 8\nnop\nnop", "bltu zero, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLTU, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bltu a0, zero, 8\nnop\nnop", "bltu a0, zero, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BLTU, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bgeu a0, a1, 8\nnop\nnop", "bgeu a0, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGEU, rv64::A0, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "nop\nbgeu ra, t6, -4", "nop\nbgeu ra, t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.branch(rv64::BranchOp::BGEU, rv64::RA, rv64::T6, l)),
RV64VD("branch", "bgeu t6, ra, 12\nnop\nnop", "bgeu t6, ra, 0xc\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGEU, rv64::T6, rv64::RA, l); e.nop(); e.nop(); e.bind(l)),
RV64VD("branch", "bgeu zero, a1, 8\nnop\nnop", "bgeu zero, a1, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGEU, rv64::ZERO, rv64::A1, l); e.nop(); e.bind(l); e.nop()),
RV64VD("branch", "bgeu a0, zero, 8\nnop\nnop", "bgeu a0, zero, 0x8\nnop\nnop", auto l = e.newLabel(); e.branch(rv64::BranchOp::BGEU, rv64::A0, rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("jal", "jal ra, 8\nnop\nnop", "jal 0x8\nnop\nnop", auto l = e.newLabel(); e.jal(rv64::RA, l); e.nop(); e.bind(l); e.nop()),
RV64VD("jal", "nop\njal t6, -4", "nop\njal t6, 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.jal(rv64::T6, l)),
RV64VD("jal", "jal zero, 8\nnop\nnop", "j 0x8\nnop\nnop", auto l = e.newLabel(); e.jal(rv64::ZERO, l); e.nop(); e.bind(l); e.nop()),
RV64VD("j", "j 8\nnop\nnop", "j 0x8\nnop\nnop", auto l = e.newLabel(); e.j(l); e.nop(); e.bind(l); e.nop()),
RV64VD("j", "nop\nj -4", "nop\nj 0x0", auto l = e.newLabel(); e.bind(l); e.nop(); e.j(l)),
RV64V("ret", "ret", e.ret()),
RV64VD("jalr", "jalr ra, t6, 0", "jalr t6", e.jalr(rv64::RA, rv64::T6, 0)),
RV64VD("jalr", "jalr zero, ra, -2048", "jr -2048(ra)", e.jalr(rv64::ZERO, rv64::RA, -2048)),
RV64VD("jalr", "jalr t6, zero, 2047", "jalr t6, 2047(zero)", e.jalr(rv64::T6, rv64::ZERO, 2047)),
RV64VD("jalr", "jalr a0, a1, 1", "jalr a0, 1(a1)", e.jalr(rv64::A0, rv64::A1, 1)),
RV64V("jalr", "ret", e.ret()),
RV64VD("jumpExternal", "auipc t6, 0\njalr zero, 0(t6)", "auipc t6, 0\njr t6", e.jumpExternal("sym", rv64::T6)),
RV64VD("jumpExternal", "auipc a0, 0\njalr zero, 0(a0)", "auipc a0, 0\njr a0", e.jumpExternal("sym", rv64::A0)),
RV64VD("jumpExternalNear", "jal zero, 0", "j 0x0", e.jumpExternalNear("sym")),
RV64V("loadExternal64", "auipc a0, 0\nld a0, 0(a0)", e.loadExternal64(rv64::A0, "sym")),
RV64V("loadExternal64", "auipc t6, 0\nld t6, 0(t6)", e.loadExternal64(rv64::T6, "sym")),
RV64VD("addressExternal", "auipc ra, 0\naddi ra, ra, 0", "auipc ra, 0\nmv ra, ra", e.addressExternal(rv64::RA, "sym")),
RV64VD("addressExternal", "auipc t6, 0\naddi t6, t6, 0", "auipc t6, 0\nmv t6, t6", e.addressExternal(rv64::T6, "sym")),
RV64V("lui", "lui a0, 0", e.lui(rv64::A0, 0)),
RV64V("lui", "lui t6, 1048575", e.lui(rv64::T6, 0xFFFFF)),
RV64V("lui", "lui ra, 1", e.lui(rv64::RA, 1)),
RV64V("lui", "lui zero, 524288", e.lui(rv64::ZERO, 0x80000)),
RV64V("auipc", "auipc a0, 0", e.auipc(rv64::A0, 0)),
RV64V("auipc", "auipc t6, 1048575", e.auipc(rv64::T6, 0xFFFFF)),
RV64V("auipc", "auipc ra, 1", e.auipc(rv64::RA, 1)),
RV64VD("auipc", "auipc zero, 524288", "lpad 524288", e.auipc(rv64::ZERO, 0x80000)),
RV64V("ecall", "ecall", e.ecall()),
RV64V("ebreak", "ebreak", e.ebreak()),
RV64V("fence", "fence 0, 0", e.fence(0, 0)),
RV64V("fence", "fence 0, w", e.fence(0, 1)),
RV64V("fence", "fence 0, r", e.fence(0, 2)),
RV64V("fence", "fence 0, o", e.fence(0, 4)),
RV64V("fence", "fence 0, i", e.fence(0, 8)),
RV64V("fence", "fence 0, iorw", e.fence(0, 15)),
RV64VD("fence", "fence w, 0", "pause", e.fence(1, 0)),
RV64V("fence", "fence w, w", e.fence(1, 1)),
RV64V("fence", "fence w, r", e.fence(1, 2)),
RV64V("fence", "fence w, o", e.fence(1, 4)),
RV64V("fence", "fence w, i", e.fence(1, 8)),
RV64V("fence", "fence w, iorw", e.fence(1, 15)),
RV64V("fence", "fence r, 0", e.fence(2, 0)),
RV64V("fence", "fence r, w", e.fence(2, 1)),
RV64V("fence", "fence r, r", e.fence(2, 2)),
RV64V("fence", "fence r, o", e.fence(2, 4)),
RV64V("fence", "fence r, i", e.fence(2, 8)),
RV64V("fence", "fence r, iorw", e.fence(2, 15)),
RV64V("fence", "fence o, 0", e.fence(4, 0)),
RV64V("fence", "fence o, w", e.fence(4, 1)),
RV64V("fence", "fence o, r", e.fence(4, 2)),
RV64V("fence", "fence o, o", e.fence(4, 4)),
RV64V("fence", "fence o, i", e.fence(4, 8)),
RV64V("fence", "fence o, iorw", e.fence(4, 15)),
RV64V("fence", "fence i, 0", e.fence(8, 0)),
RV64V("fence", "fence i, w", e.fence(8, 1)),
RV64V("fence", "fence i, r", e.fence(8, 2)),
RV64V("fence", "fence i, o", e.fence(8, 4)),
RV64V("fence", "fence i, i", e.fence(8, 8)),
RV64V("fence", "fence i, iorw", e.fence(8, 15)),
RV64V("fence", "fence iorw, 0", e.fence(15, 0)),
RV64V("fence", "fence iorw, w", e.fence(15, 1)),
RV64V("fence", "fence iorw, r", e.fence(15, 2)),
RV64V("fence", "fence iorw, o", e.fence(15, 4)),
RV64V("fence", "fence iorw, i", e.fence(15, 8)),
RV64VD("fence", "fence iorw, iorw", "fence", e.fence(15, 15)),
RV64V("fenceI", "fence.i", e.fenceI()),
RV64V("nop", "nop", e.nop()),
RV64VD("csr", "csrrw a0, frm, a1", "fsrm a0, a1", e.csr(rv64::CsrOp::RW, rv64::A0, 0x002, rv64::A1)),
RV64VD("csr", "csrrw a0, fflags, a1", "fsflags a0, a1", e.csr(rv64::CsrOp::RW, rv64::A0, 0x001, rv64::A1)),
RV64VD("csr", "csrrw a0, fcsr, a1", "fscsr a0, a1", e.csr(rv64::CsrOp::RW, rv64::A0, 0x003, rv64::A1)),
RV64V("csr", "csrrs a0, frm, a1", e.csr(rv64::CsrOp::RS, rv64::A0, 0x002, rv64::A1)),
RV64V("csr", "csrrs a0, fflags, a1", e.csr(rv64::CsrOp::RS, rv64::A0, 0x001, rv64::A1)),
RV64V("csr", "csrrs a0, fcsr, a1", e.csr(rv64::CsrOp::RS, rv64::A0, 0x003, rv64::A1)),
RV64V("csr", "csrrc a0, frm, a1", e.csr(rv64::CsrOp::RC, rv64::A0, 0x002, rv64::A1)),
RV64V("csr", "csrrc a0, fflags, a1", e.csr(rv64::CsrOp::RC, rv64::A0, 0x001, rv64::A1)),
RV64V("csr", "csrrc a0, fcsr, a1", e.csr(rv64::CsrOp::RC, rv64::A0, 0x003, rv64::A1)),
RV64VD("csr", "csrrwi zero, fcsr, 0", "csrwi fcsr, 0", e.csr(rv64::CsrOp::RWI, rv64::ZERO, 0x003, 0)),
RV64VD("csr", "csrrwi zero, fcsr, 31", "csrwi fcsr, 31", e.csr(rv64::CsrOp::RWI, rv64::ZERO, 0x003, 31)),
RV64VD("csr", "csrrsi zero, fcsr, 0", "csrsi fcsr, 0", e.csr(rv64::CsrOp::RSI, rv64::ZERO, 0x003, 0)),
RV64VD("csr", "csrrsi zero, fcsr, 31", "csrsi fcsr, 31", e.csr(rv64::CsrOp::RSI, rv64::ZERO, 0x003, 31)),
RV64VD("csr", "csrrci zero, fcsr, 0", "csrci fcsr, 0", e.csr(rv64::CsrOp::RCI, rv64::ZERO, 0x003, 0)),
RV64VD("csr", "csrrci zero, fcsr, 31", "csrci fcsr, 31", e.csr(rv64::CsrOp::RCI, rv64::ZERO, 0x003, 31)),
RV64VD("csr", "csrrs t6, 4095, zero", "csrr t6, 4095", e.csr(rv64::CsrOp::RS, rv64::T6, 0xFFF, 0)),
RV64V("csr", "csrrw ra, 0, t6", e.csr(rv64::CsrOp::RW, rv64::RA, 0, 31)),
// Edge rows of the branch and jal fields, checked by llvm-mc. A row's words are its text lines, so the padding is
// text too: RV64_NOPn is n lines of "nop" (each with its newline in front), added by the macros below. Branch and jal
// targets are word aligned, so beq 4094 and jal 1048574 (not a multiple of 4), and the 1 MiB jal edges (262144
// padding lines), are checked by TestRV64EmitterFixups only
#define RV64_NOP1 "\nnop"
#define RV64_NOP2 RV64_NOP1 RV64_NOP1
#define RV64_NOP4 RV64_NOP2 RV64_NOP2
#define RV64_NOP8 RV64_NOP4 RV64_NOP4
#define RV64_NOP16 RV64_NOP8 RV64_NOP8
#define RV64_NOP32 RV64_NOP16 RV64_NOP16
#define RV64_NOP64 RV64_NOP32 RV64_NOP32
#define RV64_NOP128 RV64_NOP64 RV64_NOP64
#define RV64_NOP256 RV64_NOP128 RV64_NOP128
#define RV64_NOP512 RV64_NOP256 RV64_NOP256
RV64VD("branch", "nop" RV64_NOP512 RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1 "\nbeq a0, a1, -4096", "nop" RV64_NOP512 RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1 "\nbeq a0, a1, 0x0", auto l = e.newLabel(); e.bind(l); for (uint i = 0; i < 1024; i++) e.nop(); e.branch(rv64::BranchOp::BEQ, rv64::A0, rv64::A1, l)),
RV64VD("branch", "bne a0, a1, 2048" RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1, "bne a0, a1, 0x800" RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1, auto l = e.newLabel(); e.branch(rv64::BranchOp::BNE, rv64::A0, rv64::A1, l); for (uint i = 0; i < 511; i++) e.nop(); e.bind(l)),
RV64VD("jal", "jal zero, 2048" RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1, "j 0x800" RV64_NOP256 RV64_NOP128 RV64_NOP64 RV64_NOP32 RV64_NOP16 RV64_NOP8 RV64_NOP4 RV64_NOP2 RV64_NOP1, auto l = e.newLabel(); e.jal(rv64::ZERO, l); for (uint i = 0; i < 511; i++) e.nop(); e.bind(l)),
#undef RV64_NOP1
#undef RV64_NOP2
#undef RV64_NOP4
#undef RV64_NOP8
#undef RV64_NOP16
#undef RV64_NOP32
#undef RV64_NOP64
#undef RV64_NOP128
#undef RV64_NOP256
#undef RV64_NOP512
