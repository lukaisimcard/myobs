# Builds the "ai-test" scene collection: a CC0 photo of a person (Unsplash via Wikimedia Commons,
# "Man working on laptop outside", rawpixel, CC0) in four quadrants with AI Background (myobs) set to
# blur / replace with image / green screen / show mask, plus a dark copy with AI Low-light Enhance.
#   python plugins/myobs-ai/test/ai_test_setup.py [--model mediapipe] [--device 0] [--lowlight]
# Then: python myobs/scripts/private_run.py --name ai --collection ai-test --wait 25 --shot .cache\ai.png
#       --pattern "myobs-ai|error"
# The script also copies ONNX Runtime, DirectML and the models into the private run copy (private_run only
# refreshes the plugin DLL and its source data folder).
import argparse, glob, json, os, shutil, urllib.request, uuid
from PIL import Image, ImageDraw, ImageFont, ImageEnhance

ap = argparse.ArgumentParser()
ap.add_argument("--model", default="mediapipe")
ap.add_argument("--device", type=int, default=0, help="0 = GPU (DirectML), 1 = CPU")
ap.add_argument("--lowlight", action="store_true", help="test AI Low-light Enhance instead")
ap.add_argument("--settings", default="{}", help="extra AI Background settings as JSON")
a = ap.parse_args()

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
cache = os.path.join(root, ".cache", "ai")
os.makedirs(cache, exist_ok=True)
scenes = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)

photo = os.path.join(cache, "person.jpg")
if not os.path.exists(photo):
    url = "https://commons.wikimedia.org/wiki/Special:FilePath/Man_working_on_laptop_outside_(Unsplash).jpg?width=1920"
    req = urllib.request.Request(url, headers={"User-Agent": "myobs-test/1.0"})
    open(photo, "wb").write(urllib.request.urlopen(req).read())
im = Image.open(photo).convert("RGB")
im = im.resize((1920, round(1920 * im.height / im.width)))
top = (im.height - 1080) // 2
test = im.crop((0, top, 1920, top + 1080))
test_path = os.path.join(cache, "test_person.png")
test.save(test_path)
dark_path = os.path.join(cache, "test_person_dark.png")
ImageEnhance.Brightness(test).enhance(0.25).save(dark_path)

# replacement background: bright gradient with a label (obviously not the photo)
bg = Image.new("RGB", (1920, 1080))
d = ImageDraw.Draw(bg)
for y in range(1080):
    t = y / 1079
    d.line([0, y, 1920, y], fill=(int(40 + 200 * t), int(120 + 80 * (1 - t)), int(230 - 120 * t)))
for i in range(12):
    d.ellipse([i * 170, 700 + (i % 3) * 60, i * 170 + 140, 840 + (i % 3) * 60], fill=(255, 220, 60))
try:
    font = ImageFont.truetype("arialbd.ttf", 120)
except OSError:
    font = ImageFont.load_default()
d.text((360, 200), "REPLACED BACKGROUND", fill=(255, 255, 255), font=font)
bg_path = os.path.join(cache, "test_bg.png")
bg.save(bg_path)

# runtime + models into the private copy used by private_run --name ai
bdir = os.path.join(root, "build_x64", "plugins", "myobs-ai", "RelWithDebInfo")
pdir = os.path.join(root, ".cache", "private", "ai", "core", "myobs-ai")
if os.path.isdir(os.path.join(root, ".cache", "private", "ai")):
    os.makedirs(os.path.join(pdir, "data", "models"), exist_ok=True)
    for f in ("onnxruntime.dll", "onnxruntime_providers_shared.dll", "DirectML.dll"):
        if os.path.exists(os.path.join(bdir, f)):
            shutil.copy2(os.path.join(bdir, f), pdir)
    for m in glob.glob(os.path.join(bdir, "models", "*.onnx")):
        shutil.copy2(m, os.path.join(pdir, "data", "models"))

def src(name, sid, settings, filters=None):
    s = {"name": name, "uuid": str(uuid.uuid4()), "id": sid, "versioned_id": sid, "settings": settings,
         "mixers": 0, "enabled": True, "muted": False, "private_settings": {}}
    if filters:
        s["filters"] = filters
    return s

def item(i, name, uid, x, y, s):
    return {"name": name, "source_uuid": uid, "visible": True, "locked": False, "rot": 0.0, "align": 5,
            "bounds_type": 0, "id": i, "pos": {"x": x, "y": y}, "scale": {"x": s, "y": s},
            "bounds": {"x": 0.0, "y": 0.0}, "private_settings": {}}

sources, items = [], []
if a.lowlight:
    quads = [("dark_original", None, 0, 270), ("dark_enhanced", {"strength": 1.0}, 960, 270)]
    for n, (name, fs, x, y) in enumerate(quads):
        filters = None
        if fs is not None:
            fs.update({"device": a.device, "log_timing": True, "every_n": 1})
            filters = [src("AI Low-light", "myobs_ai_lowlight_filter", fs)]
        s = src(name, "image_source", {"file": dark_path.replace("\\", "/")}, filters)
        sources.append(s)
        items.append(item(n + 1, name, s["uuid"], x, y, 0.5))
else:
    modes = [("blur", 0, 0, 0), ("image", 3, 960, 0), ("green", 4, 0, 540), ("mask", 5, 960, 540)]
    extra = json.loads(a.settings)
    for n, (name, mode, x, y) in enumerate(modes):
        fs = {"mode": mode, "model": a.model, "device": a.device, "log_timing": True, "blur": 60,
              "image": bg_path.replace("\\", "/")}
        fs.update(extra)
        s = src("ai_" + name, "image_source", {"file": test_path.replace("\\", "/")},
                [src("AI Background", "myobs_ai_background_filter", fs)])
        sources.append(s)
        items.append(item(n + 1, s["name"], s["uuid"], x, y, 0.5))

scene = src("AI", "scene", {"id_counter": len(items), "custom_size": False, "items": items})
coll = {"name": "ai-test", "sources": [scene] + sources, "groups": [], "scene_order": [{"name": "AI"}],
        "current_scene": "AI", "current_program_scene": "AI", "transitions": [], "modules": {}}
out = os.path.join(scenes, "ai-test.json")
json.dump(coll, open(out, "w", encoding="utf-8"), indent=1)
print("ok", out)
