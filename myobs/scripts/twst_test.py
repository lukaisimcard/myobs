# Isolated test for Time Warp Scan + Scene Transition (myobs-vfx), via private_run.py.
#   Scene "Warp": shaking image with a Time Warp Scan (start on load, 4 s, left to right).
#   At 8 s the program switches to "B" with the Scene Transition (overlay scene "Ov", wipe).
#   Screenshots: mid scan, after scan, and 3 frames during the transition -> .cache\twst_*.png
import json, os, re, shutil, subprocess, sys, uuid

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "twsttest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
cache = os.path.join(root, ".cache", "vfx")
img_a = os.path.join(cache, "test.png").replace("\\", "/")
img_b = os.path.join(cache, "test_b.png").replace("\\", "/")
img_ov = os.path.join(cache, "sgs.png").replace("\\", "/")

shot_lua = os.path.join(td, "twst_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local n = 0
local times = {2500, 7000, 8500, 9000, 9500}
local function shot()
	n = n + 1
	obs.obs_frontend_take_screenshot()
	obs.script_log(obs.LOG_INFO, "[twst-test] screenshot " .. n)
	obs.timer_remove(shot)
	if n < #times then obs.timer_add(shot, times[n + 1] - times[n]) end
end
local function switch()
	obs.timer_remove(switch)
	local s = obs.obs_get_source_by_name("B")
	obs.obs_frontend_set_current_scene(s)
	obs.obs_source_release(s)
	obs.script_log(obs.LOG_INFO, "[twst-test] switched")
end
function script_load(s)
	obs.timer_add(shot, times[1])
	obs.timer_add(switch, 8000)
end
''')


def U():
    return str(uuid.uuid4())


def item(n, u, i, x=0, y=0, sx=1.0, sy=1.0, bounds=False):
    it = {"name": n, "source_uuid": u, "visible": True, "id": i, "pos": {"x": x, "y": y},
          "scale": {"x": sx, "y": sy}, "align": 5, "bounds_type": 0}
    if bounds:
        it.update({"bounds_type": 2, "bounds": {"x": 1920, "y": 1080}, "bounds_align": 0})
    return it


sources = []
shake = {"strength": 0.0, "handheld": 100.0, "hh_x": 120.0, "hh_y": 80.0, "hh_roll": 8.0, "hh_speed": 400.0}
ia, ib, iov = U(), U(), U()
sources.append({"name": "ImgA", "uuid": ia, "id": "image_source", "versioned_id": "image_source",
                "settings": {"file": img_a},
                "filters": [{"name": "Shake", "uuid": U(), "id": "myobs_shake_filter",
                             "versioned_id": "myobs_shake_filter", "settings": shake},
                            {"name": "Warp", "uuid": U(), "id": "myobs_timewarp_filter",
                             "versioned_id": "myobs_timewarp_filter",
                             "settings": {"start_on_load": True, "duration": 4.0, "direction": 2,
                                          "line_width": 6.0, "line_glow": 24.0}}]})
sources.append({"name": "ImgB", "uuid": ib, "id": "image_source", "versioned_id": "image_source",
                "settings": {"file": img_b}})
sources.append({"name": "OvImg", "uuid": iov, "id": "image_source", "versioned_id": "image_source",
                "settings": {"file": img_ov},
                "filters": [{"name": "Shake", "uuid": U(), "id": "myobs_shake_filter",
                             "versioned_id": "myobs_shake_filter", "settings": shake}]})
for n, u in (("Warp", ia), ("B", ib)):
    sources.append({"name": n, "uuid": U(), "id": "scene", "versioned_id": "scene",
                    "settings": {"id_counter": 1, "custom_size": False, "items": [item(n + "i", u, 1, bounds=True)]}})
sources.append({"name": "Ov", "uuid": U(), "id": "scene", "versioned_id": "scene",
                "settings": {"id_counter": 1, "custom_size": False,
                             "items": [item("OvImg", iov, 1, 300, 150, 3.0, 3.0)]}})
trans = [{"name": "ST", "id": "myobs_scene_transition",
          "settings": {"scene": "Ov", "custom_duration": True, "duration": 2000, "cut_point": 50.0,
                       "base": 2, "window": 60.0, "softness": 15.0, "fade_in": 10.0, "fade_out": 10.0}}]
coll = {"name": "twst-test", "sources": sources, "groups": [],
        "scene_order": [{"name": "Warp"}, {"name": "B"}, {"name": "Ov"}],
        "current_scene": "Warp", "current_program_scene": "Warp", "transitions": trans,
        "current_transition": "ST", "transition_duration": 2000,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "twst-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "twst-test", "--wait", "22", "--pattern",
                      r"twst|myobs-vfx|error|screenshot|effect|transition", "--shot", ".cache\\twst_ui.png"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    k = 0
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            k += 1
            dst = os.path.join(root, ".cache", "twst_%d.png" % k)
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
