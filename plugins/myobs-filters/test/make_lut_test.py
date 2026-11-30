"""Writes a 'lut-test' scene collection for the Looks filter custom .cube LUT import.

Usage: python plugins/myobs-filters/test/make_lut_test.py   (after make_test_collection.py made portrait.png)
Then:  myobs\\scripts\\with_lock.bat powershell -NoProfile -ExecutionPolicy Bypass -File
       myobs\\scripts\\test_run.ps1 -Out .cache\\lut-shot.png -Pattern "myobs|error" -Collection "lut-test"

Canvas row: original | 3D LUT (17^3, swaps red and blue, split view) | 1D LUT (strong warm curve)
"""
import json
import os
import uuid

import make_test_collection as base

OUT = base.OUT_DIR
NAME = "lut-test"


def write_luts():
    os.makedirs(OUT, exist_ok=True)
    n = 17
    p3 = os.path.join(OUT, "swap_rb.cube")
    with open(p3, "w") as f:
        f.write('TITLE "swap red blue"\n# test\nLUT_3D_SIZE %d\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n' % n)
        for b in range(n):
            for g in range(n):
                for r in range(n):
                    f.write("%.6f %.6f %.6f\n" % (b / (n - 1), g / (n - 1), r / (n - 1)))
    p1 = os.path.join(OUT, "warm_1d.cube")
    with open(p1, "w") as f:
        f.write("LUT_1D_SIZE 256\n")
        for i in range(256):
            x = i / 255
            f.write("%.6f %.6f %.6f\n" % (min(1, x * 1.4), x, x * 0.4))
    return p3, p1


def main():
    if not os.path.exists(os.path.join(OUT, "portrait.png")):
        base.make_images()
    p3, p1 = write_luts()
    img = {"file": os.path.join(OUT, "portrait.png")}
    sources = [
        base.source("Original", "image_source", img),
        base.source("LUT3D", "image_source", img,
                    [("Looks", "myobs_looks_filter", {"look": 100, "lut_path": p3, "split": True, "split_pos": 50.0})]),
        base.source("LUT1D", "image_source", img,
                    [("Looks", "myobs_looks_filter", {"look": 100, "lut_path": p1})]),
    ]
    items = [base.item(s, i + 1, 640 * i, 270) for i, s in enumerate(sources)]
    sources.append(base.source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items}))
    data = {
        "name": NAME, "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "current_transition": "Fade",
        "transition_duration": 300, "transitions": [], "quick_transitions": [], "saved_projectors": [],
        "preview_locked": False, "scaling_enabled": False, "modules": {},
    }
    path = os.path.join(base.CONFIG, "basic", "scenes", NAME + ".json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path)


if __name__ == "__main__":
    main()
