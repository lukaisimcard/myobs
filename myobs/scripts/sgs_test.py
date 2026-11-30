# Isolated test for the Stroke / Glow / Shadow filter (myobs-vfx): a transparent star+circle
# image with four different setups in a 2x2 grid, a full-resolution program screenshot after
# a few seconds. Runs through private_run.py so the user's myobs is never touched.
#   python myobs/scripts/sgs_test.py   -> prints the screenshot path
import json, math, os, re, shutil, subprocess, sys, uuid
from PIL import Image, ImageDraw

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "sgstest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
cache = os.path.join(root, ".cache", "vfx")
os.makedirs(cache, exist_ok=True)

# transparent test art: a star and a ring, anti-aliased (4x supersampled)
S = 4
W, H = 440, 300
im = Image.new("RGBA", (W * S, H * S), (0, 0, 0, 0))
d = ImageDraw.Draw(im)
cx, cy, ro, ri = 150 * S, 150 * S, 120 * S, 50 * S
pts = [(cx + (ro if i % 2 == 0 else ri) * math.sin(i * math.pi / 5), cy - (ro if i % 2 == 0 else ri) * math.cos(i * math.pi / 5))
       for i in range(10)]
d.polygon(pts, fill=(255, 200, 40, 255))
d.ellipse([290 * S, 80 * S, 420 * S, 210 * S], fill=(60, 140, 255, 255))
d.ellipse([325 * S, 115 * S, 385 * S, 175 * S], fill=(0, 0, 0, 0))
im = im.resize((W, H), Image.LANCZOS)
png = os.path.join(cache, "sgs.png")
im.save(png)
wav = os.path.join(cache, "test.wav").replace("\\", "/")

shot_lua = os.path.join(td, "sgs_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local done = false
local function shot()
	if done then return end
	done = true
	obs.obs_frontend_take_screenshot()
	obs.script_log(obs.LOG_INFO, "[sgs-test] screenshot requested")
end
function script_load(s) obs.timer_add(shot, 4000) end
''')


def U():
    return str(uuid.uuid4())


configs = [
    ("Outer+Shadow", {"stroke_width": 8.0, "shadow": True, "shadow_distance": 16.0, "shadow_blur": 14.0}),
    ("Rainbow+Glow", {"stroke_pos": 2, "stroke_width": 12.0, "fill_type": 2, "rainbow_size": 200.0,
                      "glow": True, "glow_size": 40.0, "glow_intensity": 120.0}),
    ("Inner+InnerGlow", {"stroke_pos": 1, "stroke_width": 10.0, "fill_type": 1, "stroke_color": 0xFFFFFFFF,
                         "stroke_color2": 0xFF0000FF, "iglow": True, "iglow_size": 30.0, "iglow_color": 0xFFFF00FF}),
    ("Offset+Pulse", {"stroke_width": 4.0, "stroke_offset": 8.0, "stroke_color": 0xFF00FF00, "glow": True,
                      "glow_size": 60.0, "glow_pulse": 60.0, "ar_enabled": True, "ar_source": "Beat"}),
]
sources, items = [], []
bg = U()
sources.append({"name": "BG", "uuid": bg, "id": "color_source", "versioned_id": "color_source_v3",
                "settings": {"color": 0xFF808080, "width": 1920, "height": 1080}})
items.append({"name": "BG", "source_uuid": bg, "visible": True, "id": 100, "pos": {"x": 0, "y": 0},
              "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0})
beat = U()
sources.append({"name": "Beat", "uuid": beat, "id": "ffmpeg_source", "versioned_id": "ffmpeg_source",
                "settings": {"local_file": wav, "is_local_file": True, "looping": True}, "volume": 0.0})
items.append({"name": "Beat", "source_uuid": beat, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
              "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0})
for i, (n, st) in enumerate(configs):
    u = U()
    sources.append({"name": n, "uuid": u, "id": "image_source", "versioned_id": "image_source",
                    "settings": {"file": png.replace("\\", "/")},
                    "filters": [{"name": "SGS", "uuid": U(), "id": "myobs_sgs_filter",
                                 "versioned_id": "myobs_sgs_filter", "settings": st}]})
    items.append({"name": n, "source_uuid": u, "visible": True, "id": i + 2,
                  "pos": {"x": 80 + (i % 2) * 900, "y": 60 + (i // 2) * 500},
                  "scale": {"x": 1.6, "y": 1.6}, "align": 5, "bounds_type": 0})
sc = U()
sources.append({"name": "Grid", "uuid": sc, "id": "scene", "versioned_id": "scene",
                "settings": {"id_counter": len(items), "custom_size": False, "items": items}})
coll = {"name": "sgs-test", "sources": sources, "groups": [], "scene_order": [{"name": "Grid"}],
        "current_scene": "Grid", "current_program_scene": "Grid", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "sgs-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "sgs-test", "--wait", "8", "--pattern",
                      r"sgs|myobs-vfx|error|screenshot|effect", "--shot", ".cache\\sgstest_ui.png"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            # keep the user's Videos folder clean: move the shot into .cache
            dst = os.path.join(root, ".cache", "sgstest.png")
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
