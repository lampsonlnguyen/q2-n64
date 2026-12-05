#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Draws art/icon.png (52 px) and art/icon-40.png (40 px), which Q2 Pod shows for the app where it
shows card apps' icons: an original design, after PSX Emu's tools/icon.py, in its flat style: a
grey cartridge on the console's charcoal, its label the controller's four button colours.
No console maker's marks.

    python3 tools/icon.py
"""
from PIL import Image, ImageDraw

STRIPES = [(224, 36, 36), (243, 195, 0), (18, 154, 67), (31, 71, 184)]


def icon(size):
    s = 4 * size  # drawn large, then scaled down for smooth edges
    im = Image.new('RGBA', (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, s - 1, s - 1], radius=s // 5, fill=(36, 37, 42, 255))
    # the cartridge: wider than tall, round shoulders, its foot stepping in
    l, r, t, b = int(s * 0.16), int(s * 0.84), int(s * 0.22), int(s * 0.80)
    step = int(s * 0.05)
    d.rounded_rectangle([l, t, r, b - step * 2], radius=int(s * 0.09), fill=(178, 180, 186, 255))
    d.rectangle([l + step, b - step * 3, r - step, b], fill=(178, 180, 186, 255))
    # its side panels' seams
    for x in (int(s * 0.27), int(s * 0.73)):
        d.rectangle([x, t + int(s * 0.07), x + max(2, s // 90), b - step * 3], fill=(140, 142, 148, 255))
    # the label: the four colours side by side
    lx0, lx1, ly0, ly1 = int(s * 0.31), int(s * 0.69), int(s * 0.28), int(s * 0.66)
    w = (lx1 - lx0) / 4
    for i, c in enumerate(STRIPES):
        d.rectangle([int(lx0 + i * w), ly0, int(lx0 + (i + 1) * w) - 1, ly1], fill=c + (255,))
    return im.resize((size, size), Image.LANCZOS)


icon(52).save('art/icon.png')
icon(40).save('art/icon-40.png')
print('art/icon.png, art/icon-40.png')
