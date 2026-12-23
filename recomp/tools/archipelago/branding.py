#!/usr/bin/env python3
# Copyright (C) 2026 HALBERD contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Archipelago edition's logo and icon, made from HALBERD's own.

usage: branding.py DynaPuff-Bold.ttf HALBERD-logo.png HALBERD-icon.png

Writes assets/halberd-archipelago-logo.png, assets/halberd-archipelago-icon.png,
dist/halberd-recomp.png, dist/halberd-archipelago.ico and src/app_icon_pixels.hpp. Needs Pillow, numpy, scipy.
"""
import math
import pathlib
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage as nd

ROOT = pathlib.Path(__file__).resolve().parents[3]
SPHERES = ["F08A96", "96E696", "E696F0", "F5AA82", "8C9BEB", "F5E68C"]  # as ap_game.cpp's items


def rgb(h):
    return np.array([int(h[i:i + 2], 16) for i in (0, 2, 4)], float)


def over(dst, color, alpha):
    """color (h,w,3 or 3) with alpha (h,w 0-1) over dst (h,w,4 floats 0-1 alpha)."""
    a0 = dst[..., 3]
    a = alpha + a0 * (1 - alpha)
    c = np.broadcast_to(color, dst.shape[:2] + (3,))
    dst[..., :3] = np.where(a[..., None] > 0,
                            (c * alpha[..., None] + dst[..., :3] * (a0 * (1 - alpha))[..., None]) / np.maximum(a, 1e-6)[..., None], 0)
    dst[..., 3] = a


def word(text, font_path, size, spacing, s):
    """The letters' mask, each a little turned and shifted as in the logo."""
    font = ImageFont.truetype(font_path, size * s)
    tilt, rise = [-3, 3, -2, 4, 0, -3, 2, -4, 3, -2, 3], [2, -2, 1, -3, 2, -1, 3, -2, 1, -2, 2]
    widths = [font.getlength(c) for c in text]
    pad = 40 * s
    w = int(sum(widths) + spacing * s * (len(text) - 1)) + 2 * pad
    h = size * s + 2 * pad
    mask = np.zeros((h, w))
    x = float(pad)
    for i, c in enumerate(text):
        im = Image.new("L", (w, h))
        ImageDraw.Draw(im).text((x, h / 2 + rise[i % 11] * s), c, font=font, fill=255, anchor="lm")
        im = im.rotate(tilt[i % 11], Image.BICUBIC, center=(x + widths[i] / 2, h / 2))
        mask = np.maximum(mask, np.asarray(im) / 255.0)
        x += widths[i] + spacing * s
    return mask


def styled(mask, s):
    """HALBERD's look: blue letters, a thick yellow edge, a blue rim, a soft glow."""
    out_dist = nd.distance_transform_edt(mask < 0.5)
    in_dist = nd.distance_transform_edt(mask >= 0.5)
    h, w = mask.shape
    y = np.linspace(0, 1, h)[:, None] * np.ones((1, w))
    ramp = np.clip((y - 0.3) / 0.4, 0, 1)[..., None]
    edge = lambda r: np.clip(r * s - out_dist + 0.5, 0, 1)
    img = np.zeros((h, w, 4))
    glow = nd.gaussian_filter(edge(17), 7 * s)
    over(img, np.array([120, 150, 235.0]), glow * 0.55)
    rim = rgb("2A48B4") * (1 - ramp) + rgb("2FA6E4") * ramp
    bevel = np.clip((out_dist / s - 11) / 5, 0, 1)
    rim = rim + (70 * np.sin(bevel * math.pi))[..., None] * 0.6
    over(img, np.clip(rim, 0, 255), edge(16))
    over(img, rgb("FAD21A"), edge(11))
    shade = nd.shift(nd.gaussian_filter(mask, 1.6 * s), (2 * s, 1.5 * s), order=1)
    over(img, rgb("8A6A00"), np.clip(shade - mask, 0, 1) * edge(11) * 0.6)
    fill = rgb("2B55CC") * (1 - ramp) + rgb("27A4EC") * ramp
    light = np.clip(1 - in_dist / (3.2 * s), 0, 1) * (0.5 - (y - 0.5) * 3).clip(-1, 1)
    over(img, np.clip(fill + 55 * light[..., None], 0, 255), mask)
    return img


def to_image(a):
    a = a.copy()
    a[..., 3] *= 255
    return Image.fromarray(a.clip(0, 255).astype("uint8"), "RGBA")


def shrink(im, s):
    a = np.asarray(im).astype(float)
    a[..., :3] *= a[..., 3:] / 255
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    a = a[:h, :w].reshape(h // s, s, w // s, s, 4).mean((1, 3))
    a[..., :3] = np.where(a[..., 3:] > 0, a[..., :3] * 255 / np.maximum(a[..., 3:], 1e-6), 0)
    return Image.fromarray(a.clip(0, 255).astype("uint8"), "RGBA")


def ring(size, s=4):
    """Six lit spheres in a ring."""
    n = size * s
    img = np.zeros((n, n, 4))
    yy, xx = np.mgrid[0:n, 0:n] + 0.5
    r, big = n * 0.172, n * 0.29
    centers = [(n / 2 + big * math.sin(k * math.pi / 3), n / 2 - big * math.cos(k * math.pi / 3)) for k in range(6)]
    for cx, cy in centers:
        over(img, rgb("1B1F4A"), np.clip(r + n * 0.03 - np.hypot(xx - cx, yy - cy), 0, 1))
    for (cx, cy), color in zip(centers, SPHERES):
        dx, dy = (xx - cx) / r, (yy - cy) / r
        z = np.sqrt(np.clip(1 - dx * dx - dy * dy, 0, 1))
        lit = 0.62 + 0.42 * np.clip(-0.4 * dx - 0.6 * dy + 0.69 * z, 0, 1)
        shine = np.clip(-0.35 * dx - 0.5 * dy + 0.79 * z, 0, 1) ** 40 * 90
        over(img, np.clip(rgb(color) * lit[..., None] + shine[..., None], 0, 255), np.clip(r - np.hypot(xx - cx, yy - cy), 0, 1))
    return shrink(to_image(img), s)


def main():
    font, logo_path, icon_path = sys.argv[1:4]
    logo = Image.open(logo_path).convert("RGBA")
    s = 3
    line = shrink(to_image(styled(word("ARCHIPELAGO", font, 84, 5, s), s)), s)
    k = 700 / line.getbbox()[2]
    line = line.resize((round(line.width * k), round(line.height * k)), Image.LANCZOS)
    out = Image.new("RGBA", (logo.width, logo.height + 104))
    out.alpha_composite(logo)
    out.alpha_composite(line, ((logo.width - line.width) // 2, logo.height + 104 - line.height + 14 if line.height < 150 else logo.height - 38))
    out.save(ROOT / "assets/halberd-archipelago-logo.png")

    icon = Image.open(icon_path).convert("RGBA")
    icon.alpha_composite(ring(116), (icon.width - 122, icon.height - 122))
    icon.save(ROOT / "assets/halberd-archipelago-icon.png")
    dist = ROOT / "recomp/dist/halberd-recomp.png"
    icon.resize(Image.open(dist).size, Image.LANCZOS).save(dist)

    icon.save(ROOT / "recomp/dist/halberd-archipelago.ico", sizes=[(n, n) for n in (16, 24, 32, 48, 64, 128, 256)])

    px = np.asarray(icon.resize((64, 64), Image.LANCZOS)).reshape(-1, 4)
    words = ["0x%02X%02X%02X%02X" % (a, r, g, b) for r, g, b, a in px.tolist()]
    hpp = ROOT / "recomp/src/app_icon_pixels.hpp"
    head = hpp.read_text().split("kAppIconPixels[kAppIconSize * kAppIconSize] = {")[0]
    head = head.replace("(assets/halberd-icon.png)", "with Archipelago's six colors\n// (assets/halberd-archipelago-icon.png, by tools/archipelago/branding.py)")
    rows = "\n".join("    " + ", ".join(words[i:i + 8]) + "," for i in range(0, len(words), 8))
    hpp.write_text(head + "kAppIconPixels[kAppIconSize * kAppIconSize] = {\n" + rows + "\n};\n\n} // namespace halberd\n")


if __name__ == "__main__":
    main()
