# Isolated test for Move Source, Move Value, Scale to Sound and Mouse Zoom (myobs-vfx).
# Builds a "move-test" collection in a private rundir copy and runs it via private_run.py,
# so the user's running myobs is never touched. Usage: python myobs/scripts/move_zoom_test.py
import json, os, re, subprocess, sys, uuid

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
name = "movetest"
td = os.path.join(root, ".cache", "private", name)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
wav = os.path.join(root, ".cache", "vfx", "test.wav").replace("\\", "/")
img = os.path.join(root, ".cache", "vfx", "test.png").replace("\\", "/")
probe = os.path.join(root, "myobs", "scripts", "move_probe.lua").replace("\\", "/")


def U():
    return str(uuid.uuid4())


def flt(fid, fname, settings):
    return {"name": fname, "uuid": U(), "id": fid, "versioned_id": fid, "settings": settings}


def first_monitor_id():
    # same id the display capture stores: the device interface name of \\.\DISPLAY1
    import ctypes
    class DD(ctypes.Structure):
        _fields_ = [("cb", ctypes.c_uint32), ("DeviceName", ctypes.c_char * 32), ("DeviceString", ctypes.c_char * 128),
                    ("StateFlags", ctypes.c_uint32), ("DeviceID", ctypes.c_char * 128), ("DeviceKey", ctypes.c_char * 128)]
    for i in range(1, 9):
        d = DD()
        d.cb = ctypes.sizeof(DD)
        if ctypes.windll.user32.EnumDisplayDevicesA(b"\\\\.\\DISPLAY%d" % i, 0, ctypes.byref(d), 1):
            return d.DeviceID.decode()
    return ""


beat, pic, disp, main, desk = U(), U(), U(), U(), U()
sources = [
    {"name": "Beat", "uuid": beat, "id": "ffmpeg_source", "versioned_id": "ffmpeg_source",
     "settings": {"local_file": wav, "is_local_file": True, "looping": True}, "volume": 1.0},
    {"name": "Picture", "uuid": pic, "id": "image_source", "versioned_id": "image_source",
     "settings": {"file": img},
     "filters": [
         flt("color_filter_v2", "CC", {}),
         flt("myobs_scale_sound_filter", "Scale", {"ar_source": "Beat", "max_scale": 150.0}),
         flt("myobs_move_value_filter", "MV-sat", {"target_filter": "CC", "setting": "saturation", "value": -1.0,
                                                   "mode": 3, "duration": 0.8, "hold": 0.2, "start_on_load": True}),
     ]},
    {"name": "Display", "uuid": disp, "id": "monitor_capture", "versioned_id": "monitor_capture",
     "settings": {"capture_cursor": True, "monitor_id": first_monitor_id()},
     "filters": [flt("myobs_mouse_zoom_filter", "Zoom", {"trigger": 4, "zoom": 2.0})]},
    {"name": "Main", "uuid": main, "id": "scene", "versioned_id": "scene",
     "settings": {"id_counter": 3, "custom_size": False, "items": [
         {"name": "Display", "source_uuid": disp, "visible": True, "id": 3, "pos": {"x": 900, "y": 400},
          "scale": {"x": 0.3, "y": 0.3}, "align": 5, "bounds_type": 0},
         {"name": "Beat", "source_uuid": beat, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
          "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0},
         {"name": "Picture", "source_uuid": pic, "visible": True, "id": 2, "pos": {"x": 100, "y": 100},
          "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0}]},
     "filters": [
         flt("myobs_move_source_filter", "MS", {"item": "Picture", "set_pos": True, "pos_x": 600.0, "pos_y": 300.0,
                                                "set_rot": True, "rot": 45.0, "set_crop": True, "crop_l": 50,
                                                "mode": 2, "duration": 1.0, "hold": 0.5, "start_on_load": True,
                                                "next_move": "MV-color"}),
         flt("myobs_move_value_filter", "MV-color", {"target_source": "Picture", "target_filter": "CC",
                                                     "setting": "color_multiply", "value_color": 0xFF0000FF,
                                                     "mode": 0, "duration": 0.6}),
     ]},
    {"name": "Desk", "uuid": desk, "id": "scene", "versioned_id": "scene",
     "settings": {"id_counter": 1, "custom_size": False, "items": [
         {"name": "Display", "source_uuid": disp, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
          "scale": {"x": 0.5, "y": 0.5}, "align": 5, "bounds_type": 0}]}},
]
coll = {"name": "move-test", "sources": sources, "groups": [], "scene_order": [{"name": "Main"}, {"name": "Desk"}],
        "current_scene": "Main", "current_program_scene": "Main", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300,
        "modules": {"scripts-tool": [{"path": probe, "settings": {}}]}}
json.dump(coll, open(os.path.join(scenes, "move-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", name,
                      "--collection", "move-test", "--wait", "9", "--env", "MYOBS_VFX_ZOOM_LOG=1",
                      "--pattern", "move-probe|myobs-vfx|error", "--shot", ".cache\\movetest.png"],
                     capture_output=True, text=True).stdout
print(out[-200:] if "LOG:" not in out else "")
log = re.search(r"LOG: (.*)", out)
lines = open(log.group(1), encoding="utf-8", errors="replace").read().splitlines() if log else []
keep = [l for l in lines if re.search(r"move-probe|myobs-vfx\]|error", l, re.I)]
pos = [l for l in keep if "pos=" in l]
print("\n".join(l for l in keep if "pos=" not in l and "saturation=" not in l and "scale to sound" not in l
                and "mouse zoom" not in l))
print("--- positions (every 2nd)")
print("\n".join(pos[::2][:40]))
print("--- saturation / color (every 3rd)")
print("\n".join([l for l in keep if "saturation=" in l][::3][:20]))
print("--- scale to sound")
print("\n".join([l for l in keep if "scale to sound" in l][:12]))
print("--- mouse zoom")
print("\n".join([l for l in keep if "mouse zoom" in l][:6]))
import ctypes, ctypes.wintypes as w; ctypes.windll.user32.SetProcessDPIAware(); p = w.POINT(); ctypes.windll.user32.GetCursorPos(ctypes.byref(p)); print("cursor now", p.x, p.y)  
