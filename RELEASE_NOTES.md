N64 0.4.0 for Q2 Pod. This is an early emulator release.

New in 0.4.0:

- **Cover Flow game picker**, as in Pocket Boy and Q2 Pod: browse with the wheel, Previous/Next, a swipe or a controller; Centre, Play/Pause, A or a tap on the middle cover plays. **List** (top right, or a controller's X) switches to a plain list.
- **Covers**: put a `.png`, `.jpg` or `.jpeg` with the ROM's name beside it in `q2-n64/ROMs` (or in `q2-n64/Covers`); games without one show a plain cartridge.
- **Logs on the card** for troubleshooting: `q2-n64/q2-n64.log` (version, startup steps, ROMs found, games opened) and `q2-n64/q2-n64-start.log` (written by the new launcher, `.n64/q2-n64`, which starts the player, `.n64/q2-n64.bin`).
- ROMs left in `.n64/Roms` are listed too.

Since 0.3.0's first run on a Q2: the player starts there (screen, emulator, game list).

Install: unzip `n64.zip` at the card root (it contains `.n64`), replacing the old `.n64`, then copy your own ROMs into `q2-n64/ROMs`. No ROMs are included. Q2 Devices is required for Bluetooth controllers.

Game speed and compatibility on a physical Q2 are not yet measured; expect graphics glitches and game-specific limitations. If something goes wrong, the two logs above say how far the player got. See the README for controls and known limits.
