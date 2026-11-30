# Builds the "detect-test" scene collection for AI Detect (myobs) in the private run copy "detect".
# Test photos (Wikimedia Commons, see .cache/detect): street (people, cars), horses, dogs (CC0), cat + dog.
#   python plugins/myobs-ai/test/detect_test_setup.py [--device 0|1] [--model 0..4] [--faces] [--settings JSON]
# Then: python myobs/scripts/private_run.py --name detect --collection detect-test --wait 25
#       --shot .cache\detect\shot.png --pattern "myobs-ai|error"
# Quadrants: boxes + labels + IDs + count + zone | precise person blur | stickers on animals | follow cam on a horse.
# --faces: YuNet faces with landmarks | pixelated faces (person photo from ai_test_setup.py).
import argparse, glob, json, os, shutil, subprocess, uuid

ap = argparse.ArgumentParser()
ap.add_argument("--device", type=int, default=0, help="0 = GPU (DirectML), 1 = CPU")
ap.add_argument("--model", type=int, default=1, help="0 small, 1 medium, 2 large, 3 faces, 4 custom")
ap.add_argument("--faces", action="store_true")
ap.add_argument("--masks", action="store_true", help="3x2 grid: every mask mode")
ap.add_argument("--settings", default="{}", help="extra settings for every filter, JSON")
ap.add_argument("--solo", type=int, default=0, help="show only quadrant N (1-4) full canvas")
ap.add_argument("--zoom", default="", help="with --solo: crop x,y,w,h in source pixels, scaled to fill")
a = ap.parse_args()

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
media = os.path.join(os.path.dirname(root), ".cache", "detect")
if not os.path.isdir(media):
    media = os.path.join(root, ".cache", "detect")
out_dir = os.path.join(root, ".cache", "detect")
os.makedirs(out_dir, exist_ok=True)

rd = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo")
td = os.path.join(root, ".cache", "private", "detect")
if not os.path.exists(os.path.join(td, "bin", "64bit", "obs64.exe")):
    subprocess.run(["robocopy", rd, td, "/E", "/NFL", "/NDL", "/NJH", "/NJS", "/NP", "/XF", "*.pdb",
                    "/XD", "logs", "myobs-backups", "crashes", "scenes"], check=False)
bdir = os.path.join(root, "build_x64", "plugins", "myobs-ai", "RelWithDebInfo")
pdir = os.path.join(td, "core", "myobs-ai")
os.makedirs(os.path.join(pdir, "data", "models"), exist_ok=True)
for f in ("onnxruntime.dll", "onnxruntime_providers_shared.dll", "DirectML.dll"):
    src_f, dst_f = os.path.join(bdir, f), os.path.join(pdir, f)
    if os.path.exists(src_f) and (not os.path.exists(dst_f) or os.path.getsize(dst_f) != os.path.getsize(src_f)):
        shutil.copy2(src_f, pdir)
for m in glob.glob(os.path.join(bdir, "models", "*.onnx")):
    dst = os.path.join(pdir, "data", "models", os.path.basename(m))
    if not os.path.exists(dst) or os.path.getsize(dst) != os.path.getsize(m):
        shutil.copy2(m, dst)
scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)

extra = json.loads(a.settings)

def classes(ids):
    return {"cls_%d" % i: (i in ids) for i in range(81)}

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

def det(settings):
    fs = {"model": a.model, "device": a.device, "log_timing": True}
    fs.update(settings)
    fs.update(extra)
    return [src("AI Detect", "myobs_ai_detect_filter", fs)]

json_out = os.path.join(out_dir, "detections.json").replace("\\", "/")
if a.faces:
    person = os.path.join(root, ".cache", "ai", "test_person.png")
    quads = [
        ("faces_landmarks", person, det({"model": 3, "show_kps": True, "label_id": True, "corner_style": 1,
                                         "thickness": 5}), 0, 270),
        ("faces_pixelate", person, det({"model": 3, "mask_mode": 2, "mask_shape": 2, "pixel_size": 28,
                                        "show_boxes": False, "show_labels": False}), 960, 270),
    ]
elif a.masks:
    street, dogs = os.path.join(media, "street.png"), os.path.join(media, "dogs.png")
    people, dogcls = classes([0]), classes([16])
    off = {"show_boxes": False, "show_labels": False}
    quads = [
        ("m_pixelate", dogs, det(dict(dogcls, mask_mode=2, pixel_size=24, **off)), 0, 0),
        ("m_solid", dogs, det(dict(dogcls, mask_mode=3, mask_shape=2, mask_color=0xFF0000FF, **off)), 640, 0),
        ("m_transparent", dogs, det(dict(dogcls, mask_mode=4, **off)), 1280, 0),
        ("m_invert_blur", dogs, det(dict(dogcls, mask_mode=1, blur=80, mask_invert=True, **off)), 0, 360),
        ("m_binary", street, det(dict(people, mask_mode=6, precise=True, **off)), 640, 360),
        ("m_precise_solid", street, det(dict(people, mask_mode=3, precise=True, mask_color=0xFF00FF00, **off)),
         1280, 360),
    ]
else:
    people = classes([0])
    q1 = dict(classes([0, 1, 2, 3, 5, 7]), label_id=True, show_count=True, count_pos=1, show_trails=True,
              z1_enabled=True, z1_name="Crossing", z1_x=55.0, z1_y=20.0, z1_w=40.0, z1_h=55.0,
              r1_enabled=True, r1_zone=1, r1_class=0, r1_event=0, r1_action=0, r1_cooldown=1.0,
              json_on=True, json_path=json_out, json_interval=0.5)
    q2 = dict(people, mask_mode=1, blur=70, precise=True, precise_max=8, show_boxes=False, show_labels=False)
    q3 = dict(classes([15, 16]), mask_mode=5, sticker_scale=90, show_boxes=True, corner_style=1, thickness=6,
              fill_alpha=15.0, label_size=3.0)
    q4 = dict(classes([17]), follow=True, target_mode=0, obj_size=55.0, smoothing=0.0, label_id=True)
    quads = [("street_overlay", os.path.join(media, "street.png"), det(q1), 0, 0),
             ("street_blur_people", os.path.join(media, "street.png"), det(q2), 960, 0),
             ("catdog_stickers", os.path.join(media, "catdog.png"), det(q3), 0, 540),
             ("horses_follow", os.path.join(media, "horses.png"), det(q4), 960, 540)]

sources, items = [], []
for n, (name, path, filters, x, y) in enumerate(quads):
    if a.solo and n + 1 != a.solo:
        continue
    s = src(name, "image_source", {"file": path.replace("\\", "/")}, filters)
    sources.append(s)
    if a.solo:
        it = item(n + 1, name, s["uuid"], 0, 0, 1.0)
        if a.zoom:
            zx, zy, zw, zh = [int(v) for v in a.zoom.split(",")]
            k = min(1920 / zw, 1080 / zh)
            it.update({"crop_left": zx, "crop_top": zy, "crop_right": 1920 - zx - zw,
                       "crop_bottom": 1080 - zy - zh, "scale": {"x": k, "y": k}})
        items.append(it)
    else:
        items.append(item(n + 1, name, s["uuid"], x, y, 1.0 / 3.0 if a.masks else 0.5))

if a.masks:  # checkerboard-ish backdrop so the transparent mode shows through
    bg = src("backdrop", "color_source_v3", {"color": 0xFFFF00FF, "width": 1920, "height": 1080})
    sources.insert(0, bg)
    items.insert(0, item(0, "backdrop", bg["uuid"], 0, 0, 1.0))
scene = src("Detect", "scene", {"id_counter": len(items), "custom_size": False, "items": items})
coll = {"name": "detect-test", "sources": [scene] + sources, "groups": [], "scene_order": [{"name": "Detect"}],
        "current_scene": "Detect", "current_program_scene": "Detect", "transitions": [], "modules": {}}
out = os.path.join(scenes, "detect-test.json")
json.dump(coll, open(out, "w", encoding="utf-8"), indent=1)
print("ok", out)
