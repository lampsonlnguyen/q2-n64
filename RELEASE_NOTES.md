N64 0.6.0 for Q2 Pod. This is an early emulator release.

New in 0.6.0:

- **Your language.** The menus show the language Q2 Pod is set to, in 33 languages. The translations are part of the app; games keep their own language.
- **Damaged files.** A damaged console scene or intro is refused instead of reading or writing past its picture or sound.

New in 0.5.2:

- **No stripes when a game opens.** Diddy Kong Racing switches its video on before it has drawn anything, and the player showed N64 memory as it stood: a flash of coloured stripes. For a game's first 3 seconds, until it draws its first frame, the screen now stays black. Programs that draw with the CPU (homebrew, test ROMs) show after that.
- **Faster build.** As Carbon-66's PSX Emu builds its core, the CPU core, dynarec, display lists, audio microcode and rasteriser are now compiled at `-O3`, and nothing is built with a stack protector.

New in 0.5.1:

- **The intro's whole wordmark shows.** Filling the screen crops the intro's sides; the crop can now sit off-centre (an intro's `crop_x`, `tools/make-intro.py --crop-x`), and the intro packed with the app moves it right so "NINTENDO 64" is on screen to its end.


New in 0.4.9:

- **Cartridges, after slot.** Cover Flow shows each game as an N64 Game Pak with its cover as the label (a game without one gets a label with its name).
- **Cartridge insert.** Picking a game lifts its cartridge out of Cover Flow and drops it into the console with a clunk; the power light comes on and the game loads. Press any key, tap or press a controller button to skip it; **Cartridge insert** in the in-game menu turns it off (and shows plain covers again).
- **An N64 look**, after Carbon-66's PSX Emu: a grey title bar with an X to leave, the game count and the controller's four colours, a bar of control hints at the foot (Centre Play, wheel Browse, List/Covers, which a tap switches), the Exo 2 face throughout, the chosen row in the A button's blue, and an app icon.
- **A title picture** in the title bar: the release installs a default `title.png` into `.emuhub/q2-n64` (never over one already there); replace it with your own PNG (transparent, about 160 × 128) or JPEG.
- **The intro fills the screen**: scaled up to cover the whole display, its sides cropped, with no black bars.
- **In your theme's colours.** The backdrop behind the console takes the Q2 Pod theme's background (Light Mode's paper too) with its accent as a glow, and the game's name its text colours.

New in 0.4.7:

- **Installs from Emu Hub.** `.n64/q2-n64` is the player itself again, not a start-up script that ran `.n64/q2-n64.bin`: Emu Hub accepts only a MIPS program there (it stopped at 85% with "Install failed"). Its start-up notes are no longer written to `q2-n64-start.log`; `q2-n64.log` still records each run. Updating a copy you installed by hand leaves a stray `q2-n64.bin` in `.n64`, which you can delete.

New in 0.4.6:

- **No garbage between scenes.** When a game paused drawing to load (half a second or more without display lists), the player read the screen straight from N64 memory, as it does for games drawn by the CPU. A 3D game's frames are drawn by the player itself, not into that memory, so it held leftovers: coloured stripes between scenes. A game that has drawn with display lists now keeps its last frame up through a load, as on a real N64.
- **Fewer gaps in the sound.** The audio device now buffers 160 ms instead of 90 ms, enough to ride out the slow moments when a game changes scenes (new code to recompile, data to unpack).
- The log's heartbeat now says how often the sound ran dry and how many samples were dropped, so any remaining gaps show up there.

New in 0.4.5:

- **No garbage when a game starts.** While a game boots, or between scenes, it often blanks the TV (libultra's osViBlack, or the video interface not set up yet) while its frame buffer still holds leftover memory. The player showed that buffer anyway, so a second of coloured stripes appeared before the game; a blanked screen now shows black, as on a real N64.

New in 0.4.4:

- **Clear of the round corners.** The Q2's glass has corners about 80 px round; the touch MENU button, the C buttons, Cover Flow's title and List button, the speed readout and the menus' titles and rows now sit inside them.
- **Touch controls hide while you use a controller.** A Bluetooth controller (through Q2 Devices) hides them from its first press, and they stay hidden while it lies idle; they come back when it disconnects, or when you touch the screen, until the controller is used again.

New in 0.4.3:

- **The picture shows on the Q2.** The Q2's display controller reads each pixel's top byte as alpha, and 0 shows black: only the covers (drawn opaque) appeared, while the intro, game titles, menus and the games themselves were black, though games were running at full speed. Every pixel sent to the panel is now opaque, as Pocket Boy and Q2-PSXEmu do.
- **Game sound on the Q2.** The audio device now runs at a standard rate (48 kHz, else 44.1 or 32 kHz) and each game's own rate is resampled to it; the Q2 refuses rates such as Mario Kart 64's 26,807 Hz. The intro's left and right channels are no longer swapped.
- The log records the panel's layout at startup, and with each game heartbeat how many frames went to the screen and how long the slowest page flip took.

New in 0.4.2:

- **Game sound on the Q2**: a game's sample rate (Mario Kart 64's 26,807 Hz, say) now reopens the audio device; setting it on the already-open device failed on the Q2 ("Could not configure game audio"), so games ran silent.

New in 0.4.1:

- The dynarec's code buffers are now mapped executable explicitly (a fresh read-write-execute mapping), instead of relying on how the kernel maps an empty program segment. On a Q2 that could leave recompiled code unable to run, a likely cause of a black screen when a game starts.
- **CPU** in the in-game menu: Dynarec (default) or Interpreter, much slower, as a fallback if a game won't run.
- While a game runs, `q2-n64/q2-n64.log` gets a heartbeat every 5 s (VIs, frames drawn, where the CPU is), so a black screen can be told apart: running, drawing, or stuck.

From 0.4.0: the Cover Flow game picker. A game's cover is a `.png` or `.jpg` with exactly the ROM's name beside it in `q2-n64/ROMs` (`Super Mario 64.png` for `Super Mario 64.z64`) or in `q2-n64/Covers`.

Install: unzip `n64.zip` at the card root (it contains `.n64`), replacing the old `.n64`, then copy your own ROMs into `q2-n64/ROMs`. No ROMs are included. Q2 Devices is required for Bluetooth controllers.

Game speed and compatibility on a physical Q2 are not yet measured; expect graphics glitches. If something goes wrong, `q2-n64/q2-n64.log` and `q2-n64/q2-n64-start.log` say how far the player got.
