# N64

**Storage update:** On-device ROMs now live in `.emuhub/ROMs/n64` and persistent data in `.emuhub/q2-n64/`, even when launched standalone. Run the updated EmuHub first to migrate the earlier root-level ROMs and data folders; retain backups and resolve conflicting files manually. No additional stable release is implied by this source change.

A Nintendo 64 player for the Shanling Q2 running [Q2 Pod](https://github.com/DiamondBond/q2-pod). It appears as **N64** in **Library → Games**.

The emulator core is [DaedalusX64](https://github.com/DaedalusX64/daedalus), the N64 emulator written for the PSP. The PSP's CPU is MIPS, like the Q2's Ingenic X2000, so its dynamic recompiler, which turns N64 MIPS code into native MIPS code, runs on the Q2 with a small patch (`patches/daedalus-q2.patch`). Graphics and audio are high-level emulated, as on the PSP. The Q2 has no 3D GPU, so a software rasteriser draws each frame.

The archive includes no ROMs.

On the Q2, the shared game library is `/mnt/mmc/.emuhub/ROMs/n64`; saves, states, covers and settings remain in `/mnt/mmc/.emuhub/q2-n64`. Legacy standalone and EmuHub files are imported on first launch without replacing existing destination files; originals are retained. Host testing still honors `Q2N64_DATA`. Use the updated EmuHub to migrate earlier root-level data before launching this build.

> **Status: early.** On MIPS under QEMU (`qemu-mipsel -cpu P5600` with the Q2's own libraries), *The Legend of Zelda: Ocarina of Time* (USA) boots through the N64 logo, title screen, file select and name entry into the opening cutscene with the dynarec, and *Super Mario 64* plays: title, intro, the castle grounds, pause, save states and EEPROM saves. The CPU core passes the same CPU test ROMs as Daedalus' interpreter, and a hand-built F3DEX2 display list draws correctly. Nothing has run on a physical Q2 yet; the [speed estimate](#speed) below comes from counting the MIPS instructions the player runs. Turn on **Show speed** in the menu to see the real thing. Expect graphics glitches.

## Install

1. Download `n64.zip` from Releases and unzip it at the card's root. It holds the app in `.n64` and the default title in `.emuhub/q2-n64/title.png`. Extracting manually over an existing installation may replace that title; back it up if customized.
2. Copy your ROMs (`.z64`, `.n64` or `.v64`) into `.emuhub/ROMs/n64` on the card. The folder is created the first time N64 runs, or you can make it yourself.
3. Open **Library → Games → N64**.

N64 needs Q2 Pod's **Devices** app for controllers. The App Store installs it with N64 (`needs=devices`).

## Controls

### With a controller

Pair an Xbox controller (or another Bluetooth Classic gamepad) in **System settings → Bluetooth**. Devices then sends it to N64, and the picture moves to the middle of the screen.

| Controller | N64 |
| --- | --- |
| Left stick | Stick |
| D-pad | D-pad |
| A | A |
| B, X | B |
| Y, LT | Z |
| LB / RB, RT | L / R |
| Right stick | C buttons |
| Menu | Start |
| View | N64's menu (save states, settings) |
| Xbox button, held | Leave the game (as Return) |

### Without a controller

The touch controls show unless a controller is in use: they hide from a controller's first press, and come back when it disconnects or when you touch the screen.


The picture sits at the top of the screen with touch controls below it. The Q2 reports one touch at a time, so the stick and the touch buttons can't be used together; the Q2's own buttons can.

| Q2 | N64 |
| --- | --- |
| Touch and drag on the picture | Stick (centred where you touch) |
| Centre | A |
| Play/Pause | B |
| Previous | Z |
| Next | R |
| Return | Start |
| Wheel | Anticlockwise C-left, clockwise C-right (or steers the stick, see **Wheel** in the menu) |
| Touch L, R, Z, START, C buttons | Those buttons |
| Touch MENU | Opens and closes N64's menu |
| Return, held | Leave (Q2 Pod closes the game) |

## Choosing a game

Games are shown in **Cover Flow** as N64 cartridges, after [slot.](https://slot-cfw.fyi): each
game is a Game Pak with its cover as the label (a game without one gets a label with its name).
Turn the wheel (clockwise moves right), press Previous/Next, swipe, or use a controller's D-pad
or left stick to move through them; press Centre, Play/Pause or A, or tap the middle cartridge,
to play; tap a side cartridge to go to it. **List** at the top right (or a controller's X)
switches to a plain list and back; the choice is remembered.

When you pick a game, its cartridge lifts out of Cover Flow, the console appears, and the
cartridge drops into its slot with a clunk; the power light comes on and the game loads. The
backdrop takes the Q2 Pod theme's colours (its background, Light Mode's paper, and its accent
as a glow behind the console), and the game's name is written in the theme's text colours.
Press any key, tap, or press a controller button to skip to the end; **Cartridge insert** in
the menu turns the animation off and shows plain covers in Cover Flow.

For a game's cover, put a `.png`, `.jpg` or `.jpeg` with the ROM's name beside it, for
example `Super Mario 64.png` beside `Super Mario 64.z64` in `.emuhub/ROMs/n64`, or in
`.emuhub/q2-n64/Covers`. PNGs up to 1024 pixels a side and JPEGs up to 2048 are read (8 MB at most),
resized once and kept in `.emuhub/q2-n64/.cover-cache`. The label shows the top of the cover, where box
art carries its title.

The console and cartridge come from `.n64/slot.q2s`, made from a rendered clip of the console
by `tools/make-slot-scene.py` (the console cut out, the badge's logo blanked, the cartridge with
the place for each label). A `slot.q2s` in `.emuhub/q2-n64` on the card is used instead, to try another;
without either, a drawn console is used.

### Your own title picture

Every build packages `art/title.png` as `.emuhub/q2-n64/title.png` and `.n64/title.png`.
If an app installer extracts only the app folder, N64 copies the bundled title to its shared data
folder on first launch, provided no custom title exists. To customize it, replace
`.emuhub/q2-n64/title.png` or remove it and supply `title.jpg`. The picture is scaled to fit
36 pixels high and 150 wide, using the covers' reader and the same size limits.

## Menu

The wheel (clockwise moves down), Next/Previous, a controller's D-pad or stick, or touch pick a row; Centre or Play/Pause chooses it; Return, MENU or B closes the menu.

- **Save state / Load state / State slot**: ten slots per game, in `.emuhub/q2-n64/SaveStates`.
- **Frame skip**: Off, Auto, Auto ×2, 1 of 2, 2 of 3. Auto skips drawing frames when the game falls behind.
- **Resolution**: Full (320×240), 3/4 (240×180, 56% of the pixels to draw) or Half (160×120, a quarter), stretched to 320×240. Takes effect from the next game you start.
- **Drawing**: Both cores (default), Second core or Same core. The emulation thread queues triangles and drawing threads draw them: with Both cores two threads each draw their own 16-row bands of every triangle (as [Q2-ClassiCube](https://github.com/Carbon-66/Q2-ClassiCube) does), sharing the X2000's two cores with the emulation; with Second core one thread draws everything. Same core draws on the emulation thread. If the Q2 ever freezes with Both cores, try Second core.
- **Screen**: Original (1:1, 320×240) or Large (fills the width). With touch controls, Original is always used.
- **Texture filter**: Sharp (point sampling, faster) or Smooth (bilinear where the game asks for it, as on a real N64). Sharp makes textures seen up close blocky; Smooth costs about 60% more drawing.
- **Wheel**: C-left/C-right, or steering the stick.
- **Show speed**: frames drawn per second and emulation speed (100% is a real N64) in the top corner.
- **Cartridge insert**: On (default) or Off: Cover Flow of cartridges and the insert animation before a game starts, or plain covers and no animation.
- **CPU**: Dynarec (fast, the default) or Interpreter (much slower; for when a game won't run with the dynarec). Takes effect from the next game you start.
- **Quit game**: back to the game list.

In-game saves (EEPROM, SRAM, Flash, Controller Pak) are kept in `.emuhub/q2-n64/SaveGames`.

## Boot intro

The player can open with a short video of your own: put `intro.q2v` in `.emuhub/q2-n64` on the card
and it plays, with sound, each time the player starts. It fills the screen: the picture is scaled
up until it covers all of it and the overhang is cropped, so a 16:9 clip loses about a quarter of
its width at each side (keep what matters in the middle). `--crop-x N` moves the crop N pixels of
the stored picture right (or left, negative): the intro here uses `--crop-x 14`, which keeps
its whole wordmark on screen. Any button, tap or controller press
skips it; delete the file to turn it off. A build tree can also carry one: `intro/intro.q2v`
is packed into `n64.zip` (as `.n64/intro.q2v`) when it's there, and is played when the card
has none of its own. To make one from any video
(on a computer with ffmpeg and Python 3):

```sh
python3 tools/make-intro.py my-clip.mp4 intro.q2v
```

The picture is scaled to fit the 375×320 screen (a 16:9 clip becomes 374×210 with black
above and below) at 30 frames a second, with the sound as 32 kHz stereo; a 4-second clip
is typically 1 to 2 MB. Only use a clip you have the right to copy.

## Limits

- A game runs at most at its own frame rate: Ocarina of Time draws 20 frames a second on a real N64, Super Mario 64 and Mario Kart 64 30. Drawing faster than the game makes frames isn't possible without changing the game.
- Speed on the Q2 itself is estimated, not measured (see [Speed](#speed)).
- High-level emulation: games or scenes that need low-level RSP/RDP emulation (custom microcode, frame-buffer effects) draw wrongly or not at all.
- N64 doubles are kept as single-precision floats, as on the PSP; 64-bit multiplies keep 64 bits, not 128. The few games that depend on these may misbehave.
- ROMs up to 32 MB load into memory; larger ones stream through an 8 MB cache and run slower.
- Programs that draw straight into the frame buffer with the CPU (some homebrew and test ROMs) are shown from RDRAM.

## Speed

Estimated for Ocarina of Time's title sequence (the 3D Hyrule Field flyover), 320×240,
every frame drawn. The player ran under `qemu-mipsel` with QEMU's instruction-counting
plugin, which counts the MIPS instructions each thread runs; the difference between runs
of 600 and 1500 vertical blanks gives instructions per emulated second (60 vertical blanks).
These counts are exact for this binary; turning them into speed needs the X2000's
instructions per clock, which isn't published, so 0.7 to 1.0 at 1.2 GHz is assumed.

| Version | Emulation thread | Drawing |
| --- | --- | --- |
| 0.1 (one drawing thread, per-pixel combiner) | 234 M/s | 1679 M/s on one thread |
| 0.2 (compiled combiner, both cores) | 239 M/s | 396 + 353 M/s on two threads |
| 0.3 (fewer per-pixel lists) | 239 M/s | 376 + 336 M/s; 224 + 197 M/s at 3/4 resolution |

With 0.3 the two cores carry about 0.48 G instructions per emulated second each, roughly
40 to 57% of their time at the assumed rate, so the game should run at full speed (its
own 20 frames a second) with room to spare. A game of similar scenes at 30 frames a second
would need about half as much drawing again: about 0.65 G per core, 55 to 80% at full
resolution, or about 0.45 G at 3/4. A simulated X2000 cache (32 KB L1s, 512 KB L2)
gave the drawing 0.2% L1 data misses, so it's limited by arithmetic, not memory.
Under QEMU on a desktop, frames are checked against the old renderer's to the pixel.

## Building

The Q2 build needs clang 18, ld.lld, and the Q2 sysroot and libc++ that `tools/make-q2-toolchain.sh` (from q2-pico8) builds from GitHub sources and Q2 Pod's `update.tar`: `bash tools/make-q2-toolchain.sh ~/.cache/q2`.

```sh
make deps                       # DaedalusX64 (pinned), patched; glm; zlib headers
make Q2_SYSROOT=... Q2_LIBCXX=...   # dist/n64.zip
```

| Command | Does |
| --- | --- |
| `bash tools/build.sh` | Builds `dist/.n64/q2-n64` (MIPS) |
| `bash tools/package.sh` | Packs `dist/n64.zip` |
| `HOST=1 bash tools/build.sh` | Builds the x86-64 player and `build/host/raster-test` |
| `build/host/raster-test` | Checks the rasteriser: fills, shading, depth, textures, blending (`--bench [--threads [N]]` times it with N drawing threads) |
| `build/host/hle-test` | Runs a hand-built F3DEX2 display list through Daedalus' HLE and checks the picture, at full and half resolution, and with one and two drawing threads |
| `RASTER_TEST=1 bash tools/build.sh` | Also builds `build/q2/raster-test` and `build/q2/hle-test` for the Q2 or `qemu-mipsel` |
| `make check N64_TESTS=... Q2_ROOTFS=...` | Runs [PeterLemon's CPU test ROMs](https://github.com/PeterLemon/N64) on the MIPS build under `qemu-mipsel -cpu P5600` |

GitHub Actions (`.github/workflows/build.yml`) builds the toolchain (cached), the player and `n64.zip`, and runs the host tests, the MIPS tests under `qemu-mipsel` and the CPU test ROMs. Both host and MIPS jobs must pass before publishing. A new `VERSION` on `main`, a matching `v*` tag, or a manual workflow run on `main` with `publish` enabled publishes `n64.zip` as a release. Existing releases are not overwritten.

If N64 doesn't start or misbehaves on the Q2, `.emuhub/q2-n64/q2-n64.log` on the card says how far it got (the run before is `q2-n64-previous.log`): the intro, the ROMs found and where, each game opened and how it ended, and while a game runs a line every 5 s (every 30 s after the first minute) with the VIs and frames so far: if the screen stays black, those say whether the game is running, drawing or stuck.

`tests/fbshim.c` runs the real player (not headless) under `qemu-mipsel` on a fake Q2 panel: `LD_PRELOAD` it with `-E`, and `FB_DUMP=dir` writes the frames shown.

Environment for testing without a Q2: `Q2N64_HEADLESS=1` (no framebuffer), `Q2N64_DATA=dir`, `Q2N64_DUMP=dir` (frames as PPM), `Q2N64_NODYNAREC=1`, `Q2N64_DEBUG=1`, `Q2N64_NOTHREADS=1` (draw on the emulation thread), `Q2N64_WORKERS=0..2` (drawing threads), `Q2N64_NOINTRO=1` (skip the boot intro), `Q2N64_EXIT_AFTER=N` (quit after N vertical blanks, for profiling; with `Q2N64_RAMDUMP=file` also writes RDRAM there, in N64 byte order), and `--rom file` to skip the list.

### How the dynarec runs on the Q2

`patches/daedalus-q2.patch` changes Daedalus' PSP dynarec for MIPS32r2 Linux:

- The code buffers live in an RWX segment of the program, below 0x10000000, so the generated `j`/`jal` reach the program's text.
- The instruction cache is flushed with `cacheflush()` instead of the PSP's privileged `cache` op.
- Linux may clobber `k0`/`k1` at any exception, so the cached load/store base pointers use `s4`/`s5`.
- The program is o32 PIC: every call from generated code and the stubs loads the callee's address into `t9`, and `t9` is no longer a cached register.
- Text is read-only, so `_ReturnFromDynaRecIfStuffToDo` tests the flag instead of being patched in place.
- The stubs reserve the o32 argument area below their saved registers.
- clang-built C code uses `$at` as a scratch register, which the PSP's GCC never did, so `$at` no longer caches N64 registers, and the `CACHE` instruction's call into C drops cached temporaries afterwards. (Before this, Ocarina of Time hung in `osInvalICache` once the OS-function cache file existed.)

## Credits

- [DaedalusX64](https://github.com/DaedalusX64/daedalus) by StrmnNrmn and the DaedalusX64 team (GPL-2.0-or-later).
- The look (a grey title bar with its round button and four stripes, a bar of control hints, Exo 2) after Carbon-66's [PSX Emu](https://github.com/Carbon-66/Q2-PSXEmu), in the N64's colours: the console's charcoal, the controller's grey, its A button's blue, C buttons' yellow, B green and Start red. The face is [Exo 2](https://fonts.google.com/specimen/Exo+2) (SIL OFL 1.1, `fonts/OFL-Exo2.txt`), rendered into `src/SysQ2/font.h` by `tools/font.py`; the icon is drawn by `tools/icon.py`.
- Display, ALSA and input code after [Pocket Boy](https://github.com/SlayTheEarth/q2-boy) (`src/platform.c`), whose font masks (Liberation Sans, SIL OFL) are reused; Cover Flow's covers (`src/SysQ2/cover.c`) are Pocket Boy's `src/cover.c`, with the libjpeg 7 headers it uses (`src/SysQ2/jpeg7`, IJG licence).
- The controller feed is [Q2 Devices](https://github.com/DiamondBond/q2-devices)' `/tmp/q2-devices.pad` protocol.
- `src/SysQ2/crt-q2.c` is Diamond Bond's Q2 start-up code (GPL-2.0-or-later), via q2-pico8.
- Opaque pixels for the Q2's display controller (its top byte is alpha) as in Pocket Boy and [Q2-PSXEmu](https://github.com/Carbon-66/Q2-PSXEmu).
- Drawing in 16-row bands on both cores follows [Q2-ClassiCube](https://github.com/Carbon-66/Q2-ClassiCube)'s software renderer.

## Licence

GPL-2.0-or-later (see `COPYING`).

## Languages

The menus show the language Q2 Pod is set to, in 33 languages. The translations are part of the app; see
[lang/README.md](lang/README.md) to correct one.
