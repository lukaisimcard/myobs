"""Writes the myobs-captions test scene collection (captions-test) and a speech wav.

Usage: python plugins/myobs-captions/test/make_test_collection.py
Then:  python myobs/scripts/private_run.py --name captions --collection captions-test --wait 30
           --env MYOBS_CAPTIONS_TEST=1 --shot .cache/captions.png --pattern "myobs-captions"
(MYOBS_CAPTIONS_TEST=record also records from 3 s to 25 s and writes the .srt next to the recording.)

Scene 1920x1080: dark background, "Speech" media source (Windows SAPI voice, looping, with pauses) carrying the
Live Captions filter, which writes to the "CapText" text source (top) and to the "Captions" source (bottom box).
"""
import json
import os
import subprocess
import uuid
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
CONFIG = os.path.join(ROOT, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio")
COLLECTION = "captions-test"
WAV = os.path.join(ROOT, ".cache", "captions-speech.wav")

LINES = [
    "Hello and welcome to the stream. Today we are testing live captions.",
    "The quick brown fox jumps over the lazy dog.",
    "Everything runs offline on this computer.",
]


def make_wav():
    """SAPI speech, one sentence per file, joined with 1.5 s of silence after each."""
    parts = []
    for i, text in enumerate(LINES):
        p = os.path.join(ROOT, ".cache", f"captions-line{i}.wav")
        ps = ("Add-Type -AssemblyName System.Speech; $s=New-Object System.Speech.Synthesis.SpeechSynthesizer; "
              f"$s.SetOutputToWaveFile('{p}'); $s.Speak('{text}'); $s.Dispose()")
        subprocess.run(["powershell", "-NoProfile", "-Command", ps], check=True)
        parts.append(p)
    params, frames = None, []
    for p in parts:
        with wave.open(p, "rb") as wf:
            params = wf.getparams()
            frames.append(wf.readframes(wf.getnframes()))
        os.remove(p)
    silence = b"\0" * (params.sampwidth * params.nchannels * int(params.framerate * 1.5))
    with wave.open(WAV, "wb") as wf:
        wf.setparams(params)
        for f in frames:
            wf.writeframes(f + silence)


def source(name, sid, settings, filters=()):
    return {
        "name": name, "uuid": str(uuid.uuid4()), "id": sid, "versioned_id": sid, "settings": settings,
        "mixers": 255, "enabled": True, "muted": False, "volume": 1.0, "private_settings": {},
        "filters": [{"name": fn, "uuid": str(uuid.uuid4()), "id": fid, "versioned_id": fid, "settings": fs,
                     "enabled": True} for fn, fid, fs in filters],
    }


def item(src, idx, x, y):
    return {
        "name": src["name"], "source_uuid": src["uuid"], "visible": True, "locked": False, "rot": 0.0,
        "align": 5, "bounds_type": 0, "bounds_align": 0, "bounds": {"x": 0.0, "y": 0.0}, "id": idx,
        "pos": {"x": float(x), "y": float(y)}, "scale": {"x": 1.0, "y": 1.0}, "scale_filter": "disable",
        "blend_method": "default", "blend_type": "normal", "private_settings": {},
    }


def main():
    make_wav()
    bg = source("Background", "color_source_v3", {"color": 0xFF402818, "width": 1920, "height": 1080})
    text = source("CapText", "text_gdiplus_v3", {"text": "(waiting for speech)", "font": {
        "face": "Arial", "size": 40, "style": "Regular", "flags": 0}, "extents": True, "extents_cx": 1800,
        "extents_cy": 200, "extents_wrap": True, "color": 0xFF80FFFF})
    speech = source("Speech", "ffmpeg_source", {"local_file": WAV, "looping": True, "is_local_file": True},
                    [("Live Captions", "myobs_captions_filter",
                      {"text_source": "CapText", "language": "en", "profanity": True})])
    caps = source("Captions", "myobs_captions_source", {"width": 1600, "hold_s": 0.0})
    entries = [(bg, 0, 0), (text, 60, 60), (caps, 160, 820), (speech, 1920, 1080)]
    sources, items = [], []
    for s, x, y in entries:
        sources.append(s)
        items.append(item(s, len(items) + 1, x, y))
    scene = source("Scene", "scene", {"id_counter": len(items), "custom_size": False, "items": items})
    sources.append(scene)
    data = {
        "name": COLLECTION, "sources": sources, "groups": [], "scene_order": [{"name": "Scene"}],
        "current_scene": "Scene", "current_program_scene": "Scene", "current_transition": "Fade",
        "transition_duration": 300, "transitions": [], "quick_transitions": [], "saved_projectors": [],
        "preview_locked": False, "scaling_enabled": False, "modules": {},
    }
    path = os.path.join(CONFIG, "basic", "scenes", COLLECTION + ".json")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as fp:
        json.dump(data, fp, indent=2)
    print("wrote", path, "and", WAV)


if __name__ == "__main__":
    main()
