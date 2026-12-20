#pragma once

#include <cstdint>

#include "runtime/interaction_domain_types.hpp"

namespace modules {

struct NewGameGuidanceState {
    bool active = false;
    uint64_t extraStartingSquares = 0ULL;
    uint64_t missingMiddleSquares = 0ULL;
};

// A visual hint only. It is intentionally derived from occupancy and the
// acknowledged move history; it does not authorize a move or reset.
NewGameGuidanceState EvaluateNewGameGuidance(
    const runtime::InteractionModelSnapshot& snapshot);

} // namespace modules
