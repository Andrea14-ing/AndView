#!/bin/bash
# build-windows.sh - builds the two files to publish, in dist/:
#   AndView-<version>-windows-x64-setup.exe      installer (NSIS, no administrator rights)
#   AndView-<version>-windows-x64-portable.zip   the same program, to unzip and run
# Everything the program needs (GTK 3, image loaders, icons) travels inside, so nothing has to be
# installed on the PC where it runs.
#
# Usage: make dist, from the "MSYS2 UCRT64" shell.
set -euo pipefail
cd "$(dirname "$0")/.."

PREFIX=${MINGW_PREFIX:?run this from the MSYS2 UCRT64 shell}
VERSION=$(sed -n 's/^#define APP_VERSION "\(.*\)"/\1/p' src/common.h)
NAME=AndView-$VERSION-windows-x64
STAGE=build/stage/AndView
LOADERS=lib/gdk-pixbuf-2.0/2.10.0

step() { printf '\n==> %s\n' "$*"; }

step "Program"
rm -rf build/stage
mkdir -p "$STAGE/$LOADERS/loaders" dist
strip -o "$STAGE/andview.exe" andview.exe
cp README.md LICENSE "$STAGE/"
mkdir -p "$STAGE/docs"
cp docs/MANUAL.md "$STAGE/docs/"

step "Image loaders"
# the cache lists the loaders by relative path, so it works from any folder
cp "$PREFIX/$LOADERS"/loaders/*.dll "$STAGE/$LOADERS/loaders/"
# No HEIF (HEIC): its library brings in x264, x265, openh264, kvazaar and libde265, which are
# subject to the patents on H.264 and HEVC. The loader is left out, and its entry in the cache.
rm -f "$STAGE/$LOADERS/loaders/libpixbufloader-heif.dll"
sed 's/\r$//' "$PREFIX/$LOADERS/loaders.cache" |
    awk 'BEGIN { RS = ""; ORS = "\n\n" } !/libpixbufloader-heif/' |
    sed 's/^"    ftypavif" .*/"    ftypavif" "xxxx        " 100\n"    ftypavis" "xxxx        " 100/' > "$STAGE/$LOADERS/loaders.cache"
# the sed: the AVIF loader asks for a header of exactly 32 bytes (the first 4 bytes are its length)
# and refuses most files, which the HEIF loader used to open; any length is right
grep -q '^"    ftypavif" "xxxx ' "$STAGE/$LOADERS/loaders.cache" || { echo "AVIF entry not found in loaders.cache"; exit 1; }
for l in "$STAGE/$LOADERS"/loaders/*.dll; do
    grep -qF "$(basename "$l")" "$STAGE/$LOADERS/loaders.cache" || { echo "not in loaders.cache: $l"; exit 1; }
done
if grep -q '^"[A-Za-z]:' "$STAGE/$LOADERS/loaders.cache"; then
    echo "loaders.cache has absolute paths"; exit 1
fi

step "Libraries"
# liblcms2-2.dll is loaded at run time, so the program's own list does not show it
cp "$PREFIX/bin/liblcms2-2.dll" "$STAGE/"
copy_deps() {   # the DLLs a file needs, and the ones those need
    local d
    for d in $(objdump -p "$1" | awk '/DLL Name:/ { print $3 }'); do
        if [ -e "$PREFIX/bin/$d" ] && [ ! -e "$STAGE/$d" ]; then
            cp "$PREFIX/bin/$d" "$STAGE/"
            copy_deps "$STAGE/$d"
        fi
    done
}
copy_deps andview.exe
copy_deps "$STAGE/liblcms2-2.dll"
for l in "$STAGE/$LOADERS"/loaders/*.dll; do copy_deps "$l"; done
if find "$STAGE" -name '*.dll' | grep -iE 'heif|x26[45]|de265|openh264|kvazaar'; then
    echo "the libraries above must not be in the packages"; exit 1
fi
find "$STAGE" -name '*.dll' -exec strip --strip-unneeded {} +
echo "$(ls "$STAGE"/*.dll | wc -l) libraries"

step "GTK data"
mkdir -p "$STAGE/share/glib-2.0/schemas" "$STAGE/share/icons/hicolor"
cp "$PREFIX"/share/glib-2.0/schemas/org.gtk.Settings.*.xml "$STAGE/share/glib-2.0/schemas/"
glib-compile-schemas "$STAGE/share/glib-2.0/schemas"
rm "$STAGE"/share/glib-2.0/schemas/*.xml
cp -r "$PREFIX/share/icons/Adwaita" "$STAGE/share/icons/"
rm -rf "$STAGE/share/icons/Adwaita/cursors"
cp "$PREFIX/share/icons/hicolor/index.theme" "$STAGE/share/icons/hicolor/"
gtk-update-icon-cache -q -f -t "$STAGE/share/icons/Adwaita"

step "Licenses of the libraries"
# Every library travels with its license and with the address of the exact source it was built
# from, as their licenses (GPL and LGPL above all) ask. The build stops if one is missing.
SOURCES=https://repo.msys2.org/mingw/sources
mkdir -p "$STAGE/licenses"
COMMIT=$(git rev-parse HEAD 2>/dev/null || echo windows)
[ -z "$(git -c core.fileMode=false status --porcelain 2>/dev/null)" ] ||
    echo "warning: uncommitted changes, the link to the source of AndView will not match"
cat > "$STAGE/licenses/LIBRARIES.txt" <<EOF
AndView $VERSION is free software under the GNU GPL, version 3 or later (see ../LICENSE).
Source code: https://github.com/Andrea14-ing/AndView/tree/$COMMIT

The packages also carry the libraries and icons below, unmodified, as built by MSYS2. They belong
to their authors. The license of each one is in the folder with its name. "Source" is the exact
source code it was built from, with the patches and build script of MSYS2.

EOF
for f in "$STAGE"/*.dll "$STAGE/$LOADERS"/loaders/*.dll; do
    case $f in */loaders/*) echo "$PREFIX/$LOADERS/loaders/$(basename "$f")" ;; *) echo "$PREFIX/bin/$(basename "$f")" ;; esac
done | xargs pacman -Qqo | sort -u > build/packages.txt
echo "${MINGW_PACKAGE_PREFIX}-adwaita-icon-theme" >> build/packages.txt
for p in $(sort -u build/packages.txt); do
    n=${p#"$MINGW_PACKAGE_PREFIX"-}
    # the license files a package installs
    pacman -Qlq "$p" | { grep "^$PREFIX/share/licenses/.*[^/]$" || true; } | while read -r f; do
        mkdir -p "$STAGE/licenses/$n"
        cp "$f" "$STAGE/licenses/$n/"
    done
    [ -d "$STAGE/licenses/$n" ] || { echo "no license text for $n" >&2; exit 1; }
    # several packages can come from one source (gcc-libs from gcc): pacman's database tells which
    ver=$(pacman -Q "$p" | awk '{ print $2 }')
    base=$(awk '/^%BASE%/ { getline; print; exit }' "/var/lib/pacman/local/$p-$ver/desc")
    [ -n "$base" ] || { echo "source package of $n not found" >&2; exit 1; }
    src=$SOURCES/$base-${ver/:/\~}.src.tar.zst
    curl -fsIL --retry 2 -o /dev/null "$src" || { echo "source not found: $src" >&2; exit 1; }
    pacman -Qi "$p" | awk -F' : ' -v n="$n" -v s="$src" '/^Version/ {v=$2} /^URL/ {u=$2} /^Licenses/ {l=$2} END {printf "%s %s\n    license: %s\n    website: %s\n    source:  %s\n", n, v, l, u, s}'
done >> "$STAGE/licenses/LIBRARIES.txt"

step "Portable zip"
rm -f "dist/$NAME-portable.zip" "dist/$NAME-setup.exe"
# Windows' own tar writes zip files too
(cd build/stage && "$(cygpath -S)/tar.exe" -a -c -f "../../dist/$NAME-portable.zip" AndView)

step "Installer"
makensis -V2 -DVERSION="$VERSION" -DSTAGE="$(cygpath -aw "$STAGE")" -DROOT="$(cygpath -aw .)" \
    -DOUT="$(cygpath -aw "dist/$NAME-setup.exe")" packaging/installer.nsi

ls -lh dist
