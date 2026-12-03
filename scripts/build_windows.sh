#!/usr/bin/env bash
# One-click Windows build via MSYS2 MINGW64. Launched by build_windows.bat.
set -o pipefail
cd "$(dirname "$0")/.."
echo "==> [1/3] Installing toolchain (gcc, cmake, ninja, SDL2, git)"
pacman -Sy --needed --noconfirm mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-SDL2 git || { echo BUILD_FAILED_PACMAN; exit 1; }
echo "==> [2/3] Configuring"
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release || { echo BUILD_FAILED_CONFIGURE; exit 1; }
echo "==> [3/3] Compiling aria_recomp (this takes a while)"
cmake --build build --target aria_recomp || { echo BUILD_FAILED_COMPILE; exit 1; }
echo "==> Copying runtime DLLs next to aria_recomp.exe"
for f in build/aria_recomp.exe /mingw64/bin/SDL2.dll /mingw64/bin/SDL3.dll; do
  [ -f "$f" ] && cp -f "$f" build/ 2>/dev/null
  [ -f "$f" ] && ldd "$f" | grep -oiE '/mingw64/bin/[^ ]+\.dll' | while read -r d; do cp -f "$d" build/; echo "  $d"; done
done
echo BUILD_OK
