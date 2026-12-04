#include "gameplay/cheat_system.hpp"
#include "gameplay/qol_system.hpp"
#include <cstring>
#include <iostream>

namespace aria::gameplay {

using namespace aria::symbols::cvaos_us;

CheatSystem& CheatSystem::Get() {
    static CheatSystem instance;
    return instance;
}

CheatSystem::CheatSystem() = default;

void CheatSystem::Initialize(const aria::config::CheatsConfig& config) {
    m_config = config;
}

// Max LCK. The game keeps two LCK values: baseStats[3] in the save block
// (EWRAM+0x13288, grows +1 per level) and the live currentStats[3]
// (EWRAM+0x131F8, s16), which sub_08021FA4 rebuilds from base + equipment
// only on equipment/room changes -- not every frame. Everything that reads
// Luck (status screen, soul/item drop rolls) reads the live value, so pinning
// that one each frame gives max Luck without ever writing the save: turning
// the cheat off puts the real value back.
void CheatSystem::ApplyMaxLuck(uint8_t* ewram, size_t ewramSize, bool on) {
    constexpr int16_t kMaxLuck = 999;  // the status screen shows three digits
    const uint32_t off = qol_offsets::kPlayerLuckStat;
    if (!ewram || off + sizeof(int16_t) > ewramSize) return;
    int16_t live = 0;
    std::memcpy(&live, ewram + off, sizeof(live));
    if (!on) {
        // Restore only if nothing rebuilt the value meanwhile.
        if (m_luckPinned && live == kMaxLuck)
            std::memcpy(ewram + off, &m_realLuck, sizeof(m_realLuck));
        m_luckPinned = false;
        return;
    }
    // Same plausibility band as the HP/MP pins: an implausible value means
    // the player block isn't loaded (title screen) -- leave it alone.
    if (live < 0 || live > 9999) return;
    if (live != kMaxLuck) m_realLuck = live;  // latest value the game computed
    m_luckPinned = true;
    std::memcpy(ewram + off, &kMaxLuck, sizeof(kMaxLuck));
}

// Invincibility: unk_13260 bit 0x2000 (EWRAM+0x13260). The player damage
// routine checks it right before subtracting HP and, when set, plays the
// guard sound and returns (code_080211F0.c:406-411) -- no damage, no knockback
// death. The word lives in the save block, so the bit is cleared again as
// soon as the cheat is turned off (only if it was this cheat that set it).
void CheatSystem::ApplyInvincibility(uint8_t* ewram, size_t ewramSize, bool on) {
    constexpr uint32_t kFlagsOffset = 0x13260;
    constexpr uint32_t kInvincible = 0x2000;
    if (!ewram || kFlagsOffset + sizeof(uint32_t) > ewramSize) return;
    uint32_t flags = 0;
    std::memcpy(&flags, ewram + kFlagsOffset, sizeof(flags));
    if (on) {
        // Same gate as the HP/MP pins: only once a save is loaded (a sane
        // maxHP at EWRAM+0x1327E), never on the title screen.
        uint16_t maxHp = 0;
        std::memcpy(&maxHp, ewram + 0x1327E, sizeof(maxHp));
        if (maxHp == 0 || maxHp > 9999) return;
        if (!(flags & kInvincible)) {
            flags |= kInvincible;
            std::memcpy(ewram + kFlagsOffset, &flags, sizeof(flags));
        }
        m_invincibleSet = true;
    } else if (m_invincibleSet) {
        flags &= ~kInvincible;
        std::memcpy(ewram + kFlagsOffset, &flags, sizeof(flags));
        m_invincibleSet = false;
    }
}

void CheatSystem::ApplyFrameCheats(uint8_t* ewram, size_t ewramSize, uint8_t* /*iwram*/, size_t /*iwramSize*/) {
    if (!ewram || ewramSize < 0x40000) {
        return;
    }
    ApplyMaxLuck(ewram, ewramSize, m_config.enableCheats && m_config.maxLuck);
    ApplyInvincibility(ewram, ewramSize, m_config.enableCheats && m_config.invincibility);
    if (!m_config.enableCheats) {
        return;
    }

    // Offset relative to EWRAM_BASE (0x02000000)
    uint32_t playerBase = ADDR_PLAYER_ENTITY - symbols::EWRAM_BASE;
    if (playerBase + 0x38 > ewramSize) return;

    uint8_t* playerPtr = ewram + playerBase;

    // Plausibility gate: this address is reverse-engineered against this
    // exact game (see symbols/cvaos_symbols.hpp) but is still a single,
    // unverified cross-reference, and a write here lands in memory the
    // runtime flushes straight to the player's real .sav file. A max stat
    // outside a sane band, or a current value that already exceeds it,
    // means the struct isn't where this build expects it to be right now
    // (a different save slot layout, an unexpected game state, a future
    // ROM revision) -- in which case every write below must stay a no-op
    // rather than clobber whatever actually lives at this address.
    auto plausible = [](uint16_t current, uint16_t max) {
        return max > 0 && max <= 9999 && current <= max;
    };

    // Infinite HP
    if (m_config.infiniteHP) {
        auto maxHp = *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::MAX_HP);
        auto curHp = *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::HP);
        if (plausible(curHp, maxHp)) {
            *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::HP) = maxHp;
        }
    }

    // Infinite MP
    if (m_config.infiniteMP) {
        auto maxMp = *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::MAX_MP);
        auto curMp = *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::MP);
        if (plausible(curMp, maxMp)) {
            *reinterpret_cast<uint16_t*>(playerPtr + PlayerOffsets::MP) = maxMp;
        }
    }

    // One-Hit Kill: clamps all active enemy HP to 1 so the next hit defeats them
    if (m_config.oneHitKill) {
        constexpr uint32_t kEntityArrayBase = 0x004E4;
        constexpr size_t kEntitySize = 0x84;
        constexpr size_t kEntityCount = 0xE0;
        for (size_t i = 1; i < kEntityCount; ++i) {
            uint32_t offset = kEntityArrayBase + i * kEntitySize;
            if (offset + kEntitySize > ewramSize) break;
            uint8_t* entity = ewram + offset;
            uint32_t updateFunc = *reinterpret_cast<uint32_t*>(entity + 0x00);
            if (updateFunc == 0) continue; // Inactive entity
            uint8_t enemyId = entity[0x36];
            if (enemyId >= 1 && enemyId <= 120) {
                uint16_t* enemyHp = reinterpret_cast<uint16_t*>(entity + 0x2E);
                if (*enemyHp > 1) {
                    *enemyHp = 1;
                }
            }
        }
    }
}

} // namespace aria::gameplay
