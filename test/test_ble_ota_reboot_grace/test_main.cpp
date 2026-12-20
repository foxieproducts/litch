#include <cstdio>

#include "modules/board_led_frame.hpp"
#include "modules/ble_ota_reboot_grace.hpp"
#include "modules/ota_led_presentation.hpp"

namespace {

bool Expect(const bool condition, const char* const message) {
    if (!condition) {
        std::printf("FAIL: %s\n", message);
        return false;
    }
    return true;
}

bool TestRebootWaitsForBoundedNotifyGrace() {
    constexpr uint32_t armedAtMs = 1000U;
    return Expect(!modules::IsBleOtaRebootGraceElapsed(
                      armedAtMs +
                          modules::BLE_OTA_REBOOT_NOTIFY_GRACE_MS - 1U,
                      armedAtMs),
                  "reboot waits for the full notification grace") &&
           Expect(modules::IsBleOtaRebootGraceElapsed(
                      armedAtMs + modules::BLE_OTA_REBOOT_NOTIFY_GRACE_MS,
                      armedAtMs),
                  "reboot proceeds when the notification grace elapses");
}

bool TestRebootGraceHandlesMillisWrap() {
    constexpr uint32_t armedAtMs = 0xFFFFFF00U;
    const uint32_t readyAtMs =
        armedAtMs + modules::BLE_OTA_REBOOT_NOTIFY_GRACE_MS;
    return Expect(modules::IsBleOtaRebootGraceElapsed(readyAtMs, armedAtMs),
                  "notification grace is wrap-safe");
}

bool TestSuccessPresentationBoundaries() {
    modules::OtaLedFeedback feedback{};
    const auto phase = [&](uint32_t now) {
        return modules::ProjectOtaSuccessPresentation({true, 100U}, feedback, 1U, now);
    };
    constexpr uint32_t start = 0xFFFFFF00U;
    if (!Expect(phase(start).phase == modules::OtaLedPhase::Green &&
                !modules::OtaSuccessFrameReady(feedback, start + 2999U, start) &&
                modules::OtaSuccessFrameReady(feedback, start + 3000U, start),
                "unrendered success waits for output or bounded fallback")) return false;
    feedback.NoteFrame(modules::OtaLedPhase::Green, start);
    return Expect(phase(start - 1U).phase == modules::OtaLedPhase::Green,
                  "a receipt newer than the sampled clock cannot skip the hold") &&
           Expect(phase(start + 499U).phase == modules::OtaLedPhase::Green,
                  "green holds through rollover") &&
           Expect(phase(start + 500U).phase == modules::OtaLedPhase::Fade &&
                  phase(start + 650U).level256 == 128U,
                  "fade begins at 500ms and reaches half at 650ms") &&
           Expect(phase(start + 799U).phase == modules::OtaLedPhase::Fade &&
                  phase(start + 800U).phase == modules::OtaLedPhase::Dark,
                  "dark begins after the complete fade") &&
           Expect(!modules::OtaSuccessFrameReady(feedback, start + 800U, start),
                  "dark projection alone cannot permit reboot") &&
           (feedback.NoteFrame(modules::OtaLedPhase::Dark, start + 800U), true) &&
           Expect(modules::OtaSuccessFrameReady(feedback, start + 800U, start),
                  "completed dark frame permits reboot");
}

bool AnyBoardLed(const modules::BoardLedFrame& frame) {
    for (const auto& square : frame) {
        if (square.left.r || square.left.g || square.left.b ||
            square.top.r || square.top.g || square.top.b ||
            square.right.r || square.right.g || square.right.b ||
            square.bottom.r || square.bottom.g || square.bottom.b) return true;
    }
    return false;
}

bool AnyPhysicalLed(const hardware::PhysicalLedFrame& frame) {
    for (const auto& led : frame) {
        if (led.r || led.g || led.b) return true;
    }
    return false;
}

bool OnlyGreenPhysicalLeds(const hardware::PhysicalLedFrame& frame,
                           const uint8_t expectedLevel) {
    bool found = false;
    for (const auto& led : frame) {
        if (led.r || led.g || led.b) {
            if (led.r != 0U || led.b != 0U || led.g != expectedLevel) return false;
            found = true;
        }
    }
    return found;
}

bool TestFinalizedSuccessUsesGreenHoldAndFade() {
    const auto streaming = modules::ProjectOtaLedPresentation(
        true, false, false, 100U);
    if (!Expect(streaming.active && streaming.phase == modules::OtaLedPhase::Progress,
                "full byte progress before finalization remains progress, not green")) return false;

    auto finalized = modules::ProjectOtaLedPresentation(false, false, true, 100U);
    modules::OtaLedFeedback feedback{};
    auto green = modules::ProjectOtaSuccessPresentation(finalized, feedback, 1U, 1000U);
    hardware::PhysicalLedFrame physical{};
    modules::ApplyOtaPhysicalStatusPresentation(
        green, hardware::BoardRevision::V3_3S3, physical);
    if (!Expect(green.phase == modules::OtaLedPhase::Green &&
                AnyPhysicalLed(physical) && OnlyGreenPhysicalLeds(physical, 255U),
                "finalized success reaches physical status LEDs in green")) return false;

    feedback.NoteFrame(modules::OtaLedPhase::Green, 1000U);
    auto fade = modules::ProjectOtaSuccessPresentation(finalized, feedback, 1U, 1650U);
    physical = {};
    modules::ApplyOtaPhysicalStatusPresentation(
        fade, hardware::BoardRevision::V3_3S3, physical);
    if (!Expect(fade.phase == modules::OtaLedPhase::Fade && fade.level256 == 128U &&
                AnyPhysicalLed(physical) && OnlyGreenPhysicalLeds(physical, 128U),
                "success fades through the production physical LED renderer")) return false;

    auto dark = modules::ProjectOtaSuccessPresentation(finalized, feedback, 1U, 1800U);
    physical = {};
    modules::ApplyOtaPhysicalStatusPresentation(
        dark, hardware::BoardRevision::V3_3S3, physical);
    return Expect(dark.phase == modules::OtaLedPhase::Dark &&
                  !AnyPhysicalLed(physical),
                  "success presentation becomes dark after the complete fade");
}

bool TestReconnectGraceAndResumeContinuity() {
    modules::OtaLedReconnectContinuity continuity{};
    constexpr uint32_t disconnectedAt = 0xFFFFFF00U;
    continuity.NoteDisconnect(58U, disconnectedAt);
    auto duringGrace = modules::ProjectOtaReconnectContinuityPresentation(
        {false, 0U}, continuity,
        disconnectedAt + modules::OTA_LED_RESUME_GRACE_MS - 1U);
    if (!Expect(duringGrace.active && duringGrace.percent == 58U &&
                duringGrace.phase == modules::OtaLedPhase::Progress,
                "disconnect holds progress as progress presentation through grace")) return false;
    if (!Expect(!continuity.ShouldDisplay(
                    disconnectedAt + modules::OTA_LED_RESUME_GRACE_MS),
                "unresumed disconnect expires at the bounded grace")) return false;

    const uint32_t resumeAt = disconnectedAt + 5000U;
    if (!Expect(continuity.ConfirmBegin(true, 55U, resumeAt),
                "only a confirmed resume inside grace keeps the display floor")) return false;
    auto catchingUp = modules::ProjectOtaReconnectContinuityPresentation(
        {true, 56U}, continuity, resumeAt + modules::OTA_LED_RESUME_GRACE_MS + 1U);
    if (!Expect(catchingUp.active && catchingUp.percent == 58U &&
                catchingUp.phase == modules::OtaLedPhase::Progress,
                "confirmed resume keeps prior progress while receiver catches up")) return false;
    continuity.NoteProgress(57U);
    if (!Expect(continuity.ShouldDisplay(resumeAt + 10U) &&
                continuity.DisplayPercent(57U, resumeAt + 10U) == 58U,
                "catch-up below the displayed floor remains continuous")) return false;
    continuity.NoteProgress(58U);
    if (!Expect(!continuity.ShouldDisplay(resumeAt + 11U) &&
                continuity.DisplayPercent(58U, resumeAt + 11U) == 58U,
                "continuity state retires when confirmed progress catches up")) return false;

    continuity.NoteDisconnect(61U, resumeAt + 20U);
    if (!Expect(!continuity.ConfirmBegin(false, 0U, resumeAt + 21U) &&
                !continuity.ShouldDisplay(resumeAt + 21U),
                "fresh zero-start Begin clears stale disconnect progress")) return false;
    continuity.NoteDisconnect(61U, resumeAt + 30U);
    if (!Expect(!continuity.ConfirmBegin(
                    true, 55U,
                    resumeAt + 30U + modules::OTA_LED_RESUME_GRACE_MS),
                "resume after expiry cannot retain stale progress")) return false;

    continuity.NoteDisconnect(61U, resumeAt + 100U);
    auto expiredPresentation = modules::ProjectOtaReconnectContinuityPresentation(
        {false, 0U}, continuity,
        resumeAt + 100U + modules::OTA_LED_RESUME_GRACE_MS);
    return Expect(!expiredPresentation.active && expiredPresentation.percent == 0U,
                  "expiry returns ownership to the ordinary scene without stale green");
}

bool TestTwentyRepeatedInterruptedResumes() {
    modules::OtaLedReconnectContinuity continuity{};
    uint32_t nowMs = 1000U;
    uint8_t visiblePercent = 30U;
    for (unsigned attempt = 0U; attempt < 20U; ++attempt) {
        continuity.NoteDisconnect(visiblePercent, nowMs);
        if (!Expect(continuity.ShouldDisplay(nowMs + 100U),
                    "each drop enters the reconnect presentation grace")) return false;
        if (!Expect(continuity.ConfirmBegin(
                        true, static_cast<uint8_t>(visiblePercent - 1U), nowMs + 100U),
                    "each accepted resumed Begin preserves the previous display")) return false;
        const auto resumed = modules::ProjectOtaReconnectContinuityPresentation(
            {true, static_cast<uint8_t>(visiblePercent - 1U)},
            continuity, nowMs + 101U);
        if (!Expect(resumed.active && resumed.percent == visiblePercent &&
                    resumed.phase == modules::OtaLedPhase::Progress,
                    "each retry remains forward-only while catching up")) return false;
        continuity.NoteProgress(visiblePercent);
        visiblePercent = static_cast<uint8_t>(visiblePercent + 1U);
        nowMs += 1000U;
    }
    return Expect(visiblePercent == 50U && !continuity.ShouldDisplay(nowMs),
                  "twenty successful interruptions retire without stale state");
}

bool TestReconnectPresentationReachesLedRenderers() {
    modules::OtaLedReconnectContinuity continuity{};
    continuity.NoteDisconnect(42U, 100U);
    auto presentation = modules::ProjectOtaReconnectContinuityPresentation(
        {false, 0U}, continuity, 101U);
    modules::BoardLedFrame board{};
    modules::ComposeOtaLedPresentation(presentation, board);
    hardware::PhysicalLedFrame physical{};
    modules::ApplyOtaPhysicalStatusPresentation(
        presentation, hardware::BoardRevision::V3_3S3, physical);
    return Expect(presentation.active && presentation.percent == 42U &&
                  AnyBoardLed(board) && AnyPhysicalLed(physical),
                  "held progress stays on the production board and physical LED render paths");
}

} // namespace

int main() {
    if (!TestRebootWaitsForBoundedNotifyGrace() ||
        !TestRebootGraceHandlesMillisWrap() || !TestSuccessPresentationBoundaries() ||
        !TestReconnectGraceAndResumeContinuity() ||
        !TestTwentyRepeatedInterruptedResumes() ||
        !TestReconnectPresentationReachesLedRenderers() ||
        !TestFinalizedSuccessUsesGreenHoldAndFade()) {
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
