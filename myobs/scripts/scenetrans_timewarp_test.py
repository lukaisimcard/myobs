# Isolated test for Scene Transition (myobs) and Time Warp Scan (myobs) (myobs-vfx).
# Scene A: a shaking checkerboard with Time Warp Scan (start on load, 6 s sweep down).
# Scene B: blue with a "B" label. Transition: Scene Transition with an overlay "Stinger" scene
# (yellow bar + text), fixed 4 s, cut at 50 %, wipe underneath.
# Shots: 3 s (half-swept time warp), mid-transition, after the transition.
#   python myobs/scripts/scenetrans_timewarp_test.py   -> prints the screenshot paths
import json, os, re, shutil, subprocess, sys, uuid
from PIL import Image

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "sttwtest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
cache = os.path.join(root, ".cache", "vfx")
os.makedirs(cache, exist_ok=True)

# checkerboard so frozen vs. live (shaking) pixels are easy to tell apart
im = Image.new("RGBA", (800, 800))
px = im.load()
for y in range(800):
    for x in range(800):
        on = ((x // 80) + (y // 80)) % 2 == 0
        px[x, y] = (240, 240, 240, 255) if on else (200, 40, 40, 255)
png = os.path.join(cache, "checker.png")
im.save(png)

shot_lua = os.path.join(td, "sttw_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local step = 0
local function tick()
	step = step + 1
	if step == 6 then
		obs.obs_frontend_take_screenshot()
		obs.script_log(obs.LOG_INFO, "[sttw-test] shot timewarp")
	elseif step == 7 then
		local src = obs.obs_get_source_by_name("B")
		obs.obs_frontend_set_current_scene(src)
		obs.obs_source_release(src)
		obs.script_log(obs.LOG_INFO, "[sttw-test] transition started")
	elseif step == 10 then
		obs.obs_frontend_take_screenshot()
		obs.script_log(obs.LOG_INFO, "[sttw-test] shot mid transition")
	elseif step == 18 then
		obs.obs_frontend_take_screenshot()
		obs.script_log(obs.LOG_INFO, "[sttw-test] shot after")
		obs.remove_current_callback()
	end
end
function script_load(s) obs.timer_add(tick, 500) end
''')


def U():
    return str(uuid.uuid4())


def item(n, u, i, x=0, y=0, sx=1.0, sy=1.0):
    return {"name": n, "source_uuid": u, "visible": True, "id": i, "pos": {"x": x, "y": y},
            "scale": {"x": sx, "y": sy}, "align": 5, "bounds_type": 0}


def color(n, c, w=1920, h=1080):
    u = U()
    return u, {"name": n, "uuid": u, "id": "color_source", "versioned_id": "color_source_v3",
               "settings": {"color": c, "width": w, "height": h}}


def text(n, t, size, c):
    u = U()
    return u, {"name": n, "uuid": u, "id": "text_gdiplus", "versioned_id": "text_gdiplus_v3",
               "settings": {"text": t, "font": {"face": "Arial", "size": size, "flags": 1}, "color": c}}


def scene(n, items):
    u = U()
    return {"name": n, "uuid": u, "id": "scene", "versioned_id": "scene",
            "settings": {"id_counter": len(items), "custom_size": False, "items": items}}


sources = []
# scene A
ga, s = color("GreenBG", 0xFF306030); sources.append(s)
ck = U()
sources.append({"name": "Checker", "uuid": ck, "id": "image_source", "versioned_id": "image_source",
                "settings": {"file": png.replace("\\", "/")},
                "filters": [
                    {"name": "Shake", "uuid": U(), "id": "myobs_shake_filter", "versioned_id": "myobs_shake_filter",
                     "settings": {"handheld": 100.0, "hh_x": 80.0, "hh_y": 60.0, "hh_roll": 4.0, "hh_speed": 3.0}},
                    {"name": "TimeWarp", "uuid": U(), "id": "myobs_timewarp_filter",
                     "versioned_id": "myobs_timewarp_filter",
                     "settings": {"start_on_load": True, "duration": 6.0, "line_width": 6.0, "line_glow": 24.0}}]})
sources.append(scene("A", [item("GreenBG", ga, 1), item("Checker", ck, 2, 560, 140)]))
# scene B
gb, s = color("BlueBG", 0xFFA04020); sources.append(s)
tb, s = text("BLabel", "SCENE B", 200, 0xFFFFFFFF); sources.append(s)
sources.append(scene("B", [item("BlueBG", gb, 1), item("BLabel", tb, 2, 500, 400)]))
# overlay stinger scene
bar, s = color("Bar", 0xFF00D0FF, 1920, 300); sources.append(s)
tl, s = text("StLabel", "STINGER", 160, 0xFF000000); sources.append(s)
sources.append(scene("Stinger", [item("Bar", bar, 1, 0, 390), item("StLabel", tl, 2, 600, 440)]))

transitions = [{"name": "ST", "id": "myobs_scene_transition",
                "settings": {"scene": "Stinger", "custom_duration": True, "duration": 4000, "cut_point": 50.0,
                             "base": 2, "direction": 1, "window": 60.0, "softness": 10.0}}]
coll = {"name": "sttw-test", "sources": sources, "groups": [], "scene_order": [{"name": "A"}, {"name": "B"}, {"name": "Stinger"}],
        "current_scene": "A", "current_program_scene": "A", "transitions": transitions,
        "current_transition": "ST", "transition_duration": 4000,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "sttw-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "sttw-test", "--wait", "24", "--pattern",
                      r"sttw|myobs-vfx|error|screenshot|effect|transition", "--shot", ".cache\\sttwtest_ui.png"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    n = 0
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            dst = os.path.join(root, ".cache", "sttwtest_%d.png" % n)
            n += 1
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
