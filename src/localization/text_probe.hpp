#pragma once
// Phase-0 localization probe: records which recompiled functions touch the
// game's string table so we can map every on-screen text path before building
// the Chinese overlay. Observation only -- never writes guest state.
//
// Enabled only when a file named "text_probe.flag" exists next to the exe.
// Output: "text_capture.log" next to the exe.

#include <cstdint>
#include <filesystem>
#include <vector>

namespace aria::loc {

void TextProbeInit(const std::filesystem::path& exeDir,
                   const std::vector<uint8_t>* rom);

bool TextProbeEnabled();

// Call from the function-entry hook. R = guest r0..r15.
void TextProbeOnEntry(uint32_t entryPc, const uint32_t* R, uint64_t frame,
                      const uint8_t* ewram, size_t ewramSize);

}  // namespace aria::loc
