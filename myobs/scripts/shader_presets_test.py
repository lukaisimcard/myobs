# Isolated test for the Custom Shader preset library (myobs-vfx): one colorful test image shown
# 23 times in a grid, each copy with a different built-in preset (sorted by file name, left to
# right, top to bottom), plus a full-resolution program screenshot moved to .cache\presets.png.
# Also checks the log for compile failures. Runs through private_run.py (never touches the
# user's myobs).
#   python myobs/scripts/shader_presets_test.py
import glob, json, math, os, re, shutil, subprocess, sys, uuid
from PIL import Image, ImageDraw

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "presettest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
cache = os.path.join(root, ".cache", "vfx")
os.makedirs(cache, exist_ok=True)

# test art: hue gradient, a dark-to-light ramp, a white circle and a black bar
W, H = 640, 360
im = Image.new("RGBA", (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        h = x / W
        k = int(h * 6) % 6
        f = h * 6 - int(h * 6)
        r, g, b = [(1, f, 0), (1 - f, 1, 0), (0, 1, f), (0, 1 - f, 1), (f, 0, 1), (1, 0, 1 - f)][k]
        v = 0.25 + 0.75 * (1 - y / H)
        px[x, y] = (int(r * 255 * v), int(g * 255 * v), int(b * 255 * v), 255)
d = ImageDraw.Draw(im)
d.ellipse([220, 80, 420, 280], fill=(255, 255, 255, 255))
d.rectangle([40, 150, 600, 190], fill=(10, 10, 10, 255))
png = os.path.join(cache, "presets.png")
im.save(png)

presets = sorted(os.path.splitext(os.path.basename(p))[0]
                 for p in glob.glob(os.path.join(root, "plugins", "myobs-vfx", "data", "shaders", "presets",
                                                 "*.shader")))
print("presets:", len(presets), " ".join(presets))

shot_lua = os.path.join(td, "preset_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local done = false
local function shot()
	if done then return end
	done = true
	obs.obs_frontend_take_screenshot()
	obs.script_log(obs.LOG_INFO, "[preset-test] screenshot requested")
end
function script_load(s) obs.timer_add(shot, 4000) end
''')


def U():
    return str(uuid.uuid4())


sources, items = [], []
cols = 6
for i, pr in enumerate(presets):
    u = U()
    sources.append({"name": pr, "uuid": u, "id": "image_source", "versioned_id": "image_source",
                    "settings": {"file": png.replace("\\", "/")},
                    "filters": [{"name": "Shader", "uuid": U(), "id": "myobs_shader_filter",
                                 "versioned_id": "myobs_shader_filter", "settings": {"preset": pr}}]})
    items.append({"name": pr, "source_uuid": u, "visible": True, "id": i + 1,
                  "pos": {"x": (i % cols) * 320, "y": (i // cols) * 180},
                  "scale": {"x": 0.5, "y": 0.5}, "align": 5, "bounds_type": 0})
sc = U()
sources.append({"name": "Grid", "uuid": sc, "id": "scene", "versioned_id": "scene",
                "settings": {"id_counter": len(items), "custom_size": False, "items": items}})
coll = {"name": "preset-test", "sources": sources, "groups": [], "scene_order": [{"name": "Grid"}],
        "current_scene": "Grid", "current_program_scene": "Grid", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "preset-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "preset-test", "--wait", "12", "--pattern",
                      r"preset-test|custom shader|error|screenshot|Not all shader"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    loaded = failed = 0
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        loaded += "custom shader: loaded" in l
        failed += "failed to compile" in l
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            # keep the user's Videos folder clean: move the shot into .cache
            dst = os.path.join(root, ".cache", "presets.png")
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
    print("LOADED", loaded, "FAILED", failed)
