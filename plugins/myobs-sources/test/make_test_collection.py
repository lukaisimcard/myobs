"""Writes the myobs-sources test scene collection (sources-test).

Usage: python plugins/myobs-sources/test/make_test_collection.py
Then:  python myobs/scripts/private_run.py --name sources --collection sources-test --wait 12
           --env MYOBS_SOURCES_TEST=1 --shot .cache/sources.png --pattern "myobs|error|effect"

Canvas 1920x1080, 4x4 grid of 480x270 cells:
  Spinner (rotating gradient) | Clone crop + own filter | Clone delayed 1 s  | Clone frozen
  Radial 4 colors             | Conic scrolling          | Diamond mirror     | Clone of program scene (mirror)
  Clone of Program output     | Freeze filter (test: 3 s)| Replay 0.5x (4 s)  | Replay 1x loop, blend off
  Countdown 5:00              | Clock                    | Stopwatch {t}      | Clone of a clone
With MYOBS_SOURCES_TEST=1 the freeze freezes after 3 s and the replays start after 4 s.
"""
import json
import math
import os
import struct
import uuid
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
CONFIG = os.path.join(ROOT, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio")
COLLECTION = "sources-test"
CW, CH = 480, 270


def source(name, sid, settings, filters=()):
    return {
        "name": name, "uuid": str(uuid.uuid4()), "id": sid, "versioned_id": sid, "settings": settings,
        "mixers": 0, "enabled": True, "muted": False, "volume": 1.0, "private_settings": {},
        "filters": [{"name": fn, "uuid": str(uuid.uuid4()), "id": fid, "versioned_id": fid, "settings": fs,
                     "enabled": True} for fn, fid, fs in filters],
    }


def item(src, idx, x, y, visible=True):
    return {
        "name": src["name"], "source_uuid": src["uuid"], "visible": visible, "locked": False, "rot": 0.0,
        "align": 5, "bounds_type": 2, "bounds_align": 0, "bounds": {"x": float(CW), "y": float(CH)}, "id": idx,
        "pos": {"x": float(x), "y": float(y)}, "scale": {"x": 1.0, "y": 1.0}, "scale_filter": "disable",
        "blend_method": "default", "blend_type": "normal", "private_settings": {},
    }


def grad(name, **kw):
    s = {"width": 640, "height": 360}
    s.update(kw)
    return source(name, "myobs_gradient_source", s)


def main():
    spinner = grad("Spinner", gradient_type=0, color_count=3, color1=0xFF2020F0, color2=0xFF20F020,
                   color3=0xFFF02020, pos2=50.0, rotate_speed=90.0)
    cells = [
        spinner,
        source("CloneCrop", "myobs_clone_source", {"source": "Spinner", "crop_left": 160, "crop_right": 160},
               [("Hue", "color_filter_v2", {"hue_shift": 120.0, "saturation": 0.5})]),
        source("CloneDelay", "myobs_clone_source", {"source": "Spinner", "delay_ms": 1000, "buffer_scale": 50}),
        source("CloneFrozen", "myobs_clone_source", {"source": "Spinner", "frozen": True}),
        grad("Radial", gradient_type=1, color_count=4, color1=0xFFFFFFFF, color2=0xFF00D0FF, color3=0xFFFF4080,
             color4=0xFF301010, pos2=30.0, pos3=60.0, pos4=100.0, radius=60.0),
        grad("Conic", gradient_type=2, color_count=3, color1=0xFF00FFFF, color2=0xFFFF00FF, color3=0xFF00FFFF,
             pos2=50.0, rotate_speed=-45.0),
        grad("Diamond", gradient_type=3, color_count=2, repeat=2, radius=20.0, scroll_speed=0.5,
             color1=0xFF000000, color2=0xFF40C0FF),
        source("CloneProgramScene", "myobs_clone_source", {"clone_type": 2}),
        source("CloneProgram", "myobs_clone_source", {"clone_type": 1}),
        source(
            "FreezeMe", "myobs_gradient_source",
            {"width": 640, "height": 360, "gradient_type": 0, "color_count": 2, "color1": 0xFF000000,
             "color2": 0xFF00FFFF, "rotate_speed": 120.0},
            [("Freeze", "myobs_freeze_filter", {"fade_ms": 500})]),
        source("ReplaySlow", "myobs_replay_source", {"source": "Spinner", "speed": 0.5, "duration": 5,
                                                     "idle": 2, "play_on_show": False}),
        source("ReplayLoop", "myobs_replay_source", {"source": "Conic", "speed": 1.0, "loop": True, "blend": False,
                                                     "duration": 3, "scale": 25, "idle": 2,
                                                     "play_on_show": False}),
        source("Countdown", "myobs_timer_source", {"mode": 0, "minutes": 5, "prefix": "Start in "}),
        source("Clock", "myobs_timer_source", {"mode": 3, "clock_format": "%H:%M:%S", "outline": True}),
        source("Stopwatch", "myobs_timer_source", {"mode": 2, "format": "{mm}:{ss}.{t}", "color": 0xFF40FFFF}),
        source("CloneOfClone", "myobs_clone_source", {"source": "CloneCrop"}),
    ]
    # audio: a quiet looping tone and a clone of it (the only clone that should be in the mixer)
    wav = os.path.join(ROOT, ".cache", "sources-tone.wav")
    with wave.open(wav, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(48000)
        wf.writeframes(b"".join(struct.pack("<hh", v, v) for v in
                                 (int(1000 * math.sin(2 * math.pi * 440 * n / 48000)) for n in range(48000))))
    extra = [source("Tone", "ffmpeg_source", {"local_file": wav, "looping": True, "is_local_file": True}),
             source("CloneTone", "myobs_clone_source", {"source": "Tone"})]
    sources, items = [], []
    for i, s in enumerate(cells):
        sources.append(s)
        items.append(item(s, len(items) + 1, (i % 4) * CW, (i // 4) * CH))
    for s in extra:  # off-canvas, audio only
        sources.append(s)
        items.append(item(s, len(items) + 1, 1920, 1080))
    scene = source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items})
    sources.append(scene)
    data = {
        "name": COLLECTION, "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "current_transition": "Fade",
        "transition_duration": 300, "transitions": [], "quick_transitions": [], "saved_projectors": [],
        "preview_locked": False, "scaling_enabled": False, "modules": {},
    }
    path = os.path.join(CONFIG, "basic", "scenes", COLLECTION + ".json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path)


if __name__ == "__main__":
    main()
