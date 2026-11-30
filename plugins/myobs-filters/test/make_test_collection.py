"""Writes a myobs test scene collection that shows every myobs-filters filter.

Usage: python plugins/myobs-filters/test/make_test_collection.py
Then:  myobs\\scripts\\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File
       myobs\\scripts\\test_run.ps1 -Out .cache\\webcam-shot.png -Pattern "myobs|error" -Collection "webcam-test"

Canvas 1920x1080 split in a 3x2 grid of 640x540 cells:
  original | Looks (cinematic, split) | Webcam Enhance (low light)
  Shape    | Key light                | Upscale 4x (edge adaptive) of a 160x135 image
"""
import json
import math
import os
import uuid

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
        "bounds": {"x": 640.0, "y": 540.0},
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
    img = lambda f: {"file": f}

    sources = [
        source("Original", "image_source", img(portrait)),
        source("Looks", "image_source", img(portrait),
               [("Looks", "myobs_looks_filter", {"look": 0, "split": True, "split_pos": 50.0})]),
        source("Enhance", "image_source", img(portrait),
               [("Enhance", "myobs_enhance_filter",
                 {"preset": "low_light", "applied_preset": "low_light", "denoise": 75.0, "exposure": 0.6,
                  "shadows": 45.0, "smoothing": 60.0, "sharpen": 25.0})]),
        source("Shape", "image_source", img(portrait),
               [("Shape", "myobs_shape_filter",
                 {"shape": 2, "gradient": 3, "border_width": 10.0, "glow_size": 24.0, "glow_strength": 90.0,
                  "zoom": 120.0})]),
        source("KeyLight", "image_source", img(portrait),
               [("KeyLight", "myobs_keylight_filter", {"pos_x": 30.0, "pos_y": 30.0, "strength": 90.0,
                                                       "shadow": 35.0})]),
        source("Upscale", "image_source", img(small),
               [("Upscale", "myobs_upscale_filter", {"factor": 4.0, "algorithm": "edge", "sharpness": 0.4})]),
    ]
    positions = [(0, 0), (640, 0), (1280, 0), (0, 540), (640, 540), (1280, 540)]
    items = [item(s, i + 1, *p) for i, (s, p) in enumerate(zip(sources, positions))]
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
