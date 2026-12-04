#!/usr/bin/env bash
# One-click Windows build via MSYS2 MINGW64. Launched by build_windows.bat.
set -o pipefail
cd "$(dirname "$0")/.."
echo "==> [1/3] Installing toolchain (gcc, cmake, ninja, SDL2, git)"
pacman -Sy --needed --noconfirm mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-SDL2 mingw-w64-x86_64-python mingw-w64-x86_64-python-pillow git unzip || { echo BUILD_FAILED_PACMAN; exit 1; }
echo "==> Fetching Noto Sans SC for the Chinese overlay (once)"
mkdir -p assets/fonts
if [ ! -s assets/fonts/NotoSansSC-Regular.otf ]; then
  curl -sSL -o assets/fonts/NotoSansSC-Regular.otf "https://github.com/notofonts/noto-cjk/raw/main/Sans/SubsetOTF/SC/NotoSansSC-Regular.otf" || echo "  (font download failed; overlay text will be off)"
  curl -sSL -o assets/fonts/OFL.txt "https://github.com/notofonts/noto-cjk/raw/main/Sans/LICENSE" || true
fi
FP=2026.11.10
for px in 12 10 8; do
  if [ ! -s assets/fonts/FusionPixel$px-zh_hans.ttf ]; then
    echo "==> Fetching Fusion Pixel ${px}px (pixel font for the Chinese overlay)"
    tmp=$(mktemp -d)
    curl -sSL -o "$tmp/f.zip" "https://github.com/TakWolf/fusion-pixel-font/releases/download/$FP/fusion-pixel-font-${px}px-proportional-ttf-v$FP.zip" &&
      unzip -o -q "$tmp/f.zip" -d "$tmp" &&
      cp -f "$tmp/fusion-pixel-${px}px-proportional-zh_hans.ttf" "assets/fonts/FusionPixel$px-zh_hans.ttf" &&
      cp -f "$tmp/OFL.txt" assets/fonts/FusionPixel-OFL.txt || echo "  (pixel font download failed; falling back to Noto)"
    rm -rf "$tmp"
  fi
done
echo "==> Applying local gbarecomp fixes"
python scripts/patch_gbarecomp.py . || { echo BUILD_FAILED_PATCH; exit 1; }
echo "==> [2/3] Configuring"
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release || { echo BUILD_FAILED_CONFIGURE; exit 1; }
echo "==> [3/3] Compiling aria_recomp (this takes a while)"
cmake --build build --target aria_recomp || { echo BUILD_FAILED_COMPILE; exit 1; }
echo "==> Chinese area-name banners (drawn into your ROM's banner art)"
ROM=$(sed -n 's/^romPath *= *//p' build/aria_config.ini 2>/dev/null | tr -d '\r' | head -1)
[ -n "$ROM" ] && ROM=$(cygpath -u "$ROM" 2>/dev/null || echo "$ROM")
TABLE=assets/translation/zh_CN.tsv; [ -s "$TABLE" ] || TABLE=localization/zh_CN.tsv
mkdir -p build/translation
if [ -n "$ROM" ] && [ -s "$ROM" ] && [ -s assets/fonts/FusionPixel12-zh_hans.ttf ]; then
  python scripts/make_banners.py "$ROM" "$TABLE" assets/fonts/FusionPixel12-zh_hans.ttf build/translation/area_banners_zh.bin ||
    echo "  (banner generation failed; area names stay English)"
else
  echo "  (skipped: set romPath in build/aria_config.ini, or run the game once to pick the ROM, then rebuild)"
fi
echo "==> Copying runtime DLLs next to aria_recomp.exe"
for f in build/aria_recomp.exe /mingw64/bin/SDL2.dll /mingw64/bin/SDL3.dll; do
  [ -f "$f" ] && cp -f "$f" build/ 2>/dev/null
  [ -f "$f" ] && ldd "$f" | grep -oiE '/mingw64/bin/[^ ]+\.dll' | while read -r d; do cp -f "$d" build/; echo "  $d"; done
done
echo BUILD_OK
