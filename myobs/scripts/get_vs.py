"""Download a portable Visual Studio Build Tools (MSBuild + MSVC + Windows SDK) into tools/vs.

OBS only builds with the CMake "Visual Studio" generator, which needs MSBuild and the
Visual C++ MSBuild targets, not just the compiler. The normal Visual Studio installer
needs admin rights and installs to C:. This script reads Microsoft's official Visual
Studio package manifest, resolves the dependencies of the components OBS needs, and
unpacks them into tools/vs. Nothing is written outside the project folder.

Usage: tools\\venv\\Scripts\\python myobs\\scripts\\get_vs.py [--accept-license] [--dry-run]
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "tools" / "vs"
DL = ROOT / ".cache" / "vs-download"
CHANNEL = "https://aka.ms/vs/18/stable/channel"
PRODUCT = "Microsoft.VisualStudio.Product.BuildTools"

# Components from CMakePresets.json (VS 2026 generator, v143 toolset 14.44, SDK 26100).
ROOTS = [
    "Microsoft.VisualStudio.Component.VC.CoreBuildTools",
    "Microsoft.Component.MSBuild",
    "Microsoft.Build.Dependencies",  # Tracker.exe, needed by the C++ targets
    "Microsoft.VisualStudio.Component.VC.14.44.17.14.x86.x64",
    "Microsoft.VisualStudio.Component.VC.14.44.17.14.ATL",
    "Microsoft.VisualStudio.Component.Windows11SDK.26100",
    "Microsoft.VisualStudio.Component.VC.CMake.Project",
]
SKIP_PREFIXES = (
    "microsoft.visualstudio.component.vc.cmake.project",  # pulls a whole CMake; we use our own
)
SDK_MSIS = [
    "Windows SDK for Windows Store Apps Tools-x86_en-us.msi",
    "Windows SDK for Windows Store Apps Headers-x86_en-us.msi",
    "Windows SDK for Windows Store Apps Headers OnecoreUap-x86_en-us.msi",
    "Windows SDK for Windows Store Apps Libs-x86_en-us.msi",
    "Universal CRT Headers Libraries and Sources-x86_en-us.msi",
    "Windows SDK Desktop Headers x64-x86_en-us.msi",
    "Windows SDK Desktop Headers x86-x86_en-us.msi",
    "Windows SDK OnecoreUap Headers x64-x86_en-us.msi",
    "Windows SDK OnecoreUap Headers x86-x86_en-us.msi",
    "Windows SDK Desktop Libs x64-x86_en-us.msi",
    "Windows SDK Desktop Libs x86-x86_en-us.msi",
    "Windows SDK Desktop Tools x64-x86_en-us.msi",
    "Windows SDK Desktop Tools x86-x86_en-us.msi",
    "Windows SDK Signing Tools-x86_en-us.msi",
    "Windows SDK EULA-x86_en-us.msi",
    "Windows SDK-x86_en-us.msi",
    "Windows SDK for Windows Store Apps-x86_en-us.msi",
    "Windows SDK for Windows Store Apps Contracts-x86_en-us.msi",
    "Windows SDK for Windows Store Apps Metadata-x86_en-us.msi",
    "Windows SDK Facade Windows WinMD Versioned-x86_en-us.msi",
    "Windows SDK Modern Versioned Developer Tools-x86_en-us.msi",
    "Windows SDK Modern Non-Versioned Developer Tools-x86_en-us.msi",
    "Universal CRT Redistributable-x86_en-us.msi",
    "Universal CRT Tools x64-x64_en-us.msi",
    "Universal CRT Tools x86-x86_en-us.msi",
]


def fetch(url: str) -> bytes:
    with urllib.request.urlopen(url.replace(" ", "%20"), timeout=300) as r:
        return r.read()


def download(payload) -> Path:
    name = payload["fileName"].replace("\\", "/").split("/")[-1]
    dest = DL / f"{payload['sha256'][:12]}-{name}"
    if dest.exists():
        return dest
    print("  download", name, flush=True)
    data = fetch(payload["url"])
    if hashlib.sha256(data).hexdigest() != payload["sha256"].lower():
        raise SystemExit(f"checksum mismatch: {payload['url']}")
    tmp = dest.with_name(dest.name + ".part")
    tmp.write_bytes(data)
    tmp.replace(dest)
    return dest


def pick(cands):
    """Choose the variant of a package suitable for an x64, en-US host."""
    def ok(p):
        if p.get("language") not in (None, "neutral", "en-US"):
            return False
        chip = (p.get("chip") or p.get("machineArch") or "neutral").lower()
        return chip in ("neutral", "x64", "x86")
    good = [p for p in cands if ok(p)]
    x64 = [p for p in good if (p.get("chip") or p.get("machineArch") or "").lower() == "x64"]
    return (x64 or good or [None])[0]


def resolve(packages):
    seen, order, stack = set(), [], list(ROOTS)
    while stack:
        pid = stack.pop()
        key = pid.lower()
        if key in seen or key.startswith(SKIP_PREFIXES):
            continue
        seen.add(key)
        p = pick(packages.get(key, []))
        if p is None:
            print("  (not found, skipped)", pid)
            continue
        order.append(p)
        for dep, info in (p.get("dependencies") or {}).items():
            if isinstance(info, dict):
                if info.get("type") in ("Optional", "Recommended"):
                    continue
                when = info.get("when")
                if when and PRODUCT not in when:
                    continue
                chip = (info.get("chip") or "x64").lower()
                if chip not in ("x64", "x86", "neutral"):
                    continue
                dep = info.get("id", dep)
            stack.append(dep)
    return order


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--accept-license", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    channel = json.loads(fetch(CHANNEL))
    item = next(x for x in channel["channelItems"] if x["id"] == "Microsoft.VisualStudio.Manifests.VisualStudio")
    manifest = json.loads(fetch(item["payloads"][0]["url"]))
    vs_version = channel["info"]["buildVersion"]
    packages = {}
    for p in manifest["packages"]:
        packages.setdefault(p["id"].lower(), []).append(p)

    order = resolve(packages)
    vsix = [p for p in order if p.get("type") == "Vsix"]
    sdk = [p for p in order if p["id"].startswith("Win11SDK_10.0.26100")]
    if args.dry_run:
        for p in order:
            size = sum(x.get("size", 0) for x in p.get("payloads", []))
            print(f"{p.get('type'):10} {size/1e6:8.1f} MB  {p['id']}")
        print("VS version", vs_version)
        return

    if not args.accept_license:
        product = next(x for x in channel["channelItems"] if x["id"] == PRODUCT)
        lic = next(r for r in product["localizedResources"] if r["language"] == "en-us")["license"]
        if input(f"Accept the Visual Studio Build Tools licence at {lic} [y/N]? ").strip().lower()[:1] != "y":
            sys.exit(1)

    DL.mkdir(parents=True, exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)

    print(f"Extracting {len(vsix)} Visual Studio packages", flush=True)
    for p in vsix:
        for payload in p.get("payloads", []):
            path = download(payload)
            with zipfile.ZipFile(path) as z:
                for name in z.namelist():
                    if not name.startswith("Contents/") or name.endswith("/"):
                        continue
                    rel = name[len("Contents/"):].replace("%20", " ")
                    dest = OUT / rel
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes(z.read(name))

    print("Extracting Windows SDK", flush=True)
    for p in sdk:
        payloads = {x["fileName"].replace("\\", "/").split("/")[-1]: x for x in p["payloads"]}
        msis = []
        for msi_name in SDK_MSIS:
            if msi_name not in payloads:
                print("  (missing)", msi_name)
                continue
            msi_path = download(payloads[msi_name])
            data = msi_path.read_bytes()
            # The .cab files an MSI needs are referenced by name inside it.
            idx = 0
            while (idx := data.find(b".cab", idx + 4)) >= 0:
                cab = data[idx - 32:idx + 4].decode("ascii", "ignore")
                if cab in payloads:
                    src = download(payloads[cab])
                    shutil.copyfile(src, msi_path.parent / cab)
            local = msi_path.parent / msi_name
            shutil.copyfile(msi_path, local)
            msis.append(local)
        for m in msis:
            subprocess.check_call(["msiexec.exe", "/a", str(m), "/quiet", "/qn", f"TARGETDIR={OUT / 'sdk'}"])
    # msiexec /a lays files out under "Windows Kits/10"; drop the copied .msi files.
    for f in (OUT / "sdk").glob("*.msi"):
        f.unlink()

    # The VS installer turns *.config.template files into *.config; do the same.
    for tpl in OUT.rglob("*.config.template"):
        shutil.copyfile(tpl, tpl.with_suffix(""))

    # CMake identifies an unregistered VS instance by its default toolset files, which normally
    # come with the newest (v145) compiler. We only ship v143 14.44, so make that the default.
    aux = OUT / "VC" / "Auxiliary" / "Build"
    for ext in ("txt", "props"):
        shutil.copyfile(aux / f"Microsoft.VCToolsVersion.v143.default.{ext}", aux / f"Microsoft.VCToolsVersion.default.{ext}")

    (OUT / "myobs-vs-version.txt").write_text(vs_version + "\n")
    print("Visual Studio Build Tools ready in", OUT, "version", vs_version)


if __name__ == "__main__":
    main()
