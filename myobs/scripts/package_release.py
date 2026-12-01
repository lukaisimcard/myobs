"""Packages the RelWithDebInfo rundir as a portable myobs release zip + .sha256.

python myobs/scripts/package_release.py 1.0.0
-> build_x64/release/myobs-1.0.0-windows-x64-portable.zip (+ .sha256)

Layout inside the zip (what MyobsUpdater copies over an install): bin/, core/, data/,
obs-plugins/ (if present), portable_mode.txt. Never includes config/ (user settings, scenes),
logs, crash dumps or .pdb files.
"""
import hashlib, os, sys, zipfile

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
rd = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo")
ver = sys.argv[1] if len(sys.argv) > 1 else "1.0.0"
out_dir = os.path.join(root, "build_x64", "release")
os.makedirs(out_dir, exist_ok=True)
zpath = os.path.join(out_dir, f"myobs-{ver}-windows-x64-portable.zip")

SKIP_DIRS = {"config", "logs", "crashes", "myobs-backups", "profiler_data", "__pycache__"}
SKIP_EXT = {".pdb", ".ilk", ".exp", ".lib"}
n = 0
with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    for top in ("bin", "core", "data", "obs-plugins"):
        base = os.path.join(rd, top)
        if not os.path.isdir(base):
            continue
        for dp, dns, fns in os.walk(base):
            dns[:] = [d for d in dns if d not in SKIP_DIRS]
            for f in fns:
                if os.path.splitext(f)[1].lower() in SKIP_EXT:
                    continue
                full = os.path.join(dp, f)
                z.write(full, os.path.relpath(full, rd).replace(os.sep, "/"))
                n += 1
    z.writestr("portable_mode.txt", "")
h = hashlib.sha256()
with open(zpath, "rb") as f:
    for chunk in iter(lambda: f.read(1 << 20), b""):
        h.update(chunk)
with open(zpath + ".sha256", "w") as f:
    f.write(f"{h.hexdigest()}  {os.path.basename(zpath)}\n")
print(zpath, n, "files", round(os.path.getsize(zpath) / 1e6, 1), "MB", h.hexdigest())
