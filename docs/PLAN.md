# The plan

1. **Load and run** (done): homebrew packages, relocation, linking, the ARM CPU, and enough of the kernel for threads, locks, memory, files and the clock.
2. **More kernel**: message pipes, read/write locks, timers, callbacks, loading extra modules, variable imports. Correct the self-test's differences from a real Vita.
3. **An app**: Android with screen, buttons, touch and sound.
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
| Files | `src/vfs` | `app0:` is the package, `ux0:` and the rest are host folders. |

Time is simulated by default: it passes as the guest runs or sleeps, so every run is repeatable. `--real-time` uses the real clock.

Function names come from vita-headers through `tools/gen_nids.py`.

# Still guesses, until checked on a real Vita

- the priority, stack size, attributes and affinity reported for the main thread
- the error for opening a file in `app0:` for writing
- file mode bits
- FPSCR at the start of a thread
