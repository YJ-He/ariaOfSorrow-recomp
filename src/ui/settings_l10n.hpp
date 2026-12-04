#pragma once

// Settings-overlay localization: switches every string the in-game settings
// menu draws (our Cheats/Gameplay/... rows and the engine's own Display/
// Graphics/Audio/System/Assist Tools rows) with the Text language setting.
//
// recomp-ui's overlay renderer is patched (scripts/patch_gbarecomp.py) to pass
// each string through a host translator and to draw with a host font. The
// Chinese face is the l10n overlay's 12px Fusion Pixel atlas, so the menu
// stays in English when there is no translation table or pixel font.
namespace aria::ui {

// Once at startup, after aria::loc::L10nInit and before the first frame
// (registers the menu's glyphs with the atlas, installs the translator).
void SettingsL10nInit(bool chinese);

// Language setting changed (any thread).
void SettingsL10nSetLanguage(bool chinese);

// Every ImGui frame, before the settings overlay draws (presentation thread).
void SettingsL10nFrame();

} // namespace aria::ui
