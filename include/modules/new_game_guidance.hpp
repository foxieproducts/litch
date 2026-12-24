#pragma once

#include <cstdint>
#include <optional>

#include "runtime/interaction_domain_types.hpp"

namespace modules {

struct NewGameGuidanceState {
    bool active = false;
    uint64_t extraStartingSquares = 0ULL;
    uint64_t missingMiddleSquares = 0ULL;
};

// A saved-game mismatch at boot can request a fresh scan, but the boot
// snapshot itself never starts the countdown or authorizes a reset.
class NewGameRerackSequence final {
public:
    static constexpr uint64_t HOME = 0xFFFF00000000FFFFULL;
    static constexpr uint32_t HOLD_MS = 1000U;
    static constexpr uint32_t CUE_MS = 1000U;
    static constexpr uint32_t CONFIRM_MS = 500U;
    static constexpr uint32_t FADE_MS = 250U;

    void Seed(uint64_t occupancy, bool savedGameMismatch);
    bool NeedsScan() const { return phase_ == Phase::BootHome || Active(); }
    bool Observe(uint64_t occupancy, uint32_t nowMs, bool bootDisplayComplete);
    void Cancel() { phase_ = Phase::Idle; }
    bool Active() const { return phase_ == Phase::Restored; }
    bool Complete(uint32_t nowMs) const {
        return Active() && nowMs - startedMs_ >= HOLD_MS + CUE_MS;
    }
    // This is visual feedback only. The new game already owns every input.
    void Confirm(uint32_t nowMs) {
        phase_ = Phase::Confirmed;
        startedMs_ = nowMs;
    }
    std::optional<uint32_t> CueStart(uint32_t nowMs) const;

private:
    enum class Phase : uint8_t { Idle, Away, BootHome, Restored, Confirmed };
    Phase phase_ = Phase::Idle;
    uint32_t startedMs_ = 0U;
};

// A visual hint only. It is intentionally derived from occupancy and the
// acknowledged move history; it does not authorize a move or reset.
NewGameGuidanceState EvaluateNewGameGuidance(
    const runtime::InteractionModelSnapshot& snapshot);

} // namespace modules
