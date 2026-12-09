#!/bin/sh
# build-appimage.sh - builds dist/release-<version>/AndView-<version>-x86_64.AppImage, a single
# file that runs without installing, alongside the normal program (./andview and the .deb are not touched:
# the AppImage is compiled in its own folder).
#
# The desktop stack (glibc, GTK 3, GLib, cairo, pango, gdk-pixbuf, X11/Wayland, zlib, libpng)
# comes from the system, as on every Linux desktop; the less common libraries (libexif,
# libtiff and its codecs, libjpeg, LittleCMS for the Color Analysis board, zbar for the QR Code
# board) travel inside.
# They are found through a relative RPATH, so no LD_LIBRARY_PATH reaches the programs
# AndView starts (video player, thumbnailer).
#
# Usage: packaging/build-appimage.sh   (or make appimage)
# appimagetool is kept in packaging/cache; delete the folder to fetch it again.
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)

VERSION=$(sed -n 's/^#define APP_VERSION "\(.*\)"/\1/p' src/common.h)
ARCH=x86_64
CACHE=$ROOT/packaging/cache
WORK=$ROOT/build/appimage
APPDIR=$WORK/AndView.AppDir
OUT=$ROOT/dist/release-$VERSION/AndView-$VERSION-$ARCH.AppImage
TOOL_URL=https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
PKGS="gtk+-3.0 libexif libtiff-4 libpng"
# libraries carried inside, with whatever they need that is not on the system list below
BUNDLE="libexif.so.12 libtiff.so.6 libjpeg.so.62 liblcms2.so.2 libzbar.so.0"
# the desktop's own libraries: X11 and D-Bus come with every desktop (zbar asks for them)
SYSTEM='^(ld-linux[-a-z0-9_]*|libc|libm|libdl|libpthread|librt|libresolv|libgcc_s|libstdc\+\+|libz|libpng16|libX11|libxcb|libXau|libXdmcp|libdbus-1|libsystemd|libcap)\.so'

step() { printf '\n==> %s\n' "$*"; }

step "appimagetool"
mkdir -p "$CACHE"
if [ ! -s "$CACHE/appimagetool.AppImage" ]; then
    SIBLING=$ROOT/../YTdownlA/appimage/cache/appimagetool.AppImage   # already downloaded for YTdownlA
    if [ -s "$SIBLING" ]; then
        cp "$SIBLING" "$CACHE/appimagetool.AppImage"
    else
        curl -fSL --retry 3 -o "$CACHE/appimagetool.part" "$TOOL_URL"
        mv "$CACHE/appimagetool.part" "$CACHE/appimagetool.AppImage"
    fi
fi
chmod +x "$CACHE/appimagetool.AppImage"

step "Compiling AndView $VERSION"
rm -rf "$WORK"
mkdir -p "$WORK/obj" "$APPDIR/usr/bin" "$APPDIR/usr/lib"
: > "$WORK/bundled"
CFLAGS="-O2 -g -D_FORTIFY_SOURCE=2 -fstack-protector-strong -std=gnu11 $(pkg-config --cflags $PKGS)"
glib-compile-resources --sourcedir=data --generate-source --target="$WORK/obj/resources.c" data/andview.gresource.xml
for f in src/*.c "$WORK/obj/resources.c"; do
    gcc $CFLAGS -c "$f" -o "$WORK/obj/$(basename "$f" .c).o"
done
# DT_RPATH (not RUNPATH) also serves the bundled libraries' own dependencies and dlopen()
gcc -o "$APPDIR/usr/bin/andview" "$WORK"/obj/*.o -Wl,--disable-new-dtags -Wl,-rpath,'$ORIGIN/../lib' \
    $(pkg-config --libs $PKGS) -ljpeg -lm
strip --strip-unneeded "$APPDIR/usr/bin/andview"

step "Libraries"
libpath() { ldconfig -p | awk -v n="$1" '$1 == n && /x86-64/ { print $NF; exit }'; }
copy_lib() {   # copy_lib <soname>: the library and, recursively, what it needs
    name=$1
    echo "$name" | grep -Eq "$SYSTEM" && return 0
    [ -e "$APPDIR/usr/lib/$name" ] && return 0
    src=$(libpath "$name")
    [ -n "$src" ] || { echo "missing on this system: $name"; exit 1; }
    cp -L "$src" "$APPDIR/usr/lib/$name"
    printf '%s %s\n' "$name" "$(readlink -f "$src")" >> "$WORK/bundled"
    chmod 644 "$APPDIR/usr/lib/$name"
    strip --strip-unneeded "$APPDIR/usr/lib/$name"
    echo "  $name"
    for dep in $(objdump -p "$src" | awk '$1 == "NEEDED" { print $2 }'); do
        copy_lib "$dep"
    done
}
for l in $BUNDLE; do copy_lib "$l"; done

step "AppDir"
cat > "$APPDIR/AppRun" <<'EOF'
#!/bin/sh
# AndView from the AppImage: the program finds its libraries in usr/lib by itself
HERE=$(dirname "$(readlink -f "$0")")
exec "$HERE/usr/bin/andview" "$@"
EOF
chmod 755 "$APPDIR/AppRun"
sed -e 's|^Exec=.*|Exec=andview %f|' -e 's|^Name=.*|Name=AndView (AppImage)|' \
    -e '/^#!/d' andview.desktop > "$APPDIR/andview.desktop"
printf 'X-AppImage-Version=%s\n' "$VERSION" >> "$APPDIR/andview.desktop"
cp data/icons/hicolor/256x256/apps/andview.png "$APPDIR/andview.png"
ln -s andview.png "$APPDIR/.DirIcon"
for d in data/icons/hicolor/*/; do
    s=$(basename "$d")
    install -Dm644 "$d/apps/andview.png" "$APPDIR/usr/share/icons/hicolor/$s/apps/andview.png"
done
install -Dm644 README.md "$APPDIR/usr/share/doc/andview/README.md"
install -Dm644 docs/MANUAL.md "$APPDIR/usr/share/doc/andview/docs/MANUAL.md"
install -Dm644 LICENSE "$APPDIR/usr/share/doc/andview/LICENSE"

step "Licenses"
# every bundled library travels with its license and with the address of the exact source it
# was built from, as their licenses (GPL and LGPL above all) ask. Both come from the Debian
# package that owns the file; the build stops if one is missing.
LIC=$APPDIR/usr/share/doc/andview/licenses
COMMON=/usr/share/common-licenses
mkdir -p "$LIC"
COMMIT=$(git rev-parse HEAD 2>/dev/null || echo main)
[ -z "$(git status --porcelain 2>/dev/null)" ] || echo "warning: uncommitted changes, the source link will not match"
cat > "$LIC/LIBRARIES.txt" <<EOF
AndView $VERSION is free software under the GNU GPL, version 3 or later (see ../LICENSE).
Source code: https://github.com/Andrea14-ing/AndView/tree/$COMMIT

This AppImage also carries the libraries below, unmodified, as built by Debian. They belong to
their authors. The license of each one is in the folder with the name of its package, the full
text of the common licenses in common-licenses. "Source" is the exact source code it was built
from, with Debian's patches and build scripts.

EOF
while read -r name file; do
    pkg=$(dpkg-query -S "$file" | head -1 | sed 's/: .*//')
    [ -n "$pkg" ] || { echo "no Debian package owns $file"; exit 1; }
    short=${pkg%%:*}
    [ -s "/usr/share/doc/$short/copyright" ] || { echo "no license found for $short"; exit 1; }
    install -Dm644 "/usr/share/doc/$short/copyright" "$LIC/$short/copyright"
    srcname=$(dpkg-query -W -f='${source:Package}' "$pkg")
    srcver=$(dpkg-query -W -f='${source:Version}' "$pkg")
    printf '%s\n    package: %s %s\n    source:  https://snapshot.debian.org/package/%s/%s/\n' "$name" "$short" \
        "$(dpkg-query -W -f='${Version}' "$pkg")" "$srcname" "$(echo "$srcver" | sed 's/:/%3A/g; s/+/%2B/g; s/~/%7E/g')" \
        >> "$LIC/LIBRARIES.txt"
    for l in $(grep -ohE "$COMMON/[A-Za-z0-9]+(-[0-9]+(\.[0-9]+)?)?" "$LIC/$short/copyright" | sort -u); do
        install -Dm644 "$(readlink -f "$l")" "$LIC/common-licenses/$(basename "$l")"
    done
done < "$WORK/bundled"
cat >> "$LIC/LIBRARIES.txt" <<'EOF'

The part that opens the AppImage is the AppImage type 2 runtime (MIT license), which contains
musl, libfuse (LGPL), squashfuse, zstd and zlib.
    source:  https://github.com/AppImage/type2-runtime
EOF
grep -c 'source:  https://snapshot' "$LIC/LIBRARIES.txt" | sed 's/$/ libraries listed/'

# glibc decides where the AppImage can run: report the newest version the files need
NEED=$(for f in "$APPDIR/usr/bin/andview" "$APPDIR"/usr/lib/*; do objdump -T "$f"; done |
       grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
echo "needs $NEED or newer"

step "AppImage"
chmod -R a+rX "$APPDIR"
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
ARCH=$ARCH APPIMAGE_EXTRACT_AND_RUN=1 "$CACHE/appimagetool.AppImage" --no-appstream "$APPDIR" "$OUT" >"$WORK/appimagetool.log" 2>&1 ||
    { cat "$WORK/appimagetool.log"; exit 1; }
rm -rf "$WORK"
ls -lh "$OUT"
