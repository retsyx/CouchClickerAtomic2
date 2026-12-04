#!/bin/sh
# Build the bootloader for the PCB from what setup.sh fetched, with the USB ID
# and drive name in custom.conf. The results are copied to build/. See
# docs/bootloader.md.
set -eu
LC_ALL=C
export LC_ALL

BOARD=cca_pcb
# The SoftDevice the bootloader's Makefile pairs with an nRF52840.
SD=s140_6.1.1

HERE=$(cd "$(dirname "$0")" && pwd)
BUILD=$HERE/build
SRC=$BUILD/src
CONF=$HERE/custom.conf

die() {
    echo "build.sh: $*" >&2
    exit 1
}

command -v make >/dev/null || die "make is not installed"
[ -x "$BUILD/toolchain/bin/arm-none-eabi-gcc" ] && [ -x "$BUILD/venv/bin/python" ] &&
    [ -d "$SRC/src/boards" ] || die "run setup.sh first"

USB_VID=
USB_PID=
DRIVE_NAME=
while IFS='=' read -r key value; do
    case $key in
    '' | \#*) ;;
    USB_VID) USB_VID=$value ;;
    USB_PID) USB_PID=$value ;;
    DRIVE_NAME) DRIVE_NAME=$value ;;
    *) die "custom.conf: unknown setting '$key'" ;;
    esac
done <<EOF
$(tr -d '\r' <"$CONF")
EOF

is_id() {
    case $1 in
    0x[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]) return 0 ;;
    esac
    return 1
}
is_id "$USB_VID" || die "custom.conf: USB_VID must be 0x and four hex digits, not '$USB_VID'"
is_id "$USB_PID" || die "custom.conf: USB_PID must be 0x and four hex digits, not '$USB_PID'"
case $DRIVE_NAME in
'' | *[!A-Z0-9_-]*) die "custom.conf: DRIVE_NAME must be capitals, digits, _ and -, not '$DRIVE_NAME'" ;;
esac
[ ${#DRIVE_NAME} -le 11 ] || die "custom.conf: DRIVE_NAME is longer than 11 characters"

# Stage the board, with custom.conf as the header board.h includes.
rm -rf "$SRC/src/boards/$BOARD"
cp -R "$HERE/$BOARD" "$SRC/src/boards/$BOARD"
cat >"$SRC/src/boards/$BOARD/${BOARD}_custom.h" <<EOF
/* Written by build.sh from custom.conf. */
#define USB_DESC_VID          $USB_VID
#define USB_DESC_UF2_PID      $USB_PID
#define USB_DESC_CDC_ONLY_PID $USB_PID
#define UF2_VOLUME_LABEL      "$DRIVE_NAME"
EOF

VERSION=$(git -C "$SRC" describe --tags)
NAME=${BOARD}_bootloader-$VERSION
OUT=_build/build-$BOARD

# Always from scratch, so that a change to custom.conf takes effect.
rm -rf "$SRC/$OUT"
# _VER3 stands in for the Makefile's version parsing, which needs GNU sed.
make -C "$SRC" BOARD=$BOARD \
    CROSS_COMPILE="$BUILD/toolchain/bin/arm-none-eabi-" \
    PYTHON="$BUILD/venv/bin/python" \
    _VER3="$(echo "$VERSION" | tr . ' ')" \
    "$OUT/${NAME}_$SD.hex" "$OUT/update-${NAME}_nosd.uf2"

cp "$SRC/$OUT/${NAME}_$SD.hex" "$SRC/$OUT/update-${NAME}_nosd.uf2" "$BUILD/"

echo
echo "USB ID $USB_VID:$USB_PID, drive $DRIVE_NAME"
echo "To install over SWD:              $BUILD/${NAME}_$SD.hex"
echo "To update an installed bootloader: $BUILD/update-${NAME}_nosd.uf2"
