/*
 * A64EmitterVectorsAtomic.inc
 *
 * The rows of A64Emitter vectors for one group of the emitter (see
 * A64EmitterVectors.h): lines of A64V(...) / A64VD(...), each ending with a comma
 *
 * Atomic memory operations (A64EmitterAtomic.cpp): LD<op> and SWP (lseRmw), CAS and CASP. The generated rows come from the
 * macros below, which take the operation, size, width and order names, so the text and the call always agree. The
 * mnemonic is the stem, then the acquire suffix 'a' (ACQUIRE), the release suffix 'l' (RELEASE), 'al' (ACQ_REL), then the
 * size suffix 'b' or 'h' (SZ8, SZ16). The registers are W for SZ8..SZ32 and X for SZ64 (CASP: W or X by the width).
 */
#define A64_ATOMIC_STR(x) #x
#define A64_ATOMIC_XSTR(x) A64_ATOMIC_STR(x)

// lseRmw: one row. STEM is the mnemonic stem (ldadd, swp, ...), R the register prefix (w or x)
#define A64_LSE_ROW(OPE, STEM, SZE, R, ORDE, OSUF, SSUF) \
    A64V("lseRmw", A64_ATOMIC_XSTR(STEM##OSUF##SSUF) " " A64_ATOMIC_XSTR(R##0) ", " A64_ATOMIC_XSTR(R##1) ", [x2]", \
         e.lseRmw(a64::LseOp::OPE, a64::MemSize::SZE, a64::Order::ORDE, a64::X0, a64::X1, a64::X2))
// lseRmw: the four orders of one size
#define A64_LSE_ORDERS(OPE, STEM, SZE, R, SSUF) \
    A64_LSE_ROW(OPE, STEM, SZE, R, RELAXED, , SSUF), \
    A64_LSE_ROW(OPE, STEM, SZE, R, ACQUIRE, a, SSUF), \
    A64_LSE_ROW(OPE, STEM, SZE, R, RELEASE, l, SSUF), \
    A64_LSE_ROW(OPE, STEM, SZE, R, ACQ_REL, al, SSUF)
// lseRmw: the four sizes of one operation
#define A64_LSE_SIZES(OPE, STEM) \
    A64_LSE_ORDERS(OPE, STEM, SZ8, w, b), \
    A64_LSE_ORDERS(OPE, STEM, SZ16, w, h), \
    A64_LSE_ORDERS(OPE, STEM, SZ32, w, ), \
    A64_LSE_ORDERS(OPE, STEM, SZ64, x, )

// cas: one row, the four orders of one size, and the four sizes
#define A64_CAS_ROW(SZE, R, ORDE, OSUF, SSUF) \
    A64V("cas", A64_ATOMIC_XSTR(cas##OSUF##SSUF) " " A64_ATOMIC_XSTR(R##0) ", " A64_ATOMIC_XSTR(R##1) ", [x2]", \
         e.cas(a64::MemSize::SZE, a64::Order::ORDE, a64::X0, a64::X1, a64::X2))
#define A64_CAS_ORDERS(SZE, R, SSUF) \
    A64_CAS_ROW(SZE, R, RELAXED, , SSUF), \
    A64_CAS_ROW(SZE, R, ACQUIRE, a, SSUF), \
    A64_CAS_ROW(SZE, R, RELEASE, l, SSUF), \
    A64_CAS_ROW(SZE, R, ACQ_REL, al, SSUF)
#define A64_CAS_SIZES \
    A64_CAS_ORDERS(SZ8, w, b), \
    A64_CAS_ORDERS(SZ16, w, h), \
    A64_CAS_ORDERS(SZ32, w, ), \
    A64_CAS_ORDERS(SZ64, x, )

// casp: one row, the four orders of one width, and the two widths. The pairs are (R0, R1) and (R2, R3), base x4
#define A64_CASP_ROW(WID, R, ORDE, OSUF) \
    A64V("casp", A64_ATOMIC_XSTR(casp##OSUF) " " A64_ATOMIC_XSTR(R##0) ", " A64_ATOMIC_XSTR(R##1) ", " \
         A64_ATOMIC_XSTR(R##2) ", " A64_ATOMIC_XSTR(R##3) ", [x4]", \
         e.casp(a64::Width::WID, a64::Order::ORDE, a64::X0, a64::X2, a64::X4))
#define A64_CASP_ORDERS(WID, R) \
    A64_CASP_ROW(WID, R, RELAXED, ), \
    A64_CASP_ROW(WID, R, ACQUIRE, a), \
    A64_CASP_ROW(WID, R, RELEASE, l), \
    A64_CASP_ROW(WID, R, ACQ_REL, al)
#define A64_CASP_WIDTHS \
    A64_CASP_ORDERS(W, w), \
    A64_CASP_ORDERS(X, x)

// The generated rows: 9 operations x 4 sizes x 4 orders (144), 4 sizes x 4 orders of cas (16), 2 widths x 4 orders of casp (8)
A64_LSE_SIZES(ADD, ldadd),
A64_LSE_SIZES(CLR, ldclr),
A64_LSE_SIZES(EOR, ldeor),
A64_LSE_SIZES(SET, ldset),
A64_LSE_SIZES(SMAX, ldsmax),
A64_LSE_SIZES(SMIN, ldsmin),
A64_LSE_SIZES(UMAX, ldumax),
A64_LSE_SIZES(UMIN, ldumin),
A64_LSE_SIZES(SWP, swp),
A64_CAS_SIZES,
A64_CASP_WIDTHS,

// Register edges: x30 and xzr as the operands (xzr is the zero register of Rs and Rt), sp as the base. The LD<op> rows with
// xzr as Rt use ACQUIRE or ACQ_REL: a relaxed or release xzr destination is printed by the decoder as the store alias
// (stadd and friends), which is not the text of the row
A64V("lseRmw", "ldaddal x30, x1, [sp]", e.lseRmw(a64::LseOp::ADD, a64::MemSize::SZ64, a64::Order::ACQ_REL, a64::X30, a64::X1, a64::SP)),
A64V("lseRmw", "ldclra xzr, x30, [sp]", e.lseRmw(a64::LseOp::CLR, a64::MemSize::SZ64, a64::Order::ACQUIRE, a64::ZR, a64::X30, a64::SP)),
A64V("lseRmw", "swpa x0, xzr, [x1]", e.lseRmw(a64::LseOp::SWP, a64::MemSize::SZ64, a64::Order::ACQUIRE, a64::X0, a64::ZR, a64::X1)),
A64V("lseRmw", "swpalh w30, wzr, [sp]", e.lseRmw(a64::LseOp::SWP, a64::MemSize::SZ16, a64::Order::ACQ_REL, a64::X30, a64::ZR, a64::SP)),
A64V("lseRmw", "ldumaxa wzr, wzr, [sp]", e.lseRmw(a64::LseOp::UMAX, a64::MemSize::SZ32, a64::Order::ACQUIRE, a64::ZR, a64::ZR, a64::SP)),
A64V("cas", "cas xzr, x30, [sp]", e.cas(a64::MemSize::SZ64, a64::Order::RELAXED, a64::ZR, a64::X30, a64::SP)),
A64V("cas", "casal xzr, xzr, [sp]", e.cas(a64::MemSize::SZ64, a64::Order::ACQ_REL, a64::ZR, a64::ZR, a64::SP)),
A64V("casp", "caspa x30, xzr, x2, x3, [sp]", e.casp(a64::Width::X, a64::Order::ACQUIRE, a64::X30, a64::X2, a64::SP)),
A64V("casp", "casp w30, wzr, w2, w3, [sp]", e.casp(a64::Width::W, a64::Order::RELAXED, a64::X30, a64::X2, a64::SP)),

#undef A64_CASP_WIDTHS
#undef A64_CASP_ORDERS
#undef A64_CASP_ROW
#undef A64_CAS_SIZES
#undef A64_CAS_ORDERS
#undef A64_CAS_ROW
#undef A64_LSE_SIZES
#undef A64_LSE_ORDERS
#undef A64_LSE_ROW
#undef A64_ATOMIC_XSTR
#undef A64_ATOMIC_STR
