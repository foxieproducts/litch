#pragma once

#include "modules/edge_led_intent.hpp"
#include "modules/reset_hold_gesture_controller.hpp"

namespace modules {

struct GameResetHoldContext {
    bool menuVisualActive = false;
    bool menuOverlayActive = false;
    bool quickSettingsOverlayActive = false;
    bool textOverlayActive = false;
    bool promotionActive = false;
};

inline bool IsGameResetHoldEligible(const GameResetHoldContext& ctx) {
    return !ctx.menuVisualActive && !ctx.menuOverlayActive && !ctx.quickSettingsOverlayActive &&
           !ctx.textOverlayActive && !ctx.promotionActive;
}

// Consent progress is separate from the terminal action result. A rejected
// action must expose its existing failure cue even while both buttons stay down.
inline void ProjectGameResetHold(EdgeLedIntent& intent, const UiOwner owner,
                                 const uint32_t elapsedMs, const bool triggered,
                                 const bool rejected,
                                 const uint32_t holdMs = ResetHoldGestureControllerConfig::DEFAULT_HOLD_MS) {
    if (rejected) return;
    const uint32_t holdThresholdMs = holdMs == 0U
        ? ResetHoldGestureControllerConfig::DEFAULT_HOLD_MS : holdMs;
    intent.menuActive = true;
    intent.menuOwner = owner;
    intent.menuSelectionIndex = 0U;
    intent.menuHoldActive = true;
    intent.menuHoldFillAll = true;
    intent.menuValue01_255 = triggered || elapsedMs >= holdThresholdMs
        ? 255U : static_cast<uint8_t>((elapsedMs * 255U) / holdThresholdMs);
}

} // namespace modules
