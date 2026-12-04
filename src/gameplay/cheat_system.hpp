#pragma once

#include <cstdint>
#include <vector>
#include <string>
#include "config/config_system.hpp"
#include "symbols/cvaos_symbols.hpp"

namespace aria::gameplay {

class CheatSystem {
public:
    static CheatSystem& Get();

    void Initialize(const aria::config::CheatsConfig& config);
    void SetConfig(const aria::config::CheatsConfig& config) { m_config = config; }
    const aria::config::CheatsConfig& GetConfig() const { return m_config; }

    // Applied every game frame boundary on EWRAM/IWRAM pointers
    void ApplyFrameCheats(uint8_t* ewram, size_t ewramSize, uint8_t* iwram, size_t iwramSize);

    // Individual Cheat Toggles
    void ToggleInfiniteHP(bool enable)     { m_config.infiniteHP = enable; }
    void ToggleInfiniteMP(bool enable)     { m_config.infiniteMP = enable; }
    void ToggleInfiniteHearts(bool enable) { m_config.infiniteHearts = enable; }
    void ToggleInvincibility(bool enable)  { m_config.invincibility = enable; }
    void ToggleOneHitKill(bool enable)     { m_config.oneHitKill = enable; }
    void SetExpMultiplier(float mult)      { m_config.expMultiplier = mult; }
    void ToggleGuaranteedSouls(bool enable){ m_config.guaranteedSouls = enable; }

    // One-shot progression grants (all souls / all equipment / full map) are
    // not here: they live in gameplay/grant_system.hpp. A cheat in this class
    // re-pins a value every frame; a grant is a single event, and the two
    // can't share a "still on?" flag without becoming ambiguous.

private:
    CheatSystem();
    ~CheatSystem() = default;

    void ApplyMaxLuck(uint8_t* ewram, size_t ewramSize, bool on);
    void ApplyInvincibility(uint8_t* ewram, size_t ewramSize, bool on);

    aria::config::CheatsConfig m_config;
    // Max LCK: the live value the pin replaced, put back when it turns off.
    bool m_luckPinned = false;
    int16_t m_realLuck = 0;
    // Invincibility: whether the 0x2000 flag was set by us (cleared again
    // when the cheat goes off; a flag the game set itself is left alone).
    bool m_invincibleSet = false;
};

} // namespace aria::gameplay
