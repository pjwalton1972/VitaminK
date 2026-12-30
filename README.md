# VitaminK

A PlayStation Vita emulator, written from scratch. Android first, other systems to follow.

**Early days.** It runs homebrew made with SDL or vita2d, such as [RetroBeeb](https://github.com/pjwalton1972/RetroBeeb-Public), and programs that draw straight to the screen. Simple 3D homebrew works too. It doesn't run commercial games. [The plan](docs/PLAN.md) says what's next.

VitaminK shares no code with any other Vita emulator. It contains no Sony software and no keys, and can't open encrypted files. Later stages will use system modules and fonts that you've dumped from your own Vita.

## The Android app

Get VitaminK.apk from the [latest build](https://github.com/pjwalton1972/VitaminK/releases/tag/latest). It needs a 64-bit device with Android 9 or later, and Vulkan for most programs. It asks for the network because some programs use it.

Put `.vpk` files in a folder called `VitaminK` in the device's storage, or open them from anywhere with Open file. What programs save goes in `VitaminK/ux0`. `VitaminK/log.txt` says what happened in the last program you ran.

### Games

VitaminK runs games that you've taken off your own Vita, already decrypted. It doesn't decrypt anything itself, and has no use for licence files. "Add a game" takes a folder, a .zip or a .7z, or fetches the game from the Vita over Wi-Fi (once it's been opened there with VitaShell's "Open decrypted"). It can come in any order and a bit at a time: VitaminK says which files it's still waiting for.

Choose Add a game, then the folder or archive (.zip or .7z, whole or in parts) that they're in. It sorts out what's what, puts it in place, and says if anything's still encrypted, cut short or missing. You can add a game's program, data and update in one go or separately. By hand, the game goes in `VitaminK/app/ID` and its update in `VitaminK/patch/ID`, as on the Vita.

Programs that write with the Vita's own fonts use your device's until you bring in the real ones: copy the folder `sa0:data/font` from your Vita to the device, then choose Vita fonts in the app. They stay on your device.

- Buttons go by position, so the bottom button is Cross. On-screen controls disappear while you use real ones.
- Select and Start together, or Android's Back, open the menu. Select and Down swap the screens on a dual-screen handheld.
- Touching the picture is the Vita's touchscreen. Its rear touchpad goes on a second screen, or can be chosen in the menu.

## Building the command-line version

You need CMake, Ninja, a C++20 compiler, zlib, and the Boost and Vulkan headers (`apt install cmake ninja-build g++ zlib1g-dev libboost-dev libvulkan-dev`).

    cmake -B build -G Ninja
    cmake --build build
    build/vitamink --screenshot screen.png program.vpk

Programs that use the graphics processor need Vulkan (`apt install mesa-vulkan-drivers` for one in software).

`build/vitamink` with no arguments lists the options.

## The self-test

`tests/selftest` is a homebrew program that runs both here and on a real Vita (built with [vitasdk](https://vitasdk.org)). `PASS` and `FAIL` lines have one right answer. `SEEN` lines record what the system did, so the results file from a real Vita shows where the emulator differs.

    cmake -S tests/selftest -B build-selftest -G Ninja && cmake --build build-selftest
    build/vitamink --data /tmp/vita --press 12:4000 build-selftest/vitamink-selftest.vpk | tests/selftest/compare.py

`tests/graphics` does the same for drawing, message boxes, the keyboard and the network, and `tests/shaders` checks translated shaders against their source. `tests/shadertest` has a real Vita compile and draw small shaders, for VitaminK to be compared with (it needs Sony's shader compiler, `libshacccg.suprx`, on the Vita, and doesn't come with it).

## Licence

GPL-3.0-or-later, © 2026 Pete Walton. Other people's work is listed in [THIRD_PARTY.md](THIRD_PARTY.md).

PlayStation and PS Vita are trademarks of Sony Interactive Entertainment, which has nothing to do with this project.
