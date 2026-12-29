#!/usr/bin/env python3
"""Compare the RV64Emitter words with llvm-mc (tests/riscv/RV64EmitterVectors*.inc).

  python3 tests/riscv/tools/rv64_golden.py [--cli PATH] [--llvm-mc PATH]
          [--min-vectors N] [--strict]

dismount_cli rv64emit prints, for every instruction line of the vector tables,
"<llvm text>\\t<word, 8 hex digits>" (the word the RV64Emitter emitted, with
every extension). The texts are assembled by one llvm-mc invocation:

  llvm-mc -triple=riscv64 -mattr=+m,+a,+f,+d,+zba,+zbb,+zbs,+zicond,+zacas,+zabha -show-encoding

One instruction per line after a ".text" line, so line k+2 of the input is
instruction k; the "// encoding" comments come back in input order (here
"# encoding: [..]"), and llvm-mc's "<stdin>:LINE:COL: error:" messages name the
rejected lines. Nothing from llvm is stored: the input goes through stdin, the
output is parsed here.

Extensions an llvm-mc does not know. Each requested attribute is first looked
up in "llvm-mc -mattr=help"; the ones that llvm-mc does not list are left out
of -mattr. A row that needs such an extension is rejected by llvm-mc with
"instruction requires the following: ..." naming it (by its quoted name, or by
its description in parentheses for the extensions that llvm-mc prints without
a name); such a row is reported as SKIPPED with that extension's name, and is
not compared. Any other rejection is a REJECTED row (a failure).

KNOWN_SINCE gives, per extension, the LLVM major version from which llvm-mc is
expected to know it. --strict fails when a skipped row needs an extension that
the given llvm-mc is expected to know (its major version is at least the one
in KNOWN_SINCE), so an old llvm-mc cannot hide a row. The values are the
versions checked by hand: LLVM 18 lists m, a, f, d, zba, zbb, zbs and zicond but
not zacas or zabha; LLVM 20 lists all of them. An extension the table does not
name fails under --strict as well.

  --cli PATH      dismount_cli (default: out/bin/dismount_cli of the repository)
  --llvm-mc PATH  llvm-mc (default: llvm-mc on PATH, else the highest
                  /usr/bin/llvm-mc-N)
  --min-vectors N with --strict, fail when fewer than N instruction lines
                  were compared (no minimum by default)
  --strict        exit 1 on any mismatch, llvm rejection, emitter ERROR,
                  skipped row of an extension this llvm-mc is expected to know,
                  or missing llvm-mc (and below --min-vectors)

Without --strict a missing llvm-mc prints "rv64_golden: SKIP: llvm-mc not
found" and the exit status is 0; mismatches are reported and the exit status
is 0. Exit status 2 means the harness could not run (no dismount_cli, bad
output).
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
ATTRIBUTES = ['m', 'a', 'f', 'd', 'zba', 'zbb', 'zbs', 'zicond', 'zacas', 'zabha']
# The LLVM major version from which llvm-mc is expected to know each extension
# (see the module comment; checked on LLVM 18 and 20)
KNOWN_SINCE = {'m': 18, 'a': 18, 'f': 18, 'd': 18, 'zba': 18, 'zbb': 18, 'zbs': 18,
               'zicond': 18, 'zacas': 20, 'zabha': 20}
# The mnemonics of the extensions that llvm-mc may not know at all: an
# unknown mnemonic is rejected without naming its extension, so the row's text
# decides which extension it needs
MNEMONIC_EXTENSION = [
    ('zabha', re.compile(r'^amo\w+\.[bh](\.|\s|$)')),
    ('zacas', re.compile(r'^amocas\.')),
    ('zicond', re.compile(r'^czero\.')),
    ('zbs', re.compile(r'^(bclr|bext|binv|bset)i?\s')),
]
TIMEOUT = 600

ENCODING = re.compile(r'# encoding: \[([^\]]*)\]')
LLVM_ERROR = re.compile(r'^[^:\s]+:(\d+):\d+: error: (.*)$')
REQUIRES = re.compile(r"instruction requires the following: (.*)$")
QUOTED = re.compile(r"'([^']+)'")
PAREN = re.compile(r'\(([^()]*)\)')
HELP_FEATURE = re.compile(r"^\s+(\S+)\s+- '([^']*)' \((.*)\)\.?\s*$")
WORD = re.compile(r'^[0-9a-f]{8}$')
LLVM_VERSION_DIR = re.compile(r'^llvm-mc-(\d+(?:\.\d+)*)$')
LLVM_VERSION = re.compile(r'LLVM version (\d+)')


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


def llvm_major(llvm):
    """The major version of llvm-mc, or 0 when it does not say."""
    proc = subprocess.run([llvm, '--version'], capture_output=True, text=True, timeout=TIMEOUT)
    m = LLVM_VERSION.search(proc.stdout + proc.stderr)
    return int(m.group(1)) if m else 0


def llvm_features(llvm):
    """Return ({name: description}) of the features llvm-mc lists for riscv64."""
    proc = subprocess.run([llvm, '-triple=riscv64', '-mattr=help'], stdin=subprocess.DEVNULL,
                          capture_output=True, text=True, timeout=TIMEOUT)
    features = {}
    in_features = False
    for raw in (proc.stdout + proc.stderr).splitlines():
        if raw.startswith('Available features'):
            in_features = True
            continue
        if in_features:
            m = HELP_FEATURE.match(raw)
            if m:
                features[m.group(1)] = m.group(3)
    return features


def mnemonic_extension(text):
    """The extension a row's mnemonic belongs to (from MNEMONIC_EXTENSION), or None."""
    for name, pattern in MNEMONIC_EXTENSION:
        if pattern.match(text):
            return name
    return None


def read_emitter_words(cli):
    """Run dismount_cli rv64emit. Returns (lines, errors): lines is a list of
    (text, word) and errors the ERROR lines of the emitter."""
    try:
        proc = subprocess.run([cli, 'rv64emit'], capture_output=True, text=True, timeout=TIMEOUT)
    except OSError as e:
        sys.exit('rv64_golden: cannot run %s: %s' % (cli, e))
    lines, errors = [], []
    for raw in proc.stdout.splitlines():
        if raw.startswith('ERROR\t'):
            errors.append(raw)
            continue
        text, sep, word = raw.rpartition('\t')
        if not sep or not WORD.match(word):
            sys.exit('rv64_golden: bad line from dismount_cli rv64emit: %r' % raw)
        lines.append((text, int(word, 16)))
    if (proc.returncode == 1) != (len(errors) > 0) or proc.returncode not in (0, 1):
        sys.exit('rv64_golden: dismount_cli rv64emit exit %d with %d ERROR lines'
                 % (proc.returncode, len(errors)))
    return lines, errors


def missing_extension(message, features):
    """The extension a "requires the following" message names, or None."""
    m = REQUIRES.search(message)
    if not m:
        return None
    named = QUOTED.search(m.group(1))
    if named:
        return named.group(1).lower()
    for desc in PAREN.findall(m.group(1)):
        for name, text in features.items():
            if text == desc:
                return name
    return None


def assemble(llvm, texts, attributes, features):
    """Assemble the texts with llvm-mc, one per line. Returns (words, rejected):
    words[i] is the word of texts[i], or None when llvm-mc rejected it;
    rejected maps the index to (extension or None, llvm-mc's message)."""
    mattr = '+' + ',+'.join(attributes)
    source = '.text\n' + ''.join(t + '\n' for t in texts)
    try:
        proc = subprocess.run([llvm, '-triple=riscv64', '-mattr=' + mattr, '-show-encoding'],
                              input=source, capture_output=True, text=True, timeout=TIMEOUT)
    except OSError as e:
        sys.exit('rv64_golden: cannot run %s: %s' % (llvm, e))
    rejected = {}
    for raw in proc.stderr.splitlines():
        m = LLVM_ERROR.match(raw)
        if m:
            index = int(m.group(1)) - 2  # line 1 is ".text"
            if 0 <= index < len(texts):
                rejected.setdefault(index, (missing_extension(m.group(2), features), m.group(2)))
    encodings = []
    for raw in proc.stdout.splitlines():
        m = ENCODING.search(raw)
        if m:
            encodings.append(m.group(1))
    accepted = [i for i in range(len(texts)) if i not in rejected]
    if len(encodings) != len(accepted):
        sys.exit('rv64_golden: llvm-mc gave %d encodings for %d accepted lines'
                 % (len(encodings), len(accepted)))
    words = [None] * len(texts)
    for index, enc in zip(accepted, encodings):
        data = [int(x, 16) for x in enc.split(',')]
        if len(data) != 4:
            sys.exit('rv64_golden: llvm-mc encoding of %r is not 4 bytes: %s' % (texts[index], enc))
        words[index] = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24)
    return words, rejected


def main():
    parser = argparse.ArgumentParser(description='Compare the RV64Emitter words with llvm-mc.')
    parser.add_argument('--cli', default=DEFAULT_CLI, help='dismount_cli (default: out/bin of the repository)')
    parser.add_argument('--llvm-mc', dest='llvm_mc', default=None, help='llvm-mc (default: PATH, else /usr/bin/llvm-mc-N)')
    parser.add_argument('--min-vectors', dest='min_vectors', type=int, default=None,
                        help='with --strict: the least number of compared lines')
    parser.add_argument('--strict', action='store_true',
                        help='exit 1 on any mismatch, rejection, error, or skipped row of a known extension')
    args = parser.parse_args()

    llvm = find_llvm_mc(args.llvm_mc)
    if llvm is None:
        if args.strict:
            print('rv64_golden: FAIL: llvm-mc not found')
            return 1
        print('rv64_golden: SKIP: llvm-mc not found')
        return 0

    if not os.path.isfile(args.cli):
        print('rv64_golden: dismount_cli not found: %s (build it, or pass --cli)' % args.cli)
        return 2

    major = llvm_major(llvm)
    features = llvm_features(llvm)
    supported = [a for a in ATTRIBUTES if a in features]
    unsupported = [a for a in ATTRIBUTES if a not in features]

    lines, errors = read_emitter_words(args.cli)
    texts = [text for text, _ in lines]
    words, rejected = assemble(llvm, texts, supported, features)

    mismatches = 0
    rejections = 0
    skipped = {}
    unexpected = 0
    for index, (text, ours) in enumerate(lines):
        if index in rejected:
            name, message = rejected[index]
            if name is None:
                name = mnemonic_extension(text)
            if name is not None and name not in supported and name in ATTRIBUTES:
                skipped.setdefault(name, []).append(text)
                print('SKIPPED\t%s\t%s not known to this llvm-mc' % (text, name))
                if args.strict and (name not in KNOWN_SINCE or major >= KNOWN_SINCE[name]):
                    unexpected += 1
                    print('rv64_golden: %s is expected to be known by LLVM %d' % (name, major))
                continue
            rejections += 1
            print('REJECTED\t%s\t%s' % (text, message))
            continue
        if words[index] != ours:
            mismatches += 1
            print('MISMATCH\t%s\tours 0x%08x\tllvm 0x%08x' % (text, ours, words[index]))
    for error in errors:
        print(error)

    skipped_rows = sum(len(v) for v in skipped.values())
    print('rv64_golden: %d rows, %d compared, %d mismatches, %d skipped'
          % (len(lines), len(lines) - skipped_rows - rejections, mismatches, skipped_rows))
    for name in sorted(skipped):
        print('rv64_golden: skipped %d rows that need %s' % (len(skipped[name]), name))
    if rejections or errors:
        print('rv64_golden: %d llvm rejections, %d emitter errors' % (rejections, len(errors)))
    print('rv64_golden: llvm-mc %s (LLVM %d), -mattr=+%s, not listed by it: %s'
          % (llvm, major, ',+'.join(supported), ','.join(unsupported) or 'none'))

    if not args.strict:
        return 0
    failed = mismatches or rejections or errors or unexpected
    if args.min_vectors is not None and len(lines) < args.min_vectors:
        print('rv64_golden: FAIL: %d rows, at least %d expected' % (len(lines), args.min_vectors))
        return 1
    if failed:
        print('rv64_golden: FAIL')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
