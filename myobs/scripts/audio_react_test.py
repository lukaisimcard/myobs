# Isolated audio-react test: runs a private copy of the rundir so the user's running myobs
# (virtual camera, capture card) is never touched. Usage: python myobs/scripts/audio_react_test.py
import json, os, shutil, subprocess, time, uuid, re

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
rd = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo")
td = os.path.join(root, ".cache", "artest_rundir")
wav = os.path.join(root, ".cache", "vfx", "test.wav").replace("\\", "/")
img = os.path.join(root, ".cache", "vfx", "test.png").replace("\\", "/")

if not os.path.exists(td):
    subprocess.run(["robocopy", rd, td, "/E", "/NFL", "/NDL", "/NJH", "/NJS", "/XF", "*.pdb",
                    "/XD", "logs", "myobs-backups", "crashes"], check=False)
# fresh plugin build
shutil.copy2(os.path.join(root, "build_x64", "plugins", "myobs-vfx", "RelWithDebInfo", "myobs-vfx.dll"),
             os.path.join(td, "core", "myobs-vfx", "myobs-vfx.dll"))
for loc in ("en-US.ini",):
    dst = os.path.join(td, "core", "myobs-vfx", "data", "locale")
    if os.path.isdir(dst):
        shutil.copy2(os.path.join(root, "plugins", "myobs-vfx", "data", "locale", loc), dst)

def U():
    return str(uuid.uuid4())

beat_id, img_id, scene_id = U(), U(), U()
ar = {"ar_enabled": True, "ar_source": "Beat", "ar_band": 1, "ar_response": 1}
sources = [
    {"name": "Beat", "uuid": beat_id, "id": "ffmpeg_source", "versioned_id": "ffmpeg_source",
     "settings": {"local_file": wav, "is_local_file": True, "looping": True, "restart_on_activate": True},
     "monitoring_type": 0, "volume": 1.0, "muted": False},
    {"name": "Picture", "uuid": img_id, "id": "image_source", "versioned_id": "image_source",
     "settings": {"file": img},
     "filters": [
         {"name": "Shake", "uuid": U(), "id": "myobs_shake_filter", "versioned_id": "myobs_shake_filter",
          "settings": dict(ar, ar_beat_shake=True, ar_beat_punch=True, ar_amount=100.0)},
         {"name": "Glitch", "uuid": U(), "id": "myobs_glitch_filter", "versioned_id": "myobs_glitch_filter",
          "settings": dict(ar, strength=0.0, frequency=0.0)},
         {"name": "3D", "uuid": U(), "id": "myobs_transform3d_filter", "versioned_id": "myobs_transform3d_filter",
          "settings": dict(ar, yaw=0.0, zoom=1.0, ar_response=0, ar_band=0)},
         {"name": "Bloom", "uuid": U(), "id": "myobs_bloom_filter", "versioned_id": "myobs_bloom_filter",
          "settings": dict(ar)},
     ]},
    {"name": "Scene", "uuid": scene_id, "id": "scene", "versioned_id": "scene",
     "settings": {"id_counter": 2, "custom_size": False, "items": [
         {"name": "Beat", "source_uuid": beat_id, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
          "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0},
         {"name": "Picture", "source_uuid": img_id, "visible": True, "id": 2, "pos": {"x": 320, "y": 180},
          "scale": {"x": 2, "y": 2}, "align": 5, "bounds_type": 0}]}},
]
coll = {"name": "ar-test", "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300, "modules": {}}
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
json.dump(coll, open(os.path.join(scenes, "ar-test.json"), "w", encoding="utf-8"), indent=1)

binp = os.path.join(td, "bin", "64bit")
env = dict(os.environ, MYOBS_VFX_AUDIO_LOG="1")
p = subprocess.Popen([os.path.join(binp, "obs64.exe"), "--multi", "--disable-shutdown-check",
                      "--collection", "ar-test", "--minimize-to-tray"], cwd=binp, env=env)
time.sleep(14)
p.terminate()  # only our own process
p.wait(15)
logs = os.path.join(td, "config", "obs-studio", "logs")
log = max((os.path.join(logs, f) for f in os.listdir(logs)), key=os.path.getmtime)
lines = [l.rstrip() for l in open(log, encoding="utf-8", errors="replace") if "audio react" in l or "error" in l.lower()]
beats = {}
for l in lines:
    m = re.search(r"audio react '([^']*)': beat", l)
    if m:
        beats[m.group(1)] = beats.get(m.group(1), 0) + 1
print("\n".join(lines[:40]))
print("BEAT LINES:", sum(beats.values()), "LOG:", log)
