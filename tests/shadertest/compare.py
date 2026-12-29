#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compares the shader test's pictures. compare.py THEIRS OURS says where two results.bin files differ;
compare.py --strip THEIRS TO keeps only the compiled shaders, for VitaminK to draw with; --save THEIRS DIR writes them out."""
import lzma, os, struct, sys
# Where the two are known to differ, and why
LIST = 'reads past the end of its list'
SPOILT = "the test didn't get a proper picture on the Vita"
KNOWN = {'loop_long': '60 rounds of a sum that magnifies the last bit of rounding', 'list_uniform': LIST, 'list_local': LIST, 'tex_slopes': 'the level is reckoned slightly differently',
         'tex_projected': "compares colours as if they were distances, which isn't worked out yet", 'cube': "the Vita doesn't blend across a cube's edges, and Vulkan does", 'cube_level': "the Vita doesn't blend across a cube's edges, and Vulkan does",
         'slopes': "some drivers don't share one downward slope between four pixels", 'discard': SPOILT, 'clip': SPOILT, 'perspective': SPOILT, 'step.fast': SPOILT, 'step4.fast': SPOILT, 'plain.fast': SPOILT,
         'int_sums.fast': 'the Vita gives the same colour everywhere, unlike the same program compiled the plain way'}
SHADER, PROBLEM, COMPILED, TRYING, PICTURE = range(5)
def records(path):
    d = (lzma.open if path.endswith('.xz') else open)(path, 'rb').read(); at = 0
    while at + 48 <= len(d):
        name = d[at:at + 40].split(b'\0')[0].decode(); kind, size = struct.unpack_from('<II', d, at + 40); yield name, kind, d[at + 48:at + 48 + size], d[at:at + 48 + (size + 3 & ~3)]; at += 48 + (size + 3 & ~3)
if sys.argv[1] == '--strip': open(sys.argv[3], 'wb').write(b''.join(raw for _, k, _, raw in records(sys.argv[2]) if k <= COMPILED)); sys.exit()
if sys.argv[1] == '--save':
    os.makedirs(sys.argv[3], exist_ok=True); [open(os.path.join(sys.argv[3], n + ('.gxp' if k == SHADER else '.txt')), 'wb').write(d) for n, k, d, _ in records(sys.argv[2]) if k <= PROBLEM]; sys.exit()
def pictures(path): r = list(records(path)); return {n: d for n, k, d, _ in r if k == PICTURE}, [n for n, k, _, _ in r if k == TRYING], [n for n, k, _, _ in r if k == PROBLEM]
theirs, tried, problems = pictures(sys.argv[1]); ours, _, _ = pictures(sys.argv[2]); right = close = known = 0; bad = []
for n in tried:
    if n not in theirs: print(f'STUCK  {n}: the real one never finished'); continue
    why = KNOWN.get(n) or KNOWN.get(n.split('.')[0])
    if n not in ours: bad.append(n); print(f'NONE   {n}: not drawn here'); continue
    a, b = theirs[n], ours[n]; gaps = [abs(x - y) for x, y in zip(a, b)]; worst = max(gaps); off = sum(any(gaps[i:i + 4]) for i in range(0, 1024, 4))
    if worst == 0: right += 1
    elif worst <= 2: close += 1
    elif why: known += 1; print(f'known  {n}: {why}')
    else:
        bad.append(n); i = max(range(0, 1024, 4), key=lambda i: max(gaps[i:i + 4])) // 4
        print(f'WRONG  {n}: {off} of 256 dots, by up to {worst}; at {i % 16}, {i // 16} the Vita has {a[i * 4:i * 4 + 4].hex()} and we have {b[i * 4:i * 4 + 4].hex()}')
for n in problems: print(f'       {n} wouldn\'t compile')
print(f'{right} the same, {close} within 2 of 255, {known} known to differ, {len(bad)} wrong'); sys.exit(bool(bad))
