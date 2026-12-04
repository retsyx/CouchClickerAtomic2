#!/bin/sh
# Fetch what build.sh needs into build/, beside this script:
#
#   build/toolchain  Arm GNU Toolchain (arm-none-eabi-gcc)
#   build/venv       Python environment with intelhex
#   build/src        Adafruit nRF52 Bootloader source
#
# Nothing is installed outside build/. It can be run again at any time and
# skips what is already there. Needs git, curl, python3 and a tar that reads xz.
set -eu
LC_ALL=C
export LC_ALL

BOOTLOADER_VERSION=0.11.0
BOOTLOADER_COMMIT=c67f0bcf0fa8e841426335b1bbde91cda6ca1f50
BOOTLOADER_URL=https://github.com/adafruit/Adafruit_nRF52_Bootloader.git

# The version the bootloader's releases are built with.
TOOLCHAIN_VERSION=12.3.rel1
TOOLCHAIN_URL=https://developer.arm.com/-/media/Files/downloads/gnu/$TOOLCHAIN_VERSION/binrel

INTELHEX_VERSION=2.3.0

HERE=$(cd "$(dirname "$0")" && pwd)
BUILD=$HERE/build

die() {
    echo "setup.sh: $*" >&2
    exit 1
}

for tool in git curl tar; do
    command -v "$tool" >/dev/null || die "$tool is not installed"
done
mkdir -p "$BUILD"

if [ ! -x "$BUILD/toolchain/bin/arm-none-eabi-gcc" ]; then
    # Checksums as Arm publishes them beside each archive.
    case "$(uname -s)-$(uname -m)" in
    Darwin-arm64)
        host=darwin-arm64
        sha256=3b2eee0bdf71c1bbeb3c3b7424fbf7bd9d5c3f0f5a3a4a78159c9e3ad219e7bd
        ;;
    Darwin-x86_64)
        host=darwin-x86_64
        sha256=e6ed8bf930fad9ce33e120ab90b36957b1f779fccaa6de6c9ca9a58982c04291
        ;;
    Linux-x86_64)
        host=x86_64
        sha256=12a2815644318ebcceaf84beabb665d0924b6e79e21048452c5331a56332b309
        ;;
    Linux-aarch64)
        host=aarch64
        sha256=14c0487d5753f6071d24e568881f7c7e67f80dd83165dec5164b3731394af431
        ;;
    *)
        die "there is no Arm GNU Toolchain $TOOLCHAIN_VERSION for $(uname -s) $(uname -m)"
        ;;
    esac
    name=arm-gnu-toolchain-$TOOLCHAIN_VERSION-$host-arm-none-eabi
    archive=$BUILD/$name.tar.xz

    echo "Downloading $name"
    curl -fL --retry 3 -o "$archive" "$TOOLCHAIN_URL/$name.tar.xz"
    if command -v sha256sum >/dev/null; then
        sum=$(sha256sum "$archive")
    else
        sum=$(shasum -a 256 "$archive")
    fi
    [ "${sum%% *}" = "$sha256" ] || die "$archive does not match its checksum"

    echo "Unpacking $name"
    rm -rf "$BUILD/toolchain" "$BUILD/toolchain.tmp"
    mkdir "$BUILD/toolchain.tmp"
    tar -xJf "$archive" -C "$BUILD/toolchain.tmp" --strip-components 1
    mv "$BUILD/toolchain.tmp" "$BUILD/toolchain"
    rm "$archive"
fi

# The first python3 on the PATH that can make an environment and fetch into it.
find_python() {
    ifs=$IFS
    IFS=:
    for dir in $PATH; do
        IFS=$ifs
        if [ -x "$dir/python3" ] && "$dir/python3" -c 'import ssl, venv' 2>/dev/null; then
            echo "$dir/python3"
            return 0
        fi
    done
    IFS=$ifs
    return 1
}

if ! "$BUILD/venv/bin/python" -c 'import intelhex' 2>/dev/null; then
    python=$(find_python) || die "no python3 on the PATH has the ssl and venv modules"
    echo "Creating the Python environment with $python"
    rm -rf "$BUILD/venv"
    "$python" -m venv "$BUILD/venv"
    "$BUILD/venv/bin/pip" install --quiet --disable-pip-version-check "intelhex==$INTELHEX_VERSION"
fi

if [ ! -d "$BUILD/src/.git" ]; then
    echo "Cloning the bootloader $BOOTLOADER_VERSION"
    rm -rf "$BUILD/src"
    git -c advice.detachedHead=false clone --quiet --branch "$BOOTLOADER_VERSION" --depth 1 \
        "$BOOTLOADER_URL" "$BUILD/src"
fi
[ "$(git -C "$BUILD/src" rev-parse HEAD)" = "$BOOTLOADER_COMMIT" ] ||
    die "build/src is not the bootloader $BOOTLOADER_VERSION: remove it and run this again"
# Not recursive: TinyUSB's own submodules are other vendors' SDKs, 1.6 GB of them.
git -C "$BUILD/src" submodule --quiet update --init --depth 1

echo "Ready. Now run build.sh."
