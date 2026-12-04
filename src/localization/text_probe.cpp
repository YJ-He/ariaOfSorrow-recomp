#include "localization/text_probe.hpp"
#include "runtime_arm.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace aria::loc {
namespace {

// cvaos: sUnk_08506B38 -- master string pointer table, 3 languages x 964
// entries + 3 language names. GetString(id) = sub_08041434.
constexpr uint32_t kStringTable     = 0x00506B38;
constexpr uint32_t kStringCount     = 0xB4F;
constexpr uint32_t kFnGetString     = 0x08041434;  // r0 = id
constexpr uint32_t kFnPrintString   = 0x08041338;  // r0 = string struct, r1 = start
constexpr uint32_t kFnPrintString2  = 0x08041318;
constexpr uint32_t kFnPutChar       = 0x08040C60;  // menu glyph engine (8px rows), r0 = byte
constexpr uint32_t kFnPutCharDlg    = 0x08040AB8;  // dialogue glyph engine (12px rows)
constexpr uint32_t kFnPutCharAtMenu = 0x08040E10;  // (x, y, ch) wrapper of C60
constexpr uint32_t kFnPutCharAtDlg  = 0x08040BDC;  // (x, y, ch) wrapper of AB8
constexpr uint32_t kFnBgWriteStr    = 0x0800125C;
constexpr uint32_t kFnBgWriteStr2   = 0x0800148C;
constexpr uint32_t kTextLo = 0x080E0000;
constexpr uint32_t kTextHi = 0x08120000;
constexpr size_t   kMaxLines = 200000;

// Save-path watch list (diagnosing "save point freezes"): every call is logged
// with its arguments, capped per function.
struct Watch { uint32_t pc; const char* name; };
constexpr Watch kWatch[] = {
    {0x080683BC, "EnemyDefeated_Drops"},
    {0x08001004, "SramInitialize"},
    {0x08012744, "SaveData_LoadSlotFromSram"},
    {0x08013620, "SaveData_SaveSlotToSram"},
    {0x08013700, "sub_08013700_save"},
    {0x080127F0, "sub_080127F0_save"},
    {0x08012A08, "sub_08012A08_save"},
    {0x080D81A4, "WriteSramFast"},
    {0x080D8230, "SetSramFastFunc"},
    {0x080D82C8, "WriteAndVerifySramFast"},
    {0x03002140, "verifySramFast_iwram"},
    {0x030021E0, "readSramFast_iwram"},
    {0x080D8164, "ReadSramFast_Core_rom"},
    {0x080D81E4, "VerifySramFast_Core_rom"},
};
std::unordered_map<uint32_t, uint32_t> g_watchCount;

bool g_enabled = false;
std::FILE* g_log = nullptr;
size_t g_lines = 0;
const std::vector<uint8_t>* g_rom = nullptr;
std::unordered_map<uint32_t, uint32_t> g_ptrToId;   // guest addr of entry -> id
std::unordered_set<uint64_t> g_seen;
std::map<uint64_t, uint64_t> g_putCharByLr;           // (engine pc, caller) -> count
std::map<uint32_t, uint64_t> g_getStringById;         // id -> count

void Line(const char* fmt, ...) {
    if (!g_log || g_lines >= kMaxLines) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_log);
    // No per-line flush: on Windows a synchronous write per glyph stalls the
    // emulation thread long enough to starve the audio callback (crackle).
    ++g_lines;
}

bool FirstTime(uint32_t a, uint32_t b, uint32_t tag) {
    uint64_t k = (static_cast<uint64_t>(tag) << 60) ^
                 (static_cast<uint64_t>(a) << 28) ^ b;
    return g_seen.insert(k).second;
}

// Escape a guest string (ROM or EWRAM) for the log, up to the '\n' terminator.
std::string Escape(const uint8_t* p, size_t avail) {
    std::string s;
    for (size_t i = 0; i < avail && i < 160; ++i) {
        uint8_t c = p[i];
        if (c == '\n') break;
        if (c >= 0x20 && c < 0x7F && c != '|') s.push_back(static_cast<char>(c));
        else { char b[8]; std::snprintf(b, sizeof b, "\\x%02X", c); s += b; }
    }
    return s;
}

const uint8_t* Guest(uint32_t addr, const uint8_t* ewram, size_t ewramSize,
                     size_t* avail) {
    if (addr >= 0x08000000 && g_rom && addr - 0x08000000 < g_rom->size()) {
        *avail = g_rom->size() - (addr - 0x08000000);
        return g_rom->data() + (addr - 0x08000000);
    }
    if (ewram && addr >= 0x02000000 && addr - 0x02000000 < ewramSize) {
        *avail = ewramSize - (addr - 0x02000000);
        return ewram + (addr - 0x02000000);
    }
    return nullptr;
}

int IdFor(uint32_t ptr) {
    auto it = g_ptrToId.find(ptr);
    if (it != g_ptrToId.end()) return static_cast<int>(it->second);
    it = g_ptrToId.find(ptr - 2);  // pointer to text body (after 01 00)
    if (it != g_ptrToId.end()) return static_cast<int>(it->second);
    return -1;
}

void DumpSummary() {
    if (!g_log) return;
    std::fprintf(g_log, "# --- summary ---\n");
    for (auto& [k, n] : g_putCharByLr)
        std::fprintf(g_log, "PUTCHAR_CALLER|engine=%08X|lr=%08X|count=%llu\n",
                     static_cast<uint32_t>(k >> 32), static_cast<uint32_t>(k),
                     static_cast<unsigned long long>(n));
    for (auto& [id, n] : g_getStringById)
        std::fprintf(g_log, "GETSTRING_ID|id=%u|count=%llu\n", id,
                     static_cast<unsigned long long>(n));
    std::fclose(g_log);
    g_log = nullptr;
}


// Locate a text-canvas pixel on screen through BG0's tilemap. Returns false
// when the canvas tile is not mapped by BG0.
bool CanvasToScreen(uint32_t canvasBase, uint32_t cx, uint32_t cy, int* sx, int* sy) {
    const uint16_t cnt = bus_read_u16(0x04000008);
    const uint32_t charBase = 0x06000000u + ((cnt >> 2) & 3u) * 0x4000u;
    const uint32_t mapBase  = 0x06000000u + ((cnt >> 8) & 0x1Fu) * 0x800u;
    if (canvasBase < charBase) return false;
    const uint32_t tile = (canvasBase - charBase) / 32u + (cy / 8u) * 32u + (cx / 8u);
    for (uint32_t i = 0; i < 1024; ++i) {
        if ((bus_read_u16(mapBase + i * 2) & 0x3FFu) == (tile & 0x3FFu)) {
            *sx = static_cast<int>((i % 32u) * 8u + (cx % 8u));
            *sy = static_cast<int>((i / 32u) * 8u + (cy % 8u));
            return true;
        }
    }
    return false;
}
}  // namespace

bool TextProbeEnabled() { return g_enabled; }

void TextProbeInit(const std::filesystem::path& exeDir,
                   const std::vector<uint8_t>* rom) {
    std::error_code ec;
    if (!std::filesystem::exists(exeDir / "text_probe.flag", ec)) return;
    g_log = std::fopen((exeDir / "text_capture.log").string().c_str(), "w");
    if (!g_log) return;
    g_rom = rom;
    if (rom && rom->size() >= kStringTable + kStringCount * 4) {
        for (uint32_t i = 0; i < kStringCount; ++i) {
            uint32_t p;
            std::memcpy(&p, rom->data() + kStringTable + i * 4, 4);
            g_ptrToId[p] = i;
        }
    }
    g_enabled = true;
    Line("# AriaRecomp text probe v1. fields: kind|frame|...");
    std::atexit(DumpSummary);
}

void TextProbeOnEntry(uint32_t pc, const uint32_t* R, uint64_t frame,
                      const uint8_t* ewram, size_t ewramSize) {
    if (!g_enabled) return;
    const uint32_t lr = R[14];

    for (const auto& w : kWatch) {
        if (w.pc != pc) continue;
        uint32_t n = ++g_watchCount[pc];
        if (n <= 300)
            Line("WATCH|f=%llu|%s|n=%u|r0=%08X|r1=%08X|r2=%08X|r3=%08X|lr=%08X",
                 static_cast<unsigned long long>(frame), w.name, n,
                 R[0], R[1], R[2], R[3], lr);
        break;
    }

    if (pc == kFnGetString) {
        ++g_getStringById[R[0]];
        if (FirstTime(R[0], lr, 1))
            Line("GETSTRING|f=%llu|id=%u|lr=%08X",
                 static_cast<unsigned long long>(frame), R[0], lr);
        return;
    }
    if ((pc == kFnPutChar || pc == kFnPutCharDlg) && ewram && ewramSize > 0x115C8) {
        // Glyph engine state at draw time (gEwramData == EWRAM base).
        auto u16 = [&](uint32_t o) { uint16_t v; std::memcpy(&v, ewram + o, 2); return v; };
        uint32_t base; std::memcpy(&base, ewram + 0x11598, 4);
        static uint32_t s_glyphLines = 0;
        int sx = -1, sy = -1;
        if (s_glyphLines < 6000 && (R[0] & 0xE0)) {
            ++s_glyphLines;
            if (pc == kFnPutCharDlg) CanvasToScreen(base, u16(0x115A6), u16(0x115A8), &sx, &sy);
            else CanvasToScreen(base, u16(0x115B8), u16(0x115BA), &sx, &sy);
            if (pc == kFnPutCharDlg)
                Line("GLYPH|f=%llu|eng=DLG|ch=%02X|x=%u|y=%u|win=%u,%u-%u,%u|base=%08X|lr=%08X|disp=%04X|bg=%04X,%04X,%04X,%04X|scr=%d,%d|ofs=%04X,%04X",
                     static_cast<unsigned long long>(frame), R[0] & 0xFF, u16(0x115A6), u16(0x115A8),
                     u16(0x115AA), u16(0x115AC), u16(0x115AE), u16(0x115B0), base, lr,
                     bus_read_u16(0x04000000), bus_read_u16(0x04000008), bus_read_u16(0x0400000A),
                     bus_read_u16(0x0400000C), bus_read_u16(0x0400000E),
                     sx, sy,
                     bus_read_u16(0x04000010), bus_read_u16(0x04000012));
            else
                Line("GLYPH|f=%llu|eng=MENU|ch=%02X|x=%u|y=%u|win=%u,%u-%u,%u|base=%08X|lr=%08X|disp=%04X|bg=%04X,%04X,%04X,%04X|scr=%d,%d|ofs=%04X,%04X",
                     static_cast<unsigned long long>(frame), R[0] & 0xFF, u16(0x115B8), u16(0x115BA),
                     u16(0x115BC), u16(0x115BE), u16(0x115C0), u16(0x115C2), base, lr,
                     bus_read_u16(0x04000000), bus_read_u16(0x04000008), bus_read_u16(0x0400000A),
                     bus_read_u16(0x0400000C), bus_read_u16(0x0400000E),
                     sx, sy,
                     bus_read_u16(0x04000010), bus_read_u16(0x04000012));
        }
    }
    if (pc == kFnPutChar || pc == kFnPutCharDlg ||
        pc == kFnPutCharAtMenu || pc == kFnPutCharAtDlg) {
        uint64_t key = (static_cast<uint64_t>(pc) << 32) | lr;
        if (++g_putCharByLr[key] == 1)
            Line("PUTCHAR_NEWCALLER|f=%llu|engine=%08X|lr=%08X|r0=%08X|r1=%08X|r2=%08X",
                 static_cast<unsigned long long>(frame), pc, lr, R[0], R[1], R[2]);
        return;
    }
    if (pc == kFnBgWriteStr || pc == kFnBgWriteStr2) {
        size_t avail = 0;
        const uint8_t* s = Guest(R[3], ewram, ewramSize, &avail);
        if (s && FirstTime(R[3], (R[0] << 16) | (R[1] & 0xFFFF), 2))
            Line("BGWRITE|f=%llu|pc=%08X|tile=%u|row=%u|info=%u|ptr=%08X|id=%d|lr=%08X|%s",
                 static_cast<unsigned long long>(frame), pc, R[0] & 0xFFFF,
                 R[1] & 0xFFFF, R[2] & 0xFF, R[3], IdFor(R[3]), lr,
                 Escape(s, avail).c_str());
        return;
    }
    // Generic sweep: any function receiving a pointer into the text bank.
    for (int r = 0; r < 13; ++r) {
        uint32_t v = R[r];
        if (v < kTextLo || v >= kTextHi) continue;
        // r4..r12 are callee-saved: only report them when they point into the
        // string bank proper (keeps font/metric tables out of the log).
        if (r >= 4 && (v < 0x080EA72C || v >= 0x08116660)) continue;
        if (!FirstTime(pc, v, 3)) continue;
        size_t avail = 0;
        const uint8_t* s = Guest(v, ewram, ewramSize, &avail);
        Line("TEXTPTR|f=%llu|pc=%08X|r%d=%08X|id=%d|lr=%08X|%s",
             static_cast<unsigned long long>(frame), pc, r, v, IdFor(v), lr,
             s ? Escape(s, avail).c_str() : "");
    }
}

}  // namespace aria::loc
