#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Bringing in system files, with made-up ones: free fonts under the Vita's names, and files that only look the part.
# Usage: tests/import.sh path/to/vitamink path/to/some/unencrypted/eboot.bin
set -e
V=$(realpath "$1"); EBOOT=$(realpath "$2"); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cd "$T"
FONT=$(find /usr/share/fonts -name 'DejaVuSans.ttf' | head -1); mkdir -p "from/sa0 copy/font/pvf" from/font/pgf from/FAGDec to
for n in LTN0 ltn1 jpn0; do cp "$FONT" "from/sa0 copy/font/pvf/$n.pvf"; done
head -c 20000 "$FONT" > "from/sa0 copy/font/pvf/ltn2.pvf" # starts like a font
printf 'nothing of the sort' > "from/sa0 copy/font/pvf/kr0.pvf"; : > "from/sa0 copy/font/pvf/cn0.pvf"
printf '\0\0\0\0PGF0 and so on' > from/font/pgf/ltn1.pgf
python3 - from/font/pgf/ltn0.pgf <<'P'
import struct, sys # one letter, A: 2 across, 2 down
b = bytearray(0x188); struct.pack_into('<HH4sii4i', b, 0, 0, 0x188, b'PGF0', 2, 6, 34, 1, 8, 8); struct.pack_into('<4i', b, 0x24, 648, 648, 8192, 8192); b[0x35:0x39] = b'Ours'; struct.pack_into('<HH', b, 0xB6, 32, 65)
v = n = 0
for x, k in [(0, 14), (2, 7), (2, 7), (0, 7), (2, 7), (1, 6), (0, 16)] + [(x & 0xFFFFFFFF, 32) for x in (128, 128, 0, -64, 128, 128, 192, 192)] + [(12, 4), (15, 4), (0, 4), (0, 4), (15, 4)]: v |= x << n; n += k
open(sys.argv[1], 'wb').write(b + bytes([255] * 33 + [0]) + bytes(2) + bytes(4) + v.to_bytes((n + 7) // 8, 'little') + bytes(8))
P
cp "$EBOOT" from/FAGDec/libpgf.suprx.elf
python3 - "$EBOOT" from <<'P'
import struct, sys
b = bytearray(open(sys.argv[1], 'rb').read()); info, = struct.unpack_from('<Q', b, 0x58); struct.pack_into('<Q', b, info + 24, 1)
open(sys.argv[2] + '/libpgf.suprx', 'wb').write(b); open(sys.argv[2] + '/libpvf.suprx', 'wb').write(b)
empty = bytearray(open(sys.argv[1], 'rb').read()); e, p, _, i = struct.unpack_from('<4Q', empty, 0x40); n, = struct.unpack_from('<H', empty, e + 44) # decrypted, with an empty part still marked as encrypted
parts, infos = empty[p:p + 32 * n], empty[i:i + 32 * n]; at = len(empty); struct.pack_into('<H', empty, e + 44, n + 1); struct.pack_into('<Q', empty, 0x48, at); struct.pack_into('<Q', empty, 0x58, at + 32 * (n + 1))
open(sys.argv[2] + '/libSceFt2.suprx', 'wb').write(empty + parts + struct.pack('<8I', 1, 0, 0, 0, 0, 0, 6, 16) + infos + struct.pack('<4Q', at, 0, 2, 1))
P
ln -s /etc/passwd from/ltn9.pvf
"$V" --import from --data to | tee said.txt
want() { grep -qF "$1" said.txt || { echo "Expected: $1"; exit 1; }; }
want "Fonts: 3 are in and ready to use (Latin, Japanese)."; want "Older fonts (.pgf): 1 is in and ready to use."; want "Sony's own libraries: 2 are in."
want "Still encrypted: libpvf.suprx."; want "left alone: ltn1.pgf, cn0.pvf, kr0.pvf, ltn2.pvf."; want "Missing: fonts for Korean, Chinese."
[ "$(cd to && find . -type f | sort | tr '\n' ' ')" = "./sa0/data/font/pgf/ltn0.pgf ./sa0/data/font/pvf/jpn0.pvf ./sa0/data/font/pvf/ltn0.pvf ./sa0/data/font/pvf/ltn1.pvf ./vs0/sys/external/libSceFt2.suprx ./vs0/sys/external/libpgf.suprx " ] || { find to; exit 1; }
"$V" --import to --data to > said.txt; want "Fonts: 3 are in"; mkdir empty; "$V" --import empty --data fresh > said.txt; want "Missing: the fonts."; "$V" --import nowhere --data fresh > said.txt; want "Missing: the fonts."
[ "$(find to -type f | wc -l)" = 6 ]; echo "Import: as expected."
