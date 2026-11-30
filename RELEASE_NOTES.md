N64 0.4.2 for Q2 Pod. This is an early emulator release.

New in 0.4.2:

- **Game sound on the Q2**: a game's sample rate (Mario Kart 64's 26,807 Hz, say) now reopens the audio device; setting it on the already-open device failed on the Q2 ("Could not configure game audio"), so games ran silent.

New in 0.4.1:

- The dynarec's code buffers are now mapped executable explicitly (a fresh read-write-execute mapping), instead of relying on how the kernel maps an empty program segment. On a Q2 that could leave recompiled code unable to run, a likely cause of a black screen when a game starts.
- **CPU** in the in-game menu: Dynarec (default) or Interpreter, much slower, as a fallback if a game won't run.
- While a game runs, `q2-n64/q2-n64.log` gets a heartbeat every 5 s (VIs, frames drawn, where the CPU is), so a black screen can be told apart: running, drawing, or stuck.

From 0.4.0: the Cover Flow game picker. A game's cover is a `.png` or `.jpg` with exactly the ROM's name beside it in `q2-n64/ROMs` (`Super Mario 64.png` for `Super Mario 64.z64`) or in `q2-n64/Covers`.

Install: unzip `n64.zip` at the card root (it contains `.n64`), replacing the old `.n64`, then copy your own ROMs into `q2-n64/ROMs`. No ROMs are included. Q2 Devices is required for Bluetooth controllers.

Game speed and compatibility on a physical Q2 are not yet measured; expect graphics glitches. If something goes wrong, `q2-n64/q2-n64.log` and `q2-n64/q2-n64-start.log` say how far the player got.
