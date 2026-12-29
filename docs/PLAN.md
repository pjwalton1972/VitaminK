# The plan

1. **Load and run** (done): homebrew packages, relocation, linking, the ARM CPU, and enough of the kernel for threads, locks, memory, files and the clock.
2. **More kernel**: read/write locks, timers, callbacks, loading extra modules, variable imports. Correct the self-test's differences from a real Vita.
3. **An app** (first version done): Android with screen, buttons, touch and sound.
4. **Sony's modules** (started: fonts are brought in and used): import decrypted modules and fonts from the user's own Vita, and run the modules on our kernel. Needs the compact relocation forms (2-9).
5. **Graphics** (started: enough for SDL programs): the GXM library and the GPU's shaders, translated to Vulkan. By far the biggest piece.
6. **Speed, compatibility, polish**, then desktop systems.

# How it fits together

| Part | Where | Notes |
|---|---|---|
| Memory | `src/memory` | One 4 GB reservation, so a guest address is a host address plus a constant. |
| File formats | `src/formats` | Zip, PARAM.SFO, unencrypted SELF and ELF. All bounds-checked. |
| Loader | `src/module` | Relocates; turns each import into either a jump to a real module or a numbered system call. |
| CPU | `src/cpu` | A thin wrapper round dynarmic. Nothing else knows about it, so it can be replaced. |
| Kernel | `src/kernel` | Three emulated cores take turns on one host thread. System calls never block the host. |
| System functions | `src/hle` | Ordinary C++ functions, registered by library and name. |
| Sound | `src/audio` | Mixes the output ports; the host's audio thread pulls from it. |
| Session | `src/session` | One running program on its own thread: what an app talks to. |
| Android | `android` | The app. Built and tried in an emulator on every push, with pictures on the `ci-shots` branch. |
| Files | `src/vfs` | `app0:` is the package, `ux0:` and the rest are host folders. |

Time is simulated by default: it passes as the guest runs or sleeps, so every run is repeatable. `--real-time` uses the real clock.

Function names come from vita-headers through `tools/gen_nids.py`.

# Checked against a real Vita

`tests/selftest/real-vita-2000.txt` is the self-test's output from a real Vita 2000 (28 December 2026).
`tests/selftest/compare.py` compares a run with it, and the automatic build fails if they differ.

Still guesses, for the next version of the self-test:

- whether threads a program creates start with the same FPSCR and attributes as the main one
- unlocking a light mutex by too many (assumed to match an ordinary one)
- reading a file opened only for writing (assumed to match the reverse)
- `st_attr` for folders, and making, removing or renaming things in `app0:`
- the smallest stack a thread can really have: 0x100 bytes is accepted, but how much do you get?

Also unproven until `tests/graphics` has been run on a real Vita: every SEEN line in its `expected.txt` is only what VitaminK does. The ones most open to doubt are which way round culling goes, whether the viewport and clipping are reset by each scene, the odd texture orders (U8 variants, 5551), filtering when nothing's been asked for, and what the pipe modes mean.

# Graphics

| Part | Where |
|---|---|
| Compiled shaders: what's in the file | `src/gxm/gxp` |
| Their instructions | `src/gxm/usse`, which describes each to a `Builder`. One builder writes Vulkan's shaders (`spirv`); the tests' one just does the sums. |
| Textures and surfaces | `src/gxm/texture` |
| Drawing, with Vulkan | `src/gxm/renderer` |
| The SceGxm functions, and the queue of frames | `src/hle/gxm` |

Each scene is drawn when it ends, waited for, and copied back into the Vita's own memory. That's simple and always right, but it's the first thing to change for speed.

Shaders so far: everything in the 43 test programs, each checked against its source: arithmetic, paired instructions, comparisons, forward branches (carried out as conditions), throwing pixels away, reading textures, reading uniform buffers from memory (which animated characters use), and the whole-number multiply-add that finds the place. Loops work too, but only on programs written by hand (`tests/shaders`), as none of the public ones has any; each is stopped after 65,536 rounds. Still to do: other whole-number and bitwise instructions, and reading a texture at a chosen level of detail. Any instruction that isn't known is reported by name, and that object isn't drawn.

VitaGXM's five samples run: a lit cube, 300 moving blocks, sprites, video and shadows. Distances can be kept and read back.

Smoothed edges: the scene is drawn with two or four samples for each pixel (four, where the device has no two), and averaged at the end. Still to do: pictures and distances that keep every sample.

Mipmaps: each smaller copy follows the one before; faces of cubes then start every 2048 bytes. How textures that aren't powers of two are laid out, when the smaller copies are used, and what the detail bias means, are our best guess until `tests/graphics` has been run on a real Vita.

Also still to do: 16-bit float surfaces, and textures in vertex shaders.

# Text

ScePvf and ScePgf are both our own (`src/hle/fonts`), drawn with FreeType. They use the fonts in `sa0:data/font/pvf`, which are ordinary outline fonts under another name, and otherwise whatever the device has. `src/import` looks through a folder for them, checks each file by what's in it, and copies in the good ones. It also keeps the older `.pgf` fonts and decrypted copies of `libpgf` and `libpvf`, which nothing uses yet.

Still to do: reading `.pgf` fonts, whose letters are pictures, so text through ScePgf is the right size but not the same shapes; shadows; and vertical writing's own letter forms.

`tests/text` writes its measurements to a file. Until a real Vita's have been compared, the sizes, the rounding, and what each font's called are all our best guess.

# First big target: RetroBeeb

It runs. All 227 system functions it uses are there, and it draws everything with real shaders. The network uses the host's own sockets. There's no camera or tilt sensor yet, and nothing is ever plugged in.
