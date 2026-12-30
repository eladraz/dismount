#!/usr/bin/env python3
"""
Regenerates tests/semantics/corpus/sse_float.asm: the packed float operations of
the x86-64 guest which the A64 lowering takes through the IA-32 rules, for the
lift-back and native corpus tests (TestA64LoweringX86.cpp):

  minps, maxps, minpd, maxpd     the second operand for a NaN, equal values and
                                 both zeros of any sign
  sqrtps, sqrtpd                 the rounding of MXCSR.RC, the NaNs, the zeros
  cvtps2dq, cvttps2dq            the integer indefinite (0x80000000) for a NaN, an
  cvtpd2dq, cvttpd2dq            infinity and a value out of range; the rounding of
                                 the non-truncating forms: the ties, the limits
                                 of the range (2^31 - 128, 2^31, -2^31 - 256) and
                                 the halves at the limits (2147483647.5 rounds out
                                 of range to even, and truncates into it)

  python3 tests/semantics/tools/gen_sse_float.py [--out FILE]

Each operation has a line without annotations (the harness draws random states for
it) and a line with `@state:` comments: the edge lane values, with each of the four
MXCSR rounding modes (the masks set, no FTZ and no DAZ: the flush of denormals is not
propagated to the host, see TestA64LoweringX86.cpp). The tokens are the
`dismount_cli run` protocol (mxcsr, xmm0..7), applied over a random state.
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, '..', 'corpus', 'sse_float.asm'))

from gen_sse_edge import Corpus, state, x4, x2, MODES, MX_DEFAULT  # noqa: E402
from gen_sse_edge import S_ZERO, S_NZERO, S_ONE, S_NONE, S_INF, S_NINF, S_QNAN  # noqa: E402
from gen_sse_edge import S_SNAN, S_DEN1, S_NDEN1, S_NMINNORM, S_MAXNORM  # noqa: E402
from gen_sse_edge import S_HALF, S_ONE5, S_TWO5, S_NONE5, S_NTWO5, S_TWO31, S_NTWO31  # noqa: E402
from gen_sse_edge import S_NTWO31_1, S_BIG  # noqa: E402
from gen_sse_edge import D_ZERO, D_NZERO, D_ONE, D_NONE, D_INF, D_NINF, D_QNAN  # noqa: E402
from gen_sse_edge import D_SNAN, D_DEN1, D_NDEN1, D_HALF, D_ONE5, D_TWO5, D_NONE5  # noqa: E402
from gen_sse_edge import D_NTWO5, D_TWO31, D_NTWO31, D_MAXINT, D_MAXINT_HALF  # noqa: E402
from gen_sse_edge import D_NTWO31_HALF, D_BIG, D_MAXNORM, D_NMINNORM  # noqa: E402

# Single lanes beyond the edge pool of gen_sse_edge: the largest single below 2^31
# (2147483520), 2^31 + 256 and 1.5 * 2^31 (the largest value that rounds into range
# is 2^31 - 128: the ones above are out of range for any rounding)
S_BELOW31 = 0x4effffff
S_ABOVE31 = 0x4f000100
S_TWO31_PLUS = 0x4f000001
S_THREE = 0x40400000
S_TWO = 0x40000000
S_HALF_NEG = 0xbf000000

# The modes of the rounding (the masks set): nearest, down, up and toward zero
ROUNDING_MODES = MODES


def float_pack_s(lanes):
    return x4(*lanes)


def float_pack_d(lanes):
    return x2(*lanes)


def min_max_states(kind):
    """Operand pairs (xmm1 = a, xmm2 = b) of the minimum and maximum: a NaN in either
    operand, equal values, both zeros of each sign, infinities, denormals."""
    if kind == 's':
        pack = float_pack_s
        a = [[S_QNAN, S_ONE, S_ZERO, S_NZERO], [S_SNAN, S_NONE, S_INF, S_DEN1],
             [S_NZERO, S_ZERO, S_NINF, S_NDEN1], [S_ONE, S_QNAN, S_NONE5, S_HALF]]
        b = [[S_ONE, S_SNAN, S_NZERO, S_ZERO], [S_QNAN, S_NONE, S_NINF, S_DEN1],
             [S_ZERO, S_NZERO, S_INF, S_NDEN1], [S_ONE, S_QNAN, S_NONE5, S_HALF]]
    else:
        pack = float_pack_d
        a = [[D_QNAN, D_ONE], [D_SNAN, D_NONE], [D_NZERO, D_ZERO], [D_INF, D_NINF],
             [D_DEN1, D_NDEN1], [D_NONE5, D_ONE5]]
        b = [[D_ONE, D_SNAN], [D_QNAN, D_NONE], [D_ZERO, D_NZERO], [D_NINF, D_INF],
             [D_NDEN1, D_DEN1], [D_NONE5, D_ONE5]]
    return [state(mxcsr=MX_DEFAULT, xmm1=pack(x), xmm2=pack(y)) for x, y in zip(a, b)] + \
           [state(mxcsr=MX_DEFAULT, xmm1=pack(y), xmm2=pack(x)) for x, y in zip(a, b)]


def sqrt_states(kind):
    """The square root of each edge lane, with each rounding mode: the inexact roots
    (2, 3, 0.5) round by the mode, the NaNs, the infinities and the zeros are exact."""
    if kind == 's':
        pack = float_pack_s
        lanes = [[S_NINF, S_NZERO, S_ZERO, S_INF], [S_QNAN, S_SNAN, S_NONE, S_DEN1],
                 [S_TWO, S_THREE, S_HALF, S_MAXNORM], [S_NMINNORM, S_NDEN1, S_BIG, S_ONE5]]
    else:
        pack = float_pack_d
        lanes = [[D_NINF, D_NZERO], [D_QNAN, D_SNAN], [D_ZERO, D_INF], [D_NONE, D_DEN1],
                 [D_TWO31, D_MAXNORM], [D_NMINNORM, D_ONE5]]
    states = []
    for mode in ROUNDING_MODES:
        for row in lanes:
            states.append(state(mxcsr=mode, xmm2=pack(row)))
    return states


def convert_s_states():
    """The four single lanes of cvtps2dq and cvttps2dq: NaNs, infinities, the ties and
    the halves, the range limits, with each rounding mode."""
    lanes = [[S_QNAN, S_INF, S_NINF, S_TWO31],
             [S_NTWO31, S_ABOVE31, S_BELOW31, S_NTWO31_1],
             [S_HALF, S_ONE5, S_TWO5, S_NONE5],
             [S_NTWO5, S_HALF_NEG, S_ZERO, S_NZERO],
             [S_DEN1, S_NDEN1, S_BIG, S_SNAN],
             [S_TWO31_PLUS, S_NONE, S_NONE5, S_NTWO31]]
    states = []
    for mode in ROUNDING_MODES:
        for row in lanes:
            states.append(state(mxcsr=mode, xmm2=float_pack_s(row)))
    return states


def convert_d_states():
    """The two double lanes of cvtpd2dq and cvttpd2dq: the halves at the limits (2^31 - 1
    plus one half rounds out of range to even, and truncates into range), the limits
    themselves, the ties, the NaNs and the infinities, with each rounding mode."""
    lanes = [[D_MAXINT_HALF, D_NTWO31_HALF], [D_MAXINT, D_TWO31],
             [D_NTWO31, D_NONE5], [D_HALF, D_ONE5], [D_TWO5, D_NTWO5],
             [D_QNAN, D_INF], [D_NINF, D_SNAN], [D_BIG, D_NZERO], [D_DEN1, D_NDEN1],
             [D_NONE, D_ZERO]]
    states = []
    for mode in ROUNDING_MODES:
        for row in lanes:
            states.append(state(mxcsr=mode, xmm2=float_pack_d(row)))
    return states


def add_op(c, text, states):
    """One line without annotations (random states) and one line with the edge states."""
    c.line(text)
    c.line(text, *states)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', default=DEFAULT_OUT)
    args = parser.parse_args()
    c = Corpus()
    c.section('minimum and maximum: a NaN, equal values and both zeros give the second operand')
    for mnemonic in ('minps', 'maxps'):
        add_op(c, '%s xmm1, xmm2' % mnemonic, min_max_states('s'))
    for mnemonic in ('minpd', 'maxpd'):
        add_op(c, '%s xmm1, xmm2' % mnemonic, min_max_states('d'))
    c.section('square root: the rounding mode, the NaNs and the zeros')
    add_op(c, 'sqrtps xmm1, xmm2', sqrt_states('s'))
    add_op(c, 'sqrtpd xmm1, xmm2', sqrt_states('d'))
    c.section('conversions to dwords: the integer indefinite, the rounding and the limits')
    for mnemonic in ('cvtps2dq', 'cvttps2dq'):
        add_op(c, '%s xmm1, xmm2' % mnemonic, convert_s_states())
    for mnemonic in ('cvtpd2dq', 'cvttpd2dq'):
        add_op(c, '%s xmm1, xmm2' % mnemonic, convert_d_states())
    header = ['; Packed float operations of the IA-32 rules (minimum, maximum, square root and the',
              '; conversions to dwords) for the semantics tests (dismount IR vs. the interpreter), bits 32',
              '; Generated by tests/semantics/tools/gen_sse_float.py. Do not edit.',
              '; Same format as tests/ia32/corpus, plus `@state:` comments: the tokens of a state',
              '; that are applied over a random one (see tests/semantics/TEST_PLAN.md).',
              '; @file-feature: sse2',
              'bits 32']
    with open(args.out, 'w') as f:
        f.write('\n'.join(header + c.out) + '\n')
    lines = [l for l in c.out if l and not l.startswith(';')]
    print('wrote %s: %d lines' % (args.out, len(lines)))


if __name__ == '__main__':
    main()
