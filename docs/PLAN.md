# The plan

1. **Load and run** (done): homebrew packages, relocation, linking, the ARM CPU, and enough of the kernel for threads, locks, memory, files and the clock.
2. **More kernel**: read/write locks, timers, callbacks, loading extra modules, variable imports. Correct the self-test's differences from a real Vita.
3. **An app** (first version done): Android with screen, buttons, touch and sound.
4. **Sony's modules** (started: fonts are brought in, and `libpgf` runs): import decrypted modules and fonts from the user's own Vita, and run the modules on our kernel. Needs the compact relocation forms (2-9).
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

Still guesses, for `tests/questions` (a real Vita has answered most of it: rare shader instructions, which now draw the same pictures here, 193 of 193; the ready-made echoes and rooms; and which way round tilting goes. Still to be run: how bytes are blended, what effects do when told nothing, filters and distortion) and the next version of the self-test:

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
| Textures and surfaces | `src/gxm/texture`, and `src/gxm/wide` for floats |
| Drawing, with Vulkan | `src/gxm/renderer` |
| The SceGxm functions, and the queue of frames | `src/hle/gxm` |

Each scene is drawn when it ends, waited for, and copied back into the Vita's own memory. That's simple and always right, but it's the first thing to change for speed.

Shaders so far: everything in the 43 public test programs, each checked against its source, and nearly everything in 172 more, checked against a real Vita. `tests/shadertest` holds about 100 small programs of ours. On the Vita, Sony's compiler compiled each of them two ways, the graphics chip drew with them, and `vita.bin.xz` is what came out; `compare.py` sets VitaminK's pictures beside those. 149 of them are the same, or within 2 parts in 255. The rest are listed there, each with its reason. That settles arithmetic of every size, bitwise instructions, shifts, whole-number tests and multiplication, bytes, fixed point, loops within loops, lists picked from by number, memory of a program's own, and texture reads at a chosen level, with a bias, or in vertex programs. Where the public notes stopped, the open [powervr_sgx](https://github.com/The1TrueJoe/powervr_sgx) driver's notes on the SGX545, a close relative, were the starting point.

Shadows made by comparing inside a texture read, throwing pixels away and perspective are among them. Still to do: a cube's edges are blended, where the Vita leaves them sharp, and the level of detail is reckoned slightly differently. Any instruction that isn't known is reported by name, and that object isn't drawn.

VitaGXM's five samples run: a lit cube, 300 moving blocks, sprites, video and shadows. Distances can be kept and read back.

Pictures with more in them than 8 bits a colour (16 and 32-bit floats, 16-bit numbers, signed ones, and the packed kinds) are drawn and read as floats, so light brighter than white is kept from one step to the next. `src/gxm/wide` has the formats. `tests/graphics` draws on 24 of them. A real Vita agrees on every one, as well as on adding light and reading it back. Where a device can't blend between dots of 32-bit floats, they're read without blending.

What's drawn stays in the graphics processor. A frame's scenes are sent off together, and nothing waits for them; later scenes and the screen use the pictures where they are. The Vita's memory where they belong is guarded meanwhile (no reading or writing), so that if the program looks there, or anything else does, the picture's put there first. Three frames can be on their way at once. When running in real time, all this has a thread of its own (`src/gxm/apart.cpp`), fed by a queue, and the program's notifications, sceGxmFinish and the display queue wait for it as they'd wait for the Vita's. What the driver makes for each kind of drawing is kept in `cache/`, so that it's quicker the next time. `log.txt` says every 5 seconds how much was drawn, brought in and sent back.

The third commercial game (God of War Collection) is three programs: a launcher, and a game each. A program that asks for another with `sceAppMgrLoadExec` is replaced by it, in a fresh machine. It also showed that light locks mustn't be handed to whoever's waiting when they're let go: they're only free, and the first thread to run takes them. Handing them over locked up Sony's file library, whose threads take two of them in different orders.

The fourth (Uncharted: Golden Abyss) was made with the first development kit, whose programs have a fixed place in memory, an earlier file library, and shaders that are put together a little differently. It works out its light after drawing: a first pass packs each dot's colour and direction into two words, and each lamp then reads those and adds itself to what's there. So programs can read the picture that they're drawing on (a Vulkan input attachment, kept in order by the rasterization-order extension or by barriers), pictures of whole words are kept as whole words and split by a small shader of our own, and textures can be part of a picture that's been drawn. All that stays in the graphics processor. Colours can be kept as sRGB. Small cube textures have no gaps between their faces. Things learnt from its files: a buffer whose contents start in registers, halves in tests (bit 47 says that they're whole), and lists of bones longer than the shader says.

Its sound filters and the camera's JPEGs (`src/jpeg.cpp`, our own reader and writer) are in, and it saves and carries on from a save. Not done yet for it: visibility tests always say "seen", and Near.

The fifth (Ys: Memories of Celceta) shares its work out with Sony's libult, whose light threads stand on fibres: ones without a stack borrow their thread's, and begin again each time they're switched to. It reads the picture that it's drawing on as 8-bit colour, has pictures halved as they're stored, and reads how bright a tiny copy is to set the exposure. Echoes are laid out but not made yet.

The sixth (Persona 4 Golden) has a program for each way of blending: they read the picture and end with a sum of two products of bytes. Where that's something graphics processors do by themselves, the last instruction's taken off and it's left to them (`leave_blending` in `src/gxm/gxp.cpp`), which gives the same picture to within rounding.

Touch gestures (`src/hle/gestures.cpp`) have no public description. Their events are laid out as a game was seen to read them; how far a finger moves before it's a drag, and how long a tap can last, are our judgement until `tests/gestures` has been run on a real Vita.

The second commercial game (Tokyo Xanadu) needed very little: a newer way to ask for a film's pictures, one sum about ATRAC9 sounds, and three things in shaders (textures that arrive as a single number, tests of a third or fourth channel, and a pixel that sets its own depth). All of its 26,616 shaders translate.

Pipelines take the driver long enough to make that they show as stutters, and games ask for dozens in one picture. A few threads make them side by side, starting while earlier scenes are still being drawn. Everything a program has needed is listed in `cache/<title>.pipelines.list` (its shaders as it gave them to us, and what they were drawn with), so that next time it's all made while the program starts. Nothing in the list depends on our own version, so it lasts through updates.

Smoothed edges: the scene is drawn with two or four samples for each pixel (four, where the device has no two), and averaged at the end.  Still to do: pictures that keep every sample.

Mipmaps: each smaller copy follows the one before; faces of cubes then start every 2048 bytes. The layouts, and when each copy is used, are as `tests/graphics` found them on a real Vita (`tests/graphics/vita.txt`), but for cubes. Two differences remain: the Vita reckons sizes a little more roughly between copies, and leaves odd values in the parts of a colour that a texture doesn't have.

Vertex programs can read textures as well; with no neighbours to reckon a level from, they get the largest copy unless they ask.

Still to do: 16-bit float surfaces.

What else `tests/graphics/vita.txt` shows that we don't do yet: address modes 4 to 7 on swizzled textures read a differently laid out texture, with a border round it; a tiled texture of 16 x 8 is refused; and a real Vita refuses to bind a socket to 127.0.0.1 (8041010d).

# Text

ScePvf and ScePgf are both our own (`src/hle/fonts`). ScePvf's fonts (`sa0:data/font/pvf`) are ordinary outline fonts under another name, read with FreeType. Sony's own copy is FreeType 2.4.8, whose drawing step (`third_party/freetype-2.4.8`) we use as well, so that the shading is the same; reading the fonts is left to the current version, since the old one has known holes. ScePgf's (`sa0:data/font/pgf`) are Sony's older kind, small pictures of each letter, read by `src/pgf`; Korean syllables there are made of up to three others. Without a Vita's fonts, both use whatever the device has.

`src/import` looks through a folder for them, checks each file by opening it, and copies in the good ones. It also takes decrypted copies of Sony's own `libpgf`, `libpvf` and `libSceFt2`.

Where those are there, programs use them in place of ours, running on our kernel (`Machine::bring`; `--ours` turns that off). `libpgf` works, and gives the same results as a real Vita on every line of `tests/text`. So does ours: the two agree on 27,000 questions about choosing fonts, and draw the same picture to the last pixel. `libpvf` works too, with `libSceFt2` (Sony's FreeType), and with both of them every one of the text test's 187 results is the real Vita's. So does ours, but for one figure that Sony's leaves behind from the letter before. Asked side by side, the two agree on 16,000 measurements over all 18 fonts, and draw the same dots at every position, over other letters, and with 4 bits or 8. A decrypted file can have an empty part that's still marked as encrypted; that's no obstacle.

`tests/text` writes its measurements to a file, and `tests/text/vita.txt` is a real Vita's. With the same fonts ours agrees with it on every size, position and name, and on the shading of the letters.

Still to do: shadows, positions between pixels for the older fonts, and vertical writing's own letter forms.

# Films

SceAvPlayer (`src/hle/films.cpp`) plays MP4 films. We read the files (`src/film.cpp`); H.264 and AAC are decoded by the device's own decoders on Android, and by FFmpeg's libavcodec elsewhere if it's installed. `tests/film` plays a short film of our own and checks its pictures, times and sound. Not yet tried on a real Vita. Not done: subtitles, playing fast or backwards, and a program's own functions for reading files.

# First big target: RetroBeeb

It runs. All 227 system functions it uses are there, and it draws everything with real shaders. The network uses the host's own sockets. There's no camera or tilt sensor yet, and nothing is ever plugged in.

## Programs tried

All built from source with vitasdk, and run through `vitamink`.

| Program | How it does |
|---|---|
| RetroBeeb, VitaGXM's five samples | Right |
| Hydra Castle Labyrinth (SDL2, Ogg music) | Plays, with sound |
| Celeste Classic (SDL2) | Plays, with sound |
| ElevenMPV (vita2d, FreeType) | Plays FLAC, MP3, Ogg, Opus and WAV |
| The Legend of Heroes: Trails of Cold Steel (a game from a card, decrypted on its owner's Vita) | Title, menu, New Game and the opening scenes, drawn as they should be with focus blur, shadows and glow, and with music, voices and effects. Its films play too. Played only as far as the first few minutes, on a computer; not yet on a phone |
| Uncharted: Golden Abyss (likewise) | Title, New Game, the opening scene and the first climb, lit as on the Vita. The checkpoint there loads again |
| Ys: Memories of Celceta (likewise) | Title, New Game, the prologue and the first scenes in town, at 30 frames a second |
| Persona 4 Golden (likewise) | Its films, title, New Game, the Velvet Room and the first day in Inaba, at 30 frames a second |
| Steins;Gate (likewise) | Title, the prologue, menus, saving and loading its list of saves, at 60 frames a second |
| Ar nosurge Plus: Ode to an Unborn Star (likewise) | Opening and prologue films, title, first scenes with everyone talking, and walking round the first halls, at 30 frames a second. All of its 4,641 shaders can be drawn with. Fights not reached |
| Ys VIII: Lacrimosa of Dana (likewise) | Title, New Game, the quotation, the map, and the first scenes aboard the Lombardia, at 30 frames a second. Its films are inside its one big file, which it reads for the player. Fights not reached |
| Doki-Doki Universe (likewise; the first from the United States) | Title, New Game, the opening and the first conversations on the home planet; saving, and carrying on from it. Nobody's signed in, so its mail and its shop aren't there. Typing a message not reached |
| Final Fantasy X-2 HD Remaster (likewise; from the United States) | Its menu, the title, New Game, the opening film with its subtitles, and the first fight; Last Mission's title. Each spell's a library that comes and goes. Last Mission not played further, nor saving tried |
| Danganronpa 1·2 Reload (likewise; the first from Japan) | Both games' menus and openings; the first as far as its first classroom, with a save on the way. Its class trials not reached |
| Stranger of Sword City (likewise) | Naming a character, its film, walking the first dungeon with its map, and the first fight won. Its town and saving not reached |
| Mind Zero (likewise; from the US) | The town, saving and loading, its first two fights, and into its first dungeon. Its tutorial has pictures from a real Vita, which showed that colours are kept between 0 and 1 on their way between shaders |
| Atelier Totori Plus (likewise; from the US) | Its opening film, the village, the world map, and the first fight won. Saving not reached: the first dungeon has to be finished first |
| Odin Sphere Leifthrasir (likewise) | The attic, the first story scenes, and into the first stage, with one knight beaten. Saving not reached |
| STEINS;GATE 0 (likewise) | Its opening, the title, the first scenes, and saving and loading. The little picture beside a save shows only a corner of the scene: that's the game's own sums, and hasn't been compared with a real Vita |
| √Letter (likewise; the first made with Unity) | Its title, naming the hero, the first room, the flight, and the airport. Saving the game itself not reached; C#'s own errors, which the system hands to Mono, not seen to happen yet. Unity's shaders for 3D people aren't translated |
| Lara Croft GO (likewise; the first Unity game in 3D, and the first with its C# turned into native code) | Its logos, title, journal and maps, the first level from start to finish, the second begun, a vase's treasure found, and its progress kept over a restart. Music and sounds. Its shaders that move 3D people on the graphics chip aren't translated, and weren't needed: it moves Lara on the processor |
| vitasdk's samples | 18 tried. The one for SceLibJson stops, as we don't have that library; HTTP says there's no network, and there's no camera |

# What the games so far ask for

Nothing is missing: every function that the eleven programs in the eight games above import is there (`vitamink --info`, with `--program` for games whose `eboot.bin` only starts another). Some can only say no: there's no signing in to PlayStation Network, no other Vitas nearby, and no camera. Extra content goes in `ux0/addcont/<title>`, where adding a game puts it. A game's language, and which button is Enter, go by where it was sold, unless the menu says otherwise. Tilting comes from the device's own sensors.
