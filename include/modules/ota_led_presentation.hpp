#pragma once

#include <array>
#include <cstdint>

#include "hardware/board_led_output_mapping.hpp"
#include "modules/rgb.hpp"

namespace modules {

inline constexpr uint32_t OTA_LED_GREEN_HOLD_MS = 500U;
inline constexpr uint32_t OTA_LED_FADE_MS = 300U;
inline constexpr uint32_t OTA_LED_RENDER_FALLBACK_MS = 3000U;

enum class OtaLedPhase : uint8_t { Progress, Green, Fade, Dark };

// Mirrors the app's 25-second same-owner reconnect wait plus a 3-second
// verification margin for the next Begin response.
inline constexpr uint32_t OTA_LED_RESUME_GRACE_MS = 28000U;

enum class OtaLedReconnectPhase : uint8_t { None, WaitingForResume, CatchingUp };

// Presentation continuity only. It never participates in transfer admission,
// transaction state, or image activation.
struct OtaLedReconnectContinuity {
    OtaLedReconnectPhase phase = OtaLedReconnectPhase::None;
    uint8_t heldPercent = 0U;
    uint32_t disconnectedAtMs = 0U;

    void Reset() { *this = {}; }

    void NoteDisconnect(const uint8_t percent, const uint32_t nowMs) {
        phase = OtaLedReconnectPhase::WaitingForResume;
        heldPercent = percent > 100U ? 100U : percent;
        disconnectedAtMs = nowMs;
    }

    bool ConfirmBegin(const bool resumed, const uint8_t percent,
                      const uint32_t nowMs) {
        if (!resumed || phase != OtaLedReconnectPhase::WaitingForResume ||
            static_cast<uint32_t>(nowMs - disconnectedAtMs) >=
                OTA_LED_RESUME_GRACE_MS) {
            Reset();
            return false;
        }
        const uint8_t boundedPercent = percent > 100U ? 100U : percent;
        heldPercent = boundedPercent > heldPercent ? boundedPercent : heldPercent;
        if (boundedPercent >= heldPercent) {
            Reset();
            return false;
        }
        phase = OtaLedReconnectPhase::CatchingUp;
        return true;
    }

    void NoteProgress(const uint8_t percent) {
        if (phase == OtaLedReconnectPhase::CatchingUp && percent >= heldPercent) {
            Reset();
        }
    }

    bool ShouldDisplay(const uint32_t nowMs) const {
        if (phase == OtaLedReconnectPhase::CatchingUp) return true;
        return phase == OtaLedReconnectPhase::WaitingForResume &&
               static_cast<uint32_t>(nowMs - disconnectedAtMs) <
                   OTA_LED_RESUME_GRACE_MS;
    }

    uint8_t DisplayPercent(const uint8_t currentPercent, const uint32_t nowMs) const {
        const uint8_t boundedPercent = currentPercent > 100U ? 100U : currentPercent;
        if (!ShouldDisplay(nowMs)) return boundedPercent;
        return heldPercent > boundedPercent ? heldPercent : boundedPercent;
    }
};

// Main-task state updated from completed LED receipts.
struct OtaLedFeedback {
    uint32_t greenAtMs = 0U;
    bool greenRendered = false;
    bool darkRendered = false;

    void Reset() {
        *this = {};
    }

    void NoteFrame(const OtaLedPhase phase, const uint32_t nowMs) {
        if (phase == OtaLedPhase::Green && !greenRendered) {
            greenAtMs = nowMs;
            greenRendered = true;
        } else if (phase == OtaLedPhase::Dark && greenRendered) {
            darkRendered = true;
        }
    }
};

// A projection of the BLE transaction owner, not another update lifecycle.
struct OtaLedPresentation {
    bool active = false;
    uint8_t percent = 0U;
    OtaLedPhase phase = OtaLedPhase::Progress;
    uint16_t level256 = 0U;
    uint32_t generation = 0U;
};

inline OtaLedPresentation ProjectOtaReconnectContinuityPresentation(
    OtaLedPresentation presentation, const OtaLedReconnectContinuity& continuity,
    const uint32_t nowMs) {
    if (!continuity.ShouldDisplay(nowMs)) return presentation;
    presentation.active = true;
    presentation.percent = continuity.DisplayPercent(presentation.percent, nowMs);
    presentation.phase = OtaLedPhase::Progress;
    presentation.level256 = 0U;
    return presentation;
}

inline OtaLedPresentation ProjectOtaSuccessPresentation(OtaLedPresentation presentation,
    const OtaLedFeedback& feedback, const uint32_t generation, const uint32_t nowMs) {
    presentation.generation = generation;
    presentation.phase = OtaLedPhase::Green;
    presentation.level256 = 256U;
    if (!feedback.greenRendered) return presentation;
    const uint32_t elapsed = nowMs - feedback.greenAtMs;
    // A receipt may have completed just after the caller sampled the clock.
    if (static_cast<int32_t>(elapsed) < 0) return presentation;
    if (elapsed < OTA_LED_GREEN_HOLD_MS) return presentation;
    const uint32_t fadeElapsed = elapsed - OTA_LED_GREEN_HOLD_MS;
    if (fadeElapsed >= OTA_LED_FADE_MS) {
        presentation.phase = OtaLedPhase::Dark;
        presentation.level256 = 0U;
    } else {
        presentation.phase = OtaLedPhase::Fade;
        presentation.level256 = static_cast<uint16_t>(
            (OTA_LED_FADE_MS - fadeElapsed) * 256U / OTA_LED_FADE_MS);
    }
    return presentation;
}

inline bool OtaSuccessFrameReady(const OtaLedFeedback& feedback,
                                  const uint32_t nowMs, const uint32_t finalizedAtMs) {
    if (feedback.darkRendered) return true;
    const uint32_t elapsed = nowMs - (feedback.greenRendered ? feedback.greenAtMs : finalizedAtMs);
    return static_cast<int32_t>(elapsed) >= 0 && elapsed >= OTA_LED_RENDER_FALLBACK_MS;
}

inline constexpr uint32_t OTA_LED_REFRESH_MS = 200U;
inline constexpr uint16_t OTA_LED_MINIMUM_SCALE256 = 32U;

constexpr uint16_t OtaLedBrightnessScale(const uint16_t requestedScale) {
    return requestedScale < OTA_LED_MINIMUM_SCALE256
               ? OTA_LED_MINIMUM_SCALE256 : requestedScale;
}

constexpr OtaLedPresentation ProjectOtaLedPresentation(
    const bool transactionActive, const bool simulated,
    const bool rebootPending, const uint8_t percent) {
    return {!simulated && (transactionActive || rebootPending),
            static_cast<uint8_t>(percent > 100U ? 100U : percent)};
}

inline constexpr uint32_t OTA_LED_FINALIZATION_REFRESH_MS = 20U;
inline constexpr uint32_t BULK_LED_REFRESH_MS = 100U;

constexpr uint32_t OtaLedRefreshMs(const OtaLedPresentation presentation) {
    // The settings worker yields each flash access to a completed LED frame.
    // Once image bytes are complete, the faster cadence lets its durable
    // snapshot finish inside OTA's bounded persistence gate.
    return presentation.active && (presentation.percent >= 100U ||
                                   presentation.phase != OtaLedPhase::Progress)
        ? OTA_LED_FINALIZATION_REFRESH_MS : OTA_LED_REFRESH_MS;
}

constexpr uint32_t RuntimeLedRefreshMs(const OtaLedPresentation ota,
    const bool bulk, const uint32_t normalMs, const bool otaInProgress = false) {
    return ota.active ? OtaLedRefreshMs(ota)
        : bulk ? BULK_LED_REFRESH_MS
        : otaInProgress ? OtaLedRefreshMs(ota) : normalMs;
}

// Mandatory update feedback ignores cosmetic animation and orientation
// settings. Callers map the semantic board once, add fixed-physical status
// progress, and apply the conservative power/RMT exclusion policy.
void ComposeOtaLedPresentation(
    OtaLedPresentation presentation, BoardLedFrame& board);

void ApplyOtaPhysicalStatusPresentation(
    OtaLedPresentation presentation, hardware::BoardRevision revision,
    hardware::PhysicalLedFrame& physical);

} // namespace modules
