"""Generates the myobs logo and writes it everywhere OBS uses its logo.

Design: plain black and white, close to the OBS logo. A black disc with a
thin white ring and three white "comma" blades swirling around the centre
(like OBS), but turned 30 degrees and spinning the other way so it reads as
myobs at a glance. No gradients, no colour.

Tray: active (streaming/recording) is the inverted logo (white disc, black
blades), paused is the logo in grey.

Run:  python myobs\\scripts\\make_logo.py [--preview out.png]
Needs Pillow and numpy.
"""

import math
import os
import sys

import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
S = 1024  # master render size
SS = 2    # supersampling factor

ROTATE_DEG = 30.0  # turn relative to the OBS layout
MIRROR = True      # swirl the other way

# geometry in units of the logo radius (shared with make_logo_svg.py)
DISC_R = 0.985
RING_R, RING_HALF_W = 0.875, 0.055
BLADE_GAP_R = 0.78             # blades stay inside this radius
BODY_DIST, BODY_R = 0.38, 0.315
BITE_DIST, BITE_R, BITE_TURN_DEG = 0.43, 0.275, 40.0


def coverage(d, aa):
    """Coverage from a signed distance in pixels (positive = inside)."""
    return np.clip(d / aa + 0.5, 0.0, 1.0)


def shapes(size):
    """Returns (disc, ring, blades) coverage masks."""
    n = size * SS
    y, x = np.mgrid[0:n, 0:n].astype(float)
    c = n / 2.0
    px = n / 2.0  # pixels per unit
    u = (x + 0.5 - c) / px
    v = (y + 0.5 - c) / px
    if MIRROR:
        u = -u
    r = np.hypot(u, v)
    aa = 1.0 * SS

    disc = coverage((DISC_R - r) * px, aa)
    ring = coverage((RING_HALF_W - np.abs(r - RING_R)) * px, aa)

    # Three commas: a big white disc with a smaller black disc bitten out of
    # it, offset along the swirl direction, so each blade is a thick crescent.
    blades = np.zeros_like(r)
    for i in range(3):
        th = math.radians(-90 + ROTATE_DEG + i * 120)
        bx, by = BODY_DIST * math.cos(th), BODY_DIST * math.sin(th)
        # bite: shifted towards the next blade (clockwise) and slightly in
        tb = th + math.radians(BITE_TURN_DEG)
        cx, cy = BITE_DIST * math.cos(tb), BITE_DIST * math.sin(tb)
        d_body = BODY_R - np.hypot(u - bx, v - by)
        d_bite = np.hypot(u - cx, v - cy) - BITE_R
        d = np.minimum(d_body, d_bite)
        d = np.minimum(d, BLADE_GAP_R - r)  # keep a black gap inside the ring
        blades = np.maximum(blades, coverage(d * px, aa))

    def down(m):
        return m.reshape(size, SS, size, SS).mean(axis=(1, 3))

    return down(disc), down(ring), down(blades)


def render(size=S, fg=255, bg=0):
    disc, ring, blades = shapes(size)
    white = np.clip(ring + blades, 0, 1)
    lum = bg + (fg - bg) * white
    rgb = np.repeat(lum[..., None], 3, axis=2)
    out = np.dstack([rgb, disc * 255]).clip(0, 255).astype(np.uint8)
    return Image.fromarray(out, "RGBA")


def sized(master, n):
    return master.resize((n, n), Image.LANCZOS)


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "--preview":
        im = render(512)
        sheet = Image.new("RGBA", (512 * 3 + 40, 552), (120, 120, 120, 255))
        sheet.alpha_composite(im, (10, 20))
        sheet.alpha_composite(render(512, fg=0, bg=255), (532, 20))
        for i, n in enumerate((16, 24, 32, 48, 64, 128)):
            sheet.alpha_composite(sized(render(S), n), (1060 + (i % 2) * 140, 20 + (i // 2) * 170))
        sheet.save(sys.argv[2])
        return

    master = render(S)
    out = lambda *p: os.path.join(ROOT, *p)

    os.makedirs(out("myobs", "branding"), exist_ok=True)
    master.save(out("myobs", "branding", "myobs-logo-1024.png"))

    # App icon (window icon, about box, tray fallback)
    sized(master, 256).save(out("frontend", "forms", "images", "obs.png"))

    # Windows exe / installer icons (small sizes rendered directly, sharper)
    ico_sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    for ico in [out("frontend", "cmake", "windows", "obs-studio.ico"),
                out("cmake", "bundle", "windows", "obs-studio.ico"),
                out("plugins", "obs-vst3", "cmake", "windows", "obs-studio.ico")]:
        sized(master, 256).save(ico, sizes=ico_sizes)

    # Linux icons
    for n in (128, 256, 512):
        sized(master, n).save(out("frontend", "cmake", "linux", "icons", f"obs-logo-{n}.png"))

    # macOS app icon (asset catalog + legacy icns)
    appicon = out("frontend", "cmake", "macos", "Assets.xcassets", "AppIcon.appiconset")
    for n in (16, 32, 128, 256, 512):
        sized(master, n).save(os.path.join(appicon, f"icon_{n}x{n}.png"))
        sized(master, n * 2).save(os.path.join(appicon, f"icon_{n}x{n}@2x.png"))
    master.save(out("cmake", "macos", "resources", "AppIcon.icns"))

    # Tray: active = inverted, paused = grey
    sized(render(S, fg=0, bg=255), 256).save(out("frontend", "forms", "images", "tray_active.png"))
    sized(render(S, fg=200, bg=70), 256).save(out("frontend", "forms", "images", "obs_paused.png"))

    print("logo written")


if __name__ == "__main__":
    main()
