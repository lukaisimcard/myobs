# Builds the "ntsc-test" scene collection: a 1920x1080 test image with the NTSC / VHS (ntsc-rs) filter on it.
#   python plugins/myobs-ntsc/test/ntsc_test_setup.py [--height 480] [--preset 0] [--json path.json]
# Then: python myobs/scripts/private_run.py --name ntsc --collection ntsc-test --wait 25 --shot .cache\ntsc.png
#       --pattern "myobs-ntsc|error"
import argparse, json, os, uuid
from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument("--height", type=int, default=480)
ap.add_argument("--settings", default="{}", help="extra filter settings as JSON")
a = ap.parse_args()

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
cache = os.path.join(root, ".cache", "ntsc")
os.makedirs(cache, exist_ok=True)
scenes = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio", "basic", "scenes")

W, H = 1920, 1080
img = Image.new("RGB", (W, H), (20, 20, 30))
d = ImageDraw.Draw(img)
bars = [(192, 192, 192), (192, 192, 0), (0, 192, 192), (0, 192, 0), (192, 0, 192), (192, 0, 0), (0, 0, 192)]
bw = W // len(bars)
for i, c in enumerate(bars):
    d.rectangle([i * bw, 0, (i + 1) * bw, int(H * 0.6)], fill=c)
for x in range(W):
    v = int(255 * x / W)
    d.line([x, int(H * 0.6), x, int(H * 0.7)], fill=(v, v, v))
d.rectangle([0, int(H * 0.7), W, H], fill=(10, 10, 10))
try:
    font = ImageFont.truetype("arialbd.ttf", 110)
except OSError:
    font = ImageFont.load_default()
d.text((80, int(H * 0.74)), "myobs NTSC / VHS test", fill=(255, 255, 255), font=font)
d.ellipse([1500, 780, 1800, 1060], fill=(255, 40, 40))
path = os.path.join(cache, "test.png")
img.save(path)

def src(name, sid, settings, filters=None):
    s = {"name": name, "uuid": str(uuid.uuid4()), "id": sid, "versioned_id": sid, "settings": settings,
         "mixers": 0, "enabled": True, "muted": False, "private_settings": {}}
    if filters:
        s["filters"] = filters
    return s

fs = {"myobs_proc_height": a.height, "myobs_log_timing": True}
fs.update(json.loads(a.settings))
filt = src("NTSC", "myobs_ntsc_filter", fs)
image = src("ntsc_img", "image_source", {"file": path.replace("\\", "/")}, [filt])
item = {"name": "ntsc_img", "source_uuid": image["uuid"], "visible": True, "locked": False, "rot": 0.0, "align": 5,
        "bounds_type": 0, "id": 1, "pos": {"x": 0.0, "y": 0.0}, "scale": {"x": 1.0, "y": 1.0},
        "bounds": {"x": 0.0, "y": 0.0}, "private_settings": {}}
scene = src("NTSC", "scene", {"id_counter": 1, "custom_size": False, "items": [item]})
coll = {"name": "ntsc-test", "sources": [scene, image], "groups": [], "scene_order": [{"name": "NTSC"}],
        "current_scene": "NTSC", "current_program_scene": "NTSC", "transitions": [], "modules": {}}
json.dump(coll, open(os.path.join(scenes, "ntsc-test.json"), "w", encoding="utf-8"), indent=1)
print("ok", os.path.join(scenes, "ntsc-test.json"))
