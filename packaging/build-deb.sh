#!/bin/sh
# build-deb.sh - builds dist/release-<version>/andview_<version>_<arch>.deb from a clean release build
set -eu
cd "$(dirname "$0")/.."

VERSION=$(sed -n 's/^#define APP_VERSION "\(.*\)"/\1/p' src/common.h)
ARCH=$(dpkg --print-architecture)
PKG=andview_${VERSION}_${ARCH}
STAGE=build/deb/$PKG

make clean >/dev/null
CFLAGS="-O2 -g -D_FORTIFY_SOURCE=2 -fstack-protector-strong" make >/dev/null   # env, so the Makefile can still add to it
rm -rf "$STAGE"
make install DESTDIR="$STAGE" PREFIX=/usr >/dev/null
strip --strip-unneeded "$STAGE/usr/bin/andview"

DOC=$STAGE/usr/share/doc/andview
install -Dm644 README.md "$DOC/README.md"
install -Dm644 docs/MANUAL.md "$DOC/docs/MANUAL.md"
cat > "$DOC/copyright" <<COPY
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: AndView
Source: https://github.com/Andrea14-ing/AndView

Files: *
Copyright: $(date +%Y) Andrea Ancillao
License: GPL-3.0-or-later
 This program is free software: you can redistribute it and/or modify it under the terms of
 the GNU General Public License as published by the Free Software Foundation, either
 version 3 of the License, or (at your option) any later version.
 .
 On Debian systems, the full text of the GNU General Public License version 3 can be found
 in /usr/share/common-licenses/GPL-3.
COPY
printf 'andview (%s) unstable; urgency=low\n\n  * Release %s.\n\n -- Andrea Ancillao <84076687+Andrea14-ing@users.noreply.github.com>  %s\n' \
    "$VERSION" "$VERSION" "$(date -R)" | gzip -9n > "$DOC/changelog.Debian.gz"

chmod 644 "$DOC/copyright" "$DOC/changelog.Debian.gz"

# shared library dependencies, worked out from the binary
TMP=$(mktemp -d)
mkdir -p "$TMP/debian"
printf 'Source: andview\n\nPackage: andview\nArchitecture: any\n' > "$TMP/debian/control"
DEPS=$(cd "$TMP" && dpkg-shlibdeps -O "$OLDPWD/$STAGE/usr/bin/andview" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')
rm -rf "$TMP"

mkdir -p "$STAGE/DEBIAN"
cat > "$STAGE/DEBIAN/control" <<CTRL
Package: andview
Version: $VERSION
Architecture: $ARCH
Maintainer: Andrea Ancillao <84076687+Andrea14-ing@users.noreply.github.com>
Installed-Size: $(du -sk "$STAGE/usr" | cut -f1)
Depends: $DEPS
Recommends: liblcms2-2, libzbar0t64 | libzbar0, webp-pixbuf-loader, heif-gdk-pixbuf, ffmpegthumbnailer
Section: graphics
Priority: optional
Description: fast image browser, viewer and editor
 AndView browses folders of images with thumbnails, views them with
 background preloading, and edits them: crop (lossless for JPEG),
 rotate and straighten, levels, curves, shadows/highlights, sharpening,
 noise reduction, clone stamp, healing brush and drawing tools.
 It shows and edits EXIF metadata and converts or renames images in batch,
 with names built from the date the photo was taken.
CTRL

OUT=dist/release-$VERSION
mkdir -p "$OUT"
fakeroot dpkg-deb --build --root-owner-group -Zxz "$STAGE" "$OUT/$PKG.deb" >/dev/null
echo "$OUT/$PKG.deb"
