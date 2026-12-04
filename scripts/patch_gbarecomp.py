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

usage: patch_gbarecomp.py [repo root]
"""
import os, sys

PATCHES = [('src/gba/gba_io.cpp', '    uint32_t src_ctrl = (cnt_h >> 7) & 0x3u;\n', '\n    // MP2K (m4a) PCM ring guard. The driver restarts this DMA at the ring\n    // start from its VBlank handler every pcmDmaPeriod frames. When that\n    // handler runs a frame late (a long frame that holds the VBlank IRQ off),\n    // the live source walks past the ring into the SoundInfo/channel structs\n    // that follow it and the DAC plays them as PCM: a loud ~2 ms burst\n    // (heard as crackle on menu open / dialogue advance in Aria of Sorrow).\n    // Wrap at the ring end instead, as the late reset would have done.\n    if (src_ctrl == 0 && (sad >> 24) == 0x03u) {\n        const uint32_t si = bus_->read32(0x03007FF0u);\n        if ((si >> 24) == 0x03u && (bus_->read32(si) & 0xFFFFFF00u) == 0x68736D00u) {  // "Smsh" ident\n            const uint32_t ring = si + 0x350u;                       // pcmBuffer\n            const uint32_t spv = bus_->read32(si + 0x10u);          // pcmSamplesPerVBlank\n            const uint32_t period = (bus_->read32(si + 0x08u) >> 24) & 0xFFu;  // pcmDmaPeriod\n            const uint32_t size = spv * period;\n            const uint32_t chan_off = (channel == 2) ? 1584u : 0u;  // B ring follows A (PCM_DMA_BUF_SIZE)\n            const uint32_t lo = ring + chan_off, hi = lo + size;\n            if (spv > 0 && spv <= 1584u && period > 0 && size <= 1584u &&\n                sad >= lo && sad + 16u > hi && sad < lo + 1584u + 64u) {\n                sad = lo + (sad - hi > 0x7FFFFFFFu ? 0u : (sad >= hi ? sad - hi : 0u));\n                if (sad + 16u > hi) sad = lo;\n            }\n        }\n    }', 'after', 'MP2K (m4a) PCM ring guard'), ('src/gba/gba_io.cpp', '    ++dma_runs_[channel];\n    dma_words_[channel] += 4;', '    {   // GBARECOMP_FIFO_DMA_LOG=<file>: binary (u32 channel, u32 sad) per burst.\n        static std::FILE* s_log = [] {\n            const char* e = std::getenv("GBARECOMP_FIFO_DMA_LOG");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_log) { uint32_t rec[2] = {static_cast<uint32_t>(channel), sad}; std::fwrite(rec, 4, 2, s_log); }\n    }\n', 'before', 'GBARECOMP_FIFO_DMA_LOG'), ('src/gba/gba_audio.cpp', '    ring_[ring_head_] = s;', '    {   // GBARECOMP_AUDIO_RAWDUMP=<file>: every mixed sample, headless too.\n        static std::FILE* s_raw = [] {\n            const char* e = std::getenv("GBARECOMP_AUDIO_RAWDUMP");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_raw) std::fwrite(&s, sizeof(s), 1, s_raw);\n    }\n', 'before', 'GBARECOMP_AUDIO_RAWDUMP'), ('src/runtime/host_window.cpp', '    auto* b = static_cast<Backend*>(impl_);\n    if (b->audio_dev == 0) return;\n', '\n    // GBARECOMP_AUDIO_DUMP=<file>: append the emulated mono S16 stream\n    // (65536 Hz, before volume / resampling) for offline crackle analysis.\n    {\n        static std::FILE* s_dump = [] {\n            const char* e = std::getenv("GBARECOMP_AUDIO_DUMP");\n            return (e && *e) ? std::fopen(e, "wb") : nullptr;\n        }();\n        if (s_dump) std::fwrite(samples, sizeof(int16_t), count, s_dump);\n    }', 'after', 'GBARECOMP_AUDIO_DUMP')]


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..')
    base = os.path.join(root, 'third_party', 'gbarecomp')
    for rel, anchor, block, pos, mark in PATCHES:
        path = os.path.join(base, rel)
        s = open(path, encoding='utf-8', newline='').read()
        if mark in s:
            print('already applied: %s (%s)' % (rel, mark)); continue
        crlf = '\r\n' in s
        if crlf: s = s.replace('\r\n', '\n')
        if anchor not in s:
            sys.exit('patch_gbarecomp: anchor not found in %s (%s) - upstream changed?' % (rel, mark))
        s = s.replace(anchor, anchor + block if pos == 'after' else block + anchor, 1)
        if crlf: s = s.replace('\n', '\r\n')
        open(path, 'w', encoding='utf-8', newline='').write(s)
        print('applied: %s (%s)' % (rel, mark))


if __name__ == '__main__':
    main()
