#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compares the self-test's output (on standard input) with a real Vita's.
--slow: on a machine that can't keep real time, so don't judge the timing."""
import pathlib, re, sys
def tidy(text):  # object ids are never the same twice
    return [re.sub(r'\b4001[0-9a-f]{4}$', '<id>', l.rstrip()) for l in text.splitlines() if l.strip()]
real = tidy((pathlib.Path(__file__).parent / 'real-vita-2000.txt').read_text())
ours = tidy(sys.stdin.read())
slow = '--slow' in sys.argv
timing = ('60 vblanks', 'delay lasts', ' passed, ')
bad = [(a, b) for a, b in zip(real, ours) if a != b and not (slow and any(t in a and t in b for t in timing))]
for a, b in bad: print(f'real: {a}\nours: {b}\n')
if len(real) != len(ours): print(f'real: {len(real)} lines, ours: {len(ours)}')
ok = not bad and len(real) == len(ours)
print('Identical to the real Vita.' if ok else 'Different.')
sys.exit(not ok)
