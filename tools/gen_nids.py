#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns the NID database in vita-headers (MIT, github.com/vitasdk/vita-headers)
into src/generated/nids.inc. User-mode libraries only.

    tools/gen_nids.py path/to/vita-headers/db > src/generated/nids.inc"""
import glob, re, sys
out = {}
for f in sorted(glob.glob(sys.argv[1] + '/36*/*.yml')):
    lib = nid = None; kernel = funcs = False
    for l in open(f):
        if m := re.match(r'^      (\w+):\s*$', l): lib, kernel, funcs = m[1], False, False
        elif m := re.match(r'^        kernel: (\w+)', l): kernel = m[1] == 'true'
        elif m := re.match(r'^        nid: (0x\w+)', l): nid = int(m[1], 16)
        elif m := re.match(r'^        (\w+):\s*$', l): funcs = m[1] == 'functions'
        elif funcs and not kernel and (m := re.match(r'^          (\w+): (0x\w+)', l)): out[(nid, int(m[2], 16))] = (lib, m[1])
print('// Made by tools/gen_nids.py from vita-headers (MIT licence, (c) vitasdk).')
for (l, n), (ln, fn) in sorted(out.items()): print(f'{{0x{l:08x}, 0x{n:08x}, "{ln}", "{fn}"}},')
