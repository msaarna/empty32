#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Fetch the JieLi Linux x86-64 pi32v2 toolchain into ~/.jieli/toolchain (or $1).
set -e

DEST="${1:-$HOME/.jieli}"
mkdir -p "$DEST"
curl -fL --retry 3 https://pkgman.jieliapp.com/s/linux-toolchain | tar -xJ -C "$DEST"
LATEST="$(ls -d "$DEST"/jieli-linux-toolchains-* | sort | tail -n 1)"
if [ -z "$LATEST" ]; then
    echo "get_toolchain.sh: unpacked toolchain directory not found in $DEST" >&2
    exit 1
fi
ln -sfn "$(basename "$LATEST")" "$DEST/toolchain"
echo "Installed JieLi toolchain -> $DEST/toolchain ($(basename "$LATEST"))"
