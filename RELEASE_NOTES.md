N64 0.3.0 for Q2 Pod. This is an early emulator release.

- Native MIPS DaedalusX64 dynamic recompiler and software rasteriser.
- Optimised drawing, dual-core rendering and selectable resolution/frame skipping.
- Bluetooth controllers via Q2 Devices, on-device touch/button controls, save states and in-game saves.
- Optional boot intro video, including an intro packaged with the application if present.
- Automated host and MIPS/QEMU tests, verified SD-card ZIP and version-driven releases.

Install: unzip `n64.zip` at the card root (it contains `.n64`), then copy your own ROMs into `q2-n64/ROMs`. No ROMs are included. Q2 Devices is required for Bluetooth controllers.

Physical Q2 performance and compatibility are not yet verified; expect graphics glitches and game-specific limitations. See the README for controls and known limits.
