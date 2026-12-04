#!/usr/bin/env python3
"""Apply AriaRecomp's local fixes to the gbarecomp submodule (idempotent).

third_party/gbarecomp is an upstream submodule we don't push to, so its local
changes live here and are applied by scripts/build_windows.sh before building.

  * MP2K PCM ring guard (gba_io.cpp): when the m4a VBlank handler restarts the
    sound-FIFO DMA a frame late, the source walked past the PCM ring into the
    SoundInfo structs and played them as audio -> loud ~2 ms bursts on menu
    open / dialogue advance. Wrap at the ring end instead.
  * Diagnostics (env-gated, off by default): GBARECOMP_FIFO_DMA_LOG,
    GBARECOMP_AUDIO_RAWDUMP, GBARECOMP_AUDIO_DUMP.

third_party/recomp-ui (same arrangement) gets:

  * Settings-overlay localization hook (runtime_ui_imgui.cpp): every string
    the overlay draws goes through a host translator, and the host can hand
    it an ImFont (with CJK glyphs) to draw with. Set from src/ui/
    settings_l10n.cpp via recomp_runtime_ui_set_translator / _set_font.
    Without a translator/font the overlay draws exactly as upstream.

usage: patch_gbarecomp.py [repo root]
"""
import os, sys

PATCHES = [('src/gba/gba_io.cpp', '    uint32_t src_ctrl = (cnt_h >> 7) & 0x3u;\n', '\n    // MP2K (m4a) PCM ring guard. The driver restarts this DMA at the ring\n    // start from its VBlank handler every pcmDmaPeriod frames. When that\n    // handler runs a frame late (a long frame that holds the VBlank IRQ off),\n    // the live source walks past the ring into the SoundInfo/channel structs\n    // that follow it and the DAC plays them as PCM: a loud ~2 ms burst\n    // (heard as crackle on menu open / dialogue advance in Aria of Sorrow).\n    // Wrap at the ring end instead, as the late reset would have done.\n    if (src_ctrl == 0 && (sad >> 24) == 0x03u) {\n        const uint32_t si = bus_->read32(0x03007FF0u);\n        if ((si >> 24) == 0x03u && (bus_->read32(si) & 0xFFFFFF00u) == 0x68736D00u) {  // "Smsh" ident\n            const uint32_t ring = si + 0x350u;                       // pcmBuffer\n            const uint32_t spv = bus_->read32(si + 0x10u);          // pcmSamplesPerVBlank\n            const uint32_t period = (bus_->read32(si + 0x08u) >> 24) & 0xFFu;  // pcmDmaPeriod\n            const uint32_t size = spv * period;\n            const uint32_t chan_off = (channel == 2) ? 1584u : 0u;  // B ring follows A (PCM_DMA_BUF_SIZE)\n            const uint32_t lo = ring + chan_off, hi = lo + size;\n            if (spv > 0 && spv <= 1584u && period > 0 && size <= 1584u &&\n                sad >= lo && sad + 16u > hi && sad < lo + 1584u + 64u) {\n                sad = lo + (sad - hi > 0x7FFFFFFFu ? 0u : (sad >= hi ? sad - hi : 0u));\n                if (sad + 16u > hi) sad = lo;\n            }\n        }\n    }', 'after', 'MP2K (m4a) PCM ring guard'), ('src/gba/gba_io.cpp', '    ++dma_runs_[channel];\n    dma_words_[channel] += 4;', '    {   // GBARECOMP_FIFO_DMA_LOG=<file>: binary (u32 channel, u32 sad) per burst.\n        static std::FILE* s_log = [] {\n            const char* e = std::getenv("GBARECOMP_FIFO_DMA_LOG");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_log) { uint32_t rec[2] = {static_cast<uint32_t>(channel), sad}; std::fwrite(rec, 4, 2, s_log); }\n    }\n', 'before', 'GBARECOMP_FIFO_DMA_LOG'), ('src/gba/gba_audio.cpp', '    ring_[ring_head_] = s;', '    {   // GBARECOMP_AUDIO_RAWDUMP=<file>: every mixed sample, headless too.\n        static std::FILE* s_raw = [] {\n            const char* e = std::getenv("GBARECOMP_AUDIO_RAWDUMP");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_raw) std::fwrite(&s, sizeof(s), 1, s_raw);\n    }\n', 'before', 'GBARECOMP_AUDIO_RAWDUMP'), ('src/runtime/host_window.cpp', '    auto* b = static_cast<Backend*>(impl_);\n    if (b->audio_dev == 0) return;\n', '\n    // GBARECOMP_AUDIO_DUMP=<file>: append the emulated mono S16 stream\n    // (65536 Hz, before volume / resampling) for offline crackle analysis.\n    {\n        static std::FILE* s_dump = [] {\n            const char* e = std::getenv("GBARECOMP_AUDIO_DUMP");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_dump) std::fwrite(samples, sizeof(int16_t), count, s_dump);\n    }', 'after', 'GBARECOMP_AUDIO_DUMP')]


RUI = 'src/common/backends/imgui/runtime_ui_imgui.cpp'
# (file, anchor, block, mode, mark). mode: before / after insert block next to
# anchor; replace / replace_all swap anchor for block. mark: text whose
# presence means "already applied".
UI_PATCHES = [
    (RUI, 'namespace {\n\nImVec4 col(',
     '// AriaRecomp: host-supplied translator and font for the overlay text.\n'
     'static const char *(*g_rui_translate)(const char *) = nullptr;\n'
     'static ImFont *g_rui_font = nullptr;\n'
     'extern "C" void recomp_runtime_ui_set_translator(const char *(*fn)(const char *)) {\n'
     '    g_rui_translate = fn;\n'
     '}\n'
     'extern "C" void recomp_runtime_ui_set_font(void *font) {\n'
     '    g_rui_font = static_cast<ImFont *>(font);\n'
     '}\n'
     'static const char *rui_tr(const char *s) {\n'
     '    return (s && g_rui_translate) ? g_rui_translate(s) : s;\n'
     '}\n\n',
     'before', 'recomp_runtime_ui_set_translator'),
    (RUI, 'std::snprintf(out, out_size, "OPEN");',
     'std::snprintf(out, out_size, "%s", rui_tr("OPEN"));', 'replace', 'rui_tr("OPEN")'),
    (RUI, 'buf[0] ? buf : "(not set)"', 'buf[0] ? buf : rui_tr("(not set)")', 'replace', 'rui_tr("(not set)")'),
    (RUI, 'std::snprintf(out, out_size, "Unavailable");',
     'std::snprintf(out, out_size, "%s", rui_tr("Unavailable"));', 'replace_all', 'rui_tr("Unavailable")'),
    (RUI, 'value ? "On" : "Off");', 'rui_tr(value ? "On" : "Off"));', 'replace', 'rui_tr(value ? "On"'),
    (RUI, '"%s", item->choices[index]);', '"%s", rui_tr(item->choices[index]));', 'replace', 'rui_tr(item->choices[index])'),
    (RUI, 'ImGui::Selectable(ui->sections[index], selected',
     'ImGui::Selectable(rui_tr(ui->sections[index]), selected', 'replace', 'rui_tr(ui->sections[index])'),
    (RUI, 'item->label ? item->label : ""', 'item->label ? rui_tr(item->label) : ""', 'replace', 'rui_tr(item->label)'),
    (RUI, 'u32(theme.text_muted), item->description);',
     'u32(theme.text_muted), rui_tr(item->description));', 'replace', 'rui_tr(item->description)'),
    (RUI, 'ImGui::TextUnformatted(ui->sections[ui->section_index]);',
     'ImGui::TextUnformatted(rui_tr(ui->sections[ui->section_index]));', 'replace_all',
     'rui_tr(ui->sections[ui->section_index])'),
    (RUI, 'ImGui::TextUnformatted(ui->config.title ? ui->config.title : "Settings");',
     'ImGui::TextUnformatted(rui_tr(ui->config.title ? ui->config.title : "Settings"));',
     'replace', 'rui_tr(ui->config.title'),
    (RUI, 'ImGui::CalcTextSize(ui->config.subtitle).x',
     'ImGui::CalcTextSize(rui_tr(ui->config.subtitle)).x', 'replace', 'CalcTextSize(rui_tr(ui->config.subtitle))'),
    (RUI, 'ImGui::TextDisabled("%s", ui->config.subtitle);',
     'ImGui::TextDisabled("%s", rui_tr(ui->config.subtitle));', 'replace', 'TextDisabled("%s", rui_tr(ui->config.subtitle))'),
    (RUI, 'ImGui::SmallButton("< Back")', 'ImGui::SmallButton(rui_tr("< Back"))', 'replace', 'rui_tr("< Back")'),
    (RUI, 'ImGui::TextDisabled("Tap a section or setting");',
     'ImGui::TextDisabled("%s", rui_tr("Tap a section or setting"));', 'replace', 'rui_tr("Tap a section'),
    (RUI,
     '            const char *accept = ui->config.accept_label\n'
     '                                     ? ui->config.accept_label : "Select";\n'
     '            const char *back = ui->config.back_label\n'
     '                                   ? ui->config.back_label : "Back";\n'
     '            ImGui::TextDisabled(\n'
     '                "%s  Select    %s  Back    D-pad / Arrows  Navigate",\n'
     '                accept, back);\n',
     '            // Button names only when the host set them (the defaults\n'
     '            // would just repeat the action word).\n'
     '            const char *accept = ui->config.accept_label;\n'
     '            const char *back = ui->config.back_label;\n'
     '            if (accept && back)\n'
     '                ImGui::TextDisabled("%s  %s    %s  %s    %s", rui_tr(accept),\n'
     '                                    rui_tr("Select"), rui_tr(back), rui_tr("Back"),\n'
     '                                    rui_tr("D-pad / Arrows  Navigate"));\n'
     '            else\n'
     '                ImGui::TextDisabled("%s    %s    %s", rui_tr("Select"),\n'
     '                                    rui_tr("Back"),\n'
     '                                    rui_tr("D-pad / Arrows  Navigate"));\n',
     'replace', 'rui_tr("D-pad / Arrows  Navigate")'),
    (RUI, 'ImGui::TextUnformatted(ui->status);', 'ImGui::TextUnformatted(rui_tr(ui->status));', 'replace', 'rui_tr(ui->status)'),
    (RUI, 'const char *close_label = "Resume";', 'const char *close_label = rui_tr("Resume");', 'replace', 'rui_tr("Resume")'),
    (RUI, '        ImVec2(0.0f, 0.0f), display, IM_COL32(0, 0, 0, 150));\n',
     '    ImFont *const rui_font = g_rui_font;\n'
     '    if (rui_font) ImGui::PushFont(rui_font);\n',
     'after', 'ImGui::PushFont(rui_font)'),
    (RUI, '    ImGui::End();\n    pop_runtime_style();\n',
     '    ImGui::End();\n    if (rui_font) ImGui::PopFont();\n    pop_runtime_style();\n',
     'replace', 'ImGui::PopFont();'),
]


def apply(base, patches):
    for rel, anchor, block, pos, mark in patches:
        path = os.path.join(base, rel)
        s = open(path, encoding='utf-8', newline='').read()
        if mark in s:
            print('already applied: %s (%s)' % (rel, mark)); continue
        crlf = '\r\n' in s
        if crlf: s = s.replace('\r\n', '\n')
        if anchor not in s:
            sys.exit('patch_gbarecomp: anchor not found in %s (%s) - upstream changed?' % (rel, mark))
        if pos == 'replace':
            s = s.replace(anchor, block, 1)
        elif pos == 'replace_all':
            s = s.replace(anchor, block)
        else:
            s = s.replace(anchor, anchor + block if pos == 'after' else block + anchor, 1)
        if crlf: s = s.replace('\n', '\r\n')
        open(path, 'w', encoding='utf-8', newline='').write(s)
        print('applied: %s (%s)' % (rel, mark))


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..')
    apply(os.path.join(root, 'third_party', 'gbarecomp'), PATCHES)
    apply(os.path.join(root, 'third_party', 'recomp-ui'), UI_PATCHES)


if __name__ == '__main__':
    main()
