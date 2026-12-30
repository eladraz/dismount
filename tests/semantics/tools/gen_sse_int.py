#!/usr/bin/env python3
"""
Regenerates tests/semantics/corpus/sse_int.asm: the SSE2 / SSSE3 / SSE4.1 integer
and packed operations of the x86-64 guest, for the lift-back and native corpus tests
(TestA64LoweringX86.cpp). The float compares and conversions are included where they
are packed.

  python3 tests/semantics/tools/gen_sse_int.py [--out FILE]

Each operation has a line without annotations (the harness draws random states for
it) and lines with `@state:` comments: the lane edge values (zero, one, the signed
and unsigned extremes, the lane boundaries), the shift counts past the lane width,
and the immediates of the shuffles, blends and byte shifts. The tokens are the
`dismount_cli run` protocol (xmm0..7), applied over a random state.
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, '..', 'corpus', 'sse_int.asm'))

from gen_sse_edge import Corpus, state, S_ZERO, S_ONE, S_NONE, S_INF, S_NINF, S_QNAN, S_SNAN  # noqa: E402
from gen_sse_edge import S_MAXNORM, S_NZERO, D_ZERO, D_ONE, D_NONE, D_INF, D_NINF, D_QNAN  # noqa: E402
from gen_sse_edge import D_SNAN, D_NZERO, S_TWO31, S_NTWO31, D_TWO31  # noqa: E402

# The lane values of each width (the edge pool). Each pattern rotates through them
EDGE = {
    8: [0x00, 0x01, 0x7f, 0x80, 0xff, 0xfe, 0x40, 0x81],
    16: [0x0000, 0x0001, 0x7fff, 0x8000, 0xffff, 0x8001, 0x00ff, 0x0100],
    32: [0x00000000, 0x00000001, 0x7fffffff, 0x80000000, 0xffffffff, 0x80000001,
         0x0000ffff, 0x00010000],
    64: [0x0000000000000000, 0x0000000000000001, 0x7fffffffffffffff,
         0x8000000000000000, 0xffffffffffffffff, 0x8000000000000001,
         0x00000000ffffffff, 0x0000000100000000],
}

# Three edge patterns per width (rotations of the pool) and the shift counts
PATTERN_ROTATIONS = (0, 3, 5)
COUNTS = (0, 1, 7, 8, 15, 16, 17, 31, 32, 63, 64, 65, 127, 128, 255)
IMMEDIATES8 = (0x00, 0x01, 0x1b, 0x4e, 0x93, 0xe4, 0xff)


def lanes_value(width, lanes):
    """An xmm value (int) from lanes of 'width' bits, lane 0 first."""
    value = 0
    for i, lane in enumerate(lanes):
        value |= (lane & ((1 << width) - 1)) << (i * width)
    return value


def hex128(value):
    return '%032x' % value


def pattern(width, rotation):
    pool = EDGE[width]
    count = 128 // width
    return [pool[(i + rotation) % len(pool)] for i in range(count)]


def xmm(width, rotation):
    return hex128(lanes_value(width, pattern(width, rotation)))


def edge_states(width):
    """Pairs of (xmm1, xmm2) edge states for a lane width (the operands swapped too)."""
    states = []
    for a, b in ((0, 3), (3, 5), (5, 0)):
        states.append(state(xmm1=xmm(width, a), xmm2=xmm(width, b)))
    states.append(state(xmm1=hex128(0), xmm2=hex128((1 << 128) - 1)))
    states.append(state(xmm1=hex128((1 << 128) - 1), xmm2=hex128(lanes_value(width, [
        EDGE[width][3]] * (128 // width)))))
    return states


def count_states(width):
    """States of a shift by an xmm count: the count is the low qword of xmm2."""
    states = []
    for count in COUNTS:
        states.append(state(xmm1=xmm(width, 2), xmm2=hex128(count)))
    states.append(state(xmm1=xmm(width, 4), xmm2=hex128(((1 << 64) - 1) << 64 | 0x8)))
    return states


def float_states(kind):
    """Edge states of packed float compares and conversions: 4 single lanes ('ps'),
    or 2 double lanes ('pd')."""
    if kind == 'ps':
        width = 32
        a = [S_QNAN, S_ONE, S_SNAN, S_NZERO]
        b = [S_ONE, S_QNAN, S_ONE, S_SNAN]
        c = [S_INF, S_NINF, S_ZERO, S_NONE]
        d = [S_NTWO31, S_TWO31, S_MAXNORM, S_ONE]
    else:
        width = 64
        a = [D_QNAN, D_ONE]
        b = [D_ONE, D_QNAN]
        c = [D_INF, D_NINF]
        d = [D_NONE, D_SNAN]
    pack = lambda lanes: hex128(lanes_value(width, lanes))  # noqa: E731
    return [state(xmm1=pack(a), xmm2=pack(b)), state(xmm1=pack(b), xmm2=pack(a)),
            state(xmm1=pack(c), xmm2=pack(d)), state(xmm1=pack(d), xmm2=pack(c))]


def add_op(c, text, states):
    """One line without annotations (random states) and one line with the edge states."""
    c.line(text)
    c.line(text, *states)


def binary_lanes(c):
    """Lane-wise binary operations, two operands in xmm1 and xmm2."""
    section = [
        ('paddb', 8), ('paddw', 16), ('paddd', 32), ('paddq', 64),
        ('psubb', 8), ('psubw', 16), ('psubd', 32), ('psubq', 64),
        ('pcmpeqb', 8), ('pcmpeqw', 16), ('pcmpeqd', 32),
        ('pcmpgtb', 8), ('pcmpgtw', 16), ('pcmpgtd', 32),
        ('pminub', 8), ('pmaxub', 8), ('pminsw', 16), ('pmaxsw', 16),
        ('pminuw', 16), ('pmaxuw', 16),
        ('pminsd', 32), ('pmaxsd', 32), ('pminud', 32), ('pmaxud', 32),
        ('paddsb', 8), ('paddsw', 16), ('paddusb', 8), ('paddusw', 16),
        ('psubsb', 8), ('psubsw', 16), ('psubusb', 8), ('psubusw', 16),
        ('pavgb', 8), ('pavgw', 16),
        ('pmullw', 16), ('pmulhw', 16), ('pmulhuw', 16),
        ('pmuludq', 64), ('pmaddwd', 16),
        ('psadbw', 8), ('pand', 64), ('pandn', 64), ('por', 64), ('pxor', 64),
                ('punpcklbw', 8), ('punpcklwd', 16), ('punpckldq', 32), ('punpcklqdq', 64),
        ('punpckhbw', 8), ('punpckhwd', 16), ('punpckhdq', 32), ('punpckhqdq', 64),
        ('packsswb', 16), ('packuswb', 16), ('packssdw', 32),
    ]
    c.section('lane-wise binary operations, the pack, unpack and table shuffles')
    for mnemonic, width in section:
        states = edge_states(width)
        add_op(c, '%s xmm1, xmm2' % mnemonic, states)


def unary_lanes(c):
    c.section('lane-wise unary operations and the sign masks')
    c.section('sign masks to a general register')
    states = [state(xmm2=xmm(8, r)) for r in (0, 3, 5)]
    add_op(c, 'pmovmskb eax, xmm2', states)
    for mnemonic in ('movmskps', 'movmskpd'):
        width = 32 if mnemonic == 'movmskps' else 64
        states = [state(xmm2=xmm(width, r)) for r in (0, 3, 5)]
        add_op(c, '%s eax, xmm2' % mnemonic, states)
    c.section('the lane moves through a general register')
    for mnemonic, width, imm in (('pextrw', 16, 0), ('pextrw', 16, 7)):
        states = [state(xmm2=xmm(width, r)) for r in (0, 3, 5)]
        add_op(c, '%s eax, xmm2, %d' % (mnemonic, imm), states)
    for mnemonic, width, imm in (('pinsrw', 16, 0), ('pinsrw', 16, 6)):
        states = [state(xmm1=xmm(width, r), rax=0x8000000000000001 + r) for r in (0, 3, 5)]
        add_op(c, '%s xmm1, eax, %d' % (mnemonic, imm), states)


def immediate_ops(c):
    c.section('shuffles, blends and byte shifts with an immediate')
    for imm in IMMEDIATES8:
        for mnemonic in ('pshufd', 'pshuflw', 'pshufhw'):
            width = 32 if mnemonic == 'pshufd' else 16
            states = [state(xmm2=xmm(width, r)) for r in (0, 3, 5)]
            add_op(c, '%s xmm1, xmm2, 0x%02x' % (mnemonic, imm), states)
    for count in (0, 1, 2, 7, 8, 15, 16, 17, 31, 255):
        states = [state(xmm1=xmm(8, r)) for r in (0, 3, 5)]
        add_op(c, 'pslldq xmm1, %d' % count, states)
        add_op(c, 'psrldq xmm1, %d' % count, states)


def shifts(c):
    c.section('packed shifts by an immediate and by an xmm count')
    for mnemonic, width in (('psllw', 16), ('psrlw', 16), ('psraw', 16), ('pslld', 32),
                            ('psrld', 32), ('psrad', 32), ('psllq', 64), ('psrlq', 64)):
        for count in COUNTS:
            states = [state(xmm1=xmm(width, r)) for r in (0, 3, 5)]
            add_op(c, '%s xmm1, %d' % (mnemonic, count), states)
        add_op(c, '%s xmm1, xmm2' % mnemonic, count_states(width))


def conversions(c):
    c.section('packed conversions and compares of floats')
    for mnemonic, kind in (('cvtdq2pd', None), ('cvtdq2ps', None), ('cvtps2dq', 'ps'),
                           ('cvttps2dq', 'ps'), ('cvtpd2dq', 'pd'), ('cvttpd2dq', 'pd'),
                           ('cvtps2pd', 'ps')):
        if kind is None:
            states = [state(xmm2=xmm(32, r)) for r in (0, 3, 5)]
        else:
            states = float_states(kind)
        add_op(c, '%s xmm1, xmm2' % mnemonic, states)
    for predicate in range(8):
        for kind in ('ps', 'pd'):
            add_op(c, 'cmp%s xmm1, xmm2, %d' % (kind, predicate), float_states(kind))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', default=DEFAULT_OUT)
    args = parser.parse_args()
    c = Corpus()
    binary_lanes(c)
    unary_lanes(c)
    immediate_ops(c)
    shifts(c)
    conversions(c)
    header = ['; SSE2 / SSSE3 / SSE4.1 integer and packed operations for the semantics tests',
              '; (dismount IR vs. the interpreter), bits 64',
              '; Generated by tests/semantics/tools/gen_sse_int.py. Do not edit.',
              '; Same format as tests/ia32/corpus, plus `@state:` comments: the tokens of a state',
              '; that are applied over a random one (see tests/semantics/TEST_PLAN.md).',
              '; @file-feature: sse2',
              'bits 64']
    with open(args.out, 'w') as f:
        f.write('\n'.join(header + c.out) + '\n')
    lines = [l for l in c.out if l and not l.startswith(';')]
    print('wrote %s: %d lines' % (args.out, len(lines)))


if __name__ == '__main__':
    main()
