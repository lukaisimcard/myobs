"""Runs the light-* collections in the private myobs copy and crops the preview.

Usage: python plugins/myobs-filters/test/run_light_tests.py [set ...] [--time T]
Writes .cache/light/<set>_t<T>.png (preview crop) and prints the GPU timing lines.
"""
import glob
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
SCENES = os.path.join(ROOT, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio", "basic", "scenes")


def main():
    args = sys.argv[1:]
    t = "1.5"
    if "--time" in args:
        i = args.index("--time")
        t = args[i + 1]
        del args[i:i + 2]
    sets = args or sorted(os.path.basename(p)[:-5] for p in glob.glob(os.path.join(SCENES, "light-*-*.json")))
    from PIL import Image
    for s in sets:
        shot = os.path.join(".cache", "light", "%s_t%s.png" % (s, t))
        r = subprocess.run([sys.executable, os.path.join(ROOT, "myobs", "scripts", "private_run.py"), "--name", "light",
                            "--collection", s, "--wait", "14", "--shot", shot, "--env", "MYOBS_KEYLIGHT_TIME=" + t,
                            "--env", "MYOBS_KEYLIGHT_PROF=1", "--pattern", r"keylight\]|Could not|effect.*error"],
                           cwd=ROOT, capture_output=True, text=True)
        seen = set()
        for line in r.stdout.splitlines():
            if "GPU" in line:
                key = line.split("'")[1] if "'" in line else line
                if key in seen:
                    continue
                seen.add(key)
            if "LOG:" in line or "SAVED" in line:
                continue
            print(s, line.strip()[13:] if line[:2].isdigit() else line.strip())
        p = os.path.join(ROOT, shot)
        if os.path.exists(p):
            im = Image.open(p)
            # preview area: find the 16:9 canvas by its non background extent
            w, h = im.size
            box = (315, 73, 1239, 593) if (w, h) == (1296, 999) else None
            if box:
                im.crop(box).save(p)
            print(s, "->", shot)


if __name__ == "__main__":
    main()
