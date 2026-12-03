#!/bin/sh
# Build the Adafruit nRF52 Bootloader for the cca_pcb board. See docs/bootloader.md.
#
# Usage: build.sh DIR
#
# Clones the bootloader into DIR on first use, adds the board and builds it.
# Needs git, make, arm-none-eabi-gcc and python3 with intelhex on the PATH.
set -e

VERSION=0.11.0
BOARD=cca_pcb
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${1:?usage: build.sh DIR}/Adafruit_nRF52_Bootloader-$VERSION

if [ ! -d "$SRC" ]; then
    git clone --branch "$VERSION" --depth 1 --recurse-submodules --shallow-submodules \
        https://github.com/adafruit/Adafruit_nRF52_Bootloader.git "$SRC"
fi
rm -rf "$SRC/src/boards/$BOARD"
cp -R "$HERE/$BOARD" "$SRC/src/boards/"

OUT=_build/build-$BOARD
NAME=${BOARD}_bootloader-$VERSION
# _VER3 stands in for the Makefile's version parsing, which needs GNU sed.
make -C "$SRC" BOARD=$BOARD PYTHON=python3 _VER3="$(echo $VERSION | tr . ' ')" \
    "$OUT/${NAME}_s140_6.1.1.hex" "$OUT/update-${NAME}_nosd.uf2"

echo "SWD image:          $SRC/$OUT/${NAME}_s140_6.1.1.hex"
echo "UF2 self-update:    $SRC/$OUT/update-${NAME}_nosd.uf2"
