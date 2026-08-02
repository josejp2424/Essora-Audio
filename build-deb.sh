#!/bin/sh
set -eu

cd "$(dirname "$0")"
VERSION="$(cat VERSION)"

if command -v dpkg >/dev/null 2>&1; then
    ARCH="$(dpkg --print-architecture)"
else
    case "$(uname -m)" in
        x86_64) ARCH=amd64 ;;
        i?86) ARCH=i386 ;;
        aarch64) ARCH=arm64 ;;
        armv7*|armv6*) ARCH=armhf ;;
        *) ARCH="$(uname -m)" ;;
    esac
fi

./compile.sh

PKGROOT="$(pwd)/build/package"
OUTDIR="$(pwd)/dist"
rm -rf "$(pwd)/build" "$OUTDIR"
mkdir -p "$PKGROOT/DEBIAN" "$OUTDIR"

make DESTDIR="$PKGROOT" install

INSTALLED_SIZE="$(du -sk "$PKGROOT" | awk '{print $1}')"
sed \
    -e "s/@VERSION@/$VERSION/g" \
    -e "s/@ARCH@/$ARCH/g" \
    -e "s/@INSTALLED_SIZE@/$INSTALLED_SIZE/g" \
    packaging/debian/control.in > "$PKGROOT/DEBIAN/control"

install -m755 packaging/debian/postinst "$PKGROOT/DEBIAN/postinst"
install -m755 packaging/debian/postrm "$PKGROOT/DEBIAN/postrm"

PACKAGE="$OUTDIR/essora-audio_${VERSION}_${ARCH}.deb"
if dpkg-deb --help 2>&1 | grep -q -- '--root-owner-group'; then
    dpkg-deb --root-owner-group --build "$PKGROOT" "$PACKAGE"
else
    dpkg-deb --build "$PKGROOT" "$PACKAGE"
fi

echo
echo "Package created: $PACKAGE"
