# Kick sync test for myobs-vfx audio react (Shake + Scale to Sound in "Kick drum hits" mode).
#
#   python myobs/scripts/kick_sync_test.py [--wait 26]
#
# 1. Writes .cache/vfx/kick_test.wav: 1 s silence, then 16 s of 120 BPM kicks (sine sweep
#    150->50 Hz + click, varying velocity) over a legato bass line, plucked off-beat bass notes
#    and hi-hats, then 3 s of bass + hats without kicks (anything detected there is false).
# 2. Plays it through a Media Source in a private, off-screen myobs (private_run.py) with Shake
#    and Scale to Sound filters on an image, MYOBS_VFX_AUDIO_LOG / MYOBS_VFX_SHAKE_LOG on.
# 3. Matches the logged kick onsets to the known kick times and prints the timing error of the
#    onset (audio clock) and of the frame the hit landed on, false triggers, misses, and the
#    shake amplitude per velocity.
import argparse, json, os, re, subprocess, sys, uuid, wave
import numpy as np

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
ap = argparse.ArgumentParser()
ap.add_argument("--wait", type=float, default=26)
ap.add_argument("--name", default="kicksync")
a = ap.parse_args()

SR = 48000
LEAD, BEAT, NKICK, TAIL = 1.0, 0.5, 32, 3.0
VEL = [1.0, 0.45, 0.75, 0.6, 0.9, 0.4, 0.65, 0.85]
kicks = [(LEAD + i * BEAT, VEL[i % len(VEL)]) for i in range(NKICK)]
dur = LEAD + NKICK * BEAT + TAIL
n = int(dur * SR)
t = np.arange(n) / SR
x = np.zeros(n)
rng = np.random.default_rng(1)

# kicks: sine sweep 150 -> 50 Hz with a click
for k0, v in kicks:
    i0 = int(round(k0 * SR))
    m = int(0.35 * SR)
    tt = np.arange(m) / SR
    f = 50 + 100 * np.exp(-tt / 0.03)
    ph = 2 * np.pi * np.cumsum(f) / SR
    body = np.sin(ph) * np.exp(-tt / 0.16)
    click = np.zeros(m)
    c = int(0.002 * SR)
    click[:c] = rng.uniform(-1, 1, c) * np.linspace(1, 0, c)
    x[i0:i0 + m] += 0.8 * v * (body + 0.4 * click)

# legato bass line (continuous phase, pitch change every 1/8 note), 1 s .. end
notes = [55.0, 55.0, 82.4, 73.4, 65.4, 55.0, 98.0, 82.4]
seg = (np.floor((t - LEAD) / 0.25).astype(int)) % len(notes)
freq = np.array(notes)[seg]
ph = 2 * np.pi * np.cumsum(freq) / SR
bass_amp = np.where(t >= LEAD, 0.28, 0.0)
# second half of the kick section: plucked off-beat notes (40 ms gap, 30 ms attack) instead
pl = (t >= LEAD + 8.0) & (t < LEAD + NKICK * BEAT)
pos = np.mod(t - LEAD - 0.25, 0.5)  # 0 at each off-beat
pluck = np.where(pos < 0.03, pos / 0.03, np.exp(-(pos - 0.03) / 0.35))
pluck = np.where(pos > 0.46, 0.0, pluck)
bass_amp = np.where(pl, 0.3 * pluck, bass_amp)
end = LEAD + NKICK * BEAT  # legato bass fades back in after the plucked part
bass_amp = np.where(t >= end, 0.28 * np.clip((t - end) / 0.3, 0, 1), bass_amp)
x += bass_amp * (np.sin(ph) + 0.3 * np.sin(2 * ph))

# hi-hats on every 1/16 (accent on the off-beat 1/8)
hh = rng.uniform(-1, 1, n)
hh = np.diff(np.concatenate([[0.0], np.diff(np.concatenate([[0.0], hh]))]))  # crude high-pass
for j in range(int((dur - LEAD) / 0.125)):
    i0 = int((LEAD + j * 0.125) * SR)
    m = int(0.05 * SR)
    e = np.exp(-np.arange(m) / SR / 0.012) * (0.25 if j % 4 == 2 else 0.12)
    x[i0:i0 + m] += hh[i0:i0 + m] * e[: max(0, min(m, n - i0))]

x *= 0.75 / np.max(np.abs(x))
pcm = (np.clip(x, -1, 1) * 32767).astype(np.int16)
os.makedirs(os.path.join(root, ".cache", "vfx"), exist_ok=True)
wav = os.path.join(root, ".cache", "vfx", "kick_test.wav")
with wave.open(wav, "wb") as w:
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(SR)
    w.writeframes(np.repeat(pcm, 2).tobytes())
img = os.path.join(root, ".cache", "vfx", "test.png")

# collection
def U():
    return str(uuid.uuid4())

beat_id, img_id = U(), U()
ar = {"ar_enabled": True, "ar_source": "Beat", "ar_react": 0}
sources = [
    {"name": "Beat", "uuid": beat_id, "id": "ffmpeg_source", "versioned_id": "ffmpeg_source",
     "settings": {"local_file": wav.replace("\\", "/"), "is_local_file": True, "looping": False,
                  "restart_on_activate": True},
     "monitoring_type": 0, "volume": 1.0, "muted": False},
    {"name": "Picture", "uuid": img_id, "id": "image_source", "versioned_id": "image_source",
     "settings": {"file": img.replace("\\", "/")},
     "filters": [
         {"name": "Shake", "uuid": U(), "id": "myobs_shake_filter", "versioned_id": "myobs_shake_filter",
          "settings": dict(ar, ar_beat_shake=True, ar_beat_punch=True, ar_amount=100.0, strength=40.0,
                           rotation=2.0)},
         {"name": "Zoom", "uuid": U(), "id": "myobs_scale_sound_filter", "versioned_id": "myobs_scale_sound_filter",
          "settings": dict(ar, min_scale=100.0, max_scale=120.0, ar_smooth=250.0)},
     ]},
    {"name": "Scene", "uuid": U(), "id": "scene", "versioned_id": "scene",
     "settings": {"id_counter": 2, "custom_size": False, "items": [
         {"name": "Beat", "source_uuid": beat_id, "visible": True, "id": 1, "pos": {"x": 0, "y": 0},
          "scale": {"x": 1, "y": 1}, "align": 5, "bounds_type": 0},
         {"name": "Picture", "source_uuid": img_id, "visible": True, "id": 2, "pos": {"x": 320, "y": 180},
          "scale": {"x": 2, "y": 2}, "align": 5, "bounds_type": 0}]}},
]
coll = {"name": "kick-sync-test", "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "transitions": [],
        "current_transition": "Fade", "transition_duration": 300, "modules": {}}
scenes = os.path.join(root, ".cache", "private", a.name, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
json.dump(coll, open(os.path.join(scenes, "kick-sync-test.json"), "w", encoding="utf-8"), indent=1)

out = subprocess.run([sys.executable, os.path.join(root, "myobs", "scripts", "private_run.py"), "--name", a.name,
                      "--collection", "kick-sync-test", "--wait", str(a.wait), "--pattern", "error|crash",
                      "--env", "MYOBS_VFX_AUDIO_LOG=1", "--env", "MYOBS_VFX_SHAKE_LOG=1"],
                     capture_output=True, text=True).stdout
m = re.search(r"LOG: (.*)", out)
if not m:
    sys.exit("no log:\n" + out)
log = open(m.group(1).strip(), encoding="utf-8", errors="replace").read().splitlines()
for l in log:
    if "first block" in l:
        print(l.split("] ", 1)[-1] if "] " in l else l)

known = np.array([k for k, _ in kicks])
vel = np.array([v for _, v in kicks])
rx = re.compile(r"audio react '([^']*)': kick at ([\d.]+) s strength ([\d.]+) frame-onset ([-+\d.]+) ms arrive ([-+\d.]+)")
per = {}
cancelled = {}
refine = {}
rxr = re.compile(r"audio react '([^']*)': kick refine at ([\d.]+) s strength ([\d.]+)")
for l in log:
    mm = rxr.search(l)
    if mm:
        refine[(mm.group(1), mm.group(2))] = float(mm.group(3))
for l in log:
    mm = rx.search(l)
    if mm:
        g = [float(v) for v in mm.groups()[1:]]
        g[1] = refine.get((mm.group(1), mm.group(2)), g[1])  # final strength
        if g[1] == 0.0:  # tentative kick cancelled (shown for a frame or two)
            cancelled[mm.group(1)] = cancelled.get(mm.group(1), 0) + 1
            continue
        per.setdefault(mm.group(1), []).append(tuple(g))
shake_amp = []
for l in log:
    mm = re.search(r"shake 'Shake': hit amp ([\d.]+) peak offset ([\d.]+) px", l)
    if mm:
        shake_amp.append((float(mm.group(1)), float(mm.group(2))))

ok = True
for name, ev in per.items():
    det_err, vis_err, false, matched, strengths, arrive = [], [], 0, set(), {}, []
    for s, st, late, arr in ev:
        i = int(np.argmin(np.abs(known - s)))
        e = (s - known[i]) * 1000
        if abs(e) > 50 or i in matched:
            false += 1
            print(f"  [{name}] FALSE trigger at {s:.3f} s (nearest kick {known[i]:.2f}, {e:+.1f} ms)")
            continue
        matched.add(i)
        det_err.append(e)
        vis_err.append(e + late)  # frame time - true kick time
        strengths.setdefault(vel[i], []).append(st)
        arrive.append(arr)
    missed = NKICK - len(matched)
    de, ve = np.array(det_err), np.array(vis_err)
    print(f"[{name}] detected {len(ev)}, matched {len(matched)}/{NKICK}, missed {missed}, false {false}, cancelled tentative {cancelled.get(name, 0)}")
    if len(de):
        print(f"  onset error (audio clock): mean {de.mean():+.2f} ms, mean|e| {np.abs(de).mean():.2f}, max|e| {np.abs(de).max():.2f}")
        print(f"  frame error (hit frame - kick): mean {ve.mean():+.2f} ms, mean|e| {np.abs(ve).mean():.2f}, max|e| {np.abs(ve).max():.2f}")
        print("  per kick onset/frame ms: " + " ".join(f"{d:+.1f}/{v:+.1f}" for d, v in zip(de, ve)))
        print(f"  audio block arrival vs its timestamp: {np.mean(arrive):+.1f} ms avg")
        print("  strength by velocity: " + ", ".join(f"{v:.2f}->{np.mean(s):.2f}" for v, s in sorted(strengths.items())))
    ok = ok and missed == 0 and false == 0
if shake_amp:
    # shake hits are logged in order; pair with the Shake filter's matched kicks
    ev = per.get("Shake", [])
    by = {}
    for (s, st, _, _), (amp, peak) in zip(ev, shake_amp):
        i = int(np.argmin(np.abs(known - s)))
        by.setdefault(vel[i], []).append(peak)
    print("shake peak offset by velocity: " + ", ".join(f"{v:.2f}->{np.mean(p):.1f}px" for v, p in sorted(by.items())))
    vs = sorted(by)
    mono = all(np.mean(by[vs[j]]) < np.mean(by[vs[j + 1]]) for j in range(len(vs) - 1))
    print("shake amplitude rises with velocity:", mono)
    ok = ok and mono
print("RESULT", "PASS" if ok and per else "FAIL")
