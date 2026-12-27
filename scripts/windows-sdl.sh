#!/bin/sh
# The official MinGW development package includes the redistributable DLL.
set -eu
mkdir -p "$1"
cd "$1"
file=SDL2-devel-2.32.10-mingw.tar.gz
curl -fL --retry 2 -o "$file" "https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/$file"
echo "83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2  $file" | sha256sum -c -
tar xzf "$file"
touch SDL2-2.32.10/x86_64-w64-mingw32/bin/SDL2.dll
