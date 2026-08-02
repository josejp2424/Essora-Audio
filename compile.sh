#!/bin/sh
set -eu

cd "$(dirname "$0")"

if ! command -v pkg-config >/dev/null 2>&1; then
    echo "pkg-config was not found."
    exit 1
fi

if ! pkg-config --exists gtk+-3.0; then
    echo "GTK3 development files were not found."
    echo "Debian/Devuan package: libgtk-3-dev"
    exit 1
fi

make clean
make

echo
echo "Build complete: $(pwd)/essora-audio"
echo "Run with: ./essora-audio"
