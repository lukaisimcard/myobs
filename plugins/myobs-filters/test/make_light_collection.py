"""Writes the "light-test" scene collections for the Virtual Key Light filter.

Usage: python plugins/myobs-filters/test/make_light_collection.py
Then:  python myobs/scripts/private_run.py --name light --collection light-<set> --wait 15
           --shot .cache/light-<set>.png --env MYOBS_KEYLIGHT_TIME=1.5 --env MYOBS_KEYLIGHT_PROF=1

Each collection is a 2x2 grid of 960x540 cells (sets are split by 4: light-<set>-1, -2); each cell is the 1920x1080 person test
image (.cache/ai/test_person.png) with one key light setup (the filter runs at 1080p).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import make_test_collection as base  # noqa: E402

ROOT = base.ROOT
IMG = os.path.join(ROOT, ".cache", "ai", "test_person.png")
CELL_W, CELL_H = 960, 540

# face of the test person is near (67%, 22%)
SETS = {
    "anim": [
        ("Police", "Police"),
        ("Searchlight", "Searchlight"),
        ("NeonClub", "NeonClub"),
        ("Bounce", {"pos_x": 50.0, "pos_y": 40.0, "size": 25.0, "strength": 150.0, "l1_blend": 2,
                    "l1_color_mode": 3, "l1_stops": 4, "l1_palette": "", "color": 0xFF8000FF,
                    "l1_color2": 0xFFFF0080, "l1_color3": 0xFFFFC800, "l1_color4": 0xFF80FF00,
                    "l1_color_speed": 30.0, "l1_path": 5, "l1_path_size": 40.0, "l1_path_speed": 0.4,
                    "l1_anim": 1, "l1_anim_rate": 1.0, "l1_anim_depth": 50.0}),
    ],
    "rim": [
        ("RimRight", {"l1_type": 5, "pos_x": 90.0, "pos_y": 10.0, "size": 50.0, "strength": 200.0,
                      "l1_blend": 2, "color": 0xFF60C0FF, "shadow": 30.0}),
        ("RimLeft", {"l1_type": 5, "pos_x": 40.0, "pos_y": 0.0, "size": 50.0, "strength": 200.0,
                     "l1_blend": 1, "color": 0xFFFFB060, "shadow": 30.0}),
        ("Portrait", "Portrait"),
        ("WarmStudio", "WarmStudio"),
    ],
    "compat": [
        ("Original", None),
        ("OldDefault", {}),
        ("OldTuned", {"pos_x": 62.0, "pos_y": 25.0, "size": 35.0, "strength": 120.0, "shadow": 40.0,
                      "color": 0xFFB0D8FF}),
        ("ShowPattern", {"pos_x": 62.0, "pos_y": 25.0, "show_light": True, "l2_on": True}),
        ("Bump", {"pos_x": 55.0, "pos_y": 15.0, "size": 40.0, "strength": 110.0, "shadow": 40.0, "bump": 70.0,
                  "specular": 40.0}),
        ("NoBump", {"pos_x": 55.0, "pos_y": 15.0, "size": 40.0, "strength": 110.0, "shadow": 40.0}),
        ("SkinProtect", {"pos_x": 62.0, "pos_y": 25.0, "size": 40.0, "strength": 150.0, "color": 0xFF2020FF,
                         "l1_blend": 3, "protect_skin": 100.0}),
        ("SkinNoProtect", {"pos_x": 62.0, "pos_y": 25.0, "size": 40.0, "strength": 150.0, "color": 0xFF2020FF,
                           "l1_blend": 3}),
    ],
    "presets": [
        ("Portrait", "Portrait"),
        ("Cyberpunk", "Cyberpunk"),
        ("Sunset", "Sunset"),
        ("Police", "Police"),
        ("Searchlight", "Searchlight"),
        ("Disco", "Disco"),
    ],
    "presets2": [
        ("NeonClub", "NeonClub"),
        ("Candle", "Candle"),
        ("Rainbow", "Rainbow"),
        ("BrokenNeon", "BrokenNeon"),
        ("Moonlight", "Moonlight"),
        ("RingLight", "RingLight"),
    ],
    "types": [
        ("SoftBox", {"l1_type": 1, "pos_x": 60.0, "pos_y": 25.0, "size": 30.0, "l1_stretch": 150.0,
                     "l1_rotation": 20.0, "strength": 150.0, "show_light": True}),
        ("Point", {"l1_type": 2, "pos_x": 60.0, "pos_y": 25.0, "size": 30.0, "strength": 150.0,
                   "show_light": True}),
        ("Strip", {"l1_type": 3, "pos_x": 60.0, "pos_y": 40.0, "size": 30.0, "l1_rotation": 30.0,
                   "strength": 150.0, "show_light": True}),
        ("Ring", {"l1_type": 4, "pos_x": 67.0, "pos_y": 25.0, "size": 30.0, "strength": 150.0,
                  "show_light": True}),
        ("Rim", {"l1_type": 5, "pos_x": 85.0, "pos_y": 5.0, "size": 40.0, "strength": 200.0, "l1_blend": 2,
                 "color": 0xFFFFC080, "shadow": 30.0}),
        ("Beam", {"l1_type": 6, "pos_x": 50.0, "pos_y": -5.0, "size": 50.0, "l1_rotation": -25.0,
                  "strength": 150.0, "l1_blend": 2, "haze": 60.0, "shadow": 50.0}),
    ],
    "colors": [
        ("GradLinear", {"pos_x": 60.0, "pos_y": 30.0, "size": 60.0, "strength": 150.0, "l1_blend": 3,
                        "l1_color_mode": 1, "l1_stops": 3, "color": 0xFF3A5EFF, "l1_color2": 0xFF1C9FFF,
                        "l1_color3": 0xFFD400FF, "l1_grad_angle": 30.0}),
        ("GradAngular", {"pos_x": 60.0, "pos_y": 30.0, "size": 60.0, "strength": 120.0, "l1_blend": 2,
                         "l1_color_mode": 1, "l1_stops": 4, "l1_grad_type": 2, "l1_grad_spin": 90.0}),
        ("GradRadial", {"pos_x": 65.0, "pos_y": 25.0, "size": 50.0, "strength": 120.0, "l1_blend": 4,
                        "l1_color_mode": 1, "l1_stops": 2, "l1_grad_type": 1, "color": 0xFF80FFFF,
                        "l1_color2": 0xFFFF4000}),
        ("Kelvin2000", {"pos_x": 62.0, "pos_y": 25.0, "size": 50.0, "strength": 120.0, "l1_color_mode": 4,
                        "l1_kelvin": 2000.0, "shadow": 30.0}),
        ("Kelvin10000", {"pos_x": 62.0, "pos_y": 25.0, "size": 50.0, "strength": 120.0, "l1_color_mode": 4,
                         "l1_kelvin": 10000.0, "shadow": 30.0, "ambient": 60.0}),
        ("FlareLeak", {"pos_x": 80.0, "pos_y": 10.0, "size": 30.0, "strength": 120.0, "l1_blend": 2,
                       "l1_color_mode": 2, "flare": 4, "flare_amount": 70.0}),
    ],
}


def item(src, idx, x, y):
    it = base.item(src, idx, x, y)
    it["bounds"] = {"x": float(CELL_W), "y": float(CELL_H)}
    return it


def write(name, cells, modules=None):
    sources, items = [], []
    for i, (label, s) in enumerate(cells):
        filters = []
        if isinstance(s, str):
            filters = [("KeyLight", "myobs_keylight_filter", {"preset": s, "applied_preset": ""})]
        elif s is not None:
            filters = [("KeyLight", "myobs_keylight_filter", s)]
        src = base.source(label, "image_source", {"file": IMG}, filters)
        sources.append(src)
        items.append(item(src, i + 1, (i % 2) * CELL_W, (i // 2) * CELL_H))
    sources.append(base.source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items}))
    data = {
        "name": name, "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "current_transition": "Fade",
        "transition_duration": 300, "transitions": [], "quick_transitions": [], "saved_projectors": [],
        "preview_locked": False, "scaling_enabled": False, "modules": modules or {},
    }
    path = os.path.join(base.CONFIG, "basic", "scenes", name + ".json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path)


def main():
    for k, cells in SETS.items():
        for n in range(0, len(cells), 4):
            write("light-%s-%d" % (k, n // 4 + 1), cells[n:n + 4])
    probe = os.path.join(os.path.dirname(os.path.abspath(__file__)), "light_probe.lua").replace("\\", "/")
    write("light-props", [("Props", {"pos_x": 60.0})],
          {"scripts-tool": [{"path": probe, "settings": {}}]})


if __name__ == "__main__":
    main()
