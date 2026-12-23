#!/usr/bin/env bash
# Builds the freeze-frame helper and its JPEG library.
# Usage: build-freeze-frame.sh <relocated webOS SDK dir> <output dir>
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${1:?SDK directory missing}"
out="${2:?output directory missing}"
target=arm-webos-linux-gnueabi
libjpeg="$sdk/$target/sysroot/usr/lib/libjpeg.so.8"
test -s "$libjpeg"
mkdir -p "$out/lib"
# The TV only has libjpeg.so.62, so the library ships next to the helper.
"$sdk/bin/$target-gcc" -O2 -Wall -Wextra -s -rdynamic -Wl,-rpath,'$ORIGIN/lib' \
  -o "$out/ytaf-freeze-frame" "$repo_root/native-freeze-frame/main.c" \
  -lEGL -lGLESv2 -ljpeg -ldl -lpthread
cp -L "$libjpeg" "$out/lib/libjpeg.so.8"
