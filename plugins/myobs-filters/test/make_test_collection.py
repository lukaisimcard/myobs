"""Writes a myobs test scene collection that shows every myobs-filters filter.

Usage: python plugins/myobs-filters/test/make_test_collection.py
Then:  myobs\\scripts\\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File
       myobs\\scripts\\test_run.ps1 -Out .cache\\webcam-shot.png -Pattern "myobs|error" -Collection "webcam-test"

Canvas 1920x1080 split in a 4x3 grid of 480x360 cells:
  original    | Looks (cinematic, split) | Webcam Enhance (low light) | Shape (hexagon)
  Key light   | Upscale 4x (edge)        | Green screen + light wrap  | Green screen matte
  Confetti    | Sparks + motion trails   | Hearts                     | Snow + motion blur
Plus a looping quiet tone ("QuietMic", about -34 LUFS) with Auto Level (log on): the log shows
'[myobs Auto Level]' lines with the measured level and a gain near +18 dB.
"""
import json
import math
import os
import uuid
import wave
import struct

from PIL import Image, ImageDraw, ImageFilter

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
CONFIG = os.path.join(ROOT, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio")
OUT_DIR = os.path.join(ROOT, ".cache", "webcam-test")
COLLECTION = "webcam-test"


def make_images():
    os.makedirs(OUT_DIR, exist_ok=True)
    w, h = 640, 540
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        for x in range(w):
            # dim blue-grey room, darker on the right (low light)
            k = 0.35 + 0.4 * (1 - x / w)
            px[x, y] = (int(70 * k), int(85 * k), int(110 * k))
    d = ImageDraw.Draw(img)
    # shoulders and a face in skin tones
    d.ellipse((170, 380, 470, 640), fill=(60, 70, 140))
    d.ellipse((230, 120, 410, 360), fill=(205, 150, 120))
    d.ellipse((275, 200, 300, 220), fill=(40, 30, 30))
    d.ellipse((340, 200, 365, 220), fill=(40, 30, 30))
    d.arc((285, 260, 355, 310), 20, 160, fill=(150, 60, 60), width=5)
    # bright window and some colorful props
    d.rectangle((480, 40, 610, 200), fill=(240, 235, 210))
    d.rectangle((30, 300, 120, 500), fill=(200, 60, 40))
    d.rectangle((40, 60, 150, 170), fill=(40, 170, 90))
    for i in range(8):
        d.line((20 + i * 12, 520, 140 + i * 12, 330), fill=(230, 230, 230), width=2)
    img = img.filter(ImageFilter.GaussianBlur(0.6))
    # sensor noise
    noise = Image.effect_noise((w, h), 18).convert("RGB")
    img = Image.blend(img, noise, 0.08)
    img.save(os.path.join(OUT_DIR, "portrait.png"))

    small = Image.new("RGB", (160, 135), (20, 20, 30))
    d = ImageDraw.Draw(small)
    for i in range(10):
        a = i * math.pi / 10
        d.line((80, 67, 80 + 75 * math.cos(a), 67 - 75 * math.sin(a)), fill=(255, 220, 120), width=1)
    d.ellipse((50, 80, 110, 130), outline=(120, 220, 255), width=2)
    d.text((8, 4), "myobs 4x", fill=(255, 255, 255))
    small.save(os.path.join(OUT_DIR, "small.png"))

    # green screen shot: person in front of a green screen with green spill on the edges
    gs = Image.new("RGB", (w, h), (20, 175, 70))
    d = ImageDraw.Draw(gs)
    d.ellipse((170, 380, 470, 640), fill=(60, 90, 130))
    d.ellipse((230, 120, 410, 360), fill=(205, 160, 120))
    d.ellipse((275, 200, 300, 220), fill=(40, 30, 30))
    d.ellipse((340, 200, 365, 220), fill=(40, 30, 30))
    d.arc((285, 260, 355, 310), 20, 160, fill=(150, 60, 60), width=5)
    gs = gs.filter(ImageFilter.GaussianBlur(1.5))
    gs.save(os.path.join(OUT_DIR, "greenscreen.png"))

    # warm sunset background for the light wrap
    bg = Image.new("RGB", (w, h))
    px = bg.load()
    for y in range(h):
        for x in range(w):
            t = y / h
            px[x, y] = (int(250 - 80 * t), int(150 - 100 * t), int(60 + 90 * t))
    bg.save(os.path.join(OUT_DIR, "sunset.png"))

    # quiet "speech": 1 kHz + 300 Hz with a 3 Hz syllable envelope, peak 0.04 (about -34 LUFS stereo)
    rate = 48000
    with wave.open(os.path.join(OUT_DIR, "quiet_mic.wav"), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        frames = bytearray()
        for n in range(rate * 4):
            t = n / rate
            env = 0.6 + 0.4 * math.sin(2 * math.pi * 3 * t)
            v = 0.04 * env * (0.7 * math.sin(2 * math.pi * 1000 * t) + 0.3 * math.sin(2 * math.pi * 300 * t))
            s = int(v * 32767)
            frames += struct.pack("<hh", s, s)
        wf.writeframes(bytes(frames))


def source(name, sid, settings, filters=()):
    return {
        "name": name,
        "uuid": str(uuid.uuid4()),
        "id": sid,
        "versioned_id": sid,
        "settings": settings,
        "mixers": 0,
        "enabled": True,
        "muted": False,
        "volume": 1.0,
        "filters": [
            {"name": fname, "uuid": str(uuid.uuid4()), "id": fid, "versioned_id": fid, "settings": fs, "enabled": True}
            for fname, fid, fs in filters
        ],
        "private_settings": {},
    }


CELL_W, CELL_H = 480, 360


def item(src, idx, x, y):
    return {
        "name": src["name"],
        "source_uuid": src["uuid"],
        "visible": True,
        "locked": False,
        "rot": 0.0,
        "align": 5,
        "bounds_type": 2,  # scale to inner bounds
        "bounds_align": 0,
        "bounds": {"x": float(CELL_W), "y": float(CELL_H)},
        "id": idx,
        "pos": {"x": float(x), "y": float(y)},
        "scale": {"x": 1.0, "y": 1.0},
        "scale_filter": "disable",
        "blend_method": "default",
        "blend_type": "normal",
        "private_settings": {},
    }


def main():
    make_images()
    portrait = os.path.join(OUT_DIR, "portrait.png")
    small = os.path.join(OUT_DIR, "small.png")
    green = os.path.join(OUT_DIR, "greenscreen.png")
    sunset = os.path.join(OUT_DIR, "sunset.png")
    img = lambda f: {"file": f}
    key = {"bg_source": "Sunset", "wrap": 70.0, "wrap_radius": 14.0}

    def particles(name, style, extra=None, filters=()):
        s = {"width": CELL_W, "height": CELL_H, "style": style, "rate": 80.0, "size": 12.0,
             "lifetime": 6.0}
        s.update(extra or {})
        return source(name, "myobs_particles", s, filters)

    # each cell is a list of sources stacked bottom to top
    cells = [
        [source("Original", "image_source", img(portrait)),
         source("QuietMic", "ffmpeg_source",
                {"local_file": os.path.join(OUT_DIR, "quiet_mic.wav"), "looping": True, "is_local_file": True},
                [("AutoLevel", "myobs_autolevel_filter", {"log": True})])],
        [source("Looks", "image_source", img(portrait),
                [("Looks", "myobs_looks_filter", {"look": 0, "split": True, "split_pos": 50.0})])],
        [source("Enhance", "image_source", img(portrait),
                [("Enhance", "myobs_enhance_filter",
                  {"preset": "low_light", "applied_preset": "low_light", "denoise": 75.0, "exposure": 0.6,
                   "shadows": 45.0, "smoothing": 60.0, "sharpen": 25.0})])],
        [source("Shape", "image_source", img(portrait),
                [("Shape", "myobs_shape_filter",
                  {"shape": 2, "gradient": 3, "border_width": 10.0, "glow_size": 24.0, "glow_strength": 90.0,
                   "zoom": 120.0})])],
        [source("KeyLight", "image_source", img(portrait),
                [("KeyLight", "myobs_keylight_filter", {"pos_x": 30.0, "pos_y": 30.0, "strength": 90.0,
                                                        "shadow": 35.0})])],
        [source("Upscale", "image_source", img(small),
                [("Upscale", "myobs_upscale_filter", {"factor": 4.0, "algorithm": "edge", "sharpness": 0.4})])],
        [source("Sunset", "image_source", img(sunset)),
         source("GreenScreen", "image_source", img(green), [("Key", "myobs_greenscreen_filter", key)])],
        [source("GreenMatte", "image_source", img(green),
                [("Key", "myobs_greenscreen_filter", {"show_matte": True})])],
        [particles("Confetti", 0)],
        [particles("Sparks", 2, {"rate": 120.0, "speed": 250.0, "size": 6.0, "lifetime": 2.0},
                   [("Trails", "myobs_motionblur_filter", {"mode": 1, "strength": 85.0})])],
        [particles("Hearts", 3, {"size": 24.0, "speed": 300.0, "rate": 15.0})],
        [particles("Snow", 1, {"speed": 200.0, "size": 8.0},
                   [("Blur", "myobs_motionblur_filter", {"mode": 0, "strength": 70.0})])],
    ]
    sources, items = [], []
    for i, cell in enumerate(cells):
        x, y = (i % 4) * CELL_W, (i // 4) * CELL_H
        for s in cell:
            sources.append(s)
            items.append(item(s, len(items) + 1, x, y))
    scene = source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items})
    sources.append(scene)

    data = {
        "name": COLLECTION,
        "sources": sources,
        "groups": [],
        "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene",
        "current_program_scene": "Scene",
        "current_transition": "Fade",
        "transition_duration": 300,
        "transitions": [],
        "quick_transitions": [],
        "saved_projectors": [],
        "preview_locked": False,
        "scaling_enabled": False,
        "modules": {},
    }
    path = os.path.join(CONFIG, "basic", "scenes", COLLECTION + ".json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path)


if __name__ == "__main__":
    main()
