#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads the answers in a results.bin: answers.py RESULTS [OURS]. With OURS, from VitaminK, says where the two differ."""
import math, struct, sys
def records(path):
    d = open(path, 'rb').read(); at = 0
    while at + 48 <= len(d):
        name = d[at:at + 40].split(b'\0')[0].decode(); kind, size = struct.unpack_from('<II', d, at + 40); yield name, kind, d[at + 48:at + 48 + size]; at += 48 + (size + 3 & ~3)
def load(path): r = list(records(path)); return {n: d for n, k, d in r if k == 4}, {n: d for n, k, d in r if k == 5}, {n: d for n, k, d in r if k == 6}
pictures, facts, sounds = load(sys.argv[1]); ours = load(sys.argv[2]) if len(sys.argv) > 2 else None
byte = lambda v: int(min(max(v, 0), 1) * 255 + .5)
def t(x, y): u, v = (x + .5) / 16, (y + .5) / 16; return (u, v, 2 * (u + v), 2 * u - 1)
WAYS = {'x': lambda p: p[0], 'y': lambda p: p[1], 'z': lambda p: p[2], 'w': lambda p: p[3], '0': lambda p: 0, '1': lambda p: 1, 'h': lambda p: .5, '2': lambda p: 2}
def swizzle(d, lanes, how):
    s = ''
    for c in range(lanes):
        off = {}
        for n, f in WAYS.items(): off[n] = sum(min(abs(byte(how(f(t(x, y)), t(x, y)[c])) - d[(y * 16 + x) * 4 + c]), 40) for y in range(16) for x in range(16)) / 256
        best = sorted(off, key=off.get); s += best[0] if off[best[0]] < 3 and off[best[1]] > off[best[0]] + 1 else '?'
    return s
plus = lambda a, own: a * own + own
for name, lanes, how in (('mad_a', 4, plus), ('mad_b', 4, plus), ('mad_c', 4, lambda a, own: own * own + a), ('mad3_a', 3, plus), ('pair_b', 4, lambda a, own: a), ('pair3_b', 3, lambda a, own: a)):
    print(f'{name}: ' + ' '.join(f'{k}={swizzle(pictures[f"{name}{k:02}"], lanes, how)}' if f'{name}{k:02}' in pictures else f'{k}=none' for k in range(32)))
for n, d in sorted(pictures.items()):
    if n.startswith(('bytes', 'blend')): print(f'{n}: ' + ' '.join(d[i * 4:i * 4 + 4].hex() for i in (34, 124, 214)) + ('' if not ours else ' same' if ours[0].get(n) == d else ' DIFFERENT, ours ' + ' '.join(ours[0].get(n, bytes(1024))[i * 4:i * 4 + 4].hex() for i in (34, 124, 214))))
for n, d in sorted(facts.items()):
    if not n.startswith('none'): w = struct.unpack(f'<{len(d) // 4}I', d[:len(d) & ~3]); print(f'{n}: ' + ' '.join('%g' % struct.unpack('<f', struct.pack('<I', v))[0] if 0x30000000 < v & 0x7FFFFFFF < 0x4B000000 else '%x' % v for v in w))
for n, d in sorted(sounds.items()):
    s = struct.unpack(f'<{len(d) // 2}h', d); left = s[::2]; loud = [(abs(v), i) for i, v in enumerate(left) if v]
    e = [math.sqrt(sum(v * v for v in left[i:i + 4800]) / 4800) for i in range(0, len(left), 4800)]
    print(f'{n}: {len(left) / 48:.1f} ms; first at {min((i for _, i in loud), default=0) / 48:.2f} ms; loudest ' + ', '.join(f'{v} at {i / 48:.2f}' for v, i in sorted(loud, reverse=True)[:6]) + '; every 100 ms ' + ' '.join('%.0f' % x for x in e))
