#!/usr/bin/env python3
"""Compare the A64Emitter words with llvm-mc (tests/arm/A64EmitterVectors*.inc).

  python3 -I tests/arm/tools/a64_golden.py [--cli PATH] [--llvm-mc PATH]
          [--min-vectors N] [--strict]

dismount_cli a64emit prints, for every instruction line of the vector tables,
"<llvm text>\\t<word, 8 hex digits>" (the word the A64Emitter emitted). The
texts are assembled by one llvm-mc invocation:

  llvm-mc -triple=aarch64 -mattr=+lse,+rcpc,+fullfp16 -show-encoding

One instruction per line after a ".text" line, so line k+2 of the input is
instruction k; the "// encoding: [..]" comments come back in input order, and
llvm-mc's "<stdin>:LINE:COL: error:" messages name the rejected lines. Nothing
from llvm is stored: the input goes through stdin, the output is parsed here.

  --cli PATH      dismount_cli (default: out/bin/dismount_cli of the repository)
  --llvm-mc PATH  llvm-mc (default: llvm-mc on PATH, else the highest
                  /usr/bin/llvm-mc-N)
  --min-vectors N with --strict, fail when fewer than N instruction lines
                  were compared (no minimum by default)
  --strict        exit 1 when llvm-mc is missing, on any mismatch, any llvm
                  rejection or any emitter ERROR (and below --min-vectors)

Without --strict a missing llvm-mc prints "a64_golden: SKIP: llvm-mc not found"
and the exit status is 0; mismatches are reported and the exit status is 0.
Exit status 2 means the harness could not run (no dismount_cli, bad output).
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
DEFAULT_CLI = os.path.join(REPO, 'out', 'bin', 'dismount_cli')
MATTR = '+lse,+rcpc,+fullfp16'
TIMEOUT = 600

ENCODING = re.compile(r'// encoding: \[([^\]]*)\]')
LLVM_ERROR = re.compile(r'^[^:\s]+:(\d+):\d+: error: (.*)$')
WORD = re.compile(r'^[0-9a-f]{8}$')
LLVM_VERSION_DIR = re.compile(r'^llvm-mc-(\d+(?:\.\d+)*)$')


def find_llvm_mc(explicit):
    """Return the llvm-mc to run, or None when there is none."""
    if explicit is not None:
        ok = os.path.isfile(explicit) and os.access(explicit, os.X_OK)
        return explicit if ok else None
    found = shutil.which('llvm-mc')
    if found:
        return found
    best = None
    for path in glob.glob('/usr/bin/llvm-mc-*'):
        m = LLVM_VERSION_DIR.match(os.path.basename(path))
        if not m or not os.access(path, os.X_OK):
            continue
        key = tuple(int(x) for x in m.group(1).split('.'))
        if best is None or key > best[0]:
            best = (key, path)
    return best[1] if best else None


def read_emitter_words(cli):
    """Run dismount_cli a64emit. Returns (lines, errors): lines is a list of
    (text, word) and errors the ERROR lines of the emitter."""
    try:
        proc = subprocess.run([cli, 'a64emit'], capture_output=True, text=True, timeout=TIMEOUT)
    except OSError as e:
        sys.exit('a64_golden: cannot run %s: %s' % (cli, e))
    lines, errors = [], []
    for raw in proc.stdout.splitlines():
        if raw.startswith('ERROR\t'):
            errors.append(raw)
            continue
        text, sep, word = raw.rpartition('\t')
        if not sep or not WORD.match(word):
            sys.exit('a64_golden: bad line from dismount_cli a64emit: %r' % raw)
        lines.append((text, int(word, 16)))
    if (proc.returncode == 1) != (len(errors) > 0) or proc.returncode not in (0, 1):
        sys.exit('a64_golden: dismount_cli a64emit exit %d with %d ERROR lines'
                 % (proc.returncode, len(errors)))
    return lines, errors


def assemble(llvm, texts):
    """Assemble the texts with llvm-mc, one per line. Returns (words, rejected):
    words[i] is the word of texts[i] or None when llvm-mc rejected it;
    rejected maps the index to llvm-mc's message."""
    source = '.text\n' + ''.join(t + '\n' for t in texts)
    try:
        proc = subprocess.run([llvm, '-triple=aarch64', '-mattr=' + MATTR, '-show-encoding'],
                              input=source, capture_output=True, text=True, timeout=TIMEOUT)
    except OSError as e:
        sys.exit('a64_golden: cannot run %s: %s' % (llvm, e))
    rejected = {}
    for raw in proc.stderr.splitlines():
        m = LLVM_ERROR.match(raw)
        if m:
            index = int(m.group(1)) - 2  # line 1 is ".text"
            if 0 <= index < len(texts):
                rejected.setdefault(index, m.group(2))
    encodings = []
    for raw in proc.stdout.splitlines():
        m = ENCODING.search(raw)
        if m:
            encodings.append(m.group(1))
    accepted = [i for i in range(len(texts)) if i not in rejected]
    if len(encodings) != len(accepted):
        sys.exit('a64_golden: llvm-mc gave %d encodings for %d accepted lines'
                 % (len(encodings), len(accepted)))
    words = [None] * len(texts)
    for index, enc in zip(accepted, encodings):
        data = [int(x, 16) for x in enc.split(',')]
        if len(data) != 4:
            sys.exit('a64_golden: llvm-mc encoding of %r is not 4 bytes: %s' % (texts[index], enc))
        words[index] = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24)
    return words, rejected


def main():
    parser = argparse.ArgumentParser(description='Compare the A64Emitter words with llvm-mc.')
    parser.add_argument('--cli', default=DEFAULT_CLI, help='dismount_cli (default: out/bin of the repository)')
    parser.add_argument('--llvm-mc', dest='llvm_mc', default=None, help='llvm-mc (default: PATH, else /usr/bin/llvm-mc-N)')
    parser.add_argument('--min-vectors', dest='min_vectors', type=int, default=None,
                        help='with --strict: the least number of compared lines')
    parser.add_argument('--strict', action='store_true', help='exit 1 on any mismatch, rejection, error or missing llvm-mc')
    args = parser.parse_args()

    llvm = find_llvm_mc(args.llvm_mc)
    if llvm is None:
        if args.strict:
            print('a64_golden: FAIL: llvm-mc not found')
            return 1
        print('a64_golden: SKIP: llvm-mc not found')
        return 0

    if not os.path.isfile(args.cli):
        print('a64_golden: dismount_cli not found: %s (build it, or pass --cli)' % args.cli)
        return 2

    lines, errors = read_emitter_words(args.cli)
    texts = [text for text, _ in lines]
    words, rejected = assemble(llvm, texts)

    mismatches = 0
    for index, (text, ours) in enumerate(lines):
        if index in rejected:
            print('REJECTED\t%s\t%s' % (text, rejected[index]))
            continue
        if words[index] != ours:
            mismatches += 1
            print('MISMATCH\t%s\tours 0x%08x\tllvm 0x%08x' % (text, ours, words[index]))
    for error in errors:
        print(error)

    print('a64_golden: %d vectors, %d mismatches' % (len(lines), mismatches))
    if rejected or errors:
        print('a64_golden: %d llvm rejections, %d emitter errors' % (len(rejected), len(errors)))
    print('a64_golden: llvm-mc %s (%s)' % (llvm, MATTR))

    if not args.strict:
        return 0
    failed = mismatches or rejected or errors
    if args.min_vectors is not None and len(lines) < args.min_vectors:
        print('a64_golden: FAIL: %d vectors, at least %d expected' % (len(lines), args.min_vectors))
        return 1
    if failed:
        print('a64_golden: FAIL')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
