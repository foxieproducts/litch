#ifdef ARDUINO

#include <array>

#include "firmware/home_state_bridge.hpp"

#include "firmware/firmware_internal.hpp"
#include "modules/connection_state_publication.hpp"
#include "modules/home_state_snapshot.hpp"
#include "modules/home_state_wire_codec.hpp"
#include "modules/settings_state_wire_codec.hpp"
#include "modules/board_health_notification.hpp"
#include "modules/board_state_notification.hpp"

namespace firmware_internal {
namespace publication = modules::connection_state_publication;
namespace {

modules::HomeAssistanceRuntimeInputs AssistanceInputs(
    const FirmwareSystem& sys) {
    return {
        .menuOverlayActive = sys.menuOverlay.IsActive(),
        .quickSettingsOverlayActive = sys.quickSettingsOverlayActive,
        .gameResetHoldActive = sys.gameResetHoldActive,
        .coachingForcedHintDisplay =
            sys.beginnerModeForcedHintDisplay,
    };
}

void PublishConnectionSettingsState(modules::BleService& ble,
                                    const modules::SettingsStore& settings) {
    // A held D-pad changes color faster than a complete Settings snapshot can
    // cross a minimum-MTU link. Keep its physical pair/assignment atomic in one
    // replaceable State, without weakening the complete snapshot's authority.
    namespace wire = modules::settings_state_wire;
    publication::Single(ble, wire::LIVE_PALETTE_STATE_CODE, wire::EncodeLivePalette(settings));
    if (!publication::Settings(ble, settings)) return;
    if (ble.SupportsPieceWakeReadback()) {
        publication::Single(ble, wire::BOOT_DISPLAY_STATE_CODE,
                            wire::EncodeBootDisplayWithPieceWake(settings));
    } else {
        publication::Single(ble, wire::BOOT_DISPLAY_STATE_CODE, wire::EncodeBootDisplay(settings));
    }
    publication::Single(ble, wire::ASSISTANCE_STATE_CODE, wire::EncodeAssistance(settings));
}

} // namespace

void PublishHomeStateIfNeeded(FirmwareSystem& sys) {
    runtime::SystemContext& ctx = GetSystemContext();
    const auto home = modules::BuildHomeStateSnapshot(
        sys.stateMachine, sys.gamePersistence, sys.settings,
        sys.beginnerModeController, sys.persistenceDegradation,
        AssistanceInputs(sys));
    const auto healthSnapshot = sys.runtimeHealth.Snapshot();
    const auto progressSnapshot = runtime::GetProgressSnapshot();
    const auto healthState = modules::EncodeBoardHealthConnectionState(
        healthSnapshot, home.persistenceDegradation, progressSnapshot,
        sys.settings.IsDisabled());
    (void)sys.ble.PublishConnectionState(
        modules::ConnectionSession::RUNTIME_HEALTH_STATE_CODE,
        static_cast<uint32_t>(healthSnapshot.revision) + 1U,
        healthState.runtime.data(), healthState.runtime.size());
    publication::Single(sys.ble, modules::ConnectionSession::BOARD_HEALTH_CONTEXT_STATE_CODE,
                        healthState.context);
    PublishConnectionSettingsState(sys.ble, sys.settings);
    uint32_t lineRevision = 0U;
    std::array<uint8_t, 2U> lineState{};
    if (sys.currentGameSync.CopyLinePublication(lineRevision, lineState)) {
        (void)sys.ble.PublishConnectionState(
            modules::ConnectionSession::CURRENT_GAME_LINE_STATE_CODE,
            lineRevision, lineState.data(), lineState.size());
    }
    // Do not consume a pending bootstrap while reversible Duck selection
    // temporarily suppresses the authoritative Home projection.
    if (!modules::ShouldPublishHomeStateNotification(
            sys.gamePersistence.GetGameVariantStateSnapshot(),
            sys.stateMachine.GetPhysicalOccupancyMask(),
            sys.gamePersistence.IsInitialDuckRetirementObservation())) {
        return;
    }
    publication::Home(sys.ble, home);
    if (ctx.console == nullptr) return;
    bool force = false;
    uint32_t receipt = 0U;
    if (!sys.ble.TryBeginHomeStatePublication(force, &receipt)) {
        return;
    }
    const auto health = modules::FormatBoardHealth(
        healthSnapshot, home.persistenceDegradation, progressSnapshot,
        sys.settings.IsDisabled());
    modules::HomeStateNotificationLine line;
    (void)modules::TryPrepareHomeStatePublication(
        sys.stateMachine, sys.gamePersistence, sys.settings,
        sys.beginnerModeController, sys.persistenceDegradation,
        AssistanceInputs(sys), sys.homeStatePublisher, force, line);
    modules::WriteBoardStatePublication(*ctx.console, sys.lastBoardHealthLine,
                                        {line, health, sys.settings, force, receipt});
}

} // namespace firmware_internal

#endif
