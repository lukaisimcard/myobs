"""Webcam Denoise (myobs) quality and ghosting test.

  python plugins/myobs-filters/test/denoise_test.py gen          # noisy 1080p test video (.cache/denoise-test)
  python plugins/myobs-filters/test/denoise_test.py collection [--off] [--settings JSON]
  python myobs/scripts/private_run.py --name denoise --collection denoise-test --wait 25 ^
         --env MYOBS_DENOISE_PROFILE=1 --env MYOBS_DENOISE_DUMP=G:/.../.cache/denoise-test/dump ^
         --pattern "Denoise|error" --shot .cache/denoise-test/shot_on.png
  python plugins/myobs-filters/test/denoise_test.py analyze      # PSNR / SSIM / trail check of the dumps

The clean scene is synthetic and deterministic (flat panels, gradients, fine stripes, a skin toned
ellipse with low contrast texture, hair like lines), with a fast object (25 px/frame) and a slow object
(3 px/frame). Noise: luma sigma ~11 common to R, G, B plus ~8 per channel chroma noise (Rec.601 luma
sigma ~12), mildly signal dependent (Poisson like). Frames are regenerated from their index, so
the analysis needs only the dumped frames (in_XXXX.ppm = what the filter got, out_XXXX.ppm = result).
"""
import argparse
import glob
import json
import os
import subprocess
import sys
import uuid

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
OUT = os.path.join(ROOT, ".cache", "denoise-test")
PRIV = os.path.join(ROOT, ".cache", "private", "denoise", "config", "obs-studio", "basic", "scenes")
W, H, N, FPS = 1920, 1080, 60, 30
SIG_Y, SIG_C = 11.0, 8.0


def fast_pos(i):
    return 160 + 25 * i, 760


def slow_pos(i):
    return 1500, 200 + 3 * i


_bg = None


def background():
    global _bg
    if _bg is not None:
        return _bg
    y, x = np.mgrid[0:H, 0:W].astype(np.float32)
    img = np.zeros((H, W, 3), np.float32)
    # smooth gradient wall
    img[..., 0] = 60 + 90 * x / W
    img[..., 1] = 70 + 50 * y / H
    img[..., 2] = 140 - 60 * x / W
    # flat panels (where the noise estimator looks)
    img[80:380, 80:520] = (150, 150, 150)
    img[80:380, 600:900] = (60, 90, 70)
    # fine detail: stripes and a checker
    stripes = (np.sin(x * 2 * np.pi / 6.0) > 0)
    reg = (slice(450, 650), slice(80, 520))
    img[reg] = np.where(stripes[reg][..., None], 200.0, 50.0)
    chk = (((x // 3) + (y // 3)) % 2).astype(np.float32)
    reg = (slice(450, 650), slice(600, 900))
    img[reg] = (40 + 160 * chk[reg])[..., None]
    # "face": skin ellipse with low contrast texture and dark hair lines on top
    face = ((x - 1150) / 230) ** 2 + ((y - 520) / 300) ** 2 < 1
    skin = np.stack([200 + 0 * x, 150 + 0 * x, 120 + 0 * x], -1)
    skin += (4 * np.sin(x * 0.9) * np.sin(y * 0.7))[..., None]
    img = np.where(face[..., None], skin, img)
    hair = (((x - 1150) / 240) ** 2 + ((y - 300) / 140) ** 2 < 1) & (y < 330)
    lines = (np.sin(x * 2 * np.pi / 5.0 + y * 0.05) > 0.3)
    img = np.where((hair & lines)[..., None], np.array([45, 35, 30], np.float32), img)
    img = np.where((hair & ~lines)[..., None], np.array([90, 70, 55], np.float32), img)
    _bg = np.clip(img, 16, 240)
    return _bg


def disk(img, cx, cy, r, color, ring=(235, 235, 235)):
    x0, x1 = max(cx - r - 8, 0), min(cx + r + 8, W)
    y0, y1 = max(cy - r - 8, 0), min(cy + r + 8, H)
    if x0 >= x1 or y0 >= y1:
        return
    y, x = np.mgrid[y0:y1, x0:x1]
    d = np.sqrt((x - cx) ** 2 + (y - cy) ** 2)
    sub = img[y0:y1, x0:x1]
    sub[d < r + 6] = ring
    sub[d < r] = color


def clean(i):
    img = background().copy()
    disk(img, *fast_pos(i % N), 90, (220, 60, 30))
    disk(img, *slow_pos(i % N), 60, (40, 160, 220))
    return img


def noisy(i):
    rng = np.random.default_rng(1000 + i)
    c = clean(i)
    lum = c.mean(-1, keepdims=True)
    scale = np.sqrt((lum + 40.0) / 160.0)  # Poisson like: darker is a little cleaner here
    n = rng.normal(0, SIG_Y, (H, W, 1)) * scale + rng.normal(0, SIG_C, (H, W, 3)) * scale
    return np.clip(np.round(c + n), 0, 255).astype(np.uint8)


def gen():
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, "noisy.mkv")
    ff = subprocess.Popen(["ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24",
                           "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-", "-c:v", "ffv1", "-pix_fmt", "bgr0",
                           "-slices", "24", "-threads", "8", path], stdin=subprocess.PIPE)
    for i in range(N):
        ff.stdin.write(noisy(i).tobytes())
    ff.stdin.close()
    ff.wait()
    from PIL import Image
    Image.fromarray(np.clip(clean(10), 0, 255).astype(np.uint8)).save(os.path.join(OUT, "clean_10.png"))
    Image.fromarray(noisy(10)).save(os.path.join(OUT, "noisy_10.png"))
    print("wrote", path, os.path.getsize(path) // 1000000, "MB")


def collection(off, settings, name, enhance=False):
    fs = {"strength": "medium", "applied_strength": "medium"}
    fid = "myobs_denoise_video_filter"
    if enhance:
        fs = {"preset": "natural", "applied_preset": "natural"}
        fid = "myobs_enhance_filter"
    fs.update(settings)
    media = {
        "name": "Noisy", "uuid": str(uuid.uuid4()), "id": "ffmpeg_source", "versioned_id": "ffmpeg_source",
        "settings": {"local_file": os.path.join(OUT, "noisy.mkv"), "is_local_file": True, "looping": True,
                     "hw_decode": False, "restart_on_activate": True},
        "mixers": 0, "enabled": True, "muted": True, "volume": 1.0, "private_settings": {},
        "filters": [{"name": "Denoise", "uuid": str(uuid.uuid4()), "id": fid,
                     "versioned_id": fid, "settings": fs, "enabled": not off}],
    }
    item = {"name": "Noisy", "source_uuid": media["uuid"], "visible": True, "locked": False, "rot": 0.0,
            "align": 5, "bounds_type": 2, "bounds_align": 0, "bounds": {"x": 1920.0, "y": 1080.0}, "id": 1,
            "pos": {"x": 0.0, "y": 0.0}, "scale": {"x": 1.0, "y": 1.0}, "scale_filter": "disable",
            "blend_method": "default", "blend_type": "normal", "private_settings": {}}
    scene = {"name": "Scene", "uuid": str(uuid.uuid4()), "id": "scene", "versioned_id": "scene",
             "settings": {"id_counter": 1, "custom_size": False, "items": [item]}, "mixers": 0, "enabled": True,
             "muted": False, "volume": 1.0, "filters": [], "private_settings": {}}
    data = {"name": name, "sources": [media, scene], "groups": [], "scene_order": [{"name": "Scene"}],
            "current_scene": "Scene", "current_program_scene": "Scene", "current_transition": "Fade",
            "transition_duration": 300, "transitions": [], "quick_transitions": [], "saved_projectors": [],
            "preview_locked": False, "scaling_enabled": False, "modules": {}}
    os.makedirs(PRIV, exist_ok=True)
    path = os.path.join(PRIV, name + ".json")
    json.dump(data, open(path, "w", encoding="utf-8"), indent=1)
    print("wrote", path)


def read_ppm(p):
    from PIL import Image
    return np.asarray(Image.open(p).convert("RGB")).astype(np.float32)


def luma(a):
    return a @ np.array([0.299, 0.587, 0.114], np.float32)


def psnr(a, b):
    mse = np.mean((a - b) ** 2)
    return 10 * np.log10(255.0 ** 2 / mse)


def ssim(a, b):
    from scipy.ndimage import gaussian_filter
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    g = lambda z: gaussian_filter(z, 1.5)
    ma, mb = g(a), g(b)
    va, vb, cab = g(a * a) - ma * ma, g(b * b) - mb * mb, g(a * b) - ma * mb
    return float(np.mean(((2 * ma * mb + c1) * (2 * cab + c2)) / ((ma * ma + mb * mb + c1) * (va + vb + c2))))


def find_index(frame):
    small = frame[::8, ::8]
    errs = [np.mean((clean(i)[::8, ::8] - small) ** 2) for i in range(N)]
    return int(np.argmin(errs))


def trail_mask(i, back=6):
    """pixels covered by the fast object in the last `back` frames but not now (where ghosts show)."""
    y, x = np.mgrid[0:H, 0:W]
    now = np.zeros((H, W), bool)
    was = np.zeros((H, W), bool)
    cx, cy = fast_pos(i)
    now |= (x - cx) ** 2 + (y - cy) ** 2 < (96 + 4) ** 2
    for k in range(1, back + 1):
        if i - k < 0:
            break
        px, py = fast_pos(i - k)
        was |= (x - px) ** 2 + (y - py) ** 2 < 96 ** 2
    return was & ~now


def analyze(dump):
    ins = sorted(glob.glob(os.path.join(dump, "in_*.ppm")))
    rows = []
    for pin in ins:
        pout = pin.replace("in_", "out_")
        if not os.path.exists(pout):
            continue
        a, o = read_ppm(pin), read_ppm(pout)
        i = find_index(a)
        c = clean(i)
        exact = np.mean(np.abs(a - noisy(i)))
        if i < 7:
            continue  # loop restart: the history has just been reset, skip the first frames
        tm = trail_mask(i)
        oc = np.array([220, 60, 30], np.float32)
        # ghost: does the error in the trail lean towards the object colour?
        dirv = (oc - c[tm]) / np.linalg.norm(oc - c[tm], axis=1, keepdims=True)
        ghost_out = float(np.mean(np.sum((o[tm] - c[tm]) * dirv, 1)))
        ghost_in = float(np.mean(np.sum((a[tm] - c[tm]) * dirv, 1)))
        rows.append(dict(f=os.path.basename(pin), idx=i, exact=exact,
                         psnr_in=psnr(a, c), psnr_out=psnr(o, c),
                         ypsnr_in=psnr(luma(a), luma(c)), ypsnr_out=psnr(luma(o), luma(c)),
                         ssim_in=ssim(luma(a), luma(c)), ssim_out=ssim(luma(o), luma(c)),
                         trail_rmse_in=float(np.sqrt(np.mean((a[tm] - c[tm]) ** 2))),
                         trail_rmse_out=float(np.sqrt(np.mean((o[tm] - c[tm]) ** 2))),
                         ghost_in=ghost_in, ghost_out=ghost_out))
        r = rows[-1]
        print(f"{r['f']} idx {i:2d} (in==noisy {exact:.2f}) RGB PSNR {r['psnr_in']:.2f} -> {r['psnr_out']:.2f}  "
              f"Y {r['ypsnr_in']:.2f} -> {r['ypsnr_out']:.2f}  SSIM {r['ssim_in']:.3f} -> {r['ssim_out']:.3f}  "
              f"trail rmse {r['trail_rmse_in']:.1f} -> {r['trail_rmse_out']:.1f} bias {r['ghost_out']:+.2f}")
    if not rows:
        sys.exit("no frames")
    m = {k: float(np.mean([r[k] for r in rows])) for k in rows[0] if k not in ("f", "idx")}
    print("MEAN over %d frames: RGB PSNR %.2f -> %.2f dB (+%.2f), luma PSNR %.2f -> %.2f, SSIM %.3f -> %.3f, "
          "trail RMSE %.1f -> %.1f, trail bias towards object %+.2f (raw %+.2f)" % (
              len(rows), m["psnr_in"], m["psnr_out"], m["psnr_out"] - m["psnr_in"], m["ypsnr_in"], m["ypsnr_out"],
              m["ssim_in"], m["ssim_out"], m["trail_rmse_in"], m["trail_rmse_out"], m["ghost_out"], m["ghost_in"]))
    # crops for a visual check: last frame, around the fast object and the face
    from PIL import Image
    last = rows[-1]
    a = read_ppm(os.path.join(dump, last["f"]))
    o = read_ppm(os.path.join(dump, last["f"].replace("in_", "out_")))
    cx, cy = fast_pos(last["idx"])
    x0 = int(np.clip(cx - 420, 0, W - 640))
    crops = []
    for img in (a, o, clean(last["idx"])):
        crops.append(np.concatenate([img[560:960, x0:x0 + 640], img[300:700, 900:1540]], 1))
    sheet = np.concatenate(crops, 0).clip(0, 255).astype(np.uint8)
    p = os.path.join(OUT, "compare.png")
    Image.fromarray(sheet).resize((640, 600)).save(p)
    print("compare sheet (rows: input, filtered, clean):", p)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["gen", "collection", "analyze"])
    ap.add_argument("--off", action="store_true")
    ap.add_argument("--enhance", action="store_true", help="use Webcam Enhance (same engine) instead")
    ap.add_argument("--settings", default="{}")
    ap.add_argument("--name", default="denoise-test")
    ap.add_argument("--dump", default=os.path.join(OUT, "dump"))
    a = ap.parse_args()
    if a.cmd == "gen":
        gen()
    elif a.cmd == "collection":
        collection(a.off, json.loads(a.settings), a.name, a.enhance)
    else:
        analyze(a.dump)
