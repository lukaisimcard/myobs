"""python myobs/scripts/updater_fixture.py, then
  python myobs/scripts/private_run.py --name updater --collection updater-test --wait 22 --env MYOBS_UPDATE_URL=<printed url>
     --env MYOBS_UPDATE_DELAY=4 --env MYOBS_UPDATE_SHOT=<png> [--env MYOBS_UPDATE_DRYRUN=1 --env MYOBS_UPDATE_AUTOINSTALL=1]

Builds the updater test fixture in .cache/updtest: a fake v9.9.9 release JSON (releases/latest
format) whose assets point to a local zip + .sha256 (file:// URLs), and an updater-test collection."""
import hashlib, json, os, shutil, zipfile

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
d = os.path.join(root, ".cache", "updtest")
os.makedirs(d, exist_ok=True)
ver = "9.9.9"
zp = os.path.join(d, f"myobs-{ver}-windows-x64-portable.zip")
with zipfile.ZipFile(zp, "w") as z:
    z.writestr("bin/64bit/obs64.exe", b"fake exe")
    z.writestr("data/obs-studio/myobs-update-test.txt", "updated to 9.9.9\n")
    z.writestr("portable_mode.txt", "")
sha = hashlib.sha256(open(zp, "rb").read()).hexdigest()
open(zp + ".sha256", "w").write(f"{sha}  {os.path.basename(zp)}\n")
url = lambda p: "file:///" + p.replace("\\", "/")
rel = {
    "tag_name": "v" + ver, "name": "myobs 9.9.9 (test)", "draft": False, "prerelease": False,
    "html_url": "https://github.com/lukaisimcard/myobs/releases/tag/v9.9.9",
    "body": "## What's new\n\n- **Faster startup** and a new theme\n- Updater test release\n\n"
            "### Fixes\n\n- Many small things\n- See [the changelog](https://github.com/lukaisimcard/myobs)",
    "assets": [
        {"name": os.path.basename(zp), "size": os.path.getsize(zp), "browser_download_url": url(zp)},
        {"name": os.path.basename(zp) + ".sha256", "size": 100, "browser_download_url": url(zp + ".sha256")},
    ],
}
json.dump(rel, open(os.path.join(d, "latest.json"), "w"), indent=1)
# collection for private_run
sc = os.path.join(root, ".cache", "private", "updater", "config", "obs-studio", "basic", "scenes")
os.makedirs(sc, exist_ok=True)
src = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo", "config", "obs-studio", "basic", "scenes", "theme-test.json")
c = json.load(open(src, encoding="utf-8"))
c["name"] = "updater-test"
json.dump(c, open(os.path.join(sc, "updater-test.json"), "w", encoding="utf-8"))
print(url(os.path.join(d, "latest.json")))
