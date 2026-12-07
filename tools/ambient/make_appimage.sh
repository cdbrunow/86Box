#!/bin/sh
# Build an 86Box AppImage from an existing CMake build, the way upstream's
# Linux CI does (.github/workflows/cmake_linux.yml): install into an AppDir,
# add the two libraries 86Box loads at runtime, and let linuxdeploy (with its
# Qt plugin) bundle everything else.
#
# usage: tools/ambient/make_appimage.sh [build dir] [assets dir] [roms dir]
#   build dir   default: build
#   assets dir  optional: bundle these assets (sounds etc.) inside the AppImage
#   roms dir    optional: bundle this ROM set too. ROM images are copyrighted:
#               keep such an AppImage for your own use, don't share it.
#               ROMs in your own ROM folders still take priority.
#
# Run it from the 86Box checkout after `cmake --build build`. Debian/Ubuntu
# paths; needs curl and sha256sum. Writes 86Box-<commit>-Linux-<arch>.AppImage.
set -eu

BUILD=${1:-build}
ASSETS=${2:-}
ROMS=${3:-}
ARCH=$(uname -m)                       # x86_64 or aarch64
TOOLS=${TOOLS:-$PWD/$BUILD/appimage-tools}
APPDIR=$PWD/$BUILD/AppDir
OUT="86Box-$(git rev-parse --short HEAD)-Linux-$ARCH.AppImage"

# 1. linuxdeploy and its Qt plugin: the versions upstream CI pins, checked
mkdir -p "$TOOLS"
(
    cd "$TOOLS"
    [ -f "linuxdeploy-$ARCH.AppImage" ] ||
        curl -fsSLO "https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-$ARCH.AppImage"
    [ -f "linuxdeploy-plugin-qt-$ARCH.AppImage" ] ||
        curl -fsSLO "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-$ARCH.AppImage"
    sha256sum --check --ignore-missing <<'SUMS'
c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d  linuxdeploy-x86_64.AppImage
620095110d693282b8ebeb244a95b5e911cf8f65f76c88b4b47d16ae6346fcff  linuxdeploy-aarch64.AppImage
15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724  linuxdeploy-plugin-qt-x86_64.AppImage
bf1c24aff6d749b5cf423afad6f15abd4440f81dec1aab95706b25f6667cdcf1  linuxdeploy-plugin-qt-aarch64.AppImage
SUMS
    chmod +x ./*.AppImage
)

# 2. Install into a fresh AppDir
rm -rf "$APPDIR"
DESTDIR="$APPDIR" cmake --install "$BUILD" --prefix /usr

# 3. libvdeplug and libpng are loaded at runtime, so linuxdeploy can't see them
libdir=$(dpkg-architecture -qDEB_HOST_MULTIARCH)
mkdir -p "$APPDIR/usr/lib"
cp -L "/usr/lib/$libdir/libvdeplug.so" "/usr/lib/$libdir/libpng16.so" "$APPDIR/usr/lib/"

# 4. Optional: bundle the assets (86Box searches $APPDIR/usr/share/86Box/assets)
if [ -n "$ASSETS" ]; then
    mkdir -p "$APPDIR/usr/share/86Box/assets"
    (cd "$ASSETS" && tar --exclude=.git -cf - .) | (cd "$APPDIR/usr/share/86Box/assets" && tar -xf -)
fi

# 5. Optional: bundle a ROM set ($APPDIR/usr/share/86Box/roms)
if [ -n "$ROMS" ]; then
    mkdir -p "$APPDIR/usr/share/86Box/roms"
    (cd "$ROMS" && tar --exclude=.git -cf - .) | (cd "$APPDIR/usr/share/86Box/roms" && tar -xf -)
fi

# 6. Bundle the libraries and Qt, and make the AppImage
QMAKE=${QMAKE:-$(command -v qmake6 || echo /usr/lib/qt6/bin/qmake)}
export QMAKE
APPIMAGE_EXTRACT_AND_RUN=1 LDAI_OUTPUT="$OUT" PATH="$TOOLS:$PATH" \
    "linuxdeploy-$ARCH.AppImage" --appdir "$APPDIR" --plugin qt --output appimage \
    --desktop-file "$APPDIR/usr/share/applications/net.86box.86Box.desktop" \
    --icon-file "$APPDIR/usr/share/icons/hicolor/256x256/apps/net.86box.86Box.png"

echo "Made $OUT"
