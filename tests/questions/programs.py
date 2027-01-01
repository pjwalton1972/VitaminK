#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes programs.h: small shaders that each have one instruction whose meaning isn't sure. They're made from two that a Vita
compiled for tests/shadertest (from our own source), with instructions of ours in place of theirs.
Usage: programs.py FOLDER, where FOLDER is what tests/shadertest/compare.py --save made."""
import struct, sys
folder = sys.argv[1]; base = bytearray(open(folder + '/normalize.f.plain.gxp', 'rb').read()); plain = open(folder + '/default.v.plain.gxp', 'rb').read()
at = base.find(struct.pack('<II', 0, 0xFA440700)); ROOM = 11; NOP = (0xF8000940, 0)
load = lambda i: (0x40C00DBC, 0xAF998002 + (i << 21))        # all of t into internal register i
give = lambda i: (0x40810D7E, 0x2019BC00 + (i << 8))         # internal register i, as the colour
cases = []
def case(name, *words):
    body = [(0xFA440700, 0), NOP, *words[:-1]]; body += [NOP] * (ROOM - 1 - len(body)) + [words[-1]]; assert len(body) == ROOM; cases.append((name, body))
case('same', load(0), give(0))
# i0 = i1.<k1> * i2.<k2> + i0.<k3>, on four channels: all 32 ways of choosing them, for one at a time
def mad(k1, k2, k3, four=1): return (0x18A18B80 | four << 10 | four << 20 | (k2 >> 4) << 2 | (k3 >> 4) << 22, 0x2F000000 | (k2 & 15) << 18 | (k3 & 15) << 14 | k1 << 6 | 61)
XYZ = 4
three = [load(0), load(1), load(2)]
for k in range(32): case(f'mad_a{k:02}', *three, mad(k, 4, 4), give(0))
for k in range(32): case(f'mad_b{k:02}', *three, mad(4, k, 4), give(0))
for k in range(32): case(f'mad_c{k:02}', *three, mad(4, 4, k), give(0))
for k in range(32): case(f'mad3_a{k:02}', *three, mad(k, XYZ, XYZ, 0), give(0)) # and the first, on three, where the usual one's number 4
# i1 = one of three things, moved, while a reciprocal square root goes elsewhere; in pairs of operations on four channels, and on three
def pair(sel, zn, za, zb, four): return (0x20800002 | (0x08400000 if four else 0) | (zb >> 4) << 20 | zn << 16 | 5 << 12 | za << 6 | (zb & 15) << 2, 0x10000000 | 6 << 18 | sel << 16 | 1 << 12 | 1 << 10 | 7 << 7 | 125)
for k in range(32): case(f'pair_b{k:02}', *three, pair(2, 0, 0, k, 1), give(1))
for k in range(32): case(f'pair3_b{k:02}', *three, pair(2, 0, 0, k, 0), give(1))
# Two colours, as bytes in registers 0 and 1, put together in register 2 (a program has only the four that it's given t in): every way of weighing each, and every bit whose use isn't known
bytes_ = [load(0), (0x40810C3E, 0x201DBC00), (0x40810C3E, 0x2004FC01 | 1 << 21)]; show = (0x4081017E, 0xA01D8100)
case('byte_a', *bytes_, (0x4081017E, 0xA01D8000)); case('byte_b', *bytes_, (0x4081017E, 0xA01D8080))
def blend(a, b, na=0, nb=0, hi=0, lo=0): return (0x80900002 | a << 6 | b << 3 | na << 24 | nb << 15) ^ hi, (0xA0000000 | 2 << 21 | 1) ^ lo
for k in range(8):
    for n in range(2): case(f'mix_a{k}{n}', *bytes_, blend(k, 0, n, 0), show); case(f'mix_b{k}{n}', *bytes_, blend(0, k, 0, n), show)
case('mix_normal', *bytes_, blend(3, 3, 0, 1), show); case('mix_minus', *bytes_, blend(3, 0, 0, 1, 0, 1 << 18), show)
for b in (2, 9, 10, 11, 12, 13, 14, 18, 21, 22): case(f'mix_h{b:02}', *bytes_, blend(3, 3, 0, 1, 1 << b), show)
for b in (14, 15, 17, 18, 19, 20): case(f'mix_l{b:02}', *bytes_, blend(3, 3, 0, 1, 0, 1 << b), show)
with open(sys.path[0] + '/programs.h', 'w') as o:
    o.write('// SPDX-License-Identifier: GPL-3.0-or-later\n// Made by programs.py: two small shaders, and what to put in the second one\'s place for each question.\n#pragma once\n')
    for n, d in (('VERTEX', plain), ('BASE', base)): d = bytes(d) + bytes(-len(d) % 4); o.write(f'alignas(16) static const unsigned {n}[] = {{' + ', '.join('0x%x' % x for x in struct.unpack(f'<{len(d) // 4}I', d)) + '};\n')
    o.write(f'constexpr unsigned AT = {at}, LINES = {ROOM};\nstruct Question {{ const char* name; unsigned code[{ROOM * 2}]; }};\nstatic const Question QUESTIONS[] = {{\n')
    for n, b in cases: o.write(f'    {{"{n}", {{' + ', '.join('0x%x, 0x%x' % (lo, hi) for hi, lo in b) + '}},\n')
    o.write('};\n')
print(len(cases), 'questions')
