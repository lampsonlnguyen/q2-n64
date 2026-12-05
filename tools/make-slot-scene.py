#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds the cartridge-insert scene (art/slot.q2s) from a rendered clip of the console.

    python3 tools/make-slot-scene.py render.gif art/slot.q2s [--preview dir]

The clip is the console seen from the front on a light backdrop, a cartridge seated in it at
--seated (frame index) and lifted clear of it at --lifted. From those two frames:
  plate   the console cut out of the backdrop (cartridge painted out, the badge's logo blanked,
          the power light off) with its shadow on the floor as a darkening, scaled to the
          Q2's 375x320 view: the player draws the backdrop in the Q2 Pod theme's colours;
  cart    the seated cartridge cut out of the backdrop (its foot, hidden in the slot, drawn
          on), with the rectangle where each game's label goes;
  places  where the cartridge sits, the slot line it disappears behind, the power light.
The player pastes the game's cover into the label and composites the rest (Q2Frontend.cpp).

File layout (little-endian):
  "Q2S2", u16 width, u16 height, u32 size, zlib(plate RGBA8888: the console opaque, its shadow
  black at the shadow's strength, the rest clear),
  u16 cart_w, u16 cart_h, u32 size, zlib(cart RGBA8888),
  u16 label x, y, w, h (in the cart), i16 seated x, y, u16 slot_y, u16 hover_y,
  u16 light x, y, w, h, u32 reserved.
"""
import argparse
import os
import struct
import zlib

import numpy as np
from PIL import Image
from scipy import ndimage

VIEW_W, VIEW_H = 375, 320


def frames(path):
    im = Image.open(path)
    out = []
    for i in range(getattr(im, 'n_frames', 1)):
        im.seek(i)
        out.append(np.asarray(im.convert('RGB')).astype(np.float32))
    return out


def fill_rows(img, mask):
    """Each masked pixel becomes the straight blend of the nearest unmasked ones left and right."""
    out = img.copy()
    for y in range(img.shape[0]):
        xs = np.where(mask[y])[0]
        if not len(xs):
            continue
        good = np.where(~mask[y])[0]
        if len(good) < 2:
            continue
        for c in range(3):
            out[y, xs, c] = np.interp(xs, good, img[y, good, c])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--seated', type=int, default=0)
    ap.add_argument('--lifted', type=int, default=13)
    ap.add_argument('--preview')
    a = ap.parse_args()
    fr = frames(a.input)
    seated, lifted = fr[a.seated], fr[a.lifted]
    H, W, _ = lifted.shape

    # Regions in the source (640x360): measured on the render.
    cart_box = (215, 0, 425, 117)          # the lifted cartridge, to paint out
    badge_box = (272, 189, 378, 252)       # the badge: its logo is blanked
    light_box = (308, 270, 344, 284)       # the power light
    cut_box = (212, 46, 428, 158)          # the seated cartridge, down to the slot
    slot_src = 158                          # where the seated cartridge goes into the console
    console_src = 140                       # the console's top edge behind the cartridge

    # The plate: the lifted frame with the cartridge painted out.
    plate = lifted.copy()
    x0, y0, x1, y1 = cart_box
    m = np.zeros((H, W), bool)
    m[y0:y1, x0:x1] = True
    plate = fill_rows(plate, m)
    # The badge: anything light or coloured inside it is logo; blend it into the dark glass.
    x0, y0, x1, y1 = badge_box
    sub = plate[y0:y1, x0:x1]
    lum = sub.mean(2)
    sat = sub.max(2) - sub.min(2)
    logo = (lum > 52) | (sat > 22)
    # Keep the badge's own rim (its outline against the console) out of the mask.
    rim = np.zeros_like(logo)
    rim[:4, :] = rim[-4:, :] = True
    rim[:, :8] = rim[:, -8:] = True
    logo &= ~rim
    logo = ndimage.binary_dilation(logo, iterations=2) & ~rim
    plate[y0:y1, x0:x1] = fill_rows(sub, logo)
    # The power light, off: blend it into the console around it.
    x0, y0, x1, y1 = light_box
    sub = plate[y0:y1, x0:x1]
    glow = (sub[..., 0] - sub[..., 2]) > 14
    glow = ndimage.binary_dilation(glow, iterations=1)
    plate[y0:y1, x0:x1] = fill_rows(sub, glow)

    # The cartridge: everything in cut_box that isn't backdrop (above the console) or console.
    x0, y0, x1, y1 = cut_box
    sub = seated[y0:y1, x0:x1]
    lum = sub.mean(2)
    back = np.zeros(sub.shape[:2], bool)
    for y in range(sub.shape[0]):
        # The backdrop is light; past the console's top edge the console is dark: the cartridge
        # is the run of mid greys (and the label's colours) between them.
        row = lum[y]
        far = (row > 196) | (row < 96)
        back[y] = far
    solid = ~back
    solid = ndimage.binary_opening(solid, iterations=1)
    solid = ndimage.binary_fill_holes(solid)
    # Keep the largest piece and make each row one span (the cartridge's sides are straight).
    lab, n = ndimage.label(solid)
    if n:
        sizes = ndimage.sum(solid, lab, range(1, n + 1))
        solid = lab == (1 + int(np.argmax(sizes)))
    spans = []
    for y in range(solid.shape[0]):
        xs = np.where(solid[y])[0]
        spans.append((xs.min(), xs.max()) if len(xs) else None)
    # From the console's top edge down, the cartridge's sides read badly against it: hold its
    # width just above the console (the sides are straight there).
    above = console_src - 3 - y0
    widest = spans[above]
    for y in range(above, solid.shape[0]):
        spans[y] = widest
    top = next(i for i, s in enumerate(spans) if s)
    cart_h_src = (slot_src - y0) - top
    # The label: the red-topped panel in the middle, found by its colours.
    region = sub[top:top + cart_h_src]
    sat = region.max(2) - region.min(2)
    cols = np.where((sat > 40).mean(0) > 0.3)[0]
    rows = np.where((sat > 40).mean(1) > 0.3)[0]
    lx0, lx1, ly0 = int(cols.min()) - 1, int(cols.max()) + 2, int(rows.min()) - 1
    # The whole cartridge, as tall as a Game Pak is for its width (116 x 75 mm, 19 mm of it hidden
    # in the slot here): what the photo shows down to just above the console's edge, then the
    # rest rebuilt from the shell just above that, averaged so the GIF's dither doesn't streak,
    # with the label's columns in the shell's grey; the sides step in for the last rows.
    full = int(round((widest[1] - widest[0]) * 75 / 116 * 1.25))
    keep = (console_src - 3 - y0) - top
    cart = np.zeros((full, x1 - x0, 4), np.float32)
    for y in range(keep):
        s_ = spans[top + y]
        if s_:
            cart[y, s_[0]:s_[1] + 1, :3] = sub[top + y, s_[0]:s_[1] + 1]
            cart[y, s_[0]:s_[1] + 1, 3] = 255
            cart[y, s_[0], 3] = cart[y, s_[1], 3] = 128   # soft edges
    shell = sub[top + keep - 8:top + keep].mean(0)        # one smooth row of the shell
    panel = sub[top + keep - 8:top + keep, lx0 - 9:lx0 - 3].mean((0, 1))
    shell[lx0:lx1] = panel
    l, r = widest
    for y in range(keep, full):
        inset = 0 if y < full - 9 else 6
        cart[y, l + inset:r + 1 - inset, :3] = shell[l + inset:r + 1 - inset]
        cart[y, l + inset:r + 1 - inset, 3] = 255
        cart[y, l + inset, 3] = cart[y, r - inset, 3] = 128
        if y == full - 10:                                   # the step's edge, catching light
            cart[y, l:r + 1, :3] = np.minimum(cart[y, l:r + 1, :3] * 0.8, 255)
    label = (lx0, ly0, lx1 - lx0, full - 16 - ly0)

    # The console cut out: everything well darker than the backdrop, holes (the light ports)
    # filled, the largest piece. The backdrop under it is estimated from what's round it, and
    # what's darker than that outside the console is its shadow.
    lum = plate.mean(2)
    console = ndimage.binary_closing(lum < 150, iterations=3)
    console = ndimage.binary_fill_holes(console)
    # The floor seen between the feet is enclosed too: below the ports, light is floor.
    floor = (lum > 140) & (np.arange(H)[:, None] > 290)
    console &= ~ndimage.binary_dilation(floor, iterations=1)
    lab_c, n = ndimage.label(console)
    sizes = ndimage.sum(console, lab_c, range(1, n + 1))
    console = lab_c == (1 + int(np.argmax(sizes)))
    console = ndimage.binary_erosion(console, iterations=1)    # no backdrop in its edge
    outside = ~ndimage.binary_dilation(console, iterations=6)
    w = ndimage.gaussian_filter(outside.astype(np.float32), 30)
    bg = ndimage.gaussian_filter(np.where(outside, lum, 0), 30) / np.maximum(w, 1e-3)
    shadow = np.clip((bg - lum) / np.maximum(bg, 1), 0, 1) * 1.3
    shadow = ndimage.gaussian_filter(np.where(console, 0, shadow), 2)
    shadow[shadow < 0.04] = 0
    shadow = np.minimum(shadow, 0.75)
    rgba = np.zeros((H, W, 4), np.float32)
    rgba[console, :3] = plate[console]
    rgba[console, 3] = 255
    out_shadow = ~console
    rgba[out_shadow, 3] = shadow[out_shadow] * 255   # black at that strength

    # Everything to the view: scale s, the console centred, its feet clear of the corners.
    s = 0.70
    crop_x = (W - VIEW_W / s) / 2
    top_y = VIEW_H - H * s                  # the plate sits at the bottom; the backdrop above it is extended
    def sx(x): return (x - crop_x) * s
    def sy(y): return y * s + top_y

    # Scaled premultiplied, so no backdrop bleeds into the edges.
    size = (round(W * s), round(H * s))
    cover = rgba[..., 3] / 255
    pre = [np.asarray(Image.fromarray((rgba[..., i] * cover).astype(np.float32), 'F').resize(size, Image.LANCZOS)) for i in range(3)]
    alpha = np.asarray(Image.fromarray(rgba[..., 3].astype(np.float32), 'F').resize(size, Image.LANCZOS))
    alpha = np.clip(alpha, 0, 255)
    rgb = np.stack(pre, -1) / np.maximum(alpha[..., None] / 255, 1e-3)
    small = np.dstack([np.clip(rgb, 0, 255), alpha])
    plate_out = np.zeros((VIEW_H, VIEW_W, 4), np.float32)
    off_x, t = round(-crop_x * s), round(top_y)
    sx0, dx0 = max(0, -off_x), max(0, off_x)
    wcopy = min(size[0] - sx0, VIEW_W - dx0)
    hcopy = min(size[1], VIEW_H - t)
    plate_out[t:t + hcopy, dx0:dx0 + wcopy] = small[:hcopy, sx0:sx0 + wcopy]

    cw, ch = round(cart.shape[1] * s), round(cart.shape[0] * s)
    rgb = Image.fromarray(cart[..., :3].clip(0, 255).astype(np.uint8)).resize((cw, ch), Image.LANCZOS)
    alpha = Image.fromarray(cart[..., 3].clip(0, 255).astype(np.uint8)).resize((cw, ch), Image.LANCZOS)
    cart_out = np.dstack([np.asarray(rgb), np.asarray(alpha)])
    lab = tuple(round(v * s) for v in label)
    seat = (round(sx(x0 + 0)), round(sy(y0 + top)))
    slot = round(sy(slot_src))
    console_top = round(sy(console_src))
    hover = console_top - ch - 10
    light = (round(sx(light_box[0])), round(sy(light_box[1])), round((light_box[2] - light_box[0]) * s), round((light_box[3] - light_box[1]) * s))

    with open(a.output, 'wb') as f:
        f.write(b'Q2S2' + struct.pack('<HH', VIEW_W, VIEW_H))
        z = zlib.compress(np.rint(plate_out).astype(np.uint8).tobytes(), 9)
        f.write(struct.pack('<I', len(z)) + z)
        f.write(struct.pack('<HH', cw, ch))
        z = zlib.compress(cart_out.astype(np.uint8).tobytes(), 9)
        f.write(struct.pack('<I', len(z)) + z)
        f.write(struct.pack('<HHHH', *lab))
        f.write(struct.pack('<hhHH', seat[0], seat[1], slot, max(0, hover)))
        f.write(struct.pack('<HHHH', *light))
        f.write(struct.pack('<I', 0))
    print(f'{a.output}: {os.path.getsize(a.output)} bytes; cart {cw}x{ch}, label {lab}, seated {seat}, slot {slot}, hover {hover}, light {light}')

    if a.preview:
        os.makedirs(a.preview, exist_ok=True)
        Image.fromarray(np.rint(plate_out).astype(np.uint8), 'RGBA').save(os.path.join(a.preview, 'plate.png'))
        Image.fromarray(cart_out.astype(np.uint8), 'RGBA').save(os.path.join(a.preview, 'cart.png'))


if __name__ == '__main__':
    main()
