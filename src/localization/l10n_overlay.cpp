#include "localization/l10n_overlay.hpp"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "runtime_arm.h"

#if defined(GBARECOMP_RUNTIME_UI)
#include <SDL.h>
#include "imgui.h"
#endif

namespace aria::loc {
namespace {

// ---- guest layout (cvaos) -------------------------------------------------
constexpr uint32_t kStringTable   = 0x00506B38;  // sUnk_08506B38, ROM offset
constexpr uint32_t kEnCount       = 964;          // English block of the table
constexpr uint32_t kTableCount    = 0xB4F;
constexpr uint32_t kFnGetString   = 0x08041434;
constexpr uint32_t kNarrationLr    = 0x080093EFu;  // sub_080093E0: opening narration, one line per call
constexpr uint32_t kFnAreaBanner   = 0x0800FE98;   // (unk60*, area): decompresses the area-name picture to VRAM 0x06006000
constexpr uint32_t kFnBannerMap    = 0x08046DD4;   // map write it calls right after the picture is in VRAM
constexpr uint32_t kFnPrintDlg    = 0x08041318;   // (str, start) -> AB8 loop
constexpr uint32_t kFnPrintMenu   = 0x08041338;   // (str, start) -> C60 loop
constexpr uint32_t kFnGlyphDlg    = 0x08040AB8;   // 12px engine
constexpr uint32_t kFnGlyphMenu   = 0x08040C60;   // 8px engine
constexpr uint32_t kFnClearDlg    = 0x08040FE0;   // clears the AB8 window
constexpr uint32_t kFnClearMenu   = 0x08041204;   // clears the C60 window
constexpr uint32_t kStartDialogueLr = 0x08067995; // GetString call in sub_08067934
constexpr uint32_t kLanguage      = 0x004D0;      // gEwramData+0x4D0 (0/1 = English)

enum Engine : uint8_t { kDlg = 0, kMenu = 1 };

// One translatable unit: a whole string, or one dialogue page.
struct Unit {
    uint16_t id = 0;
    uint16_t page = 0;        // 0 for non-dialogue
    uint32_t start = 0;       // byte range in the string body (after the 2-byte header)
    uint32_t end = 0;
    uint32_t printable = 0;   // glyphs the game draws for this unit
    std::string zh;           // translation (UTF-8), empty = untranslated
    uint32_t zhChars = 0;
    uint16_t enLines = 1;     // English lines (0x06 separated) in this unit
};

struct StringInfo {
    uint32_t bodyAddr = 0;    // guest address of the body
    std::vector<uint8_t> raw; // body bytes up to (excluding) 0x0A
    std::vector<int> units;   // indices into g_units, ordered by start
};

struct Run {
    uint32_t uid = 0;     // stable id (indices shift when runs are erased)
    int unit = -1;
    Engine engine = kDlg;
    uint32_t canvasBase = 0;
    uint16_t cx = 0, cy = 0;          // canvas px of the first glyph
    uint16_t lastCx = 0;              // canvas x of the latest glyph (same line)
    uint16_t winLeft = 0, winRight = 0, winTop = 0, winBottom = 0;  // window at creation, canvas px
    uint16_t clipRight = 0;           // right edge used for wrapping
    uint8_t ink = 1;                  // palette index the game draws glyphs with (+0x115C4)
    bool resumed = false;             // line-by-line text (opening narration)
    uint16_t rows = 1;                // English rows drawn so far
    uint16_t lastRowY = 0;
    uint32_t drawn = 0;
    uint64_t lastFrame = 0;
    uint64_t fingerprint = 0;         // VRAM of the run's first line once drawn
    bool hasFingerprint = false;
};

struct Active {
    int id = -1;
    uint32_t pos = 0;     // next byte to consume
    uint32_t runUid = 0;  // run of the unit currently being drawn (0 = none)
};

struct DrawItem {
    float x, y;           // GBA screen px of the first glyph (incl. widescreen margin)
    float wrap;           // px available to the right of x
    float lineH;          // engine row height in px
    float fontPx;         // glyph size in px
    float centerSpan;     // >0: center the text in this many px (English span)
    std::string text;     // already truncated to the revealed part (unless lineReveal)
    float lineFrac = -1;  // >=0: text is complete; draw this fraction of its wrapped lines (whole lines)
    uint32_t color = 0xFFF8F8F8u;  // ImGui ABGR, from the game's palette
    bool shadow = true;            // drop shadow (light text only)
};

bool g_active = false;
std::filesystem::path g_exeDir;
std::vector<Unit> g_units;
std::vector<StringInfo> g_strings;                       // by id (< kEnCount)
std::unordered_map<uint32_t, int> g_bodyToId;           // body guest addr -> id
std::deque<Active> g_recent;                             // most recent at front
Active g_dialogue;                                       // string started by sub_08067934
std::vector<Run> g_runs;
uint32_t g_nextRunUid = 1;
uint64_t g_frame = 0;
const uint8_t* g_ewram = nullptr;
size_t g_ewramSize = 0;

std::mutex g_pubMutex;
std::vector<DrawItem> g_published;
std::unordered_set<uint32_t> g_fontChars;               // code points needed by the atlas

// ---- helpers ----------------------------------------------------------------
bool IsTwoByte(uint8_t c) { return c == 0x02 || c == 0x03 || c == 0x07; }

uint32_t Utf8Count(const std::string& s) {
    uint32_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}

std::string Utf8Prefix(const std::string& s, uint32_t chars) {
    uint32_t n = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) != 0x80) {
            if (n == chars) return s.substr(0, i);
            ++n;
        }
    }
    return s;
}

void CollectCodepoints(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp; int len;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; len = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; len = 3; }
        else { cp = c & 0x07; len = 4; }
        for (int k = 1; k < len && i + k < s.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        g_fontChars.insert(cp);
        i += len;
    }
}

// Translation tokens -> display text. Button glyph bytes as the game uses them
// (tutorial strings): 0B=B 0C=A 0D=L 0E=R 0F=Up 10=Down.
std::string RenderTokens(const std::string& zh) {
    std::string out;
    for (size_t i = 0; i < zh.size();) {
        if (zh[i] == '{') {
            size_t j = zh.find('}', i);
            if (j == std::string::npos) { out += zh.substr(i); break; }
            std::string tok = zh.substr(i + 1, j - i - 1);
            if (tok.rfind("btn:", 0) == 0) {
                // 0B-0E: the player's mapped buttons (resolved per frame to
                // U+E100-E103 A/B/L/R); 0F-12: fixed glyph icons U+E104-E107.
                // Both are drawn with the game's own icon glyphs.
                static const std::unordered_map<std::string, std::string> kBtn = {
                    {"0B", "\xEE\x80\x80"}, {"0C", "\xEE\x80\x81"}, {"0D", "\xEE\x80\x82"}, {"0E", "\xEE\x80\x83"},
                    {"0F", "\xEE\x84\x84"}, {"10", "\xEE\x84\x85"},
                    {"11", "\xEE\x84\x86"}, {"12", "\xEE\x84\x87"}};
                auto it = kBtn.find(tok.substr(4));
                out += it != kBtn.end() ? it->second : tok.substr(4);
            }
            // {sub}, {02:01} ... : drawn by the game / no visible text
            i = j + 1;
            continue;
        }
        out += zh[i++];
    }
    return out;
}

// Same page split as scripts/extract_text.py (split_pages / tokenize).
void BuildUnits(int id, StringInfo& si, bool dialogue,
                const std::unordered_map<std::string, std::string>& zhByKey) {
    char key[24];
    auto printableIn = [&](uint32_t a, uint32_t b) {
        uint32_t n = 0;
        for (uint32_t k = a; k < b; ++k) {
            uint8_t c = si.raw[k];
            if (IsTwoByte(c)) { ++k; continue; }
            if (c >= 0x20) ++n;
        }
        return n;
    };
    auto addUnit = [&](uint16_t page, uint32_t a, uint32_t b, const char* k) {
        Unit u;
        u.id = static_cast<uint16_t>(id); u.page = page; u.start = a; u.end = b;
        u.printable = printableIn(a, b);
        {
            uint32_t nl = 0, lastGlyph = a;
            for (uint32_t k = a; k < b; ++k) {
                const uint8_t c = si.raw[k];
                if (IsTwoByte(c)) { ++k; continue; }
                if (c >= 0x20) lastGlyph = k;
            }
            for (uint32_t k = a; k < lastGlyph; ++k) {
                const uint8_t c = si.raw[k];
                if (IsTwoByte(c)) { ++k; continue; }
                if (c == 0x06) ++nl;
            }
            u.enLines = static_cast<uint16_t>(nl + 1);
        }
        auto it = zhByKey.find(k);
        // A "translation" that only restates the English (e.g. "???", or
        // "SOUL　　%" whose gap the game fills with digits) is left to the game:
        // overlaying it would only misplace text the game positions itself.
        auto squeeze = [](const std::string& t) {
            std::string o;
            for (size_t i = 0; i < t.size(); ++i) {
                if (t[i] == ' ') continue;
                if (t.compare(i, 3, "\xE3\x80\x80") == 0) { i += 2; continue; }  // U+3000
                o += t[i];
            }
            return o;
        };
        std::string en;
        for (uint32_t k = a; k < b; ++k) {
            const uint8_t c = si.raw[k];
            if (IsTwoByte(c)) { ++k; continue; }
            if (c >= 0x20 && c < 0x7F) en += static_cast<char>(c);
        }
        if (it != zhByKey.end() && squeeze(it->second) == squeeze(en)) it = zhByKey.end();
        if (it != zhByKey.end()) {
            u.zh = RenderTokens(it->second);
            u.zhChars = Utf8Count(u.zh);
            CollectCodepoints(u.zh);
        }
        si.units.push_back(static_cast<int>(g_units.size()));
        g_units.push_back(std::move(u));
    };
    const uint32_t n = static_cast<uint32_t>(si.raw.size());
    if (!dialogue) {
        std::snprintf(key, sizeof key, "S%04d", id);
        addUnit(0, 0, n, key);
        return;
    }
    uint32_t chunkStart = 0;
    uint16_t page = 0;
    auto flush = [&](uint32_t a, uint32_t b) {
        if (printableIn(a, b) == 0) return;
        ++page;
        std::snprintf(key, sizeof key, "S%04d.p%02d", id, page);
        addUnit(page, a, b, key);
    };
    for (uint32_t k = 0; k < n; ++k) {
        uint8_t c = si.raw[k];
        if (IsTwoByte(c)) { ++k; continue; }
        if (c == 0x05) { flush(chunkStart, k); chunkStart = k + 1; }
    }
    flush(chunkStart, n);
}

std::vector<std::string> SplitTab(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : line) {
        if (c == '\t') { out.push_back(cur); cur.clear(); }
        else if (c != '\r' && c != '\n') cur += c;
    }
    out.push_back(cur);
    return out;
}

// ---- canvas -> screen -------------------------------------------------------
struct BgMapCache {
    uint64_t frame = ~0ull;
    uint16_t cnt = 0;
    std::vector<uint16_t> rev;   // tile index -> map cell (row*mapW+col), 0xFFFF none
    std::vector<uint8_t> pal;    // tile index -> palette bank of that cell
    uint32_t mapW = 32, mapH = 32;
};
BgMapCache g_bgCache[4];

const BgMapCache& BgCache(int bg) {
    BgMapCache& c = g_bgCache[bg];
    uint16_t cnt = bus_read_u16(0x04000008u + 2u * bg);
    if (c.frame == g_frame && c.cnt == cnt) return c;
    c.frame = g_frame; c.cnt = cnt;
    const uint32_t size = (cnt >> 14) & 3u;
    c.mapW = (size & 1u) ? 64u : 32u;
    c.mapH = (size & 2u) ? 64u : 32u;
    const uint32_t mapBase = 0x06000000u + ((cnt >> 8) & 0x1Fu) * 0x800u;
    c.rev.assign(1024, 0xFFFF);
    c.pal.assign(1024, 0);
    for (uint32_t row = 0; row < c.mapH; ++row) {
        for (uint32_t col = 0; col < c.mapW; ++col) {
            const uint32_t sb = (col / 32u) + (row / 32u) * (c.mapW / 32u);
            const uint32_t addr = mapBase + sb * 0x800u + ((row % 32u) * 32u + (col % 32u)) * 2u;
            const uint16_t e = bus_read_u16(addr);
            const uint16_t t = e & 0x3FFu;
            if (c.rev[t] == 0xFFFF) {
                c.rev[t] = static_cast<uint16_t>(row * c.mapW + col);
                c.pal[t] = static_cast<uint8_t>(e >> 12);
            }
        }
    }
    return c;
}

// Screen px (GBA 240x160 frame) of canvas px (cx, cy). requireEnabled limits
// the search to BG layers shown by DISPCNT.
bool CanvasToScreen(uint32_t canvasBase, uint32_t cx, uint32_t cy,
                    bool requireEnabled, int* sx, int* sy, int* palBank = nullptr) {
    const uint16_t disp = bus_read_u16(0x04000000);
    if ((disp & 7u) > 2u) return false;  // bitmap modes: no text BG
    // Text canvases are mostly shown on BG0, but long canvases (e.g. the soul
    // list on 0x06008000 while BG0 uses char block 1) continue on BG1, which
    // can address tiles BG0 cannot. Scenery that reuses canvas tile indices
    // after a menu closes is caught by the per-run VRAM fingerprint.
    for (int bg = 0; bg < 4; ++bg) {
        if (requireEnabled && !(disp & (0x100u << bg))) continue;
        const uint16_t cnt = bus_read_u16(0x04000008u + 2u * bg);
        const uint32_t charBase = 0x06000000u + ((cnt >> 2) & 3u) * 0x4000u;
        if (canvasBase < charBase || (cnt & 0x80u)) continue;  // 8bpp: not a text canvas
        const uint32_t tile = (canvasBase - charBase) / 32u + (cy / 8u) * 32u + (cx / 8u);
        if (tile >= 1024u) continue;
        const BgMapCache& c = BgCache(bg);
        const uint16_t cell = c.rev[tile];
        if (cell == 0xFFFF) continue;
        const int hofs = bus_read_u16(0x04000010u + 4u * bg) & 0x1FF;
        const int vofs = bus_read_u16(0x04000012u + 4u * bg) & 0x1FF;
        const int pw = static_cast<int>(c.mapW * 8), ph = static_cast<int>(c.mapH * 8);
        int x = static_cast<int>((cell % c.mapW) * 8u + (cx % 8u)) - hofs;
        int y = static_cast<int>((cell / c.mapW) * 8u + (cy % 8u)) - vofs;
        x = ((x % pw) + pw) % pw; y = ((y % ph) + ph) % ph;
        if (x >= 240) x -= pw;
        if (y >= 160) y -= ph;
        *sx = x; *sy = y;
        if (palBank) *palBank = c.pal[tile];
        return true;
    }
    return false;
}

// FNV-1a over the canvas tiles covered by the first line of a run. Blanked
// glyphs leave these tiles unchanged until the game puts something else there
// (other text, a cleared window, scenery after the menu closes).
uint64_t RunFingerprint(const Run& r) {
    const uint32_t lineH = r.engine == 0 ? 12u : 8u;
    const uint32_t tx0 = r.cx / 8u, tx1 = (std::max<uint32_t>(r.lastCx, r.cx) + 6u) / 8u;
    const uint32_t ty0 = r.cy / 8u, ty1 = (r.cy + lineH - 1u) / 8u;
    uint64_t h = 1469598103934665603ull;
    for (uint32_t ty = ty0; ty <= ty1 && ty < 32u; ++ty) {
        for (uint32_t tx = tx0; tx <= tx1 && tx < 32u; ++tx) {
            const uint32_t addr = r.canvasBase + (ty * 32u + tx) * 32u;
            for (uint32_t w = 0; w < 8; ++w) {
                h ^= bus_read_u32(addr + w * 4u);
                h *= 1099511628211ull;
            }
        }
    }
    return h;
}

uint16_t Ew16(uint32_t off) {
    uint16_t v = 0;
    if (g_ewram && off + 2 <= g_ewramSize) std::memcpy(&v, g_ewram + off, 2);
    return v;
}
uint32_t Ew32(uint32_t off) {
    uint32_t v = 0;
    if (g_ewram && off + 4 <= g_ewramSize) std::memcpy(&v, g_ewram + off, 4);
    return v;
}

// ---- attribution --------------------------------------------------------------
int UnitAt(const StringInfo& si, uint32_t pos) {
    for (int u : si.units)
        if (pos >= g_units[u].start && pos < g_units[u].end) return u;
    return -1;
}

// Position of the next glyph byte at or after pos (skipping control codes).
int g_narrationId = -1;
std::atomic<bool> g_resetPending{false};
std::vector<uint8_t> g_banners;   // 13 x 0x800: Chinese area-name pictures (translation/area_banners_zh.bin)
int g_bannerPending = -1;

uint32_t NextGlyph(const StringInfo& si, uint32_t pos) {
    const uint32_t n = static_cast<uint32_t>(si.raw.size());
    while (pos < n) {
        uint8_t c = si.raw[pos];
        if (IsTwoByte(c)) { pos += 2; continue; }
        if (c >= 0x20) return pos;
        ++pos;
    }
    return n;
}

void PushActive(int id, uint32_t pos) {
    Active a; a.id = id; a.pos = pos;
    g_recent.push_front(a);
    if (g_recent.size() > 24) g_recent.pop_back();
}

bool TraceLife() { static const bool t = [] { const char* e = std::getenv("ARIA_L10N_DEBUG"); return e && e[0] == '4'; }(); return t; }

void RemoveRuns(uint32_t base, Engine eng, uint16_t left, uint16_t right, uint16_t top, uint16_t bottom) {
    if (TraceLife()) std::printf("[l10n-life] f=%llu CLEAR eng=%d base=%08X x %u-%u rows %u-%u\n", (unsigned long long)g_frame, eng, base, left, right, top, bottom);
    g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [&](const Run& r) {
        // Match on the window the run was drawn in: some lists position text
        // with their own row pitch, so glyph y does not fall inside the
        // window's row range.
        return r.canvasBase == base && r.engine == eng &&
               r.winLeft < right && left < r.winRight && r.winTop < bottom && top < r.winBottom;
    }), g_runs.end());
}

Run* FindRun(uint32_t uid) {
    if (!uid) return nullptr;
    for (Run& r : g_runs) if (r.uid == uid) return &r;
    return nullptr;
}

uint32_t StartRun(int unit, Engine eng, uint32_t base, uint16_t cx, uint16_t cy) {
    Run r;
    r.uid = g_nextRunUid++;
    r.unit = unit; r.engine = eng; r.canvasBase = base; r.cx = cx; r.cy = cy;
    r.ink = static_cast<uint8_t>(Ew16(0x115C4) & 0xFu);
    r.resumed = g_units[unit].id == g_narrationId;
    if (eng == kDlg) {
        r.winLeft = static_cast<uint16_t>(Ew16(0x115AA) * 6);
        r.winRight = static_cast<uint16_t>((Ew16(0x115AE) + 2) * 6);
        r.winTop = static_cast<uint16_t>(Ew16(0x115AC) * 12);
        r.winBottom = static_cast<uint16_t>((Ew16(0x115B0) + 1) * 12);
    } else {
        r.winLeft = static_cast<uint16_t>(Ew16(0x115BC) * 6);
        r.winRight = static_cast<uint16_t>((Ew16(0x115C0) + 2) * 6);
        r.winTop = static_cast<uint16_t>(Ew16(0x115BE) * 8);
        r.winBottom = static_cast<uint16_t>((Ew16(0x115C2) + 1) * 8);
    }
    r.clipRight = r.winRight <= cx ? static_cast<uint16_t>(cx + 120) : r.winRight;
    r.lastFrame = g_frame;
    // A new text that starts inside an existing text's drawn span on the same
    // line replaces it (re-print in place). Texts further right on the line
    // (e.g. "Yes   No") are separate; one growing into the next is handled per
    // glyph in OnGlyph.
    const uint16_t lineH = eng == kDlg ? 12 : 8;
    g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [&](const Run& o) {
        const uint16_t oEnd = static_cast<uint16_t>(std::max(o.lastCx, o.cx) + 6);
        bool kill = o.canvasBase == base && o.cy + lineH > cy && cy + lineH > o.cy &&
               cx + 6 > o.cx && cx < oEnd;
        if (kill && TraceLife()) std::printf("[l10n-life] f=%llu REPLACE id=%u c=(%u,%u) by id=%u c=(%u,%u) winR=%u\n", (unsigned long long)g_frame, g_units[o.unit].id, o.cx, o.cy, g_units[unit].id, cx, cy, r.winRight);
        return kill;
    }), g_runs.end());
    if (TraceLife()) std::printf("[l10n-life] f=%llu START id=%u c=(%u,%u) eng=%d win=%u-%u,%u-%u\n", (unsigned long long)g_frame, g_units[unit].id, cx, cy, eng, r.winLeft, r.winRight, r.winTop, r.winBottom);
    g_runs.push_back(r);
    return r.uid;
}

void OnGlyph(Engine eng) {
    uint8_t ch = static_cast<uint8_t>(g_cpu.R[0] & 0xFF);
    if (!(ch & 0xE0)) return;  // control: the engine returns without drawing
    const uint32_t lr = g_cpu.R[14];
    Active* match = nullptr;
    uint32_t at = 0;
    auto tryActive = [&](Active& a) {
        if (a.id < 0) return false;
        const StringInfo& si = g_strings[a.id];
        uint32_t p = NextGlyph(si, a.pos);
        if (p < si.raw.size() && si.raw[p] == ch) { match = &a; at = p; return true; }
        return false;
    };
    const bool fromDialogueEngine = lr >= 0x08067000u && lr < 0x08068400u;
    if (fromDialogueEngine) tryActive(g_dialogue);
    if (!match) for (Active& a : g_recent) if (tryActive(a)) break;
    if (!match && ch >= 0x80 && ch <= 0x8D && lr >= 0x08046B58u && lr < 0x08046D60u) {
        // Button icon glyphs drawn by the description printer for codes
        // 0B-12. Blank them inside a translated run (the overlay draws the
        // icon itself), keyed on the run currently being drawn.
        static uint32_t iconRun = 0;
        for (Active& a : g_recent) {
            if (a.id < 0 || !a.runUid) continue;
            Run* r = FindRun(a.runUid);
            if (!r || r->lastFrame != g_frame) continue;
            const StringInfo& si = g_strings[a.id];
            const bool atCode = a.pos < si.raw.size() && si.raw[a.pos] >= 0x0B && si.raw[a.pos] <= 0x12;
            if (atCode) { ++a.pos; iconRun = a.runUid; }
            if (atCode || iconRun == a.runUid) {
                static const bool kNoBlank = std::getenv("ARIA_L10N_NOBLANK") != nullptr;
                if (!kNoBlank) g_cpu.R[0] = (g_cpu.R[0] & ~0xFFu) | 0x20u;
                return;
            }
        }
        return;
    }
    if (!match) return;

    const StringInfo& si = g_strings[match->id];
    match->pos = at + 1;
    const int unit = UnitAt(si, at);
    if (unit < 0 || g_units[unit].zh.empty()) return;

    const uint32_t base = Ew32(0x11598);
    const uint16_t cx = eng == kDlg ? Ew16(0x115A6) : Ew16(0x115B8);
    // sub_08040C60 addresses VRAM by its row counter (+0x115B4, 8px rows),
    // not by the pixel y at +0x115BA: some lists (item use) set the latter to
    // row*12, so it doesn't say where the glyph lands.
    const uint16_t cy = eng == kDlg ? Ew16(0x115A8) : static_cast<uint16_t>(Ew16(0x115B4) * 8u);
    // Only blank text we can find on screen; otherwise keep the English.
    // Only the game's text canvases (set via sub_080412DC) are blanked.
    // Text canvases: the menu/dialogue canvases at 0x06000000/4000/8000, and
    // smaller ones placed elsewhere in BG VRAM (e.g. the save prompt at
    // 0x06005000).
    if (base < 0x06000000u || base >= 0x06010000u || (base & 0x3FFu) != 0) {
        static const bool kTraceOther = [] { const char* e = std::getenv("ARIA_L10N_DEBUG"); return e && e[0] == '2'; }();
        if (kTraceOther)
            std::printf("[l10n-glyph-other] f=%llu id=%d ch=%c c=(%u,%u) base=%08X lr=%08X\n",
                        static_cast<unsigned long long>(g_frame), match->id, ch, cx, cy, base, lr);
        return;
    }
    // The tilemap showing the canvas is often written after the text (next
    // frame), so a glyph may not be on screen yet: blank it anyway, the run is
    // resolved to the screen every frame.
    int sx, sy;
    const bool mapped = CanvasToScreen(base, cx, cy, false, &sx, &sy);
    static const bool kTrace = [] { const char* e = std::getenv("ARIA_L10N_DEBUG"); return e && e[0] == '2'; }();
    if (kTrace)
        std::printf("[l10n-glyph] f=%llu id=%d ch=%c c=(%u,%u) base=%08X mapped=%d scr=(%d,%d) bg0=%04X bg1=%04X bg2=%04X bg3=%04X disp=%04X lr=%08X\n",
                    static_cast<unsigned long long>(g_frame), match->id, ch, cx, cy, base, mapped ? 1 : 0,
                    mapped ? sx : -1, mapped ? sy : -1, bus_read_u16(0x04000008), bus_read_u16(0x0400000A),
                    bus_read_u16(0x0400000C), bus_read_u16(0x0400000E), bus_read_u16(0x04000000), lr);

    const bool firstOfUnit = NextGlyph(si, g_units[unit].start) == at;
    Run* r = firstOfUnit ? nullptr : FindRun(match->runUid);
    if ((!r || r->unit != unit) && !firstOfUnit) {
        // The game resumed this unit in a later print call (e.g. the opening
        // narration prints one line per call, each on its own canvas row):
        // keep drawing the whole translation from where the unit started.
        for (auto it = g_runs.rbegin(); it != g_runs.rend(); ++it)
            if (it->unit == unit && it->canvasBase == base && it->engine == eng) { r = &*it; break; }
        if (r) match->runUid = r->uid;
    }
    if (!r || r->unit != unit) {
        match->runUid = StartRun(unit, eng, base, cx, cy);
        r = FindRun(match->runUid);
    }
    if (r->drawn > 0 && cy != r->lastRowY) ++r->rows;
    r->lastRowY = cy;
    ++r->drawn;
    r->lastFrame = g_frame;
    if (cy == r->cy) {
        r->lastCx = cx;
        // This text reached the start of another one on the same line: the
        // game is overwriting it.
        const uint32_t uid = r->uid, rBase = r->canvasBase, rCx = r->cx, rCy = r->cy;
        const uint16_t lineH = eng == kDlg ? 12 : 8;
        g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [&](const Run& o) {
            return o.uid != uid && o.canvasBase == rBase && o.cy + lineH > rCy && rCy + lineH > o.cy &&
                   o.cx > rCx && o.cx <= cx;
        }), g_runs.end());
        r = FindRun(uid);
    }
    static const bool kNoBlank = std::getenv("ARIA_L10N_NOBLANK") != nullptr;
    if (!kNoBlank) g_cpu.R[0] = (g_cpu.R[0] & ~0xFFu) | 0x20u;  // draw a space instead
}

}  // namespace

// ---- public -------------------------------------------------------------------
const std::vector<uint8_t>* g_rom = nullptr;

void L10nInit(const std::filesystem::path& exeDir, const std::vector<uint8_t>* rom) {
    g_rom = rom;
    {
        std::ifstream b(exeDir / "translation" / "area_banners_zh.bin", std::ios::binary);
        if (b) g_banners.assign(std::istreambuf_iterator<char>(b), std::istreambuf_iterator<char>());
        if (g_banners.size() != 13u * 0x800u) g_banners.clear();
    }
    g_exeDir = exeDir;
    const auto tsv = exeDir / "translation" / "zh_CN.tsv";
    std::ifstream f(tsv, std::ios::binary);
    if (!f || !rom || rom->size() < kStringTable + kTableCount * 4) return;
    std::unordered_map<std::string, std::string> zh;
    std::string line;
    int colKey = -1, colZh = -1;
    bool header = true;
    while (std::getline(f, line)) {
        if (header) {
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line = line.substr(3);
            auto cols = SplitTab(line);
            for (size_t i = 0; i < cols.size(); ++i) {
                if (cols[i] == "key") colKey = static_cast<int>(i);
                if (cols[i] == "zh") colZh = static_cast<int>(i);
            }
            header = false;
            if (colKey < 0 || colZh < 0) return;
            continue;
        }
        auto cols = SplitTab(line);
        if (static_cast<int>(cols.size()) <= std::max(colKey, colZh)) continue;
        if (!cols[colZh].empty()) zh[cols[colKey]] = cols[colZh];
    }
    if (zh.empty()) return;

    g_strings.assign(kEnCount, {});
    for (uint32_t id = 0; id < kEnCount; ++id) {
        uint32_t ptr;
        std::memcpy(&ptr, rom->data() + kStringTable + id * 4, 4);
        const uint32_t off = ptr - 0x08000000u + 2u;
        StringInfo& si = g_strings[id];
        si.bodyAddr = ptr + 2u;
        for (uint32_t k = off; k < rom->size() && (*rom)[k] != 0x0A; ++k) si.raw.push_back((*rom)[k]);
        g_bodyToId[si.bodyAddr] = static_cast<int>(id);
        g_bodyToId[ptr] = static_cast<int>(id);
        BuildUnits(static_cast<int>(id), si, id >= 11 && id <= 90, zh);
    }
    for (uint32_t c = 0x20; c < 0x7F; ++c) g_fontChars.insert(c);
    g_active = true;
    std::printf("[l10n] loaded %zu translations from %s\n", zh.size(), tsv.string().c_str());
}

bool L10nActive() { return g_active; }

namespace { std::atomic<bool> g_enabled{true}; }
bool L10nEnabled() { return g_enabled.load(); }
void L10nSetEnabled(bool enabled) {
    if (g_enabled.exchange(enabled) == enabled) return;
    g_resetPending = true;   // emulation thread drops its text state
}

void L10nOnFunctionEntry(uint32_t pc) {
    if (!g_active || !g_enabled.load(std::memory_order_relaxed)) return;
    static const bool kTracePc = std::getenv("ARIA_L10N_TRACEPC") != nullptr;
    if (kTracePc && pc >= 0x0800FB00u && pc < 0x08010300u) {
        static std::unordered_set<uint32_t> seen;
        if (seen.insert(pc).second) std::printf("[l10n-pc] f=%llu %08X r0=%08X r1=%08X\n", (unsigned long long)g_frame, pc, g_cpu.R[0], g_cpu.R[1]);
    }
    switch (pc) {
    case kFnGetString: {
        if (Ew32(kLanguage) >= 2) return;
        const uint32_t id = g_cpu.R[0];
        if (id >= kEnCount) return;
        PushActive(static_cast<int>(id), 0);
        if (g_cpu.R[14] == kNarrationLr) g_narrationId = static_cast<int>(id);
        if (g_cpu.R[14] == kStartDialogueLr) {
            g_dialogue = Active{}; g_dialogue.id = static_cast<int>(id);
        }
        return;
    }
    case kFnPrintDlg:
    case kFnPrintMenu: {
        auto it = g_bodyToId.find(g_cpu.R[0]);
        if (it == g_bodyToId.end()) return;
        PushActive(it->second, g_cpu.R[1]);
        return;
    }
    case kFnAreaBanner:
        if (std::getenv("ARIA_L10N_DEBUG")) std::printf("[l10n] f=%llu FE98 r1=%u banners=%zu\n", (unsigned long long)g_frame, g_cpu.R[1], g_banners.size());
        g_bannerPending = (!g_banners.empty() && g_cpu.R[1] < 13u) ? static_cast<int>(g_cpu.R[1]) : -1;
        return;
    case kFnBannerMap:
        // The English picture has just been copied (immediate DMA): swap in
        // the Chinese one before the frame is shown.
        if (g_bannerPending >= 0) {
            const uint8_t* src = g_banners.data() + g_bannerPending * 0x800;
            for (uint32_t i = 0; i < 0x800u; i += 2)
                bus_write_u16(0x06006000u + i, static_cast<uint16_t>(src[i] | (src[i + 1] << 8)));
            if (std::getenv("ARIA_L10N_DEBUG")) std::printf("[l10n] f=%llu area banner %d -> zh\n", (unsigned long long)g_frame, g_bannerPending);
            g_bannerPending = -1;
        }
        return;
    case kFnGlyphDlg: OnGlyph(kDlg); return;
    case kFnGlyphMenu: OnGlyph(kMenu); return;
    case kFnClearDlg:
        RemoveRuns(Ew32(0x11598), kDlg,
                   static_cast<uint16_t>(Ew16(0x115AA) * 6), static_cast<uint16_t>((Ew16(0x115AE) + 2) * 6),
                   static_cast<uint16_t>(Ew16(0x115AC) * 12), static_cast<uint16_t>((Ew16(0x115B0) + 1) * 12));
        return;
    case kFnClearMenu:
        RemoveRuns(Ew32(0x11598), kMenu,
                   static_cast<uint16_t>(Ew16(0x115BC) * 6), static_cast<uint16_t>((Ew16(0x115C0) + 2) * 6),
                   static_cast<uint16_t>(Ew16(0x115BE) * 8), static_cast<uint16_t>((Ew16(0x115C2) + 1) * 8));
        return;
    default: return;
    }
}

void L10nOnFrame(const uint8_t* ewram, size_t ewramSize, uint32_t extraLeft) {
    if (!g_active) return;
    g_ewram = ewram; g_ewramSize = ewramSize;
    ++g_frame;
    if (g_resetPending.exchange(false)) {
        g_runs.clear(); g_recent.clear(); g_dialogue = Active{}; g_bannerPending = -1;
    }
    if (!g_enabled.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(g_pubMutex);
        g_published.clear();
        return;
    }
    {   // Debug: dump banner VRAM at a frame.
        static const long kDump = [] { const char* e = std::getenv("ARIA_L10N_DUMP_BANNER_AT"); return e ? atol(e) : -1L; }();
        if (kDump >= 0 && static_cast<long>(g_frame) == kDump) {
            if (FILE* f = std::fopen("banner_vram.bin", "wb")) {
                for (uint32_t i = 0; i < 0x800u; i += 2) { uint16_t v = bus_read_u16(0x06006000u + i); std::fwrite(&v, 2, 1, f); }
                std::fclose(f);
            }
        }
    }
    {   // Debug: forget visited areas at a given frame so the next room shows its banner.
        static const long kForget = [] { const char* e = std::getenv("ARIA_L10N_FORGET_AREAS_AT"); return e ? atol(e) : -1L; }();
        if (kForget >= 0 && static_cast<long>(g_frame) == kForget && ewramSize > 0x3E0) std::memset(const_cast<uint8_t*>(ewram) + 0x37C, 0, 2);  // visited-area bits (u16 at EWRAM+0x37C)
        if (kForget >= 0 && (g_frame == 3 || g_frame == 6 || g_frame == 50)) std::printf("[l10n] f=%llu areas=%08X bus=%08X\n", (unsigned long long)g_frame, Ew16(0x37C), bus_read_u32(0x0200037Cu));
    }
    // Drop runs whose canvas area changed since they were last drawn into.
    g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [](Run& r) {
        const uint64_t fp = RunFingerprint(r);
        if (r.lastFrame + 1 >= g_frame || !r.hasFingerprint) {  // still being drawn
            r.fingerprint = fp; r.hasFingerprint = true;
            return false;
        }
        if (fp != r.fingerprint && TraceLife()) std::printf("[l10n-life] f=%llu FPCHANGE id=%u c=(%u,%u)\n", (unsigned long long)g_frame, g_units[r.unit].id, r.cx, r.cy);
        return fp != r.fingerprint;
    }), g_runs.end());
    std::vector<DrawItem> items;
    static const bool kTraceRuns = [] { const char* e = std::getenv("ARIA_L10N_DEBUG"); return e && e[0] == '3'; }();
    for (const Run& r : g_runs) {
        int sx, sy;
        // Some pages (item use) show a BG that is only enabled mid-frame by a
        // VCOUNT split, so DISPCNT at frame end doesn't list it: fall back to
        // any BG whose map references the canvas.
        int bank = 0;
        if (!CanvasToScreen(r.canvasBase, r.cx, r.cy, true, &sx, &sy, &bank) &&
            !CanvasToScreen(r.canvasBase, r.cx, r.cy, false, &sx, &sy, &bank)) {
            if (kTraceRuns && g_frame % 30 == 0)
                std::printf("[l10n-unmapped] f=%llu unit=%d id=%u c=(%u,%u) base=%08X bg0=%04X disp=%04X bg1=%04X bg2=%04X bg3=%04X\n",
                            static_cast<unsigned long long>(g_frame), r.unit, g_units[r.unit].id, r.cx, r.cy,
                            r.canvasBase, bus_read_u16(0x04000008), bus_read_u16(0x04000000), bus_read_u16(0x0400000A), bus_read_u16(0x0400000C), bus_read_u16(0x0400000E));
            continue;
        }
        const Unit& u = g_units[r.unit];
        DrawItem d;
        d.x = static_cast<float>(sx + static_cast<int>(extraLeft));
        d.y = static_cast<float>(sy);
        d.lineH = r.engine == kDlg ? 12.0f : 8.0f;
        // Pixel fonts at their native size: 12px fills a dialogue row; menu
        // rows are 8px, too small for hanzi, so they get the 10px face.
        d.fontPx = r.engine == kDlg ? 12.0f : 10.0f;
        d.wrap = static_cast<float>(std::max<int>(24, r.clipRight - r.cx));
        // Speaker name plates are centered by the game: keep the Chinese name
        // centered on the span the English name occupied.
        // Speaker plates and the small prompt canvases (save prompt) are
        // centred by the game: centre the Chinese over the English span.
        const bool mainCanvas = r.canvasBase == 0x06000000u || r.canvasBase == 0x06004000u ||
                                r.canvasBase == 0x06008000u;
        // Speaker names stay left-aligned where the game starts them.
        d.centerSpan = (!mainCanvas && r.lastCx >= r.cx)
                           ? static_cast<float>(r.lastCx - r.cx + 6) : 0.0f;
        uint32_t reveal = u.zhChars;
        if (u.printable > 0 && r.drawn < u.printable)
            reveal = static_cast<uint32_t>(std::ceil(static_cast<double>(u.zhChars) * r.drawn / u.printable));
        if (r.resumed) {
            // One print call per English line (narration): show whole
            // Chinese lines instead of cutting a line in the middle.
            d.text = u.zh;
            d.lineFrac = std::min(1.0f, static_cast<float>(r.rows) / std::max<uint16_t>(1, u.enLines));
            if (r.drawn >= u.printable) d.lineFrac = 1.0f;
        } else {
            d.text = Utf8Prefix(u.zh, reveal);
        }
        // Player-mapped buttons -> the icon of the physical key (+0x13398).
        for (int n = 0; n < 4; ++n) {
            const std::string from = std::string("\xEE\x80") + static_cast<char>(0x80 + n);
            const uint16_t key = Ew16(0x13398u + 2u * n);
            const int icon = key == 1 ? 0 : key == 2 ? 1 : key == 0x200 ? 2 : 3;  // A B L R
            const std::string to = std::string("\xEE\x84") + static_cast<char>(0x80 + icon);
            for (size_t k = d.text.find(from); k != std::string::npos; k = d.text.find(from, k + 3))
                d.text.replace(k, 3, to);
        }
        // Ink colour: the glyph's palette index in the cell's BG palette bank,
        // so brown text on the bestiary pages stays brown.
        {
            const uint16_t c555 = bus_read_u16(0x05000000u + (bank * 16u + r.ink) * 2u);
            const uint32_t cr = (c555 & 31u) * 255u / 31u, cg = ((c555 >> 5) & 31u) * 255u / 31u,
                           cb = ((c555 >> 10) & 31u) * 255u / 31u;
            d.color = 0xFF000000u | (cb << 16) | (cg << 8) | cr;
            d.shadow = (cr * 299u + cg * 587u + cb * 114u) / 1000u >= 200u;  // white menu text only
        }
        items.push_back(std::move(d));
    }
    static const bool kDebug = std::getenv("ARIA_L10N_DEBUG") != nullptr;
    static const int kEvery = [] { const char* e = std::getenv("ARIA_L10N_EVERY"); return e ? std::max(1, atoi(e)) : 30; }();
    if (kDebug && g_frame % kEvery == 0 && !items.empty()) {
        for (const DrawItem& d : items)
            std::printf("[l10n] f=%llu at(%.0f,%.0f) wrap=%.0f \"%s\" col=%06X%s lr=%d\n",
                        static_cast<unsigned long long>(g_frame), d.x, d.y, d.wrap, d.text.c_str(),
                        d.color & 0xFFFFFFu, d.shadow ? "" : " noshadow", static_cast<int>(d.lineFrac * 100));
        std::fflush(stdout);
    }
    // 8px-row lists (equipment, souls): rows sit 8px apart, too tight for the
    // 10px face, so menu text with a neighbour one row away uses the 8px face.
    for (DrawItem& a : items) {
        if (a.lineH != 8.0f) continue;
        for (const DrawItem& b : items)
            if (&a != &b && b.lineH == 8.0f && std::fabs(a.y - b.y) > 0.5f && std::fabs(a.y - b.y) < 9.5f) { a.fontPx = 8.0f; break; }
    }
    std::lock_guard<std::mutex> lock(g_pubMutex);
    g_published.swap(items);
}

#if defined(GBARECOMP_RUNTIME_UI)
namespace {
struct FontAtlas {
    bool tried = false;
    bool pixel = false;           // pixel faces loaded (else smooth fallback)
    std::unique_ptr<ImFontAtlas> atlas;
    ImFont* font12 = nullptr;     // dialogue rows (12px)
    ImFont* font10 = nullptr;     // menu rows (8px rows, 10px face)
    ImFont* font8 = nullptr;      // dense 8px-row lists
    float top12 = 0, h12 = 12, top10 = 0, h10 = 10, top8 = 0, h8 = 8;  // hanzi ink box: offset from line top, height
    SDL_Texture* tex = nullptr;
};
FontAtlas g_font;

void BuildFont() {
    g_font.tried = true;
    ImGuiIO& io = ImGui::GetIO();
    // ImGui_ImplSDLRenderer2_Data starts with the SDL_Renderer* it draws with.
    SDL_Renderer* renderer = io.BackendRendererUserData
        ? *static_cast<SDL_Renderer**>(io.BackendRendererUserData) : nullptr;
    if (!renderer) return;

    ImFontGlyphRangesBuilder b;
    for (uint32_t cp : g_fontChars)
        if (cp <= 0xFFFF) b.AddChar(static_cast<ImWchar>(cp));
    static ImVector<ImWchar> ranges;
    ranges.clear();
    b.BuildRanges(&ranges);

    g_font.atlas = std::make_unique<ImFontAtlas>();
    ImFontConfig cfg;
    cfg.OversampleH = 1; cfg.OversampleV = 1; cfg.PixelSnapH = true;
    auto exists = [](const std::filesystem::path& p) { std::ifstream f(p, std::ios::binary); return static_cast<bool>(f); };
    // Fusion Pixel (SIL OFL 1.1): bitmap-style faces drawn 1:1 on the GBA
    // pixel grid so the Chinese matches the game's own pixel font.
    const auto px12 = g_exeDir / "fonts" / "FusionPixel12-zh_hans.ttf";
    const auto px10 = g_exeDir / "fonts" / "FusionPixel10-zh_hans.ttf";
    const auto px8 = g_exeDir / "fonts" / "FusionPixel8-zh_hans.ttf";
    if (exists(px12) && exists(px10)) {
        // ImGui sizes a face by ascent-descent, not by em: these faces are
        // 12px/10px per em with (asc-desc) = 16px/14px, so 16 and 14 give
        // exactly one font pixel per GBA pixel.
        g_font.font12 = g_font.atlas->AddFontFromFileTTF(px12.string().c_str(), 16.0f, &cfg, ranges.Data);
        g_font.font10 = g_font.atlas->AddFontFromFileTTF(px10.string().c_str(), 14.0f, &cfg, ranges.Data);
        if (exists(px8)) g_font.font8 = g_font.atlas->AddFontFromFileTTF(px8.string().c_str(), 12.0f, &cfg, ranges.Data);
        g_font.pixel = g_font.font12 && g_font.font10;
    }
    if (!g_font.pixel) {
        const auto noto = g_exeDir / "fonts" / "NotoSansSC-Regular.otf";
        if (!exists(noto)) { std::printf("[l10n] no font in %s\n", (g_exeDir / "fonts").string().c_str()); return; }
        g_font.font12 = g_font.font10 = g_font.atlas->AddFontFromFileTTF(noto.string().c_str(), 48.0f, &cfg, ranges.Data);
    }
    // Button icons from the game's own 12px font (ROM glyphs 0x80-0x8D):
    // A B L R up down + two pairs, as U+E100-E107.
    struct Icon { uint32_t cp; uint8_t g[2]; };
    static const Icon kIcons[] = {{0xE100, {0x80, 0x81}}, {0xE101, {0x82, 0x83}}, {0xE102, {0x84, 0x85}},
                                  {0xE103, {0x86, 0x87}}, {0xE104, {0x88, 0}}, {0xE105, {0x89, 0}},
                                  {0xE106, {0x8C, 0x8D}}, {0xE107, {0x8A, 0x8B}}};
    struct IconRect { int id; uint32_t cp; int w; uint8_t g[2]; ImFont* f; };
    std::vector<IconRect> iconRects;
    if (g_font.pixel && g_rom && g_rom->size() > 0x50A136u + 0x80u * 14u) {
        auto width = [](uint8_t c) { return static_cast<int>((*g_rom)[0xE2B4Cu + (c - 0x20u) * 4u + 1u]); };
        for (const Icon& ic : kIcons) {
            const int w = width(ic.g[0]) + (ic.g[1] ? width(ic.g[1]) : 0);
            if (w <= 0 || w > 32) continue;
            for (ImFont* f : {g_font.font12, g_font.font10, g_font.font8}) {
                if (!f) continue;
                const float yoff = f == g_font.font12 ? 0.0f : 0.0f;
                const int id = g_font.atlas->AddCustomRectFontGlyph(f, static_cast<ImWchar>(ic.cp), w, 12,
                                                                    static_cast<float>(w + 1), ImVec2(0, yoff));
                iconRects.push_back({id, ic.cp, w, {ic.g[0], ic.g[1]}, f});
            }
        }
    }
    if (!g_font.font12 || !g_font.atlas->Build()) { g_font.font12 = g_font.font10 = nullptr; return; }
    // Ink box of the hanzi, so text can be centred on the game's rows (the
    // faces' ascent is taller than their glyphs).
    auto measure = [](ImFont* f, float* top, float* hgt) {
        float y0 = 1e9f, y1 = -1e9f;
        for (const ImFontGlyph& g : f->Glyphs)
            if (g.Codepoint >= 0x4E00 && g.Codepoint <= 0x9FFF) { y0 = std::min(y0, g.Y0); y1 = std::max(y1, g.Y1); }
        if (y0 < y1) { *top = y0; *hgt = y1 - y0; }
    };
    if (g_font.pixel) {
        measure(g_font.font12, &g_font.top12, &g_font.h12); measure(g_font.font10, &g_font.top10, &g_font.h10);
        if (g_font.font8) measure(g_font.font8, &g_font.top8, &g_font.h8);
    }
    unsigned char* px; int w, h;
    g_font.atlas->GetTexDataAsRGBA32(&px, &w, &h);
    for (const IconRect& ir : iconRects) {
        const ImFontAtlasCustomRect* rc = g_font.atlas->GetCustomRectByIndex(ir.id);
        if (!rc || !rc->IsPacked()) continue;
        int x0 = 0;
        for (int k = 0; k < 2 && ir.g[k]; ++k) {
            const uint8_t c = ir.g[k];
            const int shift = (*g_rom)[0xE2B4Cu + (c - 0x20u) * 4u];
            const int gw = (*g_rom)[0xE2B4Cu + (c - 0x20u) * 4u + 1u];
            for (int row = 0; row < 12; ++row) {
                uint8_t bits = static_cast<uint8_t>((*g_rom)[0x50A136u + (c - 0x20u) * 14u + row] << shift);
                for (int col = 0; col < gw; ++col, bits = static_cast<uint8_t>(bits << 1)) {
                    unsigned char* p = px + ((rc->Y + row) * w + rc->X + x0 + col) * 4;
                    const unsigned char a = (bits & 0x80) ? 255 : 0;
                    p[0] = p[1] = p[2] = 255; p[3] = a;
                }
            }
            x0 += gw;
        }
        // Line up the icon's 12 rows with the game row the hanzi are centred on.
        ImFontGlyph* g = const_cast<ImFontGlyph*>(ir.f->FindGlyphNoFallback(static_cast<ImWchar>(ir.cp)));
        if (g) {
            const bool big = ir.f == g_font.font12;
            const float ft = big ? g_font.top12 : ir.f == g_font.font8 ? g_font.top8 : g_font.top10;
            const float fh = big ? g_font.h12 : ir.f == g_font.font8 ? g_font.h8 : g_font.h10;
            const float top = ft - std::floor(((big ? 12.0f : 8.0f) - fh) * 0.5f);
            g->Y0 = top; g->Y1 = top + 12.0f;
        }
    }
    g_font.tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!g_font.tex) { g_font.font12 = g_font.font10 = nullptr; return; }
    SDL_UpdateTexture(g_font.tex, nullptr, px, w * 4);
    SDL_SetTextureBlendMode(g_font.tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(g_font.tex, g_font.pixel ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    g_font.atlas->SetTexID(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(g_font.tex)));
    std::printf("[l10n] font atlas %dx%d (%s), %zu glyphs, ink12 %.0f+%.0f ink10 %.0f+%.0f\n", w, h,
                g_font.pixel ? "pixel" : "smooth", g_fontChars.size(), g_font.top12, g_font.h12, g_font.top10, g_font.h10);
}
}  // namespace
#endif

void L10nAddFontText(const char* utf8) {
    if (utf8) CollectCodepoints(utf8);
}

ImFont* L10nUiFont() {
#if defined(GBARECOMP_RUNTIME_UI)
    if (!g_active) return nullptr;
    if (!g_font.tried) BuildFont();
    return g_font.pixel ? g_font.font12 : nullptr;
#else
    return nullptr;
#endif
}

void L10nRender(ImDrawList* dl, float originX, float originY, float scale) {
#if defined(GBARECOMP_RUNTIME_UI)
    if (!g_active || !dl) return;
    if (!g_font.tried) BuildFont();
    if (!g_font.font12) return;
    std::vector<DrawItem> items;
    {
        std::lock_guard<std::mutex> lock(g_pubMutex);
        items = g_published;
    }
    if (items.empty()) return;
    dl->PushTextureID(g_font.atlas->TexID);
    for (const DrawItem& d : items) {
        if (d.text.empty()) continue;
        ImFont* font = d.fontPx >= 12.0f ? g_font.font12 : (d.fontPx <= 8.0f && g_font.font8) ? g_font.font8 : g_font.font10;
        // Size in GBA px at which this face is drawn 1:1 (see BuildFont).
        const float base = g_font.pixel ? font->FontSize : d.fontPx;
        const float size = base * scale;
        // Work in GBA pixels and snap to the grid so every font pixel lands on
        // one game pixel (scaled with the frame, nearest-neighbour).
        float gx = d.x;
        if (d.centerSpan > 0.0f) {
            const float tw = font->CalcTextSizeA(base, FLT_MAX, 0.0f, d.text.c_str()).x;
            gx += (d.centerSpan - tw) * 0.5f;
        }
        const bool big = d.fontPx >= 12.0f;
        const bool small = font == g_font.font8 && font != g_font.font10;
        const float inkTop = g_font.pixel ? (big ? g_font.top12 : small ? g_font.top8 : g_font.top10) : 0.0f;
        const float inkH = g_font.pixel ? (big ? g_font.h12 : small ? g_font.h8 : g_font.h10) : d.fontPx;
        // Centre the hanzi ink box on the game's row.
        const float gy = d.y + std::floor((d.lineH - inkH) * 0.5f) - inkTop;
        const float x = originX + std::floor(gx + 0.5f) * scale;
        float y = originY + std::floor(gy + 0.5f) * scale;
        // Wrap ourselves: ImGui would advance lines by the face's 16/14px
        // line height, the game's rows are 12/8px.
        const float lineStep = std::max(d.lineH, inkH + 1.0f) * scale;
        const char* t = d.text.c_str();
        const char* end = t + d.text.size();
        std::vector<std::pair<const char*, const char*>> lines;
        while (t < end) {
            const char* brk = font->CalcWordWrapPositionA(base / font->FontSize, t, end, std::floor(d.wrap));
            if (brk == t) brk = t + 1;
            const char* nl = static_cast<const char*>(std::memchr(t, '\n', static_cast<size_t>(brk - t)));
            lines.emplace_back(t, nl ? nl : brk);
            t = nl ? nl + 1 : brk;
            while (t < end && *t == ' ') ++t;
        }
        size_t shown = lines.size();
        if (d.lineFrac >= 0.0f)
            shown = std::min(lines.size(), static_cast<size_t>(std::ceil(d.lineFrac * lines.size() - 1e-4f)));
        for (size_t i = 0; i < shown; ++i) {
            if (d.shadow && !g_font.pixel)
                dl->AddText(font, size, ImVec2(x + scale * 0.6f, y + scale * 0.6f), IM_COL32(0, 0, 0, 200), lines[i].first, lines[i].second);
            dl->AddText(font, size, ImVec2(x, y), d.color, lines[i].first, lines[i].second);
            y += lineStep;
        }
    }
    dl->PopTextureID();
#else
    (void)dl; (void)originX; (void)originY; (void)scale;
#endif
}

}  // namespace aria::loc
