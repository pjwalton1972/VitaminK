# VitaminK

A PlayStation Vita emulator, written from scratch. Android first, other systems to follow.

**Early days.** It runs simple homebrew that draws straight to the screen. It doesn't run commercial games, and has no app yet: only a command-line program for development. [The plan](docs/PLAN.md) says what's next.

VitaminK shares no code with any other Vita emulator. It contains no Sony software and no keys, and can't open encrypted files. Later stages will use system modules and fonts that you've dumped from your own Vita.

## Building

You need CMake, Ninja, a C++20 compiler, zlib and the Boost headers (`apt install cmake ninja-build g++ zlib1g-dev libboost-dev`).

    cmake -B build -G Ninja
    cmake --build build
    build/vitamink --screenshot screen.png program.vpk

`build/vitamink` with no arguments lists the options.

## The self-test

`tests/selftest` is a homebrew program that runs both here and on a real Vita (built with [vitasdk](https://vitasdk.org)). `PASS` and `FAIL` lines have one right answer. `SEEN` lines record what the system did, so the results file from a real Vita shows where the emulator differs.

    cmake -S tests/selftest -B build-selftest -G Ninja && cmake --build build-selftest
    build/vitamink --data /tmp/vita --press 12:4000 build-selftest/vitamink-selftest.vpk | tests/selftest/compare.py

## Licence

GPL-3.0-or-later, © 2026 Pete Walton. Other people's work is listed in [THIRD_PARTY.md](THIRD_PARTY.md).

PlayStation and PS Vita are trademarks of Sony Interactive Entertainment, which has nothing to do with this project.
