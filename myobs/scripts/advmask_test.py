# Isolated test for Advanced Mask (myobs) in myobs-vfx: 16 copies of a colorful test image in a
# 4x4 grid over gray, each with a different Advanced Mask setup (shapes, feather/invert,
# rotation/scale, gradients, image luma mask, source alpha mask, adjustments-inside-mask,
# show-mask). Program screenshot moved to .cache\advmask.png. Runs through private_run.py so the
# user's myobs is never touched.
#   python myobs/scripts/advmask_test.py
import json, os, re, shutil, subprocess, sys, uuid
from PIL import Image, ImageDraw

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "advmasktest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
cache = os.path.join(root, ".cache", "vfx")
os.makedirs(cache, exist_ok=True)

W, H = 640, 360
im = Image.new("RGBA", (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        h = x / W
        k = int(h * 6) % 6
        f = h * 6 - int(h * 6)
        r, g, b = [(1, f, 0), (1 - f, 1, 0), (0, 1, f), (0, 1 - f, 1), (f, 0, 1), (1, 0, 1 - f)][k]
        v = 0.35 + 0.65 * (1 - y / H)
        px[x, y] = (int(r * 255 * v), int(g * 255 * v), int(b * 255 * v), 255)
d = ImageDraw.Draw(im)
for i in range(0, W, 40):
    d.line([i, 0, i, H], fill=(0, 0, 0, 255), width=2)
d.ellipse([260, 120, 380, 240], fill=(255, 255, 255, 255))
art = os.path.join(cache, "advmask_art.png")
im.save(art)

# luma mask image: white stripes + disc on black
lm = Image.new("RGB", (W, H), (0, 0, 0))
d = ImageDraw.Draw(lm)
for i in range(0, W, 80):
    d.rectangle([i, 0, i + 40, H], fill=(255, 255, 255))
d.ellipse([200, 60, 440, 300], fill=(128, 128, 128))
luma = os.path.join(cache, "advmask_luma.png")
lm.save(luma)

# alpha mask source: a ring with transparency
am = Image.new("RGBA", (W, H), (0, 0, 0, 0))
d = ImageDraw.Draw(am)
d.ellipse([170, 30, 470, 330], fill=(255, 255, 255, 255))
d.ellipse([250, 110, 390, 250], fill=(0, 0, 0, 0))
alpha = os.path.join(cache, "advmask_alpha.png")
am.save(alpha)

shot_lua = os.path.join(td, "am_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local done = false
local function shot()
	if done then return end
	done = true
	obs.obs_frontend_take_screenshot()
	obs.script_log(obs.LOG_INFO, "[am-test] screenshot requested")
end
function script_load(s) obs.timer_add(shot, 4000) end
''')

cases = [
    ("rect", {"shape": 0, "shape_w": 70, "shape_h": 50, "feather": 0}),
    ("rounded", {"shape": 1, "corner": 60}),
    ("circle", {"shape": 2, "shape_w": 80, "shape_h": 80}),
    ("ellipse rot30", {"shape": 3, "shape_w": 80, "shape_h": 40, "shape_rot": 30}),
    ("star", {"shape": 4, "points": 5, "shape_w": 80, "shape_h": 140}),
    ("heart", {"shape": 5, "shape_w": 60, "shape_h": 100}),
    ("hexagon rot", {"shape": 6, "points": 6, "shape_w": 60, "shape_h": 100, "shape_rot": 15}),
    ("star feather invert", {"shape": 4, "points": 7, "star_inner": 60, "feather": 40, "invert": True,
                             "shape_w": 70, "shape_h": 120}),
    ("linear grad 45", {"mask_type": 1, "grad_angle": 45, "grad_width": 40}),
    ("radial grad", {"mask_type": 1, "grad_type": 1, "grad_pos": 50, "grad_width": 30, "shape_x": 30}),
    ("image luma", {"mask_type": 3, "mask_image": luma.replace("\\", "/"), "channel": 1}),
    ("source alpha", {"mask_type": 2, "mask_source": "AlphaArt", "channel": 0, "outside": 25}),
    ("adjust desat circle", {"mode": 1, "shape": 2, "shape_w": 70, "shape_h": 70, "saturation": -100,
                             "feather": 30}),
    ("adjust blur rounded", {"mode": 1, "shape": 1, "corner": 30, "blur": 20, "shape_x": 35}),
    ("adjust bright+hue grad", {"mode": 1, "mask_type": 1, "grad_angle": 90, "brightness": 30,
                                "hue": 120, "contrast": 40}),
    ("show mask star scaled", {"shape": 4, "shape_scale": 60, "show_mask": True, "feather": 10,
                               "shape_w": 80, "shape_h": 140}),
]


def U():
    return str(uuid.uuid4())


sources, items = [], []
bg = U()
sources.append({"name": "BG", "uuid": bg, "id": "color_source", "versioned_id": "color_source_v3",
                "settings": {"color": 0xFF606060, "width": 1920, "height": 1080}})
items.append({"name": "BG", "source_uuid": bg, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
              "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0})
sources.append({"name": "AlphaArt", "uuid": U(), "id": "image_source", "versioned_id": "image_source",
                "settings": {"file": alpha.replace("\\", "/")}})
for i, (nm, st) in enumerate(cases):
    u = U()
    sources.append({"name": nm, "uuid": u, "id": "image_source", "versioned_id": "image_source",
                    "settings": {"file": art.replace("\\", "/")},
                    "filters": [{"name": "Mask", "uuid": U(), "id": "myobs_advmask_filter",
                                 "versioned_id": "myobs_advmask_filter", "settings": st}]})
    items.append({"name": nm, "source_uuid": u, "visible": True, "id": i + 2,
                  "pos": {"x": (i % 4) * 480, "y": (i // 4) * 270},
                  "scale": {"x": 0.75, "y": 0.75}, "align": 5, "bounds_type": 0})
sources.append({"name": "Grid", "uuid": U(), "id": "scene", "versioned_id": "scene",
                "settings": {"id_counter": len(items), "custom_size": False, "items": items}})
coll = {"name": "am-test", "sources": sources, "groups": [], "scene_order": [{"name": "Grid"}],
        "current_scene": "Grid", "current_program_scene": "Grid", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "am-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "am-test", "--wait", "20", "--pattern",
                      r"am-test|myobs-vfx|error|screenshot|effect|Not all shader"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            # keep the user's Videos folder clean: move the shot into .cache
            dst = os.path.join(root, ".cache", "advmask.png")
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
