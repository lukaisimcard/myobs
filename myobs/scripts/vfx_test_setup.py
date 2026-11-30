# Prepares the "vfx-test" scene collection: test image, test audio, a copy of the
# collection with the vfx_test.lua script attached.  Usage: python myobs/scripts/vfx_test_setup.py
import json, math, os, struct, wave
from PIL import Image, ImageDraw

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
cache = os.path.join(root, ".cache", "vfx")
os.makedirs(cache, exist_ok=True)
rd = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo")
scenes = os.path.join(rd, "config", "obs-studio", "basic", "scenes")

# test image: gradient, color blocks, bright shapes (for bloom) and grid lines
W, H = 640, 360
img = Image.new("RGBA", (W, H))
px = img.load()
for y in range(H):
    for x in range(W):
        px[x, y] = (int(40 + 120 * x / W), int(30 + 80 * y / H), int(120 - 60 * x / W), 255)
d = ImageDraw.Draw(img)
for i, c in enumerate([(255, 60, 60), (60, 255, 90), (70, 120, 255), (255, 220, 40)]):
    d.rectangle([30 + i * 150, 40, 140 + i * 150, 150], fill=c + (255,))
d.ellipse([250, 190, 390, 330], fill=(255, 255, 255, 255))
for x in range(0, W, 40):
    d.line([x, 0, x, H], fill=(0, 0, 0, 255))
d.text((20, 320), "myobs VFX test", fill=(255, 255, 255, 255))
img.save(os.path.join(cache, "test.png"))
Image.new("RGBA", (W, H), (30, 90, 160, 255)).save(os.path.join(cache, "test_b.png"))

# test audio: beats + sweeping tone, 60 s
sr = 48000
with wave.open(os.path.join(cache, "test.wav"), "wb") as w:
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(sr)
    frames = bytearray()
    for i in range(sr * 60):
        t = i / sr
        f = 100 + 4000 * ((t % 4) / 4) ** 2
        s = 0.3 * math.sin(2 * math.pi * f * t)
        beat = t % 0.5
        s += 0.5 * math.sin(2 * math.pi * 60 * t) * math.exp(-beat * 12)
        frames += struct.pack("<h", int(max(-1, min(1, s)) * 32000))
    w.writeframes(bytes(frames))

src = json.load(open(os.path.join(scenes, "Untitled.json"), encoding="utf-8"))
src["name"] = "vfx-test"
src["transitions"] = [{"name": n, "id": i, "settings": {}} for n, i in [
    ("Cube 3D", "myobs_cube_transition"), ("Flip 3D", "myobs_flip_transition"), ("Zoom 3D", "myobs_zoom_transition"),
    ("Move", "myobs_move_transition"), ("Page Curl", "myobs_pagecurl_transition"),
    ("Shatter", "myobs_shatter_transition")]]
src["modules"]["scripts-tool"] = [{"path": os.path.join(root, "myobs", "scripts", "vfx_test.lua").replace("\\", "/"),
                                   "settings": {}}]
json.dump(src, open(os.path.join(scenes, "vfx-test.json"), "w", encoding="utf-8"), indent=4)
print("ok", cache)
