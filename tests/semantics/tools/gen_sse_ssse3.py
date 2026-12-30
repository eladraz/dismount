#!/usr/bin/env python3
"""
Regenerates tests/semantics/corpus/sse_ssse3.asm: the SSSE3 and SSE4.1 operations
of the x86-64 guest that the lifter covers (dismount IR vs. the interpreter, and the
A64 lowering, see TestA64LoweringX86.cpp).

  python3 tests/semantics/tools/gen_sse_ssse3.py [--out FILE]

The lane edge states and the immediates come from gen_sse_int.py. Each operation
has a line without annotations (random states) and, where the operands are
registers, a line with the edge states. The blend-by-xmm0 forms also get xmm0 in
their states. The memory forms only get the random line (the harness keeps the
accesses in its window).
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, '..', 'corpus', 'sse_ssse3.asm'))

from gen_sse_edge import Corpus, state  # noqa: E402
from gen_sse_int import edge_states, xmm, hex128, add_op  # noqa: E402

FULL = (1 << 128) - 1


def unary_states(width):
    """Source-only states of the lane absolute values (xmm2)."""
    return [state(xmm2=xmm(width, r)) for r in (0, 3, 5)] + [state(xmm2=hex128(FULL))]


def blend_states(width):
    """Blend-by-xmm0 states: the sign of each lane of xmm0 selects the source."""
    states = []
    for r in (0, 3, 5):
        states.append(state(xmm0=xmm(width, r), xmm1=xmm(width, 2), xmm2=xmm(width, 4)))
    states.append(state(xmm0=hex128(FULL), xmm1=hex128(0), xmm2=hex128(FULL)))
    return states


def immediate_lines(c, mnemonic, immediates, states_for, operands='xmm1, xmm2'):
    for imm in immediates:
        add_op(c, '%s %s, %d' % (mnemonic, operands, imm), states_for(imm))


def packed_lanes(c):
    c.section('SSSE3: byte shuffle, sign, horizontal add, absolute value, multiply and round')
    add_op(c, 'pshufb xmm1, xmm2', edge_states(8))
    for mnemonic, width in (('phaddw', 16), ('phaddd', 32), ('psignb', 8),
                            ('psignw', 16), ('psignd', 32), ('pmulhrsw', 16)):
        add_op(c, '%s xmm1, xmm2' % mnemonic, edge_states(width))
    for mnemonic, width in (('pabsb', 8), ('pabsw', 16), ('pabsd', 32)):
        c.line('%s xmm1, xmm2' % mnemonic, *unary_states(width))
    for imm in (0, 1, 7, 8, 15, 16, 17, 31, 32, 255):
        add_op(c, 'palignr xmm1, xmm2, %d' % imm, edge_states(8))


def sse41_lanes(c):
    c.section('SSE4.1: the 64 bit compares, the packed multiply and the pack')
    add_op(c, 'pcmpeqq xmm1, xmm2', edge_states(64))
    add_op(c, 'pcmpgtq xmm1, xmm2', edge_states(64))
    add_op(c, 'pmulld xmm1, xmm2', edge_states(32))
    add_op(c, 'pmuldq xmm1, xmm2', edge_states(32))
    add_op(c, 'packusdw xmm1, xmm2', edge_states(32))
    add_op(c, 'ptest xmm1, xmm2', edge_states(32))


def extend_rows(c):
    c.section('SSE4.1: sign and zero extension of the low lanes')
    for prefix in ('pmovzx', 'pmovsx'):
        for pair, width in (('bw', 8), ('bd', 8), ('bq', 8), ('wd', 16), ('wq', 16),
                            ('dq', 32)):
            add_op(c, '%s%s xmm1, xmm2' % (prefix, pair), edge_states(width))
        # the memory forms: the source is 64, 32 or 16 bits (random states)
        for pair, memory in (('bw', 'qword'), ('bd', 'dword'), ('bq', 'word'),
                             ('wd', 'qword'), ('wq', 'dword'), ('dq', 'qword')):
            c.line('%s%s xmm1, %s ptr [rax]' % (prefix, pair, memory))


def blend_rows(c):
    c.section('SSE4.1: blends with a mask in xmm0 and with an immediate')
    for mnemonic, width in (('pblendvb', 8), ('blendvps', 32), ('blendvpd', 64)):
        c.line('%s xmm1, xmm2' % mnemonic, *blend_states(width))
    immediate_lines(c, 'blendps', (0x00, 0x01, 0x05, 0x0A, 0x0F),
                    lambda imm: edge_states(32))
    immediate_lines(c, 'blendpd', (0x00, 0x01, 0x02, 0x03), lambda imm: edge_states(64))
    immediate_lines(c, 'pblendw', (0x00, 0x01, 0x5A, 0xA5, 0xFF), lambda imm: edge_states(16))


def element_rows(c):
    c.section('SSE4.1: insert and extract of one element')
    for imm in (0, 5, 15):
        add_op(c, 'pinsrb xmm1, eax, %d' % imm, [state(xmm1=xmm(8, 2), eax=0x80)])
    c.line('pinsrb xmm1, byte ptr [rax], 5')
    for imm in (0, 1, 2, 3):
        add_op(c, 'pinsrd xmm1, eax, %d' % imm, [state(xmm1=xmm(32, 2), eax=0x80000000)])
    c.line('pinsrd xmm1, dword ptr [rax], 2')
    for imm in (0, 5, 15):
        add_op(c, 'pextrb eax, xmm1, %d' % imm, [state(xmm1=xmm(8, 2))])
    c.line('pextrb byte ptr [rax], xmm1, 5')
    for imm in (0, 1, 2, 3):
        add_op(c, 'pextrd eax, xmm1, %d' % imm, [state(xmm1=xmm(32, 2))])
    c.line('pextrd dword ptr [rax], xmm1, 2')
    add_op(c, 'pextrd rax, xmm1, 1', [state(xmm1=xmm(64, 2))])
    add_op(c, 'extractps eax, xmm1, 3', [state(xmm1=xmm(32, 2))])
    # pinsrq (REX.W) and the non-temporal load: random states only
    c.line('pinsrd xmm1, rax, 1')
    c.line('movntdqa xmm1, oword ptr [rax]')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', default=DEFAULT_OUT)
    args = parser.parse_args()
    c = Corpus()
    packed_lanes(c)
    sse41_lanes(c)
    extend_rows(c)
    blend_rows(c)
    element_rows(c)
    header = ['; SSSE3 and SSE4.1 operations for the semantics tests (dismount IR vs. the',
              '; interpreter), bits 64',
              '; Generated by tests/semantics/tools/gen_sse_ssse3.py. Do not edit.',
              '; Same format as sse_int.asm, plus `@state:` comments: the tokens of a state',
              '; that are applied over a random one (see tests/semantics/TEST_PLAN.md).',
              '; @file-feature: sse4.1',
              'bits 64']
    with open(args.out, 'w') as f:
        f.write('\n'.join(header + c.out) + '\n')
    lines = [l for l in c.out if l and not l.startswith(';')]
    print('wrote %s: %d lines' % (args.out, len(lines)))


if __name__ == '__main__':
    main()
