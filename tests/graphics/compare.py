#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compares the graphics test's output (on standard input) with expected.txt.
Colours may be out by a little: graphics processors round differently."""
import pathlib, re, sys
def tidy(t): return [l.rstrip() for l in t.splitlines() if re.match(r'(PASS|FAIL|SEEN|\d+ passed)', l)]
want = tidy((pathlib.Path(__file__).parent / 'expected.txt').read_text()); ours = tidy(sys.stdin.read())
def close(a, b):
    a, b = a.rsplit(None, 1), b.rsplit(None, 1)
    if a[0] != b[0] or not all(re.fullmatch('[0-9a-f]{8}', x[1]) for x in (a, b)): return False
    if 'pixels in' in a[0]: return abs(int(a[1], 16) - int(b[1], 16)) <= 64
    x, y = bytes.fromhex(a[1]), bytes.fromhex(b[1]); return all(abs(i - j) <= 3 for i, j in zip(x, y))
def varies(l): return re.match(r'SEEN  2 samples: (pixels|covered)', l) # many graphics processors have no such mode, and use four
bad = [(a, b) for a, b in zip(want, ours) if a != b and not close(a, b) and not varies(a)]
for a, b in bad: print(f'expected: {a}\nours:     {b}\n')
if len(want) != len(ours): print(f'expected {len(want)} lines, got {len(ours)}')
ok = not bad and len(want) == len(ours); print('As expected.' if ok else 'Different.'); sys.exit(not ok)
