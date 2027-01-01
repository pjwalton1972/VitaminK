#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Usage: run.sh VITAMINK BUILD_FOLDER: puts the test in a game's folder, as if it had been added, and compares what it says.
set -e
here=$(cd "$(dirname "$0")" && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/app/PCSG99999" "$t/ux0/addcont/PCSG99999/TESTCONTENT00001"
cp "$2/eboot.bin" "$2/library.suprx" "$t/app/PCSG99999/"; printf 'hello there' > "$t/ux0/addcont/PCSG99999/TESTCONTENT00001/hello.txt"
"$1" --seconds 9 --tilt 1:0,-1,0 --tilt 3.1:-1,0,0 --type "A robot" --data "$t" "$t/app/PCSG99999" 2>/dev/null > "$t/said.txt" || true
diff "$here/expected.txt" "$t/said.txt" && echo "As expected."
