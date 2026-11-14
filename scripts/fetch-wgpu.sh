#!/bin/sh
# Fetches the prebuilt wgpu-native library that gives cbang its GPU device.
# Without it cbang still builds; gpu_* calls then return NoGpu.
set -e
VERSION=v29.0.1.1
case "$(uname -s)-$(uname -m)" in
    Darwin-arm64) PLATFORM=macos-aarch64 ;;
    Darwin-x86_64) PLATFORM=macos-x86_64 ;;
    Linux-x86_64) PLATFORM=linux-x86_64 ;;
    Linux-aarch64) PLATFORM=linux-aarch64 ;;
    *) echo "no prebuilt wgpu-native for $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac
DIR="deps/wgpu/$PLATFORM"
if [ -f "$DIR/lib/libwgpu_native.a" ]; then echo "wgpu-native is already in $DIR"; exit 0; fi
mkdir -p "$DIR"
URL="https://github.com/gfx-rs/wgpu-native/releases/download/$VERSION/wgpu-$PLATFORM-release.zip"
echo "fetching $URL"
curl -fsSL -o "$DIR/wgpu.zip" "$URL"
(cd "$DIR" && unzip -qo wgpu.zip && rm wgpu.zip)
echo "wgpu-native $VERSION is in $DIR"
