"""Writes the "blur-test" scene collection for the Blur pack filter.

Usage: python plugins/myobs-filters/test/make_blur_collection.py
Then:  myobs\\scripts\\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File
       myobs\\scripts\\test_run.ps1 -Out .cache\\blur-shot.png -Pattern "myobs|error" -Collection "blur-test"

Canvas 1920x1080 split in a 3x2 grid of 640x540 cells:
  original              | Gaussian 24 px         | Tilt-shift (mask highlighted)
  Zoom blur             | Spin blur              | Region: ellipse around the face kept sharp
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import make_test_collection as base  # noqa: E402

COLLECTION = "blur-test"
CELL_W, CELL_H = 640, 540


def item(src, idx, x, y):
    it = base.item(src, idx, x, y)
    it["bounds"] = {"x": float(CELL_W), "y": float(CELL_H)}
    return it


def main():
    base.make_images()
    portrait = os.path.join(base.OUT_DIR, "portrait.png")

    def blurred(name, settings):
        return base.source(name, "image_source", {"file": portrait}, [("Blur", "myobs_blur_filter", settings)])

    cells = [
        base.source("Original", "image_source", {"file": portrait}),
        blurred("Gaussian", {"mode": 0, "radius": 24.0}),
        blurred("TiltShift", {"mode": 1, "radius": 20.0, "focus_pos": 45.0, "focus_width": 20.0,
                              "focus_falloff": 25.0, "angle": 10.0, "show_mask": True}),
        blurred("Zoom", {"mode": 2, "zoom_amount": 30.0, "center_x": 50.0, "center_y": 45.0, "inner": 15.0}),
        blurred("Spin", {"mode": 3, "spin_angle": 20.0, "center_x": 50.0, "center_y": 45.0, "inner": 10.0}),
        blurred("Region", {"mode": 4, "radius": 32.0, "region_shape": 1, "center_x": 50.0, "center_y": 45.0,
                           "region_width": 36.0, "region_height": 55.0, "feather": 50.0, "invert": True}),
    ]
    sources, items = [], []
    for i, s in enumerate(cells):
        sources.append(s)
        items.append(item(s, i + 1, (i % 3) * CELL_W, (i // 3) * CELL_H))
    sources.append(base.source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items}))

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
    path = os.path.join(base.CONFIG, "basic", "scenes", COLLECTION + ".json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path)


if __name__ == "__main__":
    main()
