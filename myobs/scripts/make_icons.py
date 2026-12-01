#!/usr/bin/env python3
"""Generate the myobs UI icon set.

Replaces the OBS-derived SVG icons in frontend/forms/images and
frontend/data/themes/<Theme>/ with a consistent minimal line-icon set
(1.75 stroke, round caps/joins) drawn on a 16x16 design grid.

For every existing target file the script keeps the original file name,
viewBox and width/height and re-uses the colour (and opacity, for single
shape icons) found in the original so the .qss/.ui files need no changes.
Multi-colour status icons (network bars), checkboxes, app logos and
myobs-* files are left untouched.

Run from the repo root:  python myobs/scripts/make_icons.py
"""
import glob
import math
import os
import re
import sys

STROKE = 1.75
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))


def gear(cx=8, cy=8, r_out=6.5, r_in=5.0, teeth=8, top=9.0, base=15.0):
    """Gear outline: straight tooth flanks, flat tooth tops on the outer circle and
    smooth arcs on the inner circle between teeth (degrees for top/base half widths)."""
    p = lambda r, deg: '%.2f %.2f' % (cx + r * math.cos(math.radians(deg)), cy + r * math.sin(math.radians(deg)))
    step = 360.0 / teeth
    d = 'M' + p(r_in, -base)
    for i in range(teeth):
        a = i * step
        d += 'L%sA%g %g 0 0 1 %sL%s' % (p(r_out, a - top), r_out, r_out, p(r_out, a + top), p(r_in, a + base))
        d += 'A%g %g 0 0 1 %s' % (r_in, r_in, p(r_in, a + step - base))
    return d + 'Z'


def network(active, total=4):
    """Signal bars: `active` bars in the main colour, the rest faint."""
    xs, hs = (2.5, 6.17, 9.83, 13.5), (3, 6, 9, 12)
    return [('M%g %gv%g' % (xs[i], 13.5, -hs[i]), i < active) for i in range(total)]


SPEAKER = 'M2 6h2.5l3.5-3v10l-3.5-3H2z'
EYE = 'M1.5 8s2.5-4.75 6.5-4.75S14.5 8 14.5 8s-2.5 4.75-6.5 4.75S1.5 8 1.5 8z'
HEADPHONES = ['M2.5 9.5v-1a5.5 5.5 0 0 1 11 0v1', 'R1.5 9.5 3 4.5 1', 'R11.5 9.5 3 4.5 1']
BROADCAST = ['D8 8 1.4', 'M5.35 10.65a3.75 3.75 0 0 1 0-5.3', 'M10.65 5.35a3.75 3.75 0 0 1 0 5.3',
             'M3.05 12.95a7 7 0 0 1 0-9.9', 'M12.95 3.05a7 7 0 0 1 0 9.9']
FRAME = 'R1.5 2.5 13 11 1.5'
GEAR = [gear(), 'C8 8 2.1']
HELP = ['C8 8 6.25', 'M6.1 6.2a1.9 1.9 0 1 1 2.7 1.7c-.5.25-.8.6-.8 1.1v.4', 'D8 11.6 .95']

# Element mini language:
#   'M...' stroked path     'F...' filled path
#   'C cx cy r' stroked circle   'D cx cy r' filled dot
#   'R x y w h rx' stroked rect
ICONS = {
    'plus': ['M8 3v10', 'M3 8h10'],
    'minus': ['M3 8h10'],
    'close': ['M4 4l8 8', 'M12 4l-8 8'],
    'entry-clear': ['C8 8 6.25', 'M5.75 5.75l4.5 4.5', 'M10.25 5.75l-4.5 4.5'],
    'up': ['M4 10l4-4 4 4'],
    'down': ['M4 6l4 4 4-4'],
    'left': ['M10 4l-4 4 4 4'],
    'right': ['M6 4l4 4-4 4'],
    'collapse': ['M4.5 6.25l3.5 3.5 3.5-3.5'],
    'expand': ['M6.25 4.5l3.5 3.5-3.5 3.5'],
    'hide': ['M4.5 6.25l3.5 3.5 3.5-3.5'],
    'updown': {'box': (8, 16), 'els': ['M1.5 6l2.5-2.5 2.5 2.5', 'M1.5 10l2.5 2.5 2.5-2.5']},
    'dots': ['D3 8 1.25', 'D8 8 1.25', 'D13 8 1.25'],
    'dots-vert': ['D8 3 1.25', 'D8 8 1.25', 'D8 13 1.25'],
    'cogs': GEAR,
    'filter': ['M2.5 3.5h11l-4.25 5v4.25l-2.5 1.25v-5.5z'],
    'headphones': HEADPHONES,
    'headphones-off': HEADPHONES + ['M2 2l12 12'],
    'interact': ['M4 2.5v10l2.75-2.5 1.75 3.75 1.6-.75-1.75-3.75h3.65z'],
    'layout-horizontal': [FRAME, 'M8 2.5v11'],
    'layout-vertical': [FRAME, 'M1.5 8h13'],
    'locked': ['R3 7 10 7 1.5', 'M5 7V5a3 3 0 0 1 6 0v2', 'M8 9.75v1.5'],
    'unlocked': ['R3 7 10 7 1.5', 'M5 7V5a3 3 0 0 1 5.8-1.1', 'M8 9.75v1.5'],
    'media-pause': ['M5.5 3.5v9', 'M10.5 3.5v9'],
    'mute': [SPEAKER, 'M10.75 6l3.5 4', 'M14.25 6l-3.5 4'],
    'no_sources': ['R2 3 12 10 1.5', 'M8 6v4', 'M6 8h4'],
    'popout': ['M7 3.5H3.5a1 1 0 0 0-1 1v8a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1V9', 'M9.5 2.5h4v4', 'M13.5 2.5L7.5 8.5'],
    'recording-inactive': ['C8 8 6', 'D8 8 2.75'],
    'recording-active': ['C8 8 6', 'D8 8 2.75'],
    'recording-pause': ['C8 8 6', 'M6.5 5.75v4.5', 'M9.5 5.75v4.5'],
    'recording-pause-inactive': ['C8 8 6', 'M6.5 5.75v4.5', 'M9.5 5.75v4.5'],
    'streaming-active': BROADCAST,
    'streaming-inactive': BROADCAST,
    'refresh': ['M13 8a5 5 0 1 1-1.46-3.54', 'M11.54 1.6v2.86H8.68'],
    'revert': ['M4.75 2.75L2.25 5.25l2.5 2.5', 'M2.5 5.25H9a4 4 0 0 1 0 8H5'],
    'save': ['M3.5 2.5h7l3 3V13a1 1 0 0 1-1 1h-9a1 1 0 0 1-1-1V3.5a1 1 0 0 1 1-1z', 'M5.5 2.5v3h4v-3', 'M5 14v-4h6v4'],
    'trash': ['M2.5 4.5h11', 'M6 4.5v-2h4v2', 'M4 4.5l.75 9a1 1 0 0 0 1 .9h4.5a1 1 0 0 0 1-.9l.75-9',
              'M6.75 7v4.5', 'M9.25 7v4.5'],
    'unassigned': ['C8 8 5.75', 'M3.95 12.05l8.1-8.1'],
    'visible': [EYE, 'C8 8 2'],
    'invisible': [EYE, 'C8 8 2', 'M2.5 2.5l11 11'],
    'alert': ['C8 8 6.25', 'M8 4.75v3.75', 'D8 11.25 .95'],
    'warning': ['M8 2.25l6.25 11.25H1.75z', 'M8 6.5v3', 'D8 11.6 .9'],
    'help': HELP,
    'help_light': HELP,
    # media controls
    'media_play': ['M5 3.5v9l7-4.5z'],
    'media_pause': ['M5.5 3.5v9', 'M10.5 3.5v9'],
    'media_stop': ['R4 4 8 8 1.5'],
    'media_next': ['M4 4v8l5.5-4z', 'M12 4v8'],
    'media_previous': ['M12 4v8L6.5 8z', 'M4 4v8'],
    'media_restart': ['M3 8a5 5 0 1 0 1.46-3.54', 'M4.46 1.6v2.86h2.86'],
    # settings pages
    'general': GEAR,
    'stream': BROADCAST,
    'output': ['M8 2.5v7.5', 'M5 7l3 3 3-3', 'M2.5 11v1.5a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1V11'],
    'audio': [SPEAKER, 'M10.5 5.75a3 3 0 0 1 0 4.5', 'M12.5 3.75a6 6 0 0 1 0 8.5'],
    'video': ['R1.5 2.5 13 9 1.5', 'M5.5 14h5', 'M8 11.5V14'],
    'hotkeys': ['R1.5 4 13 8 1.5', 'D4.5 6.75 .8', 'D8 6.75 .8', 'D11.5 6.75 .8', 'M5 9.5h6'],
    'accessibility': ['C8 8 6.25', 'D8 4.9 .9', 'M5 6.75l3 .75 3-.75', 'M8 7.5v2', 'M6.5 12l1.5-2.5 1.5 2.5'],
    'advanced': ['M2.5 4.5h5', 'M10.5 4.5h3', 'C9 4.5 1.5', 'M2.5 11.5h2', 'M7.5 11.5h6', 'C6 11.5 1.5'],
    'appearance': ['C8 8 6', 'F8 2a6 6 0 0 0 0 12z'],
    # source types
    'brush': ['M13.5 2.5L8.25 7.75', 'M6.5 8.5c-1.5 0-2.5 1-2.5 2.5 0 1.25-.75 2-1.5 2.5H6c1.75 0 3-1.25 3-3a2 2 0 0 0-2.5-2z'],
    'camera': ['R1.5 4.5 9 7 1.5', 'M10.5 7l4-2v6l-4-2'],
    'default': ['R2.5 2.5 11 11 2'],
    'gamepad': ['M5 4.5h6a3.5 3.5 0 0 1 3.4 4.3l-.7 3a1.8 1.8 0 0 1-3 .9l-1.2-1.2h-3l-1.2 1.2a1.8 1.8 0 0 1-3-.9l-.7-3A3.5 3.5 0 0 1 5 4.5z',
                'M5 7v2.5', 'M3.75 8.25h2.5', 'D10.5 7.6 .75', 'D11.9 9.1 .75'],
    'globe': ['C8 8 6.25', 'M1.75 8h12.5', 'M8 1.75c-3 3.5-3 9 0 12.5', 'M8 1.75c3 3.5 3 9 0 12.5'],
    'group': ['M2 4a1 1 0 0 1 1-1h3l1.5 1.5H13a1 1 0 0 1 1 1V12a1 1 0 0 1-1 1H3a1 1 0 0 1-1-1z'],
    'image': [FRAME, 'D5.5 6 1.25', 'M1.5 11.5l4-3.5 3 2.5 2-1.5 4 3'],
    'media': [FRAME, 'M6.5 5.75v4.5l3.75-2.25z'],
    'microphone': ['R5.5 1.5 5 8 2.5', 'M3 7.5a5 5 0 0 0 10 0', 'M8 12.5v2'],
    'scene': ['R1.5 4.5 10 8.5 1.5', 'M4.5 2h8.5a1.5 1.5 0 0 1 1.5 1.5V10'],
    'slideshow': ['R1.5 4.5 10 8.5 1.5', 'M4.5 2h8.5a1.5 1.5 0 0 1 1.5 1.5V10', 'M1.5 11.5l3-2.5 3 2.5 1.5-1 2.5 2'],
    'text': ['M3 4.25v-1.5h10v1.5', 'M8 2.75v10.5', 'M6 13.25h4'],
    'window': [FRAME, 'M1.5 5.5h13'],
    'windowaudio': [FRAME, 'M1.5 5.5h13', 'M4.5 8.75h1.25L7.5 7.5v4.5L5.75 10.75H4.5z', 'M9.75 8.25a1.75 1.75 0 0 1 0 2.5', 'M11.5 7.25a3.25 3.25 0 0 1 0 4.5'],
}

SKIP_PREFIX = ('checkbox', 'aero', 'obs_', 'tray_', 'myobs')
DEFAULT_COLOR = {'Dark': '#fefefe', 'Light': '#202020'}
NAMED = {'white': '#ffffff', 'black': '#000000'}


def element(e, color):
    k, rest = e[0], e[1:].strip()
    s = 'fill="none" stroke="%s"' % color
    if k == 'M':
        return '<path d="%s" %s/>' % (e, s)
    if k == 'F':
        return '<path d="M%s" fill="%s"/>' % (rest, color)
    n = rest.split()
    if k == 'C':
        return '<circle cx="%s" cy="%s" r="%s" %s/>' % (n[0], n[1], n[2], s)
    if k == 'D':
        return '<circle cx="%s" cy="%s" r="%s" fill="%s"/>' % (n[0], n[1], n[2], color)
    if k == 'R':
        return '<rect x="%s" y="%s" width="%s" height="%s" rx="%s" %s/>' % (n[0], n[1], n[2], n[3], n[4], s)
    raise ValueError(e)


def analyse(path):
    t = open(path, encoding='utf8', errors='ignore').read()
    root = re.search(r'<svg\b[^>]*>', t, re.S).group(0)
    attr = lambda n: (re.search(r'\s%s="([^"]*)"' % n, root) or [None, None])[1]
    cols = [c.lower() for c in re.findall(r'#[0-9a-fA-F]{6}\b|#[0-9a-fA-F]{3}\b', t)]
    cols += ['#%02x%02x%02x' % tuple(map(int, m)) for m in re.findall(r'rgb\((\d+),\s*(\d+),\s*(\d+)\)', t)]
    cols += [NAMED[m] for m in re.findall(r'(?:fill|stroke)[=:]"?\s*(white|black)\b', t)]
    uniq = sorted(set(cols))
    if len(uniq) > 1:
        uniq = [c for c in uniq if c not in ('#000', '#000000')] or uniq
    shapes = len(re.findall(r'<(?:path|circle|rect|ellipse|polygon)\b', t))
    op = None
    ops = [float(x) for x in re.findall(r'(?<![-\w])(?:fill-)?opacity[=:]"?\s*([\d.]+)', t)]
    if shapes == 1 and ops and max(ops) < 1:
        op = max(0.35, max(ops))
    g = re.search(r'<g stroke-width="[\d.]+" stroke-linecap="round"[^>]*\sopacity="([\d.]+)"', t)
    if g:  # already generated by this script: keep its group opacity so re-runs are stable
        op = float(g.group(1))
    return attr('viewBox'), attr('width'), attr('height'), uniq, op


NETWORK = {'network-excellent': 4, 'network-good': 3, 'network-mediocre': 2, 'network-bad': 1,
           'network-inactive': 0, 'network-disconnected': 0}


def render_network(name, vb, w, h, cols, default):
    reds = [c for c in cols if c not in ('#fff', '#ffffff', '#000', '#000000')]
    mono = [c for c in cols if c not in reds] or [default]
    main = (reds or mono)[0]
    faint_col = mono[0] if name == 'network-disconnected' and len(cols) > 1 else main
    els = ''
    for d, on in network(NETWORK[name]):
        col, opa = (main, '') if on else (faint_col, ' opacity="0.3"')
        els += '<path d="%s" fill="none" stroke="%s"%s/>' % (d, col, opa)
    if name == 'network-disconnected':
        els += '<path d="M2 2l4 4M6 2L2 6" fill="none" stroke="%s"/>' % (reds or mono)[0]
    head = '<svg xmlns="http://www.w3.org/2000/svg" width="%s" height="%s" viewBox="%s">' % (
        w or '16px', h or '16px', vb or '0 0 16 16')
    return ('<?xml version="1.0" encoding="UTF-8"?>\n%s<g stroke-width="%s" stroke-linecap="round">%s</g></svg>\n'
            % (head, 2.25, els))


def render(spec, vb, w, h, color, op):
    if isinstance(spec, dict):
        bw, bh, els = spec['box'][0], spec['box'][1], spec['els']
    else:
        bw, bh, els = 16, 16, spec
    if vb:
        x, y, tw, th = map(float, vb.replace(',', ' ').split())
    else:
        x = y = 0.0
        tw = float(re.sub(r'[^\d.]', '', w or '16'))
        th = float(re.sub(r'[^\d.]', '', h or '16'))
    sc = min(tw / bw, th / bh)
    dx, dy = x + (tw - bw * sc) / 2, y + (th - bh * sc) / 2
    tf = '' if (sc, dx, dy) == (1, 0, 0) else ' transform="translate(%g %g) scale(%g)"' % (dx, dy, sc)
    opa = ' opacity="%g"' % op if op else ''
    head = '<svg xmlns="http://www.w3.org/2000/svg"'
    if w: head += ' width="%s"' % w
    if h: head += ' height="%s"' % h
    if vb: head += ' viewBox="%s"' % vb
    body = ''.join(element(e, color) for e in els)
    return ('<?xml version="1.0" encoding="UTF-8"?>\n%s>'
            '<g stroke-width="%s" stroke-linecap="round" stroke-linejoin="round"%s%s>%s</g></svg>\n'
            % (head, STROKE, tf, opa, body))


def main():
    files = glob.glob(os.path.join(ROOT, 'frontend/forms/images/**/*.svg'), recursive=True)
    files += glob.glob(os.path.join(ROOT, 'frontend/data/themes/**/*.svg'), recursive=True)
    done, skipped = 0, []
    for f in sorted(files):
        name = os.path.basename(f)[:-4]
        rel = os.path.relpath(f, ROOT).replace('\\', '/')
        theme = rel.split('/')[3] if '/themes/' in rel else ''
        if name in NETWORK:
            vb, w, h, cols, _ = analyse(f)
            with open(f, 'w', encoding='utf8', newline='\n') as fh:
                fh.write(render_network(name, vb, w, h, cols, DEFAULT_COLOR.get(theme, '#000000')))
            done += 1
            continue
        if name.startswith(SKIP_PREFIX) or '/themes/myobs/' in rel or name not in ICONS:
            skipped.append(rel)
            continue
        vb, w, h, cols, op = analyse(f)
        if len(cols) > 1:
            skipped.append(rel + ' (multi-colour)')
            continue
        color = cols[0] if cols else DEFAULT_COLOR.get(theme, '#000000')
        with open(f, 'w', encoding='utf8', newline='\n') as fh:
            fh.write(render(ICONS[name], vb, w, h, color, op))
        done += 1
    print('wrote %d icons, skipped %d' % (done, len(skipped)))
    if '-v' in sys.argv:
        print('\n'.join(skipped))


if __name__ == '__main__':
    main()
