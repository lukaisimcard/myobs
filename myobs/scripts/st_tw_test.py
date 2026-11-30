# Isolated test for Scene Transition (myobs) + Time Warp Scan (myobs) in myobs-vfx.
# Scene A (red + white box) -> Scene B (hue-cycling color with a Time Warp Scan filter that
# starts when B goes live) using a Scene Transition whose overlay scene is a yellow box,
# base = wipe around a 50% cut, fixed 3 s. Program screenshots at several points, moved to
# .cache\sttest_<n>.png. Runs through private_run.py so the user's myobs is never touched.
#   python myobs/scripts/st_tw_test.py
import json, os, re, shutil, subprocess, sys, uuid

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "sttest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)

# switch to B at 3 s, screenshots at 3.9 / 4.5 / 5.4 / 7.5 s (transition t ~ .3 / .5 / .8 / done)
shot_lua = os.path.join(td, "st_shot.lua")
open(shot_lua, "w").write('''obs = obslua
local n = 0
local shots = {39, 45, 54, 75}
local function set_color(c)
	local src = obs.obs_get_source_by_name("Cycler")
	if src ~= nil then
		local s = obs.obs_data_create()
		obs.obs_data_set_int(s, "color", c)
		obs.obs_source_update(src, s)
		obs.obs_data_release(s)
		obs.obs_source_release(src)
	end
end
local function hue(h)
	local r, g, b = 0, 0, 0
	local i = math.floor(h * 6) % 6
	local f = h * 6 - math.floor(h * 6)
	if i == 0 then r, g, b = 1, f, 0 elseif i == 1 then r, g, b = 1 - f, 1, 0
	elseif i == 2 then r, g, b = 0, 1, f elseif i == 3 then r, g, b = 0, 1 - f, 1
	elseif i == 4 then r, g, b = f, 0, 1 else r, g, b = 1, 0, 1 - f end
	return 0xFF000000 + math.floor(b * 255) * 65536 + math.floor(g * 255) * 256 + math.floor(r * 255)
end
local function tick()
	n = n + 1
	set_color(hue((n % 20) / 20))
	if n == 30 then
		local b = obs.obs_get_source_by_name("B")
		obs.obs_frontend_set_current_scene(b)
		obs.obs_source_release(b)
		obs.script_log(obs.LOG_INFO, "[st-test] switching to B")
	end
	for _, v in ipairs(shots) do
		if n == v then
			obs.obs_frontend_take_screenshot()
			obs.script_log(obs.LOG_INFO, "[st-test] screenshot " .. v)
		end
	end
	if n > 80 then obs.timer_remove(tick) end
end
function script_load(s) obs.timer_add(tick, 100) end
''')


def U():
    return str(uuid.uuid4())


sources = []


def color(nm, c, w, h, filters=None):
    u = U()
    sources.append({"name": nm, "uuid": u, "id": "color_source", "versioned_id": "color_source_v3",
                    "settings": {"color": c, "width": w, "height": h}, "filters": filters or []})
    return u


def scene(nm, items):
    its = []
    for i, (u, n, x, y) in enumerate(items):
        its.append({"name": n, "source_uuid": u, "visible": True, "id": i + 1, "pos": {"x": x, "y": y},
                    "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0})
    sources.append({"name": nm, "uuid": U(), "id": "scene", "versioned_id": "scene",
                    "settings": {"id_counter": len(its), "custom_size": False, "items": its}})


red = color("Red", 0xFF2020D0, 1920, 1080)
box = color("WhiteBox", 0xFFFFFFFF, 400, 400)
scene("A", [(red, "Red", 0, 0), (box, "WhiteBox", 760, 340)])
tw = [{"name": "TW", "uuid": U(), "id": "myobs_timewarp_filter", "versioned_id": "myobs_timewarp_filter",
       "settings": {"duration": 2.5, "on_activate": True, "line_width": 6.0, "line_glow": 24.0,
                    "line_color": 0xFFFFFFFF, "hide_line_when_done": True}}]
cyc = color("Cycler", 0xFF00FF00, 1920, 1080, tw)
scene("B", [(cyc, "Cycler", 0, 0)])
yel = color("YellowBox", 0xC000E0FF, 900, 240)
scene("Overlay", [(yel, "YellowBox", 510, 420)])

trans = [{"name": "SceneTrans", "id": "myobs_scene_transition", "versioned_id": "myobs_scene_transition",
          "settings": {"scene": "Overlay", "custom_duration": True, "duration": 3000, "base": 2,
                       "direction": 1, "window": 40.0, "softness": 5.0, "cut_point": 50.0}}]
coll = {"name": "st-test", "sources": sources, "groups": [], "scene_order": [{"name": "A"}, {"name": "B"},
                                                                          {"name": "Overlay"}],
        "current_scene": "A", "current_program_scene": "A", "transitions": trans,
        "current_transition": "SceneTrans", "transition_duration": 3000,
        "modules": {"scripts-tool": [{"path": shot_lua.replace("\\", "/"), "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "st-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "st-test", "--wait", "14", "--pattern",
                      r"st-test|myobs-vfx|error|screenshot|effect|Not all shader|transition"],
                     capture_output=True, text=True).stdout
print(out)
m = re.search(r"LOG: (.*)", out)
if m:
    k = 0
    for l in open(m.group(1), encoding="utf-8", errors="replace"):
        s = re.search(r"Saved screenshot to '(.*)'", l)
        if s and os.path.exists(s.group(1)):
            # keep the user's Videos folder clean: move the shots into .cache
            dst = os.path.join(root, ".cache", "sttest_%d.png" % k)
            if os.path.exists(dst):
                os.remove(dst)
            shutil.move(s.group(1), dst)
            print("SCREENSHOT", dst)
            k += 1
