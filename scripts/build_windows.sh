#!/usr/bin/env bash
# One-click Windows build via MSYS2 MINGW64. Launched by build_windows.bat.
set -o pipefail
cd "$(dirname "$0")/.."
# Usage: build_windows.bat ["path\to\Castlevania - Aria of Sorrow (USA).gba"]
# (or drag the ROM onto build_windows.bat). The ROM is needed once, to
# generate recomp_out/ and the Chinese area banners; later builds reuse
# romPath from build/aria_config.ini.
US_SHA1=abd71fe01ebb201bcc133074db1dd8c5253776c7
ROM_ARG="$1"
echo "==> [1/4] Installing toolchain (gcc, cmake, ninja, SDL2, python, git)"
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
echo "==> Submodules"
if [ ! -f third_party/gbarecomp/CMakeLists.txt ] || [ ! -f third_party/recomp-ui/recomp_ui.cmake ] || [ ! -d third_party/cvaos/src ]; then
  git submodule update --init --recursive || { echo BUILD_FAILED_SUBMODULES; exit 1; }
fi

echo "==> Locating your ROM (USA, SHA-1 ${US_SHA1:0:8}...)"
ROM=""
for cand in "$ROM_ARG" \
            "$(sed -n 's/^romPath *= *//p' build/aria_config.ini 2>/dev/null | tr -d '\r' | head -1)" \
            *.gba ../*.gba; do
  [ -n "$cand" ] || continue
  c=$(cygpath -u "$cand" 2>/dev/null || echo "$cand")
  if [ -s "$c" ] && [ "$(sha1sum "$c" | cut -d' ' -f1)" = "$US_SHA1" ]; then ROM=$(realpath "$c"); break; fi
done
if [ -n "$ROM" ]; then
  echo "  $ROM"
  mkdir -p build
  WINROM=$(cygpath -w "$ROM")
  if [ ! -f build/aria_config.ini ]; then
    printf '[Paths]\r\nromPath = %s\r\n' "$WINROM" > build/aria_config.ini
  elif ! grep -qE '^romPath *= *[^[:space:]]' build/aria_config.ini; then
    sed -i "s|^romPath *=.*|romPath = ${WINROM//\\/\\\\}|" build/aria_config.ini
  fi
else
  echo "  (not found: drag the US ROM onto build_windows.bat, or put it next to this repo)"
fi

echo "==> Applying local gbarecomp fixes"
python scripts/patch_gbarecomp.py . || { echo BUILD_FAILED_PATCH; exit 1; }
echo "==> [2/4] Configuring"
cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release || { echo BUILD_FAILED_CONFIGURE; exit 1; }
echo "==> [3/4] Recompiling the ROM into recomp_out/ (when missing or game.toml changed)"
# recomp_out/.game_toml.sha1 records the game.toml it was generated from.
TOML_SHA=$(tr -d '\r' < game.toml | sha1sum | cut -d' ' -f1)
if [ -f recomp_out/dispatch_table.cpp ] && [ ! -f recomp_out/.game_toml.sha1 ]; then
  echo "$TOML_SHA" > recomp_out/.game_toml.sha1   # existing output: adopt as current
fi
if [ ! -f recomp_out/dispatch_table.cpp ] || [ "$(cat recomp_out/.game_toml.sha1 2>/dev/null)" != "$TOML_SHA" ]; then
  if [ -z "$ROM" ]; then echo "BUILD_FAILED_NO_ROM (recomp_out/ must be generated from your ROM)"; exit 1; fi
  cmake --build build --target gba_recompile || { echo BUILD_FAILED_RECOMPILER; exit 1; }
  rm -rf recomp_out.new
  ./build/third_party/gbarecomp/gba_recompile.exe --rom "$ROM" --config game.toml --entry 0x080000C0 \
      --codegen-shards 16 --out recomp_out.new || { echo BUILD_FAILED_RECOMPILE; exit 1; }
  rm -rf recomp_out && mv recomp_out.new recomp_out
  echo "$TOML_SHA" > recomp_out/.game_toml.sha1
  cmake -B build -S . -G Ninja -DCMAKE_BUILD_TYPE=Release || { echo BUILD_FAILED_CONFIGURE; exit 1; }
else
  echo "  up to date"
fi
echo "==> [4/4] Compiling aria_recomp (the first build takes a while)"
cmake --build build --target aria_recomp || { echo BUILD_FAILED_COMPILE; exit 1; }
echo "==> Chinese area-name banners (drawn into your ROM's banner art)"
TABLE=assets/translation/zh_CN.tsv; [ -s "$TABLE" ] || TABLE=localization/zh_CN.tsv
mkdir -p build/translation
if [ -n "$ROM" ] && [ -s "$ROM" ] && [ -s assets/fonts/FusionPixel12-zh_hans.ttf ]; then
  python scripts/make_banners.py "$ROM" "$TABLE" assets/fonts/FusionPixel12-zh_hans.ttf build/translation/area_banners_zh.bin ||
    echo "  (banner generation failed; area names stay English)"
else
  echo "  (skipped: no ROM found; area names stay English)"
fi
echo "==> Copying runtime DLLs next to aria_recomp.exe"
for f in build/aria_recomp.exe /mingw64/bin/SDL2.dll /mingw64/bin/SDL3.dll; do
  [ -f "$f" ] && cp -f "$f" build/ 2>/dev/null
  [ -f "$f" ] && ldd "$f" | grep -oiE '/mingw64/bin/[^ ]+\.dll' | while read -r d; do cp -f "$d" build/; echo "  $d"; done
done
echo BUILD_OK
