"""Exact vector SVG of the myobs logo, geometry imported from make_logo.py.

Each blade is (body circle AND gap circle) minus the bite circle; its outline
is built from real circle arcs, so no masks or clip paths are needed (QtSvg
and macOS template icons render plain paths only).

Run:  python myobs\\scripts\\make_logo_svg.py           -> myobs/branding/myobs-logo.svg
      python myobs\\scripts\\make_logo_svg.py --write   -> also the frontend SVG icons
"""

import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_logo as L  # noqa: E402

ROOT = L.ROOT
OUT = os.path.join(ROOT, "myobs", "branding", "myobs-logo.svg")
EPS = 1e-9

# frontend SVGs: (path, variant). "full" = black disc + white glyph,
# "template" = white glyph on transparent (macOS menu bar template icon).
TARGETS = [
    ("frontend/cmake/linux/icons/obs-logo-scalable.svg", "full"),  # Linux/FreeBSD app icon
    ("frontend/forms/images/obs_macos.svg", "template"),           # macOS tray
    ("frontend/forms/images/obs_paused_macos.svg", "paused"),      # macOS tray, paused
    ("frontend/forms/images/tray_active_macos.svg", "active"),     # macOS tray, live (inverted)
]


def f(x):
    s = "%.5f" % x
    s = s.rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def circle_hits(a, b):
    """Angles on circle a where it meets circle b."""
    (ax, ay, ar), (bx, by, br) = a[:3], b[:3]
    d = math.hypot(bx - ax, by - ay)
    if d < EPS or d > ar + br or d < abs(ar - br):
        return []
    base = math.atan2(by - ay, bx - ax)
    c = (ar * ar + d * d - br * br) / (2 * ar * d)
    h = math.acos(max(-1.0, min(1.0, c)))
    return [base - h, base + h]


def inside(p, circ, tol=1e-7):
    x, y, r, keep_in = circ
    d = math.hypot(p[0] - x, p[1] - y) - r
    return d <= tol if keep_in else d >= -tol


def point(c, t):
    return (c[0] + c[2] * math.cos(t), c[1] + c[2] * math.sin(t))


def region_path(circles):
    """SVG path of the intersection of circle constraints (x, y, r, keep_in)."""
    arcs = []
    for i, c in enumerate(circles):
        others = [o for j, o in enumerate(circles) if j != i]
        ts = sorted(t % (2 * math.pi) for o in others for t in circle_hits(c, o))
        if not ts:
            if all(inside(point(c, 0.0), o) for o in others):
                arcs.append((c, 0.0, 2 * math.pi))
            continue
        for k, t0 in enumerate(ts):
            t1 = ts[(k + 1) % len(ts)] + (2 * math.pi if k + 1 == len(ts) else 0)
            if t1 - t0 < EPS:
                continue
            if all(inside(point(c, (t0 + t1) / 2), o) for o in others):
                arcs.append((c, t0, t1))
    # orient: keep_in circles run with increasing angle, holes run backwards
    segs = []
    for c, t0, t1 in arcs:
        segs.append((c, t0, t1) if c[3] else (c, t1, t0))
    parts = []
    while segs:
        c, t0, t1 = segs.pop(0)
        start = point(c, t0)
        d = ["M%s %s" % (f(start[0]), f(start[1]))]
        while True:
            d.append(arc_cmd(c, t0, t1))
            end = point(c, t1)
            if math.dist(end, start) < 1e-6:
                break
            nxt = min(range(len(segs)), key=lambda k: math.dist(point(segs[k][0], segs[k][1]), end))
            c, t0, t1 = segs.pop(nxt)
        parts.append("".join(d) + "Z")
    return "".join(parts)


def arc_cmd(c, t0, t1):
    span = t1 - t0
    if abs(abs(span) - 2 * math.pi) < 1e-9:  # full circle: two halves
        mid = t0 + span / 2
        return arc_cmd(c, t0, mid) + arc_cmd(c, mid, t1)
    x, y = point(c, t1)
    large = 1 if abs(span) > math.pi else 0
    sweep = 1 if span > 0 else 0  # y-down: increasing angle is sweep 1
    return "A%s %s 0 %d %d %s %s" % (f(c[2]), f(c[2]), large, sweep, f(x), f(y))


def blade_paths():
    out = []
    for i in range(3):
        th = math.radians(-90 + L.ROTATE_DEG + i * 120)
        tb = th + math.radians(L.BITE_TURN_DEG)
        out.append(region_path([
            (L.BODY_DIST * math.cos(th), L.BODY_DIST * math.sin(th), L.BODY_R, True),
            (L.BITE_DIST * math.cos(tb), L.BITE_DIST * math.sin(tb), L.BITE_R, False),
            (0.0, 0.0, L.BLADE_GAP_R, True),
        ]))
    return out


def ring_path():
    o, i = L.RING_R + L.RING_HALF_W, L.RING_R - L.RING_HALF_W
    return region_path([(0, 0, o, True)]) + region_path([(0, 0, i, True)])


def svg(variant="full", size=1024):
    glyph = 'fill="#fff"' + (' fill-opacity="0.5"' if variant == "paused" else "")
    flip = ' transform="scale(-1 1)"' if L.MIRROR else ""
    body = []
    if variant == "full":
        body.append('<circle r="%s" fill="#000"/>' % f(L.DISC_R))
    body.append('<g %s%s>' % (glyph, flip))
    if variant == "active":  # inverted: white disc with the glyph cut out
        disc = region_path([(0, 0, L.DISC_R, True)])
        body.append('<path fill-rule="evenodd" d="%s"/>'
                    % (disc + ring_path() + "".join(blade_paths())))
    else:
        body.append('<path fill-rule="evenodd" d="%s"/>' % ring_path())
        for d in blade_paths():
            body.append('<path d="%s"/>' % d)
    body.append("</g>")
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="-1 -1 2 2">\n%s\n</svg>\n'
            % (size, size, "\n".join(body)))


def save(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", newline="\n") as fh:
        fh.write(text)
    print("wrote", os.path.relpath(path, ROOT))


def main():
    save(OUT, svg("full"))
    if "--write" in sys.argv:
        for rel, variant in TARGETS:
            save(os.path.join(ROOT, rel), svg(variant, 1024 if variant == "full" else 32))
    else:
        print("frontend targets (pass --write):")
        for rel, variant in TARGETS:
            print("  ", rel, "(%s)" % variant)


if __name__ == "__main__":
    main()
