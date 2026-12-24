#include "modules/game_persistence_coordinator.hpp"

#include "fxc/millis.hpp"
#include "modules/edge_led_cue.hpp"
#include "modules/first_player_migration.hpp"
#include "modules/initial_fen.hpp"
#include "runtime/game_state_machine.hpp"
#include "runtime/square_mapping.hpp"

#include <string_view>

namespace modules {
namespace {
// Both modes respect physical rotation. Only Play applies the selected player end.
uint64_t MapBetweenPlayAndCraft(const SettingsStore& settings, uint64_t occupancy) {
    return runtime::MapSquareMask(occupancy, first_player_migration::ReadFirstPlayerIsP2FromDoc(settings.Doc()));
}
} // namespace
bool GamePersistenceCoordinator::TryBeginLitchcraftPresentation(
    const LitchcraftSession::PresentationAccess access) {
    if (access == LitchcraftSession::PresentationAccess::None ||
        m_litchcraftPresentationLease != 0U ||
        m_litchcraftPresentationAdmission.begin == nullptr) return true;
    m_litchcraftPresentationLease = m_litchcraftPresentationAdmission.begin(
        m_litchcraftPresentationAdmission.context, access);
    return m_litchcraftPresentationLease != 0U;
}

bool GamePersistenceCoordinator::TryBeginLitchcraftOrdered(const uint8_t opcode,
    const uint8_t* const bytes, const size_t size, const bool runtimeEligible) {
    if (!runtimeEligible) return true; // existing wrapper refuses without mutation
    if (!TryBeginLitchcraftPresentation(m_litchcraft.OrderedPresentationAccess(opcode)))
        return false;
    if (!m_litchcraft.OrderedWaitsForPresentedFrame(opcode, bytes, size)) return true;
    EndLitchcraftPresentation();
    return false;
}

bool GamePersistenceCoordinator::TryBeginLitchcraftPacket(
    const uint8_t* const bytes, const size_t size) {
    if (!TryBeginLitchcraftPresentation(m_litchcraft.PacketPresentationAccess(bytes, size)))
        return false;
    if (!m_litchcraft.PacketWaitsForPresentedFrame(bytes, size)) return true;
    EndLitchcraftPresentation();
    return false;
}

void GamePersistenceCoordinator::EndLitchcraftPresentation() {
    EndLitchcraftPresentation(m_litchcraftPresentationLease);
}

void GamePersistenceCoordinator::EndLitchcraftPresentation(const uint32_t lease) {
    if (lease == 0U || lease != m_litchcraftPresentationLease) return;
    m_litchcraftPresentationLease = 0U;
    if (lease != 0U && m_litchcraftPresentationAdmission.end != nullptr)
        m_litchcraftPresentationAdmission.end(m_litchcraftPresentationAdmission.context, lease);
}

ControlCoordinatorResult GamePersistenceCoordinator::AdmitControlStartOnlyMutation(
    const char* const canonicalKey) {
    const auto result = CheckControlStartOnlyGate(canonicalKey);
    const std::string_view key = canonicalKey == nullptr ? "" : canonicalKey;
    const bool occupiedBrush = result == ControlCoordinatorResult::Busy &&
        m_litchcraft.IsActive() && m_litchcraft.Occupancy() != 0ULL &&
        (key == "BOARD_ROTATE" || key == "GAME_FIRST_PLAYER");
    if (result == ControlCoordinatorResult::NotAtStart || occupiedBrush) {
        m_occupiedBoardFeedbackPending = true;
    }
    return result;
}

bool GamePersistenceCoordinator::IsLitchcraftEntryContextEligible(
    const bool requireEmptyBoard) const {
    // Empty/fresh setup is eligible, including its normal missing-piece cues.
    // Clock/history/FEN protect a running or resumable game even at idle input.
    return !GuidedResumeActive() &&
           m_stateMachine.GetChessInteractionModel().board.valid &&
           (!requireEmptyBoard ||
            m_stateMachine.GetPhysicalOccupancyMask() == 0ULL) &&
           IsAnyInitialFen(GetAuthoritativeFen()) && !HasUndoHistory() &&
           m_stateMachine.GetMovedSquaresMask() == 0U &&
           !m_gameClock.IsRunning() && !m_gameClock.IsPaused() && !m_clockSessionStarted &&
           !m_hintThinking && !m_vsCpuThinking &&
           !(UsesAsyncThinkWorker() && ThinkWorker().IsActive()) &&
           !m_stateMachine.IsCpuThinkingActive() && !m_stateMachine.HasQueuedCpuMove() &&
           !m_stateMachine.IsHumanPieceInHand() && !m_stateMachine.IsMoveSettlingActive() &&
           !m_stateMachine.IsPromotionActive() && !m_stateMachine.IsUndoPromptActive() &&
           !m_stateMachine.IsKingQueenSwapPromptActive() &&
           !m_stateMachine.IsDuckRelocationActive() && !HasPendingUndoCommand() &&
           !m_boardSettingsActive && !HasClockTerminalOutcome();
}
bool GamePersistenceCoordinator::CanEnterLitchcraft() const {
    return IsLitchcraftEntryContextEligible(true);
}
bool GamePersistenceCoordinator::CanEnterLitchcraftFromBoardControls() const {
    using guided_resume::Phase;
    return m_runtimeHealthClocksAllowed && m_stateMachine.GetChessInteractionModel().board.valid &&
           m_stateMachine.GetPhysicalOccupancyMask() == 0U && !m_boardSettingsActive &&
           !m_litchcraft.IsInitialStoreModePending() && !m_stateMachine.IsPromotionActive() &&
           !m_stateMachine.IsUndoPromptActive() && !m_stateMachine.IsKingQueenSwapPromptActive() &&
           !HasPendingUndoCommand() && m_heldDiscard == HeldDiscard::None &&
           (m_guidedPhase == Phase::Idle || m_guidedPhase == Phase::Committed ||
            m_guidedPhase == Phase::Setup || m_guidedPhase == Phase::Reconcile);
}
void GamePersistenceCoordinator::BeginPhysicalResetHold() {
    m_rerack.Cancel();
    m_resetHoldOccupancy = m_stateMachine.GetPhysicalOccupancyMask();
    m_resetHoldHasSample = false;
}
bool GamePersistenceCoordinator::PhysicalResetHoldMatches() const {
    return m_runtimeHealthClocksAllowed && m_resetHoldOccupancy != 0U && m_resetHoldHasSample &&
           fxc::Millis() - m_resetHoldSampleMs <= 500U &&
           m_stateMachine.GetPhysicalOccupancyMask() == m_resetHoldOccupancy;
}
void GamePersistenceCoordinator::ObservePhysicalChordScan(uint64_t occupancy) {
    m_litchcraft.ObserveModeChordOccupancy(occupancy);
    if (m_resetHoldOccupancy != 0U) {
        if (m_resetHoldOccupancy != occupancy) EndPhysicalResetHold();
        else {
            m_resetHoldHasSample = true;
            m_resetHoldSampleMs = fxc::Millis();
        }
    }
    if (!m_litchcraft.NeedsPhysicalModeScan()) return;
    if (occupancy != 0U || !m_runtimeHealthClocksAllowed) {
        (void)m_litchcraft.TakePhysicalModeScan(occupancy, fxc::Millis());
        return;
    }
    const bool outerLease = m_litchcraftPresentationLease != 0U;
    if (!TryBeginLitchcraftPresentation(LitchcraftSession::PresentationAccess::Control)) return;
    if (m_litchcraft.TakePhysicalModeScan(occupancy, fxc::Millis())) {
        if (m_litchcraft.IsActive()) {
            m_litchcraft.Exit();
            UpdateLitchcraft();
        } else if (CanEnterLitchcraftFromBoardControls()) {
            if (GuidedResumeActive()) {
                (void)CommandGuidedResume(m_guidedRequest.id, guided_resume::Operation::Craft, 0U);
            } else if (CanEnterLitchcraft()) {
                m_litchcraft.EnterFromEmptyBoard();
            } else {
                const auto id = m_guidedRequest.id == UINT32_MAX ? 1U : m_guidedRequest.id + 1U;
                (void)SuspendGameForCraft(id, true);
            }
        }
    }
    if (!outerLease) EndLitchcraftPresentation();
}
bool GamePersistenceCoordinator::IsLitchcraftEntryBlockedByOccupiedBoard() const {
    return !m_litchcraft.IsActive() &&
           m_stateMachine.GetPhysicalOccupancyMask() != 0ULL &&
           IsLitchcraftEntryContextEligible(false);
}
bool GamePersistenceCoordinator::EnterLitchcraftForResume() {
    return SetLitchcraftForResume(true);
}

bool GamePersistenceCoordinator::ExitLitchcraftForResume() {
    return SetLitchcraftForResume(false);
}

bool GamePersistenceCoordinator::SetLitchcraftForResume(const bool active) {
    // This path is reached only after the guided owner has retained the game,
    // suspended its clock and stopped search. Legacy Enter keeps its own gate.
    if (!GuidedResumeInCraft()) return false;
    const bool outerLease = m_litchcraftPresentationLease != 0U;
    if (!TryBeginLitchcraftPresentation(LitchcraftSession::PresentationAccess::Control))
        return false;
    const bool applied = m_litchcraft.SetGuidedMode(
        active, MapBetweenPlayAndCraft(m_settings, m_stateMachine.GetPhysicalOccupancyMask()));
    if (applied) {
        UpdateLitchcraft();
        // Normally ConsumeExited hands off the last brush mask. If the canvas
        // was already inactive, Hall observations belong to the game again.
        if (!active && GuidedResumeInCraft() && !m_litchcraft.IsActive())
            (void)OnGuidedLitchcraftExited(m_stateMachine.GetPhysicalOccupancyMask());
    }
    if (!outerLease) EndLitchcraftPresentation();
    return applied && m_litchcraft.IsActive() == active;
}

void GamePersistenceCoordinator::HandleLitchcraftPacket(const uint8_t* bytes,
                                                        const size_t size,
                                                        const bool runtimeEligible) {
    m_litchcraft.HandlePacket(bytes, size, runtimeEligible && CanEnterLitchcraft(),
                              m_stateMachine.GetPhysicalOccupancyMask());
    UpdateLitchcraft();
}
void GamePersistenceCoordinator::HandleLitchcraftBulkPacket(
    const uint8_t* bytes, const size_t size, const bool runtimeEligible) {
    m_litchcraft.HandleBulkPacket(
        bytes, size, runtimeEligible && CanEnterLitchcraft(),
        m_stateMachine.GetPhysicalOccupancyMask());
    UpdateLitchcraft();
}
LitchcraftSession::Status
GamePersistenceCoordinator::HandleLitchcraftConnectionMode(
    const uint8_t* const bytes, const size_t size, const bool runtimeEligible) {
    const auto status = m_litchcraft.HandleCompactMode(
        bytes, size, runtimeEligible && CanEnterLitchcraft(),
        m_stateMachine.GetPhysicalOccupancyMask());
    UpdateLitchcraft();
    return status;
}
LitchcraftSession::Status
GamePersistenceCoordinator::HandleLitchcraftConnectionOrdered(
    const uint8_t opcode, const uint8_t* const bytes, const size_t size,
    const bool runtimeEligible, const uint32_t connectionEpoch) {
    if (!runtimeEligible) return LitchcraftSession::Status::Busy;
    const auto status = m_litchcraft.ApplyConnectionOrdered(
        opcode, bytes, size, connectionEpoch);
    UpdateLitchcraft();
    return status;
}
void GamePersistenceCoordinator::UpdateLitchcraft() {
    // The Play-mode arbiter owns a captured face-button edge for its complete
    // priority window. In a live game that edge must survive ordinary update
    // ticks so a second face button can form the bounded New Game chord; its
    // normal expiry path replays an unmatched button to Undo/Hint.
    const bool alreadyAdmitted = m_litchcraftPresentationLease != 0U;
    const bool admitted = alreadyAdmitted || TryBeginLitchcraftPresentation(
        m_litchcraft.UpdatePresentationAccess());
    if (admitted) {
        // A reboot can restore an older persisted active canvas. A retained
        // game's reconciliation owns input until the player confirms it.
        if (GuidedResumeActive() && !GuidedResumeInCraft() && m_litchcraft.IsActive()) {
            (void)m_litchcraft.SetGuidedMode(false, m_stateMachine.GetPhysicalOccupancyMask());
        }
        m_litchcraft.Update();
        if (m_litchcraft.ConsumeOccupiedEntryRejected()) {
            m_occupiedBoardFeedbackPending = true;
        }
        if (m_litchcraft.ConsumeExited()) {
            const uint64_t occupancy = MapBetweenPlayAndCraft(m_settings, m_litchcraft.Occupancy());
            if (!OnGuidedLitchcraftExited(occupancy)) {
                // Standalone artwork entered from an empty setup retains its
                // original placement handoff. Brush changes never become moves.
                m_stateMachine.HandleRecoveryBoardObservation(
                    occupancy ^ m_stateMachine.GetPhysicalOccupancyMask(), occupancy,
                    fxc::Millis(), m_stateMachine.GetLastBoardObservationSequence() + 1U);
                (void)m_stateMachine.ForceEnterPlacementMode();
            }
        }
        if (!alreadyAdmitted) EndLitchcraftPresentation();
    }
    // External ingress owns its whole bounded batch. Persistence runs on the
    // ordinary next update after that owner has published/released its lease.
    if (m_litchcraftPresentationLease == 0U) m_litchcraftPersistence.Update();
}
void GamePersistenceCoordinator::PresentPendingOccupiedBoardFeedback(
    EdgeLedCueController& edgeCue) {
    if (!m_occupiedBoardFeedbackPending) return;
    m_occupiedBoardFeedbackPending = false;
    const uint32_t nowMs = fxc::Millis();
    // Local adapters may already have presented this same domain rejection.
    // A second request during the bounded warning must not pin or restart it.
    if (edgeCue.Current(nowMs).kind == EdgeLedCueKind::OccupiedBoardBlocked) return;
    m_stateMachine.TriggerAllPiecesFlash(
        EdgeLedCueController::OCCUPIED_BOARD_BLOCKED_DURATION_MS);
    edgeCue.Show(EdgeLedCueKind::OccupiedBoardBlocked, UiOwner::None, nowMs);
}
void GamePersistenceCoordinator::ObserveLitchcraftButton(const ButtonEvent& event) {
    ObserveLitchcraftButton(event, fxc::Millis());
}
void GamePersistenceCoordinator::ObserveLitchcraftButton(
    const ButtonEvent& event, const uint32_t eventTimeMs) {
    m_litchcraft.ObserveButton(event, eventTimeMs, true);
}
} // namespace modules
