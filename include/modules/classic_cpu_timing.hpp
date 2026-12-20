#pragma once

#include <algorithm>
#include <cstdint>

#include "modules/engine.hpp"

namespace modules {

inline constexpr uint32_t CLASSIC_LEVEL11_BOARD_TARGET_MS = 11000U;
inline constexpr uint32_t CLASSIC_LEVEL11_DELIVERY_RESERVE_MS = 250U;
inline constexpr uint32_t CLASSIC_LEVEL11_BOARD_SEARCH_MS =
    CLASSIC_LEVEL11_BOARD_TARGET_MS - CLASSIC_LEVEL11_DELIVERY_RESERVE_MS;
inline constexpr uint32_t CLASSIC_LEVEL11_BOARD_NODE_LIMIT = 67759U;

static_assert(CLASSIC_LEVEL11_BOARD_SEARCH_MS == 10750U);

// Board CPU only. Keep the search's root/depth/seed policy, but bound both
// elapsed work and nodes so local, connected, and ponder paths share one cap.
inline bool ApplyBoardClassicLevel11Cap(ThinkConfig& config, const uint32_t selectedLevel,
                                        const bool classicVariant) {
    if (!classicVariant || selectedLevel != 11U || config.continuousAnalysis || config.maxThinkMs == 0U ||
        config.maxNodes == 0U) return false;
    config.maxThinkMs = std::min(config.maxThinkMs, CLASSIC_LEVEL11_BOARD_SEARCH_MS);
    config.maxNodes = std::min(config.maxNodes, CLASSIC_LEVEL11_BOARD_NODE_LIMIT);
    return true;
}

} // namespace modules
