#!/usr/bin/env python3
"""Runs PeterLemon's N64 CPU/COP1 test ROMs (github.com/PeterLemon/N64) in the MIPS
player under qemu-mipsel and reads the PASS/FAIL column of each result screen.

    python3 -I tests/cpu_tests.py PLAYER ROOTFS N64_CHECKOUT [seconds]

PLAYER is dist/.n64/q2-n64, ROOTFS the Q2 firmware root (for its libraries), or
"-" to run a host build (build/host/q2-n64-host) directly.
A test fails if its result column (right of x=512 on the 640x480 screen) shows
any red FAIL marks, or shows no green PASS marks at all."""
import glob, os, subprocess, sys, tempfile

player, rootfs, checkout = sys.argv[1:4]
seconds = int(sys.argv[4]) if len(sys.argv) > 4 else 25
pattern = os.environ.get("TESTS", "CPUTest/CPU/*/*.N64,CPUTest/CP1/*/*.N64")
roms = sorted(p for pat in pattern.split(",") for p in glob.glob(os.path.join(checkout, pat)))

def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    parts = data.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

failures = 0
for rom in roms:
    with tempfile.TemporaryDirectory() as tmp:
        dump = os.path.join(tmp, "fb.ppm")
        env = dict(os.environ, Q2N64_HEADLESS="1", Q2N64_DATA=tmp, Q2N64_FBDUMP=dump)
        try:
            cmd = [player, "--rom", rom] if rootfs == "-" else ["qemu-mipsel", "-cpu", "P5600", "-L", rootfs, player, "--rom", rom]
            subprocess.run(cmd,
                           env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=seconds)
        except subprocess.TimeoutExpired:
            pass
        subprocess.run(["pkill", "-9", "-f", "q2-n64.*" + os.path.basename(rom)], stderr=subprocess.DEVNULL)
        name = os.path.relpath(rom, checkout)
        if not os.path.exists(dump):
            print(f"NOFRAME {name}"); failures += 1; continue
        w, h, px = read_ppm(dump)
        red = green = 0
        x0 = w * 4 // 5
        for y in range(h // 24, h):
            for x in range(x0, w):
                i = (y * w + x) * 3
                r, g, b = px[i], px[i + 1], px[i + 2]
                if r > 100 and g < 60 and b < 60: red += 1
                if g > 100 and r < 60 and b < 60: green += 1
        ok = red == 0 and green > 0
        failures += not ok
        print(f"{'PASS' if ok else 'FAIL'} {name} (green {green}, red {red})", flush=True)
print(f"{len(roms) - failures}/{len(roms)} passed")
sys.exit(1 if failures else 0)
