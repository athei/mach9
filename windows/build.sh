#!/bin/bash
set -euo pipefail

# build.sh <dir> [<arch>]: compile every program of this directory for
# <arch> (x86_64 by default) into <dir>, with the llvm-mingw at MINGW_DIR.
# A program is one .cpp file. The workflow windows.yml runs them on Windows,
# and docs/internals.md ("Measurements on Windows") says how to run them on
# the bundle.

HERE="$(cd "$(dirname "$0")" && pwd)"
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    echo "Usage: $0 <dir> [<arch>]"
    exit 1
fi
OUT="$1"
ARCH="${2:-x86_64}"
CXX="${MINGW_DIR:-/opt/llvm-mingw}/bin/$ARCH-w64-mingw32-clang++"

mkdir -p "$OUT"
for source in "$HERE"/*.cpp; do
    name=$(basename "$source" .cpp)
    echo "==> $name.exe ($ARCH)"
    "$CXX" -std=c++20 -O1 -static -Wall -Wextra -Werror -Wno-missing-field-initializers \
        -o "$OUT/$name.exe" "$source" \
        -ld3d11 -ld3d12 -ldxgi -ld3dcompiler_47 -ldxguid -lversion -lws2_32
done
