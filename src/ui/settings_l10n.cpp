#include "ui/settings_l10n.hpp"

#include <atomic>
#include <string_view>
#include <unordered_map>

#include "localization/l10n_overlay.hpp"

// Defined by the patched recomp-ui overlay renderer (runtime_ui_imgui.cpp).
extern "C" void recomp_runtime_ui_set_translator(const char* (*fn)(const char*));
extern "C" void recomp_runtime_ui_set_font(void* font);

namespace aria::ui {
namespace {

struct Entry {
    const char* en;
    const char* zh;
};

// English exactly as the rows/engine spell it -> Chinese. Game terms follow
// the 九柳 translation (攻击类/防御类/加强类/能力类魂, LCK). A string missing
// here simply stays English.
const Entry kZh[] = {
    // Frame, footer, generic values
    {"Castlevania: Aria of Sorrow (USA)", "恶魔城 晓月圆舞曲"},
    {"Game Boy Advance runtime settings", "GBA 运行设置"},
    {"Settings", "设置"},
    {"Select", "选择"},
    {"Back", "返回"},
    {"D-pad / Arrows  Navigate", "方向键  移动"},
    {"< Back", "< 返回"},
    {"Tap a section or setting", "点按分类或设置项"},
    {"Resume", "继续游戏"},
    {"On", "开"},
    {"Off", "关"},
    {"OPEN", "执行"},
    {"(not set)", "（未设置）"},
    {"Unavailable", "不可用"},
    {"Saved", "已保存"},
    {"Applied", "已应用"},
    {"Done", "完成"},

    // Sections
    {"Language", "语言"},
    {"Cheats", "作弊"},
    {"Gameplay", "游戏性"},
    {"Display", "显示"},
    {"Graphics", "画面"},
    {"Audio", "音频"},
    {"System", "系统"},
    {"Assist Tools", "辅助工具"},
    {"Motion", "体感"},

    // Language
    {"Text language", "文本语言"},
    {"Language of the in-game text and this menu. Chinese needs translation/zh_CN.tsv "
     "next to the game; switching takes effect from the next text drawn.",
     "游戏内文字与设置菜单的语言。中文需要游戏目录下的 translation/zh_CN.tsv，"
     "切换后从下一段文字开始生效。"},
    {"Chinese (Simplified)", "简体中文"},

    // Cheats
    {"Enable cheats", "启用作弊"},
    {"Master switch for the cheats below.", "下列作弊功能的总开关。"},
    {"Infinite HP", "无限HP"},
    {"Keeps HP pinned to its current maximum every frame.", "每帧将HP保持在当前最大值。"},
    {"Infinite MP", "无限MP"},
    {"Keeps MP pinned to its current maximum every frame.", "每帧将MP保持在当前最大值。"},
    {"Max LCK", "LCK最大化"},
    {"Holds LCK at 999 (status screen and drop rates). The save is not "
     "changed; turning it off restores the real value.",
     "将LCK固定为999（状态画面与掉落率均生效）。不修改存档，关闭后恢复原值。"},
    {"Invincibility", "无敌"},
    {"Enemy hits do no damage (the guard sound plays instead).", "受到敌人攻击不会损血（改为播放防御音效）。"},
    {"EXP multiplier", "经验倍率"},
    {"Multiplies the EXP each defeated enemy gives.", "击败敌人获得的经验值按倍率增加。"},
    {"Guaranteed soul drops", "魂必定掉落"},
    {"Every defeated enemy that has a soul drops it.", "击败带魂的敌人时必定掉魂。"},
    {"Guaranteed rare item drops", "稀有道具必定掉落"},
    {"Every defeated enemy with a rare item drops it. When the soul is "
     "also guaranteed, the soul comes first.",
     "击败带稀有道具的敌人时必定掉落该道具。与魂必定掉落同时开启时优先掉魂。"},
    {"All souls to 9", "全部魂补满9个"},
    {"Sets every bullet, guardian and enchant soul to 9 (the maximum), "
     "including ones not found yet.",
     "将攻击类、防御类、加强类魂全部设为9个（上限），包括尚未获得的魂。"},
    {"Max gold", "金钱最大化"},
    {"Sets gold to 999,999, the most the game holds.", "将金钱设为游戏上限 999,999。"},
    {"Level up (+1)", "升级（+1）"},
    {"Gains exactly one level, applying the same stat growth the game itself would.",
     "提升一级，能力成长与游戏中正常升级相同。"},
    {"Target level", "目标等级"},
    {"Destination level for \"Set level to target\" below.", "下方“升至目标等级”所用的等级。"},
    {"Set level to target", "升至目标等级"},
    {"Levels up to the target level above in one step. Never lowers the current level.",
     "一次升到上方设定的目标等级。不会降低当前等级。"},
    {"Grant all bullet souls", "获得全部攻击类魂"},
    {"Adds one of every red (bullet) soul to the current save.",
     "向当前存档加入每种红色（攻击类）魂各一个。"},
    {"Grant all guardian souls", "获得全部防御类魂"},
    {"Adds one of every blue (guardian) soul to the current save.",
     "向当前存档加入每种蓝色（防御类）魂各一个。"},
    {"Grant all enchant souls", "获得全部加强类魂"},
    {"Adds one of every yellow (enchant) soul to the current save.",
     "向当前存档加入每种黄色（加强类）魂各一个。"},
    {"Grant all ability souls", "获得全部能力类魂"},
    {"Adds every traversal ability soul to the current save.", "向当前存档加入全部能力类魂。"},
    {"Grant all weapons", "获得全部武器"},
    {"Puts one of every weapon in the inventory.", "每种武器各放入道具栏一件。"},
    {"Grant all armor and accessories", "获得全部防具与饰品"},
    {"Puts one of every body armor and accessory in the inventory.",
     "每种防具与饰品各放入道具栏一件。"},
    {"Grant all consumables", "获得全部消耗品"},
    {"Puts one of every consumable item in the inventory.", "每种消耗道具各放入道具栏一个。"},
    {"Reveal full map", "显示全部地图"},
    {"Marks every room in the castle as visited on the map screen.",
     "在地图画面上将城内所有房间标记为已探索。"},

    // Gameplay
    {"Quick loadout presets", "快速切换装备预设"},
    {"Cycle active Soul and Weapon loadout presets on L2/LT or Q without opening pause menu.",
     "无需打开暂停菜单，用 L2/LT 或 Q 键循环切换魂与武器的装备预设。"},
    {"Fix Luck stat bug", "修正LCK数值错误"},
    {"Corrects the retail GBA formula where Luck reduced drop rates, ensuring Luck properly "
     "boosts drop chances.",
     "修正原版公式中LCK反而降低掉落率的问题，使LCK正确提高掉落几率。"},
    {"Soul drop pity system", "魂掉落保底"},
    {"Guarantees a soul drop after consecutive dry kills of an enemy.",
     "连续击败同种敌人都未掉魂时，保证下一次掉落。"},
    {"Pity kill threshold", "保底击杀次数"},
    {"Number of consecutive kills without a soul drop before guaranteed drop occurs.",
     "触发保底掉落前，连续未掉魂的击杀次数。"},
    {"Transparent mini-map", "半透明小地图"},
    {"Displays a live transparent castle map overlay in HUD during gameplay.",
     "游戏中在画面上显示实时的半透明城堡地图。"},
    {"Enemy soul ownership indicators", "敌人魂持有数提示"},
    {"Displays owned soul count (e.g. 1/9) next to enemy health bars.",
     "在敌人体力条旁显示已持有的魂数量（如 1/9）。"},
    {"Fast room transitions", "快速房间切换"},
    {"Bypasses the fade-and-load wait when moving through castle doors for fluid traversal.",
     "穿过城内的门时跳过淡出与读取等待，移动更流畅。"},
    {"Fast text display", "快速文字显示"},
    {"Instantly prints dialogue text without typewriter delays.", "对话文字立即全部显示，不再逐字出现。"},
    {"Cutscene fast-forward", "剧情快进"},
    {"Hold FastForward action or Start to speed through cutscene dialogues.",
     "按住快进键或START键可加速剧情对话。"},

    // Display / Graphics (ours)
    {"Integer scaling", "整数倍缩放"},
    {"Clamps the viewport to whole integer multiples (1x, 2x, 3x, etc.) without fractional shimmer.",
     "将画面限定为整数倍（1x、2x、3x 等），避免非整数缩放的闪烁。"},
    {"Physical screen filter", "屏幕滤镜"},
    {"Authentic physical display simulation (LCD subpixel grid, AGS-001, AGS-101, CRT aperture).",
     "模拟实机屏幕效果（LCD 子像素网格、AGS-001、AGS-101、CRT 荫栅）。"},
    {"None", "无"},
    {"GBA LCD Grid", "GBA LCD 网格"},
    {"AGS-001 Frontlit", "AGS-001 前光"},
    {"AGS-101 Backlit", "AGS-101 背光"},
    {"CRT Aperture Grille", "CRT 荫栅"},
    {"Adaptive widescreen camera", "自适应宽屏镜头"},
    {"Dynamically extends camera view horizontally to reveal room geometry without stretching.",
     "横向扩展视野以显示更多房间内容，画面不拉伸。"},
    {"HD atmospheric background", "高清氛围背景"},
    {"Replaces flat outdoor backdrops and fills widescreen borders with high-definition painted "
     "Gothic scenery.",
     "以高清哥特风景替换单调的户外背景，并填充宽屏两侧。"},
    {"HD vectorized typography", "高清矢量字体"},
    {"Replaces low-resolution 8x8 font tiles with crisp anti-aliased vectorized text.",
     "用清晰的抗锯齿矢量文字替换低分辨率的 8x8 字块。"},
    {"HD dialogue styling", "高清对话框样式"},
    {"Renders sleek high-resolution dialogue box frames and backdrop styling.",
     "以高分辨率绘制对话框边框与底色。"},

    // Engine rows (recomp-ui standard settings, gbarecomp extras)
    {"Fullscreen", "全屏"},
    {"Choose windowed or fullscreen output.", "选择窗口或全屏显示。"},
    {"Windowed", "窗口"},
    {"Borderless", "无边框"},
    {"Exclusive", "独占全屏"},
    {"Window scale", "窗口缩放"},
    {"Resize the window in native-size steps.", "按原生分辨率的倍数调整窗口大小。"},
    {"View mode", "视野模式"},
    {"Native, fixed widescreen, or live window aspect.", "原生、固定宽屏或跟随窗口比例。"},
    {"Native", "原生"},
    {"16:9 fixed", "固定 16:9"},
    {"Adaptive", "自适应"},
    {"Edge HUD", "贴边 HUD"},
    {"Anchor status groups to widescreen edges.", "将状态显示贴靠到宽屏边缘。"},
    {"Snap output to whole native-pixel multiples.", "将输出对齐为原生像素的整数倍。"},
    {"Linear filter", "线性过滤"},
    {"Smooth the final game image.", "平滑最终画面。"},
    {"Texture filtering", "纹理过滤"},
    {"Choose nearest or linear sampling.", "选择最近邻或线性采样。"},
    {"Nearest", "最近邻"},
    {"Linear", "线性"},
    {"FMV filtering", "视频过滤"},
    {"Choose how full-motion video is scaled up.", "选择过场视频的放大方式。"},
    {"Bilinear", "双线性"},
    {"Sharp", "锐利"},
    {"Bicubic", "双三次"},
    {"Resolution scale", "渲染分辨率"},
    {"Set the internal rendering resolution.", "设置内部渲染分辨率。"},
    {"Color correction", "色彩校正"},
    {"Use display-aware handheld color correction.", "按显示屏特性校正掌机色彩。"},
    {"LCD ghosting", "LCD 残影"},
    {"Simulate the original LCD response.", "模拟原机 LCD 的响应残影。"},
    {"Enable or mute game audio output.", "开启或关闭游戏声音。"},
    {"Volume", "音量"},
    {"Set the in-game mixer volume.", "设置游戏音量。"},
    {"Resume game", "返回游戏"},
    {"Close settings and return to the game.", "关闭设置并返回游戏。"},
    {"Save state", "即时存档"},
    {"Save the current state.", "保存当前状态。"},
    {"Save the current position to this slot.", "将当前进度保存到此栏位。"},
    {"Load state", "即时读档"},
    {"Load the current state slot.", "读取当前栏位的即时存档。"},
    {"Restore the selected state slot.", "恢复所选栏位的即时存档。"},
    {"Reset game", "重置游戏"},
    {"Reset the emulated machine.", "重置模拟的主机。"},
    {"State slot", "即时存档栏位"},
    {"Slot used by Save state and Load state (slots 1-9 also have function-key shortcuts).",
     "即时存档/读档使用的栏位（1-9 号栏位也可用功能键快捷操作）。"},
    {"Enable save states, fast-forward, and rewind.", "启用即时存档、快进和倒带。"},
    {"Fast-forward", "快进"},
    {"Run without the normal frame limiter until switched off.", "解除帧率限制运行，直到关闭为止。"},
    {"Fast-forward speed", "快进速度"},
    {"Target emulation multiplier while Fast-forward is active.", "快进时的目标运行倍速。"},
    {"Rewind 1 second", "倒带 1 秒"},
    {"Return to an earlier point kept in temporary memory.", "回到暂存记录中较早的时刻。"},
    {"Show FPS", "显示 FPS"},
    {"Presents-per-second in the window title bar.", "在窗口标题栏显示每秒画面数。"},
    {"Gyro sensitivity", "陀螺仪灵敏度"},
    {"Adjust phone or controller motion steering.", "调整手机或手柄的体感操控。"},
};

std::atomic<bool> g_want{false};   // language setting says Chinese
std::atomic<bool> g_shown{false};  // ...and the Chinese face is available

const std::unordered_map<std::string_view, const char*>& Table() {
    static const auto table = [] {
        std::unordered_map<std::string_view, const char*> m;
        for (const Entry& e : kZh) m.emplace(e.en, e.zh);
        return m;
    }();
    return table;
}

const char* Translate(const char* en) {
    if (!g_shown.load(std::memory_order_relaxed)) return en;
    const auto& table = Table();
    const auto it = table.find(en);
    return it == table.end() ? en : it->second;
}

} // namespace

void SettingsL10nInit(bool chinese) {
    for (const Entry& e : kZh) aria::loc::L10nAddFontText(e.zh);
    Table();
    g_want.store(chinese);
    recomp_runtime_ui_set_translator(&Translate);
}

void SettingsL10nSetLanguage(bool chinese) { g_want.store(chinese); }

void SettingsL10nFrame() {
    ImFont* font = g_want.load(std::memory_order_relaxed) ? aria::loc::L10nUiFont() : nullptr;
    recomp_runtime_ui_set_font(font);
    g_shown.store(font != nullptr, std::memory_order_relaxed);
}

} // namespace aria::ui
