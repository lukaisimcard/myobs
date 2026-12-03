"""Checks that every DLL/EXE of a packaged myobs tree can find its imports.

python myobs/scripts/check_deps.py <tree>   (tree = folder with bin/, core/, ...)

An import is found when it is next to the module, in bin/64bit, in System32, an api-ms-win-* / ext-ms-* API set,
or a known delay-loaded / driver-provided DLL. Exits 1 and lists the misses, so a release with a module that
cannot load (myobs 1.2.0: myobs-captions.dll -> whisper.dll) is caught before upload.
"""
import glob, os, shutil, subprocess, sys

root = os.path.abspath(sys.argv[1])
here = os.path.dirname(os.path.abspath(__file__))

def find_dumpbin():
    for pat in (os.path.join(here, "..", "..", "tools", "vs", "**", "Hostx64", "x64", "dumpbin.exe"),
                os.path.join(here, "..", "..", "tools", "vs", "**", "dumpbin.exe")):
        hits = glob.glob(pat, recursive=True)
        if hits:
            return hits[0]
    w = shutil.which("dumpbin.exe")
    if w:
        return w
    vctools = os.environ.get("VCToolsInstallDir")
    if vctools:
        cand = os.path.join(vctools, "bin", "Hostx64", "x64", "dumpbin.exe")
        if os.path.exists(cand):
            return cand
    vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                           "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if os.path.exists(vswhere):
        inst = subprocess.run([vswhere, "-latest", "-products", "*", "-property", "installationPath"],
                              capture_output=True, text=True).stdout.strip()
        if inst:
            hits = glob.glob(os.path.join(inst, "VC", "Tools", "MSVC", "*", "bin", "Hostx64", "x64", "dumpbin.exe"))
            if hits:
                return sorted(hits)[-1]
    for pf in (os.environ.get("ProgramFiles", r"C:\Program Files"),
               os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
        hits = glob.glob(os.path.join(pf, "Microsoft Visual Studio", "*", "*", "VC", "Tools", "MSVC", "*", "bin", "Hostx64", "x64", "dumpbin.exe"))
        if hits:
            return sorted(hits)[-1]
    return None

dumpbin = find_dumpbin()
if not dumpbin:
    sys.exit("dumpbin.exe not found under tools/vs or Visual Studio")

sysdirs = [os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), d) for d in ("System32", "SysWOW64")]
bin64 = os.path.join(root, "bin", "64bit")
# provided by GPU drivers / optional runtimes; plugins check for them at runtime
optional = {"nvcuda.dll", "nvencodeapi64.dll", "nvapi64.dll", "amfrt64.dll", "libvpl.dll", "nvaudioeffects.dll",
            "nvvideoeffects.dll", "nvcvimageproc.dll", "libcef.dll", "chrome_elf.dll", "d3dcompiler_47.dll",
            "nvml.dll", "opencl.dll", "vulkan-1.dll", "cudart64_12.dll", "cublas64_12.dll", "cublaslt64_12.dll"}

def imports(path):
    out = subprocess.run([dumpbin, "/nologo", "/dependents", path], capture_output=True, text=True).stdout
    names, on = [], False
    for line in out.splitlines():
        s = line.strip()
        if s.lower().startswith("image has the following"):
            on = True
            continue
        if on:
            if not s:
                if names:
                    on = False
                continue
            if s.lower().startswith("summary"):
                break
            if s.lower().endswith(".dll"):
                names.append(s)
    return names

missing = []
mods = [p for p in glob.glob(os.path.join(root, "**", "*.*"), recursive=True)
        if p.lower().endswith((".dll", ".exe")) and os.sep + "32bit" + os.sep not in p and "obs-browser" not in p.lower()]
for m in mods:
    d = os.path.dirname(m)
    for imp in imports(m):
        low = imp.lower()
        if low.startswith(("api-ms-win-", "ext-ms-")) or low in optional:
            continue
        if any(os.path.exists(os.path.join(x, imp)) for x in [d, bin64] + sysdirs):
            continue
        missing.append((os.path.relpath(m, root), imp))
for m, imp in missing:
    print(f"MISSING {imp}  <- {m}")
print(f"{len(mods)} modules checked, {len(missing)} missing imports")
sys.exit(1 if missing else 0)
