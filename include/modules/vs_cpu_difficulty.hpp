#pragma once

#include <algorithm>
#include <cstdint>

#include "modules/engine.hpp"
#include "modules/classic_cpu_timing.hpp"

namespace modules {

enum class CpuSearchVariant : uint8_t { Classic, Duck };

#if defined(LITCH_CLASSIC_QUICK_LEVELS) && LITCH_CLASSIC_QUICK_LEVELS
inline constexpr bool CLASSIC_QUICK_LEVELS = true;
#else
inline constexpr bool CLASSIC_QUICK_LEVELS = false;
#endif

#ifndef LITCH_CLASSIC_LEVEL11_MS
#define LITCH_CLASSIC_LEVEL11_MS 60000
#endif
static_assert(LITCH_CLASSIC_LEVEL11_MS == 30000 || LITCH_CLASSIC_LEVEL11_MS == 60000,
              "Use a 30- or 60-second Classic level 11 budget");
inline constexpr uint32_t CLASSIC_LEVEL11_TARGET_MS = LITCH_CLASSIC_LEVEL11_MS;
// The worker polls its deadline and still needs to unwind and deliver its move.
inline constexpr uint32_t CLASSIC_LEVEL11_SEARCH_MS =
    CLASSIC_QUICK_LEVELS || CLASSIC_LEVEL11_TARGET_MS == 30000U
        ? CLASSIC_LEVEL11_TARGET_MS - 250U : CLASSIC_LEVEL11_TARGET_MS;
inline constexpr const char* CLASSIC_CPU_POLICY_ID = CLASSIC_QUICK_LEVELS
    ? (CLASSIC_LEVEL11_TARGET_MS == 30000U ? "classic-quick-v2-30s" : "classic-quick-v2-60s")
    : (CLASSIC_LEVEL11_TARGET_MS == 30000U ? "classic-fast-deadlines-v3-30s" : "classic-fast-deadlines-v3");

// Calibrated novice move-selection probabilities. Hint and Coach use the
// scored search result independently of the CPU's sampled playing move.
inline constexpr uint8_t QuickClassicRandomMovePercent(const uint8_t level) {
    constexpr uint8_t byLevel[] = {0, 52, 27, 39, 34, 29, 21, 17, 14, 10, 8, 0};
    return CLASSIC_QUICK_LEVELS && level <= 11U ? byLevel[level] : 0U;
}

inline ThinkConfig MakeThinkConfigForVsCpuLevel(const uint32_t vsCpuLevel,
                                                const uint32_t rngSeed,
                                                const CpuSearchVariant variant = CpuSearchVariant::Classic) {
    const uint8_t lvl = static_cast<uint8_t>(std::clamp<uint32_t>(vsCpuLevel, 0u, 11u));

    // Shipped Classic and Duck profiles.
    static constexpr uint32_t NODE_MAX_BY_LEVEL[12] = {
        0U, 256U, 4096U, 180000U, 210000U, 225000U,
        300000U, 360000U, 540000U, 810000U, 1200000U, 1800000U,
    };

    static constexpr uint32_t DEPTH_MAX_BY_LEVEL[12] = {
        0U,
        1U,
        2U,
        4U,
        6U,
        7U,
        8U,
        9U,
        11U,
        12U,
        14U,
        16U,
    };

    static constexpr uint32_t THINK_MS_MAX_BY_LEVEL[12] = {
        0U, 900U, 900U, 900U, 2000U, 4000U,
        7000U, 10000U, 15000U, 25000U, 40000U, 60000U,
    };

    ThinkConfig cfg;
    cfg.difficulty = lvl;
    cfg.maxThinkMs = THINK_MS_MAX_BY_LEVEL[lvl];
    cfg.rngSeed = rngSeed;
    cfg.maxNodes = NODE_MAX_BY_LEVEL[lvl];
    cfg.maxDepth = DEPTH_MAX_BY_LEVEL[lvl];
    if (variant == CpuSearchVariant::Classic) {
        cfg.quickClassicProfile = CLASSIC_QUICK_LEVELS;
        if (CLASSIC_QUICK_LEVELS && lvl >= 1U && lvl <= 10U) {
            const bool onePly = lvl <= 2U;
            cfg.maxDepth = onePly ? 1U : 2U;
            cfg.maxNodes = onePly ? 256U : 4096U;
            cfg.maxThinkMs = onePly ? 100U : 300U;
        } else if (lvl == 11U) {
            cfg.maxThinkMs = CLASSIC_LEVEL11_SEARCH_MS;
        } else if (lvl >= 3U && lvl <= 10U) {
            cfg.maxThinkMs = cfg.maxThinkMs * 7U / 10U;
        }
    } else if (lvl >= 1U && lvl <= 2U) {
        cfg.maxNodes = 180000U;
        cfg.maxDepth = 3U;
    }
    cfg.firstRootNodeReserve = static_cast<uint16_t>(std::min<uint32_t>(16384U, cfg.maxNodes));
    return cfg;
}

inline ThinkConfig MakeThinkConfigForVsCpuTurn(const uint32_t vsCpuLevel,
                                               const uint32_t completedTurns,
                                               const uint32_t rngSeed,
                                               const CpuSearchVariant variant = CpuSearchVariant::Classic) {
    const uint32_t level = std::min<uint32_t>(vsCpuLevel, 11U);
    if (CLASSIC_QUICK_LEVELS && variant == CpuSearchVariant::Classic)
        return MakeThinkConfigForVsCpuLevel(level, rngSeed, variant);
    // Three CPU turns: start with competent analyzed work and reach the selected
    // profile on turn three. Every level keeps its best completed decision.
    const uint32_t openingLevel = level <= 3U ? level
        : 3U + ((level - 3U) * std::min<uint32_t>(completedTurns, 2U)) / 2U;
    ThinkConfig config = MakeThinkConfigForVsCpuLevel(openingLevel, rngSeed, variant);
    // The ramp reduces search work, while the selected level owns the time bound.
    config.maxThinkMs = MakeThinkConfigForVsCpuLevel(level, rngSeed, variant).maxThinkMs;
    return config;
}

} // namespace modules
