#pragma once
// Chinese text overlay.
//
// The game draws all of its text through two glyph engines that render into a
// BG0 text canvas in VRAM:
//   sub_08040AB8  12px rows (dialogue, descriptions), state at EWRAM+0x115A0
//   sub_08040C60   8px rows (menus, names),           state at EWRAM+0x115B2
// Every string comes out of GetString(id) (sub_08041434) or is printed whole by
// sub_08041318 / sub_08041338.
//
// At each glyph-engine entry the overlay attributes the glyph to the string it
// belongs to (stream matching against recently fetched strings). If that string
// (or dialogue page) has a translation, the glyph is replaced by a space so the
// game keeps its layout and timing but draws nothing, and the position of the
// text on the canvas is recorded. Every frame the canvas position is resolved
// to the screen through the BG tilemaps, and the overlay draws the Chinese text
// there with its own font atlas (Noto Sans SC subset).
//
// Thread model: OnFunctionEntry / OnFrame run on the emulation thread,
// Render on the presentation thread (ImGui overlay callback).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

struct ImDrawList;
struct ImFont;

namespace aria::loc {

// Loads <exeDir>/translation/zh_CN.tsv. Overlay stays inactive if missing.
void L10nInit(const std::filesystem::path& exeDir, const std::vector<uint8_t>* rom);
bool L10nActive();
// Language switch (settings): false = English, the overlay stays out of the
// way (no blanking, no drawing, English area banners).
void L10nSetEnabled(bool enabled);
bool L10nEnabled();

// Adds the code points of a UTF-8 string to the font atlas, for text drawn
// outside the game (the settings overlay). Call before the first frame.
void L10nAddFontText(const char* utf8);
// The 12px pixel face, for ImGui UI drawn with this atlas (the settings
// overlay). Builds the atlas on first use; nullptr when there is no
// translation table or the pixel faces are missing. Presentation thread only.
ImFont* L10nUiFont();

// Function-entry hook (may rewrite g_cpu.R[0] of a glyph-engine call).
void L10nOnFunctionEntry(uint32_t entryPc);

// Frame boundary: resolve text runs to screen positions and publish them.
void L10nOnFrame(const uint8_t* ewram, size_t ewramSize, uint32_t extraLeft);

// Draw the published text. (originX, originY) is the top-left of GBA pixel
// (0,0) on screen, `scale` the size of one GBA pixel.
void L10nRender(ImDrawList* drawList, float originX, float originY, float scale);

}  // namespace aria::loc
