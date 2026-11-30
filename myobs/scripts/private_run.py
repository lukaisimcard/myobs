# Runs myobs from a private copy of the rundir, so tests never touch the copy the user is
# running (virtual camera, capture card, streams). Safe to use while myobs is open.
#
#   python myobs/scripts/private_run.py --name mylane --collection my-test [--wait 15]
#          [--env KEY=VAL ...] [--pattern "myobs|error"] [--shot .cache\mylane.png]
#
# - Copies build_x64\rundir\RelWithDebInfo to .cache\private\<name> once, then refreshes the
#   myobs plugin DLLs, their data folders, obs64.exe and frontend data from the build folders
#   (they build fine even while the real rundir DLLs are locked by the user's myobs).
# - Uses the collection from the private config, falling back to the real config's file.
#   Capture devices (webcams, capture cards) are stripped from the copy so the user's devices
#   are never opened twice. "Untitled" (the user's collection) is refused.
# - Starts with --multi, screenshots the window, prints matching log lines and closes only the
#   process it started.
import argparse, ctypes, glob, json, os, re, shutil, subprocess, sys, time

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
rd = os.path.join(root, "build_x64", "rundir", "RelWithDebInfo")
ap = argparse.ArgumentParser()
ap.add_argument("--name", default="default")
ap.add_argument("--collection", required=True)
ap.add_argument("--wait", type=float, default=15)
ap.add_argument("--env", action="append", default=[])
ap.add_argument("--pattern", default="myobs|error|warning")
ap.add_argument("--shot", default=None)
ap.add_argument("--visible", action="store_true",
                help="show the test window on screen (default: off-screen, no focus, no taskbar button)")
a = ap.parse_args()
if a.collection.lower() == "untitled":
    sys.exit("refusing to use the user's Untitled collection; make your own test collection")

td = os.path.join(root, ".cache", "private", a.name)
if not os.path.exists(os.path.join(td, "bin", "64bit", "obs64.exe")):
    subprocess.run(["robocopy", rd, td, "/E", "/NFL", "/NDL", "/NJH", "/NJS", "/NP", "/XF", "*.pdb",
                    "/XD", "logs", "myobs-backups", "crashes", "scenes"], check=False)

def refresh(src, dst):
    if os.path.isfile(src):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
    elif os.path.isdir(src):
        shutil.copytree(src, dst, dirs_exist_ok=True)

for p in glob.glob(os.path.join(root, "plugins", "myobs-*")):
    n = os.path.basename(p)
    refresh(os.path.join(root, "build_x64", "plugins", n, "RelWithDebInfo", n + ".dll"), os.path.join(td, "core", n, n + ".dll"))
    refresh(os.path.join(p, "data"), os.path.join(td, "core", n, "data"))
refresh(os.path.join(root, "build_x64", "frontend", "RelWithDebInfo", "obs64.exe"), os.path.join(td, "bin", "64bit", "obs64.exe"))
# obs.dll carries the core module allowlist (new myobs-* plugins only load with a fresh one)
refresh(os.path.join(root, "build_x64", "libobs", "RelWithDebInfo", "obs.dll"), os.path.join(td, "bin", "64bit", "obs.dll"))
refresh(os.path.join(root, "frontend", "data"), os.path.join(td, "data", "obs-studio"))

scenes = os.path.join(td, "config", "obs-studio", "basic", "scenes")
os.makedirs(scenes, exist_ok=True)
coll = os.path.join(scenes, a.collection + ".json")
real = os.path.join(rd, "config", "obs-studio", "basic", "scenes", a.collection + ".json")
if os.path.exists(real) and (not os.path.exists(coll) or os.path.getmtime(real) > os.path.getmtime(coll)):
    shutil.copy2(real, coll)
if not os.path.exists(coll):
    sys.exit("collection not found: " + coll)
DEVICES = {"dshow_input", "av_capture_input", "decklink-input", "v4l2_input", "wasapi_input_capture",
           "wasapi_output_capture", "wasapi_process_output_capture"}
d = json.load(open(coll, encoding="utf-8"))
before = len(d.get("sources", []))
d["sources"] = [s for s in d.get("sources", []) if s.get("id") not in DEVICES]
for k in list(d.keys()):
    if re.match(r"(Desktop|Aux)AudioDevice\d", k):
        del d[k]
json.dump(d, open(coll, "w", encoding="utf-8"), indent=1)
if before != len(d["sources"]):
    print("stripped", before - len(d["sources"]), "capture device source(s) from the private copy")

binp = os.path.join(td, "bin", "64bit")
for s in glob.glob(os.path.join(td, "config", "obs-studio", ".sentinel", "run_*")):
    os.remove(s)
env = dict(os.environ)
for kv in a.env:
    k, _, v = kv.partition("=")
    env[k] = v
logs = os.path.join(td, "config", "obs-studio", "logs")
os.makedirs(logs, exist_ok=True)
t0 = time.time()
si = subprocess.STARTUPINFO()
if not a.visible:
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = 4  # SW_SHOWNOACTIVATE: never steal focus from the user
p = subprocess.Popen([os.path.join(binp, "obs64.exe"), "--multi", "--disable-shutdown-check",
                      "--collection", a.collection], cwd=binp, env=env, startupinfo=si)

# Keep every window of the test process off-screen and off the taskbar, so test runs never pop
# up in front of the user. PrintWindow still captures off-screen windows for --shot.
stop_hide = False
def hide_loop():
    import ctypes.wintypes as w
    u = ctypes.windll.user32
    u.GetWindowLongPtrW.restype = ctypes.c_ssize_t
    u.SetWindowLongPtrW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_ssize_t]
    u.GetWindowLongPtrW.argtypes = [ctypes.c_void_p, ctypes.c_int]
    u.SetWindowPos.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                               ctypes.c_int, ctypes.c_uint]
    proc = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    vx, vw = u.GetSystemMetrics(76), u.GetSystemMetrics(78)  # virtual screen left / width
    off_x = vx + vw + 400
    def cb(h, _):
        pid = ctypes.c_ulong()
        u.GetWindowThreadProcessId(h, ctypes.byref(pid))
        if pid.value != p.pid or not u.IsWindowVisible(h):
            return True
        r = w.RECT()
        u.GetWindowRect(h, ctypes.byref(r))
        ex = u.GetWindowLongPtrW(h, -20)  # GWL_EXSTYLE
        want = (ex | 0x80) & ~0x40000     # +WS_EX_TOOLWINDOW, -WS_EX_APPWINDOW (no taskbar button)
        if want != ex:
            u.SetWindowLongPtrW(h, -20, want)
        if r.left < off_x:
            if os.environ.get("PRIVATE_RUN_DEBUG"):
                print("hide", hex(h), r.left, r.top, flush=True)
            # SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED
            u.SetWindowPos(h, None, off_x, r.top if r.top > -10000 else 0, 0, 0, 0x1 | 0x4 | 0x10 | 0x20)
        return True
    fn = proc(cb)
    while not stop_hide and p.poll() is None:
        u.EnumWindows(fn, 0)
        time.sleep(0.03)

if not a.visible:
    import threading
    threading.Thread(target=hide_loop, daemon=True).start()
time.sleep(a.wait)

if a.shot and p.poll() is None:
    user32 = ctypes.windll.user32
    user32.SetProcessDPIAware()
    found = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(h, _):
        pid = ctypes.c_ulong()
        user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
        if pid.value == p.pid and user32.IsWindowVisible(h):
            buf = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(h, buf, 256)
            if buf.value.startswith("myobs"):
                found.append(h)
        return True
    user32.EnumWindows(WNDENUMPROC(cb), 0)
    if found:
        from PIL import Image
        import ctypes.wintypes as w
        h = found[0]
        r = w.RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        W, H = r.right - r.left, r.bottom - r.top
        gdi = ctypes.windll.gdi32
        hdc = user32.GetWindowDC(h)
        mdc = gdi.CreateCompatibleDC(hdc)
        bmp = gdi.CreateCompatibleBitmap(hdc, W, H)
        gdi.SelectObject(mdc, bmp)
        user32.PrintWindow(h, mdc, 2)
        class BI(ctypes.Structure):
            _fields_ = [("a", ctypes.c_uint32), ("w", ctypes.c_int32), ("h", ctypes.c_int32), ("p", ctypes.c_uint16),
                        ("b", ctypes.c_uint16), ("c", ctypes.c_uint32), ("rest", ctypes.c_uint32 * 6)]
        bi = BI(ctypes.sizeof(BI), W, -H, 1, 32, 0)
        buf = ctypes.create_string_buffer(W * H * 4)
        gdi.GetDIBits(mdc, bmp, 0, H, buf, ctypes.byref(bi), 0)
        Image.frombuffer("RGBA", (W, H), buf, "raw", "BGRA", 0, 1).convert("RGB").save(os.path.join(root, a.shot))
        gdi.DeleteObject(bmp); gdi.DeleteDC(mdc); user32.ReleaseDC(h, hdc)
        print("SAVED", a.shot)
    else:
        print("NO WINDOW")

stop_hide = True
if p.poll() is None:
    p.terminate()  # only the process this script started
    try:
        p.wait(15)
    except subprocess.TimeoutExpired:
        p.kill()
for s in glob.glob(os.path.join(td, "config", "obs-studio", ".sentinel", "run_*")):
    os.remove(s)
cand = [f for f in glob.glob(os.path.join(logs, "*.txt")) if os.path.getmtime(f) >= t0 - 1]
if cand:
    log = max(cand, key=os.path.getmtime)
    print("LOG:", log)
    rx = re.compile(a.pattern, re.I)
    n = 0
    for l in open(log, encoding="utf-8", errors="replace"):
        if rx.search(l) and "VST3 Scanner" not in l:
            print(l.rstrip())
            n += 1
            if n >= 60:
                break
else:
    print("NO LOG (crash before logging?)")
