"""Generates the myobs logo and writes it everywhere OBS uses its logo.

Design: a dark rounded tile with a teal gradient ring, three curved
"aperture" blades swirling around the centre (a nod to the OBS swirl, but
sharper and in myobs colours) and a red "live" dot in the middle.

Run:  python myobs\\scripts\\make_logo.py
Needs Pillow and numpy.
"""

import math
import os

import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
S = 1024  # master render size, downsampled for anti-aliasing

TEAL_DARK = np.array([0x0B, 0x6F, 0x6B], float)
TEAL = np.array([0x14, 0xAD, 0xA6], float)
CYAN = np.array([0x4F, 0xD1, 0xC9], float)
WHITE = np.array([0xF2, 0xFB, 0xFA], float)
RED = np.array([0xE0, 0x3A, 0x4A], float)
RED_HOT = np.array([0xFF, 0x7A, 0x85], float)
BG_TOP = np.array([0x22, 0x26, 0x2E], float)
BG_BOT = np.array([0x0B, 0x0C, 0x10], float)


def smooth(edge_dist, aa=1.5):
    """Coverage from a signed distance (positive = inside)."""
    return np.clip(edge_dist / aa + 0.5, 0.0, 1.0)


def over(dst_rgb, dst_a, src_rgb, src_a):
    a = src_a[..., None]
    out_rgb = src_rgb * a + dst_rgb * (1 - a)
    out_a = src_a + dst_a * (1 - src_a)
    return out_rgb, out_a


def render(size=S, tile=True, live=False):
    y, x = np.mgrid[0:size, 0:size].astype(float)
    c = size / 2.0
    u = (x - c) / (size / 2.0)  # -1..1
    v = (y - c) / (size / 2.0)
    r = np.hypot(u, v)
    ang = np.arctan2(v, u)
    px = size / 2.0  # pixels per unit

    rgb = np.zeros((size, size, 3))
    alpha = np.zeros((size, size))

    # Rounded tile (superellipse) with vertical gradient
    if tile:
        n = 5.0
        se = (np.abs(u / 0.94) ** n + np.abs(v / 0.94) ** n) ** (1 / n)
        tile_a = smooth((1 - se) * px * 0.94)
        t = np.clip((v + 1) / 2, 0, 1)[..., None]
        tile_rgb = BG_TOP * (1 - t) + BG_BOT * t
        rgb, alpha = over(rgb, alpha, tile_rgb, tile_a)
        # thin teal rim light at the top edge
        rim = smooth((1 - se) * px * 0.94) * (1 - smooth((1 - se) * px * 0.94 - 6))
        rim *= np.clip(-v * 1.2, 0, 1) * 0.55
        rgb, alpha = over(rgb, alpha, np.broadcast_to(TEAL, rgb.shape), rim * tile_a)

    # Outer ring with angular gradient
    ring_r, ring_w = 0.74, 0.085
    ring_a = smooth((ring_w / 2 - np.abs(r - ring_r)) * px)
    k = (np.sin(ang - 2.2) + 1) / 2
    lo, hi = (RED * 0.6, RED_HOT) if live else (TEAL_DARK, CYAN)
    ring_rgb = lo[None, None] * (1 - k[..., None]) + hi[None, None] * k[..., None]
    rgb, alpha = over(rgb, alpha, ring_rgb, ring_a)

    # Ring glow
    glow = np.exp(-((r - ring_r) ** 2) / (2 * 0.05 ** 2)) * 0.35
    rgb, alpha = over(rgb, alpha, np.broadcast_to(RED if live else TEAL, rgb.shape), glow * (1 - ring_a))

    # Three aperture blades: crescent = inside circle A and outside circle B
    blades_a = np.zeros_like(r)
    for i in range(3):
        th = -math.pi / 2 + i * 2 * math.pi / 3
        ca = (0.20 * math.cos(th), 0.20 * math.sin(th))
        cb = (0.20 * math.cos(th + 0.95) * 1.35, 0.20 * math.sin(th + 0.95) * 1.35)
        ra, rb = 0.40, 0.36
        da = ra - np.hypot(u - ca[0], v - ca[1])
        db = np.hypot(u - cb[0], v - cb[1]) - rb
        inside = np.minimum(da, db)
        inside = np.minimum(inside, 0.60 - r)  # keep inside the ring
        inside = np.minimum(inside, r - 0.19)  # gap around the live dot
        blades_a = np.maximum(blades_a, smooth(inside * px))
    t = np.clip((u + v + 1.2) / 2.4, 0, 1)[..., None]
    blade_rgb = WHITE * (1 - t) + CYAN * t
    rgb, alpha = over(rgb, alpha, blade_rgb, blades_a)

    # Red live dot with soft glow
    dot_r = 0.13
    dot_glow = np.exp(-(r ** 2) / (2 * 0.16 ** 2)) * 0.55
    rgb, alpha = over(rgb, alpha, np.broadcast_to(RED, rgb.shape), dot_glow * (1 - blades_a))
    dot_a = smooth((dot_r - r) * px)
    hk = np.clip(1 - np.hypot(u + 0.04, v + 0.04) / dot_r, 0, 1)[..., None]
    dot_rgb = RED * (1 - hk) + RED_HOT * hk
    rgb, alpha = over(rgb, alpha, dot_rgb, dot_a)

    out = np.dstack([np.clip(rgb, 0, 255), np.clip(alpha * 255, 0, 255)]).astype(np.uint8)
    return Image.fromarray(out, "RGBA")


def sized(master, n):
    return master.resize((n, n), Image.LANCZOS)


def main():
    master = render(S)
    out = lambda *p: os.path.join(ROOT, *p)

    os.makedirs(out("myobs", "branding"), exist_ok=True)
    master.save(out("myobs", "branding", "myobs-logo-1024.png"))

    # App icon (window icon, about box, tray fallback)
    sized(master, 256).save(out("frontend", "forms", "images", "obs.png"))

    # Windows exe / installer icons
    ico_sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    for ico in [out("frontend", "cmake", "windows", "obs-studio.ico"),
                out("cmake", "bundle", "windows", "obs-studio.ico")]:
        sized(master, 256).save(ico, sizes=ico_sizes)

    # Linux icons
    for n in (128, 256, 512):
        sized(master, n).save(out("frontend", "cmake", "linux", "icons", f"obs-logo-{n}.png"))

    # Tray icons: active = streaming/recording (red ring), paused = greyed out
    tray = sized(render(S, live=True), 256)
    tray.save(out("frontend", "forms", "images", "tray_active.png"))
    paused = master.copy()
    arr = np.array(paused).astype(float)
    grey = arr[..., :3].mean(axis=2, keepdims=True)
    arr[..., :3] = arr[..., :3] * 0.35 + grey * 0.65
    Image.fromarray(arr.astype(np.uint8), "RGBA").resize((256, 256), Image.LANCZOS).save(
        out("frontend", "forms", "images", "obs_paused.png"))

    print("logo written")


if __name__ == "__main__":
    main()
