#!/usr/bin/env bash
# Packages build_macos/OBS.app (already built) as
#   myobs-<ver>-macos-<arch>.dmg      (drag to Applications)
#   myobs-<ver>-macos-<arch>-app.zip  (zipped myobs.app, portable)
# plus a .sha256 per file, into <repo>/release. Not notarized: users right-click > Open the first time.
# bash myobs/packaging/macos/package.sh 1.0.0 arm64 [build_macos/OBS.app]
set -euo pipefail

VER="${1:?version}"
ARCH="${2:?arch (arm64 or x86_64)}"
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$ROOT"
SRC="${3:-}"
if [ -z "$SRC" ]; then
  for c in build_macos/OBS.app build_macos/myobs.app build_macos/frontend/*/OBS.app; do
    if [ -d "$c" ]; then SRC="$c"; break; fi
  done
fi
[ -n "$SRC" ] && [ -d "$SRC" ] || { echo "::error::no app bundle found in build_macos"; exit 1; }
OUT="$ROOT/release"
STAGE="$ROOT/release_stage/dmg"
rm -rf "$STAGE"
mkdir -p "$OUT" "$STAGE"

ditto "$SRC" "$STAGE/myobs.app"
# keep the existing signature (ad-hoc from the build) if it is still valid, else re-sign ad-hoc
if ! codesign --verify --deep --strict "$STAGE/myobs.app" 2>/dev/null; then
  echo "Re-signing ad-hoc"
  codesign --force --deep --sign - --preserve-metadata=entitlements,requirements,flags,runtime "$STAGE/myobs.app"
fi
codesign -dv "$STAGE/myobs.app" 2>&1 | head -5 || true
lipo -archs "$STAGE/myobs.app/Contents/MacOS/"* 2>/dev/null || true

BASE="myobs-$VER-macos-$ARCH"
ZIP="$OUT/$BASE-app.zip"
rm -f "$ZIP"
ditto -c -k --sequesterRsrc --keepParent "$STAGE/myobs.app" "$ZIP"

ln -s /Applications "$STAGE/Applications"
DMG="$OUT/$BASE.dmg"
rm -f "$DMG"
for i in 1 2 3; do
  # hdiutil sometimes fails with "Resource busy" on CI runners, retry
  if hdiutil create -volname "myobs $VER" -srcfolder "$STAGE" -ov -fs HFS+ -format UDZO -imagekey zlib-level=9 "$DMG"; then
    break
  fi
  if [ "$i" = 3 ]; then exit 1; fi
  sleep 10
done

cd "$OUT"
for f in "$BASE.dmg" "$BASE-app.zip"; do
  shasum -a 256 "$f" > "$f.sha256"
  echo "$f $(du -h "$f" | cut -f1) $(cut -d' ' -f1 "$f.sha256")"
done
