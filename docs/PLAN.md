# The plan

1. **Load and run** (done): homebrew packages, relocation, linking, the ARM CPU, and enough of the kernel for threads, locks, memory, files and the clock.
2. **More kernel**: message pipes, read/write locks, timers, callbacks, loading extra modules, variable imports. Correct the self-test's differences from a real Vita.
3. **An app** (first version done): Android with screen, buttons, touch and sound.
4. **Sony's modules**: import decrypted modules and fonts from the user's own Vita, and run them on our kernel. Needs the compact relocation forms (2-9).
5. **Graphics**: the GXM library and the GPU's shaders, translated to Vulkan. By far the biggest piece.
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

# First big target: RetroBeeb

RetroBeeb's Vita version is a 10 MB SDL program, and exercises most of what 2D homebrew needs. On 28 December 2026 it loads, starts, gets through its own setup and stops at its first screen texture. Of the 227 system functions it uses, 145 are still to do: 52 of those are GXM (graphics) and 32 networking. The rest are sound, dialogs, power, motion, camera, keyboard, mouse, and odds and ends of the kernel.

SDL draws with a few small fixed shaders, so this needs only a corner of stage 5.
