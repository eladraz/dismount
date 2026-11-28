#!/usr/bin/env python3
"""
Legalizer differential (no oracle): the IA-32 lifted block against the same
block after the legalizer rule (see tests/semantics/TEST_PLAN.md, "Legalizer
differential").

  python3 -I tests/semantics/run_legalizer_diff.py [--mode subregs|flags|fused|all]
          [--files a,b] [--states N] [--grep RE] [--cli PATH]
          [--allow RE ...] [--out DIR]

Per corpus line: dismount_cli asm --bits 32 gives the bytes, N states are
drawn (seeded from the line text), and dismount_cli run --bits 32 --legalize
MODE runs the lifted block and its legalized copy from every state. The two
records must be equal. The driver writes DIR/inputs/<corpus>.txt (the state
lines it ran), DIR/report.txt, and prints one summary line. Exit status is 1
when a run differs, or when a refusal matches none of the allow patterns.

No nasm, no Unicorn: the reference is the lifted block itself.
"""
import argparse
import collections
import os
import random
import re
import subprocess
import sys
import zlib

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(TESTS_DIR, '..', '..'))
IA32_DIR = os.path.join(TESTS_DIR, '..', 'ia32')
sys.path.insert(0, TESTS_DIR)
sys.path.insert(0, os.path.normpath(IA32_DIR))

import run_compat as rc                                    # noqa: E402  (corpus parser)

DEFAULT_CLI = os.path.join(REPO, 'out', 'bin', 'dismount_cli')
DEFAULT_OUT = os.path.join(REPO, 'out', 'legalizer_diff')

DEFAULT_FILES = [
    os.path.join(TESTS_DIR, 'corpus', 'baseline.asm'),
    os.path.join(TESTS_DIR, 'corpus', 'flags.asm'),
    os.path.join(IA32_DIR, 'corpus', 'i386.asm'),
    os.path.join(IA32_DIR, 'corpus', 'pentium.asm'),
    os.path.join(IA32_DIR, 'corpus', 'p6.asm'),
    os.path.join(IA32_DIR, 'corpus', '00_addressing32.asm'),
    os.path.join(IA32_DIR, 'corpus', '02_prefixes.asm'),
    os.path.join(IA32_DIR, 'corpus', '03_immediates.asm'),
    os.path.join(IA32_DIR, 'corpus', '04_branches.asm'),
    os.path.join(TESTS_DIR, 'corpus', 'x87_edge.asm'),
    os.path.join(IA32_DIR, 'corpus', 'x87.asm'),
]

MODES = ('subregs', 'flags', 'fused', 'all')

# The refusals each mode accepts (the rules which come later in the plan)
# (the x87 fields of IA-32 are expanded: no refusal is allowed for them;
# an MMX write (a 64 bit field of an 80 bit parent) stays refused)
X87_ALLOW = r'sub-register (write which keeps its parent )?mm[0-7]'
LOWERING_ALLOW = (r'undefined guest instruction',)
DEFAULT_ALLOW = {
    'subregs': [],
    'flags': [],
    'fused': [],
    'all': list(LOWERING_ALLOW),
}

# The shift and rotate lines: ecx takes a count from this list in half the states
COUNT_RE = re.compile(r'\b(sh[lr]|sa[lr]|ro[lr]|rc[lr]|shld|shrd)\b')
COUNT_VALUES = [0, 1, 2, 7, 8, 9, 15, 16, 17, 31, 32, 33, 0xff]
# The string and loop lines: ecx is bounded
LOOP_RE = re.compile(r'\brep|\bloop|\b(movs|stos|lods|cmps|scas|ins|outs)')
EDGES = [0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x7fffffff,
         0x80000000, 0xffffffff, 0xaabbccdd]
FLAG_BITS = [0x1, 0x4, 0x10, 0x40, 0x80, 0x800]     # CF PF AF ZF SF OF


def state_lines(text, count, rng_seed_base):
    """The state lines of one corpus instruction (the bytes are added by the caller)."""
    lines = []
    for k in range(count):
        rng = random.Random(rng_seed_base * 1000 + k)
        gpr = {}
        for name in ('eax', 'ecx', 'edx', 'ebx', 'ebp'):
            if rng.random() < 0.5:
                gpr[name] = rng.choice(EDGES)
            else:
                gpr[name] = rng.getrandbits(32)
        if COUNT_RE.search(text) and rng.random() < 0.5:
            gpr['ecx'] = (gpr['ecx'] & ~0xff) | rng.choice(COUNT_VALUES)
        if LOOP_RE.search(text):
            gpr['ecx'] = gpr['ecx'] & 0xf
        esi = 0x200000 + rng.getrandbits(12)
        edi = 0x200000 + rng.getrandbits(12)
        eflags = 0x202
        for bit in FLAG_BITS:
            if rng.random() < 0.5:
                eflags |= bit
        lines.append(
            'eax=%x ecx=%x edx=%x ebx=%x esp=100000 ebp=%x esi=%x edi=%x '
            'eip=401000 eflags=%x' % (gpr['eax'], gpr['ecx'], gpr['edx'],
                                      gpr['ebx'], gpr['ebp'], esi, edi, eflags))
    return lines


def run_cli(cli, args, stdin_text):
    proc = subprocess.run([cli] + args, input=stdin_text.encode(),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode not in (0, 1):
        sys.stderr.write(proc.stderr.decode(errors='replace'))
        raise SystemExit('dismount_cli %s failed with %d' % (' '.join(args),
                                                             proc.returncode))
    return proc.stdout.decode(errors='replace').splitlines()


def assemble(cli, texts):
    """The bytes of every text: a hex string, or None for an ERR line."""
    out = run_cli(cli, ['asm', '--bits', '32'], '\n'.join(texts) + '\n')
    if len(out) != len(texts):
        raise SystemExit('dismount_cli asm answered %d lines for %d'
                         % (len(out), len(texts)))
    result = []
    for line in out:
        result.append(line[3:] if line.startswith('OK ') else None)
    return result


def main():
    parser = argparse.ArgumentParser(description='Legalizer differential (no oracle)')
    parser.add_argument('--mode', default='subregs', choices=MODES)
    parser.add_argument('--files', default=None,
                        help='comma separated corpus files (paths or names)')
    parser.add_argument('--states', type=int, default=8)
    parser.add_argument('--grep', default=None, help='only lines matching RE')
    parser.add_argument('--cli', default=DEFAULT_CLI)
    parser.add_argument('--allow', nargs='*', default=[],
                        help='more refusal patterns (regex) which are accepted')
    parser.add_argument('--out', default=DEFAULT_OUT)
    args = parser.parse_args()

    if args.files:
        files = []
        for name in args.files.split(','):
            if os.path.exists(name):
                files.append(name)
            else:
                files.append(os.path.join(TESTS_DIR, 'corpus', name)
                             if os.path.exists(os.path.join(TESTS_DIR, 'corpus', name))
                             else os.path.join(IA32_DIR, 'corpus', name))
    else:
        files = DEFAULT_FILES
    grep = re.compile(args.grep) if args.grep else None
    allow = [re.compile(p) for p in DEFAULT_ALLOW[args.mode] + list(args.allow)]

    inputs_dir = os.path.join(args.out, 'inputs')
    os.makedirs(inputs_dir, exist_ok=True)
    report = []
    refused = collections.OrderedDict()
    counts = collections.Counter()
    unallowed = set()
    total_lines = 0
    total_runs = 0

    for path in files:
        info = rc.parse_corpus(path)
        if info['bits'] != 32:
            continue
        name = os.path.splitext(info['name'])[0]
        recs = [r for r in info['lines'] if grep is None or grep.search(r['text'])]
        bytes_of = assemble(args.cli, [r['text'] for r in recs]) if recs else []
        total_lines += len(recs)
        run_inputs = []     # (corpus text, state line)
        input_lines = []
        for rec, hexbytes in zip(recs, bytes_of):
            if hexbytes is None:
                counts['asm_err'] += 1
                continue
            seed = zlib.crc32(rec['text'].encode())
            for state in state_lines(rec['text'], args.states, seed):
                line = '%s ; %s' % (hexbytes, state)
                run_inputs.append((rec['text'], line))
                input_lines.append(line)
        with open(os.path.join(inputs_dir, name + '.txt'), 'w') as f:
            f.write('\n'.join(input_lines) + '\n')
        if not input_lines:
            continue    # no line of the file is selected, or none assembles

        outputs = run_cli(args.cli, ['run', '--bits', '32', '--legalize',
                                     args.mode], '\n'.join(input_lines) + '\n')
        if len(outputs) != len(input_lines):
            raise SystemExit('%s: %d results for %d inputs' % (name, len(outputs),
                                                               len(input_lines)))
        total_runs += len(input_lines)
        for (text, line), result in zip(run_inputs, outputs):
            if result.startswith('OK '):
                counts['ok'] += 1
            elif result.startswith('DIFF '):
                counts['diff'] += 1
                report.append('DIFF %s\n    %s\n    %s' % (text, line, result))
            elif result.startswith('REFUSED '):
                counts['refused'] += 1
                reason = result[len('REFUSED '):]
                entry = refused.setdefault(reason, [0, []])
                entry[0] += 1
                if len(entry[1]) < 3:
                    entry[1].append('%s  [%s]' % (text, line))
                if not any(p.search(reason) for p in allow):
                    unallowed.add(reason)
            else:
                counts['err'] += 1
                report.append('ERR %s\n    %s\n    %s' % (text, line, result))

    with open(os.path.join(args.out, 'report.txt'), 'w') as f:
        f.write('legalizer_diff mode=%s\n\n' % args.mode)
        f.write('\n'.join(report) + '\n\n' if report else 'no DIFF or ERR lines\n\n')
        f.write('REFUSED reasons (count, then up to 3 examples)\n')
        for reason, (n, examples) in sorted(refused.items()):
            mark = '' if reason not in unallowed else '  (NOT ALLOWED)'
            f.write('%6d  %s%s\n' % (n, reason, mark))
            for example in examples:
                f.write('          %s\n' % example)

    print('legalizer_diff mode=%s lines=%d asm_err=%d states=%d ok=%d diff=%d '
          'refused=%d err=%d' % (args.mode, total_lines, counts['asm_err'],
                                 total_runs, counts['ok'], counts['diff'],
                                 counts['refused'], counts['err']))
    for reason in sorted(unallowed):
        print('not allowed: %s' % reason)
    if counts['diff'] > 0 or unallowed:
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
