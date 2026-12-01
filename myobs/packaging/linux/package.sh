#!/usr/bin/env bash
# Packages an Ubuntu build (build_ubuntu, already compiled) as
#   myobs-<ver>-linux-x86_64.AppImage  (portable, linuxdeploy + qt plugin)
#   myobs-<ver>-linux-amd64.deb        (self-contained, installs to /opt/myobs)
# plus a .sha256 per file, into <repo>/release.
# bash myobs/packaging/linux/package.sh 1.0.0 [build_ubuntu]
set -euo pipefail

VER="${1:?version}"
BUILD="${2:-build_ubuntu}"
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$ROOT"
OUT="$ROOT/release"
TOOLS="$ROOT/.cache/linuxdeploy"
APPDIR="$ROOT/release_stage/AppDir"
mkdir -p "$OUT" "$TOOLS"
rm -rf "$APPDIR"

echo "::group::Install into AppDir"
DESTDIR="$APPDIR" cmake --install "$BUILD" --prefix /usr
test -x "$APPDIR/usr/bin/obs"
# headers and cmake package files are not needed at runtime
rm -rf "$APPDIR/usr/include" "$APPDIR"/usr/lib/*/cmake "$APPDIR"/usr/lib/*/pkgconfig "$APPDIR"/usr/lib/cmake "$APPDIR"/usr/lib/pkgconfig
echo "::endgroup::"

echo "::group::Desktop entry"
DESK_SRC="$(ls "$APPDIR"/usr/share/applications/*.desktop | head -1)"
DESK="$APPDIR/usr/share/applications/myobs.desktop"
sed -e 's/^Name=.*/Name=myobs/' -e 's/^GenericName=.*/GenericName=Streaming and Recording/' \
    -e '/^Name\[/d' -e '/^GenericName\[/d' "$DESK_SRC" > "$DESK.tmp"
rm -f "$APPDIR"/usr/share/applications/*.desktop
mv "$DESK.tmp" "$DESK"
ICON_NAME="$(sed -n 's/^Icon=//p' "$DESK" | head -1)"
ICON="$(ls "$APPDIR"/usr/share/icons/hicolor/256x256/apps/"$ICON_NAME".png 2>/dev/null | head -1 || true)"
if [ -z "$ICON" ]; then ICON="$(find "$APPDIR/usr/share/icons" -name "$ICON_NAME.png" | head -1)"; fi
cat "$DESK"
echo "::endgroup::"

echo "::group::linuxdeploy"
if [ ! -x "$TOOLS/linuxdeploy-x86_64.AppImage" ]; then
  curl -fsSL -o "$TOOLS/linuxdeploy-x86_64.AppImage" \
    https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage
  curl -fsSL -o "$TOOLS/linuxdeploy-plugin-qt-x86_64.AppImage" \
    https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage
  chmod +x "$TOOLS"/*.AppImage
fi
export PATH="$TOOLS:$PATH"
# cmake --install clears RPATHs. Move the core libraries (libobs, libobs-opengl, frontend-api, scripting)
# to usr/lib where linuxdeploy's $ORIGIN rpaths point. Plugins stay in lib/<triplet>/obs-modules,
# where OBS looks for them relative to the executable.
for so in "$APPDIR"/usr/lib/*-linux-gnu/lib*.so*; do
  [ -e "$so" ] || [ -L "$so" ] || continue
  mv "$so" "$APPDIR/usr/lib/"
done
export LD_LIBRARY_PATH="$APPDIR/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export APPIMAGE_EXTRACT_AND_RUN=1
QMAKE="$(command -v qmake6 || true)"
[ -n "$QMAKE" ] || QMAKE="$(ls /usr/lib/qt6/bin/qmake /usr/lib/*/qt6/bin/qmake 2>/dev/null | head -1 || true)"
export QMAKE
WAYLAND=""
for p in libqwayland-generic.so libqwayland-egl.so; do
  if find /usr/lib -path "*qt6/plugins/platforms/$p" 2>/dev/null | grep -q .; then WAYLAND="${WAYLAND:+$WAYLAND;}$p"; fi
done
[ -z "$WAYLAND" ] || export EXTRA_PLATFORM_PLUGINS="$WAYLAND"
# svg icon/image plugins (qt6-svg-plugins) only if installed, else the qt plugin aborts
if find /usr/lib -path "*qt6/plugins/iconengines/libqsvgicon.so" 2>/dev/null | grep -q .; then export EXTRA_QT_MODULES="svg"; fi

# libraries of plugins (dlopen'ed, so linuxdeploy cannot see them from the executable).
# CEF (obs-browser, libcef and its GL/Vulkan libs) keeps its own $ORIGIN rpath and is not touched.
DEPS=()
while IFS= read -r -d '' so; do DEPS+=(--deploy-deps-only "$so"); done < <(
  find "$APPDIR/usr/lib" \( -path '*obs-modules*' -o -path '*obs-scripting*' -o -path '*obs-plugins*' \) \
    -name '*.so*' -type f ! -name 'obs-browser*' ! -name 'libcef.so' ! -name 'libEGL.so' \
    ! -name 'libGLESv2.so' ! -name 'libvk_swiftshader.so' ! -name 'libvulkan.so*' -print0)
while IFS= read -r -d '' so; do DEPS+=(--library "$so"); done < <(
  find "$APPDIR/usr/lib" -maxdepth 1 -name 'libobs*.so*' -type f -print0)

APPIMAGE="myobs-$VER-linux-x86_64.AppImage"
export LDAI_OUTPUT="$APPIMAGE" OUTPUT="$APPIMAGE" LINUXDEPLOY_OUTPUT_VERSION="$VER"
cd "$ROOT/release_stage"
rm -f ./*.AppImage
linuxdeploy-x86_64.AppImage --appdir "$APPDIR" \
  -e "$APPDIR/usr/bin/obs" -d "$DESK" ${ICON:+-i "$ICON"} \
  "${DEPS[@]}" --plugin qt --output appimage
mv -f "$APPIMAGE" "$OUT/$APPIMAGE"
cd "$ROOT"
echo "::endgroup::"

echo "::group::deb"
DEB="$ROOT/release_stage/deb"
rm -rf "$DEB"
mkdir -p "$DEB/DEBIAN" "$DEB/opt" "$DEB/usr/bin" "$DEB/usr/share/applications" "$DEB/usr/share/icons/hicolor/256x256/apps"
cp -a "$APPDIR" "$DEB/opt/myobs"
rm -f "$DEB/opt/myobs/AppRun" "$DEB/opt/myobs"/*.desktop "$DEB/opt/myobs"/*.png "$DEB/opt/myobs/.DirIcon"
cat > "$DEB/usr/bin/myobs" <<'EOF'
#!/bin/sh
# myobs launcher: same environment as the AppImage AppRun
APPDIR=/opt/myobs
export APPDIR
for hook in "$APPDIR"/apprun-hooks/*.sh; do
  [ -e "$hook" ] && . "$hook"
done
exec "$APPDIR/usr/bin/obs" "$@"
EOF
chmod 755 "$DEB/usr/bin/myobs"
sed -e 's|^Exec=obs|Exec=myobs|' -e 's|^TryExec=.*|TryExec=myobs|' -e 's|^Icon=.*|Icon=myobs|' "$DESK" \
  > "$DEB/usr/share/applications/myobs.desktop"
[ -z "$ICON" ] || cp "$ICON" "$DEB/usr/share/icons/hicolor/256x256/apps/myobs.png"
SIZE="$(du -sk "$DEB" | cut -f1)"
DEBVER="$(echo "$VER" | sed 's/^v//; s/-/~/')"
cat > "$DEB/DEBIAN/control" <<EOF
Package: myobs
Version: $DEBVER
Section: video
Priority: optional
Architecture: amd64
Installed-Size: $SIZE
Maintainer: myobs <noreply@github.com>
Depends: libc6, libgl1, libegl1, libx11-6, libxcb1, libfontconfig1, libfreetype6
Recommends: libasound2t64 | libasound2, libpulse0, libpipewire-0.3-0t64 | libpipewire-0.3-0
Homepage: https://github.com/lukaisimcard/myobs
Description: OBS Studio with built-in effects, 3D studio and AI filters
 myobs is a fork of OBS Studio with Source Clone, Move, Vertical canvas,
 Downstream Keyer, 3D Studio, VFX, Virtual Key Light and Game Mode built in.
 Installs to /opt/myobs and does not replace an installed obs-studio package.
EOF
DEBFILE="$OUT/myobs-$VER-linux-amd64.deb"
dpkg-deb --root-owner-group -Zxz --build "$DEB" "$DEBFILE"
echo "::endgroup::"

cd "$OUT"
for f in "$APPIMAGE" "$(basename "$DEBFILE")"; do
  sha256sum "$f" > "$f.sha256"
  echo "$f $(du -h "$f" | cut -f1) $(cut -d' ' -f1 "$f.sha256")"
done
