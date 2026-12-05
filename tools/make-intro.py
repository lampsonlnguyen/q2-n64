#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Converts a video into a boot intro for the N64 player: q2-n64/intro.q2v on the card.

    python3 tools/make-intro.py clip.mp4 intro.q2v [--fps 30] [--rate 32000]

Needs ffmpeg. The picture is scaled to fit the Q2's 375x320 view (keeping its shape) and
kept as RGB565; each frame is XORed with the one before and zlib-compressed, so whatever
stays still costs almost nothing. The sound becomes 16-bit stereo PCM.

File layout (little-endian):
  "Q2V1", u16 width, u16 height, u16 fps_num, u16 fps_den, u32 frames,
  u32 audio_rate, u16 channels (2), i16 crop_x, u32 audio_frames,
  audio_frames * 4 bytes of PCM, then per frame: u32 size, zlib(RGB565 XOR previous).
"""
import argparse
import json
import struct
import subprocess
import sys
import zlib

VIEW_W, VIEW_H = 375, 320


def probe(path):
    out = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                          'stream=width,height', '-of', 'json', path], capture_output=True, text=True, check=True)
    s = json.loads(out.stdout)['streams'][0]
    return s['width'], s['height']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--fps', type=int, default=30, help='frame rate to store (default 30)')
    ap.add_argument('--rate', type=int, default=32000, help='audio sample rate (default 32000)')
    ap.add_argument('--crop-x', type=int, default=0,
                    help='the player fills the screen and crops what overhangs: move the crop this many '
                         'pixels of the stored picture right (+) or left (-) of the middle')
    a = ap.parse_args()

    sw, sh = probe(a.input)
    scale = min(VIEW_W / sw, VIEW_H / sh)
    w, h = max(2, int(sw * scale) // 2 * 2), max(2, int(sh * scale) // 2 * 2)

    video = subprocess.run(['ffmpeg', '-v', 'error', '-i', a.input, '-vf', f'fps={a.fps},scale={w}:{h}:flags=area',
                            '-pix_fmt', 'rgb565le', '-f', 'rawvideo', '-'], capture_output=True, check=True).stdout
    audio = subprocess.run(['ffmpeg', '-v', 'error', '-i', a.input, '-vn', '-ac', '2', '-ar', str(a.rate),
                            '-f', 's16le', '-'], capture_output=True).stdout
    frame_bytes = w * h * 2
    frames = len(video) // frame_bytes
    if frames == 0:
        sys.exit('no video frames')

    with open(a.output, 'wb') as f:
        f.write(b'Q2V1')
        f.write(struct.pack('<HHHHIIHhI', w, h, a.fps, 1, frames, a.rate, 2, a.crop_x, len(audio) // 4))
        f.write(audio[:len(audio) // 4 * 4])
        prev = bytes(frame_bytes)
        total = 0
        for i in range(frames):
            cur = video[i * frame_bytes:(i + 1) * frame_bytes]
            delta = (int.from_bytes(cur, 'little') ^ int.from_bytes(prev, 'little')).to_bytes(frame_bytes, 'little')
            packed = zlib.compress(delta, 9)
            f.write(struct.pack('<I', len(packed)))
            f.write(packed)
            total += len(packed)
            prev = cur
    print(f'{a.output}: {w}x{h}, {frames} frames at {a.fps} fps, {len(audio) // 4 / a.rate:.1f} s of sound, '
          f'{(total + len(audio)) / 1e6:.1f} MB')


if __name__ == '__main__':
    main()
