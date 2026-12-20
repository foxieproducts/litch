#include <algorithm>

#include "foxie_embedded/byte_order.hpp"
#include "modules/edge_led_cue.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "runtime/chess_interaction_duck_projection.hpp"
namespace modules {

using guided_resume::Operation;
using guided_resume::Phase;
using guided_resume::Reason;
namespace {
constexpr uint32_t PLACEMENT_RETRY_MS = 1000U;
constexpr uint32_t DISCARD_SCAN_WINDOW_MS = 500U;
constexpr uint16_t FACE_BUTTONS = 3U << 4U;

bool IsDiscardReceipt(JsonArrayConst marker) {
    return marker.size() == 4 && marker[0].is<uint32_t>() && marker[0].as<uint32_t>() != 0 &&
           marker[1].is<uint8_t>() && marker[3].is<uint32_t>() && marker[3].as<uint32_t>() != 0 &&
           marker[1].as<uint8_t>() == static_cast<uint8_t>(Phase::Idle) &&
           marker[2].is<uint8_t>() && marker[2].as<uint8_t>() == static_cast<uint8_t>(Operation::DiscardHeldGame);
}

Reason AdmissionReason(ControlCoordinatorResult result) {
    switch (result) {
        case ControlCoordinatorResult::Applied:
            return Reason::None;
        case ControlCoordinatorResult::ArchiveRequired:
            return Reason::ArchiveRequired;
        case ControlCoordinatorResult::StorageUnavailable:
            return Reason::Storage;
        case ControlCoordinatorResult::Unsupported:
            return Reason::Unsupported;
        default:
            return Reason::Busy;
    }
}
}  // namespace

Reason GamePersistenceCoordinator::CheckGuidedReplacementAdmission(
    const guided_resume::Request& request) {
    if (m_settings.IsDisabled() || m_settings.HasTerminalSaveFailure() ||
        m_guidedSaveGeneration.load() == UINT32_MAX) {
        return Reason::Storage;
    }
    const auto& live = m_gameHistoryPersistence;
    if (!live.valid || !live.present || request.baseGame != live.gameId ||
        request.baseRevision != live.lineRevision) {
        return Reason::Stale;
    }
    return AdmissionReason(CheckReplacementAdmission(ReplacementKind::GuidedBranch));
}

void GamePersistenceCoordinator::SetGuidedPhase(Phase phase, Reason reason) {
    if (phase != m_guidedPhase) {
        m_litchcraft.CancelEntryHold();
        EndPhysicalResetHold();
        m_guidedAutoRetryPending = false;
        m_guidedResetHold.Reset();
        m_guidedResetOwner = UiOwner::None;
        // A gesture belongs to the mode in which its buttons went down.
        m_guidedResetBlockedFaces = m_guidedOwnedButtons & (FACE_BUTTONS | (FACE_BUTTONS << 6U));
    }
    if (m_heldDiscardButtonOwner != UiOwner::None) {
        if (reason != Reason::None)
            m_guidedResetRefusal = m_heldDiscardButtonOwner;
        if (reason != Reason::None || phase == Phase::Idle)
            m_heldDiscardButtonOwner = UiOwner::None;
    }
    m_guidedPhase = phase;
    m_guidedReason = reason;
    if ((phase == Phase::Idle || phase == Phase::Committed) && reason == Reason::None) {
        m_guidedRequestRetired = true;
    }
    if (++m_guidedRevision == 0)
        ++m_guidedRevision;
}

const game_history::Position* GamePersistenceCoordinator::GetStagedGuidedPlacement() const {
    const bool savingTarget = m_guidedPhase == Phase::Saving &&
        (m_guidedSavedPhase == Phase::Committed ||
         (m_guidedSavedPhase == Phase::Craft && m_guidedReturnPhase == Phase::Setup));
    return m_guidedPhase == Phase::Setup || savingTarget ? &m_guidedRequest.position : nullptr;
}

void GamePersistenceCoordinator::ResetGuidedPlacementButtons() {
    m_guidedOwnedButtons = 0U;
    m_guidedResetBlockedFaces = 0U;
    m_guidedResetHold.Reset();
    m_guidedResetOwner = UiOwner::None;
    m_guidedResetRefusal = UiOwner::None;
    EndPhysicalResetHold();
}

bool GamePersistenceCoordinator::HandleGuidedPlacementButton(const ButtonEvent& event) {
    const bool held = m_stateMachine.IsGuidedSetupHold();
    const bool craft = m_litchcraft.IsActive();
    const bool placement = held && !craft;
    if (!IsDpadButton(event.button) && !IsXButton(event.button) && !IsOButton(event.button))
        return placement;
    const unsigned bank = ResolveButtonEventOwner(event) == UiOwner::P2 ? 6U : 0U;
    const unsigned role = IsOButton(event.button) ? 5U : IsXButton(event.button)
        ? 4U : static_cast<unsigned>(event.button);
    const uint16_t bit = static_cast<uint16_t>(1U << (bank + role));
    const bool owned = (m_guidedOwnedButtons & bit) != 0;
    const uint16_t faces = FACE_BUTTONS << bank;
    const bool blocked = (m_guidedResetBlockedFaces & faces) != 0U;
    if (placement && !blocked && (bit & faces) != 0U &&
        (m_guidedPhase == Phase::Setup || m_guidedPhase == Phase::Reconcile)) {
        const uint32_t throughMs = event.timestampValid ? event.tMs : fxe::Millis();
        AdvanceGuidedPlacementButtons(throughMs);
        const auto chord = (m_litchcraft.IsEntryHoldActive() ||
                            (event.event == fxe::Button::Event::Press && (m_guidedOwnedButtons & faces) == 0U))
            ? ObserveLitchcraftEntryButton(event, throughMs) : LitchcraftSession::ModeChordResult::Ignored;
        if (chord == LitchcraftSession::ModeChordResult::Replay) {
            ButtonEvent first;
            uint32_t firstMs;
            ResetHoldAction firstAction;
            if (m_litchcraft.TakeEntryButtonForReplay(first, firstMs))
                m_guidedResetHold.HandleButtonEvent(first, firstAction, firstMs);
        }
        ResetHoldAction action;
        if (chord == LitchcraftSession::ModeChordResult::Ignored || chord == LitchcraftSession::ModeChordResult::Replay)
            m_guidedResetHold.HandleButtonEvent(event, action, throughMs);
        if (action.type == ResetHoldActionType::StartHold) {
            BeginPhysicalResetHold();
            m_guidedResetOwner = action.owner;
            m_guidedResetStartedMs = throughMs;
        } else if (action.type == ResetHoldActionType::CancelHold && action.owner == m_guidedResetOwner) {
            m_guidedResetOwner = UiOwner::None;
            EndPhysicalResetHold();
        }
    }
    if (held && event.event == fxe::Button::Event::Press)
        m_guidedOwnedButtons |= bit;
    if (event.event == fxe::Button::Event::Release)
        m_guidedOwnedButtons &= ~bit;
    if (blocked && (m_guidedOwnedButtons & faces) == 0U)
        m_guidedResetBlockedFaces &= ~faces;
    // Craft owns its chord. After exit, a held button's repeat or release
    // still belongs to that press even if placement has already finished.
    return !craft && (placement || owned);
}

void GamePersistenceCoordinator::AdvanceGuidedPlacementButtons(uint32_t throughMs) {
    if (m_litchcraft.IsActive() || (m_guidedPhase != Phase::Setup && m_guidedPhase != Phase::Reconcile))
        return;
    ResetHoldAction action;
    if (!m_guidedResetHold.Tick(action, throughMs)) return;
    m_guidedResetOwner = UiOwner::None;
    const auto result = PhysicalResetHoldMatches()
        ? CommandHeldDiscard(m_guidedRequest.id, guided_resume::DISCARD_AT_CURRENT_PLACEMENT | 1U)
        : Reason::Mismatch;
    EndPhysicalResetHold();
    if (result == Reason::None) {
        m_heldDiscardButtonOwner = action.owner;
    } else {
        m_guidedResetRefusal = action.owner;
        SetGuidedPhase(m_guidedPhase, result);
    }
}

bool GamePersistenceCoordinator::PresentGuidedResetHold(EdgeLedIntent& intent, EdgeLedCueController& cue,
                                                       uint32_t nowMs) {
    if (m_guidedResetRefusal != UiOwner::None) {
        cue.Show(EdgeLedCueKind::Unavailable, m_guidedResetRefusal, nowMs);
        m_guidedResetRefusal = UiOwner::None;
    }
    if (m_guidedResetOwner == UiOwner::None) return false;
    ProjectGameResetHold(intent, m_guidedResetOwner, nowMs - m_guidedResetStartedMs, false, false);
    intent.menuHoldFillAll = false; // keep setup visible and show consent beside the held controls
    return true;
}

bool GamePersistenceCoordinator::GuidedPlacementNeedsScan() const {
    const bool automatic = m_guidedPhase == Phase::Reconcile ||
                           (m_guidedPhase == Phase::Setup && m_guidedAutomaticSetup);
    return automatic && m_guidedRequest.id != 0 && m_guidedDurableGeneration.load(std::memory_order_acquire) != 0 &&
           m_runtimeHealthClocksAllowed && !m_litchcraft.IsActive() &&
           m_stateMachine.GuidedSetupReady() &&
           (!m_guidedAutoRetryPending || m_guidedRetryElapsed.HasElapsed(PLACEMENT_RETRY_MS));
}

void GamePersistenceCoordinator::ObserveGuidedPlacementScan(uint64_t occupancy) {
    if (GuidedResumeInCraft() && m_litchcraft.NeedsGuidedEntryScan()) {
        // An unchanged empty sample normally has no Hall edge to dispatch.
        m_litchcraft.ObserveOccupancy(occupancy);
        return;
    }
    if (m_heldDiscard == HeldDiscard::AwaitingScan || m_heldDiscard == HeldDiscard::Prepare) {
        if (occupancy == m_heldDiscardOccupancy && m_stateMachine.GuidedOccupancyReady(occupancy))
            m_heldDiscard = HeldDiscard::Prepare;
        else {
            m_heldDiscard = HeldDiscard::None;
            SetGuidedPhase(m_heldDiscardSource, Reason::Mismatch);
        }
        return;
    }
    // A stationary, interrupt-driven board still gets a full read after settling.
    // Use both the admitted sample and the placement model updated by dispatch.
    if (!GuidedPlacementNeedsScan() || occupancy != m_stateMachine.GetPhysicalOccupancyMask()) {
        return;
    }
    const auto reason = CompleteGuidedPlacement();
    if (reason != Reason::None && m_guidedPhase != Phase::Saving) {
        m_guidedAutoRetryPending = true;
        m_guidedRetryElapsed.Reset();
    }
    if (reason != m_guidedReason)
        SetGuidedPhase(m_guidedPhase, reason);
}

bool GamePersistenceCoordinator::PrepareGuidedResume(const uint8_t* bytes, size_t length) {
    if (m_heldDiscard != HeldDiscard::None) return false;
    guided_resume::Request request;
    if (!guided_resume::Decode(bytes, length, request)) {
        if (m_guidedPhase == Phase::Idle && bytes && length >= 7) {
            const uint32_t attempted = fxe::ReadU32LE(bytes + 3);
            if (attempted != m_guidedRequest.id) {
                m_guidedRequestRetired = false;
            }
            m_guidedRequest.id = attempted;
        }
        SetGuidedPhase(m_guidedPhase, Reason::Invalid);
        return false;
    }
    if (m_settings.IsDisabled()) {
        SetGuidedPhase(m_guidedPhase, Reason::Storage);
        return false;
    }
    const auto& live = m_gameHistoryPersistence;
    if (!live.valid || !live.present || !(request.baseGame == live.gameId) ||
        request.baseRevision != live.lineRevision) {
        if (m_guidedPhase == Phase::Idle) {
            if (request.id != m_guidedRequest.id) {
                m_guidedRequestRetired = false;
            }
            m_guidedRequest = request;
        }
        SetGuidedPhase(m_guidedPhase, Reason::Stale);
        return false;
    }
    if (m_guidedPhase != Phase::Idle && m_guidedPhase != Phase::Committed) {
        // Identical replay is harmless; a request ID never replaces a target.
        if (guided_resume::SameRequest(request, m_guidedRequest))
            return true;
        SetGuidedPhase(m_guidedPhase, Reason::Busy);
        return false;
    }
    if (request.id == m_guidedRequest.id && m_guidedRequestRetired) {
        SetGuidedPhase(m_guidedPhase, Reason::Stale);
        return false;
    }
    const Reason admission = CheckGuidedReplacementAdmission(request);
    if (admission != Reason::None) {
        if (m_guidedPhase == Phase::Idle) {
            if (request.id != m_guidedRequest.id) {
                m_guidedRequestRetired = false;
            }
            m_guidedRequest = request;
        }
        SetGuidedPhase(m_guidedPhase, admission);
        return false;
    }
    m_guidedRequest = request;
    m_guidedRequestRetired = false;
    SetGuidedPhase(Phase::Prepared);
    return true;
}

bool GamePersistenceCoordinator::FreezeGuidedResume(bool physicalEmpty) {
    // Both fresh Begin and fresh game-to-Craft suspension pass here before
    // cancellation, clock pause or persistence. Existing-hold recovery does not.
    if (m_guidedHoldAdmissionCallback != nullptr &&
        !m_guidedHoldAdmissionCallback(m_guidedHoldAdmissionContext))
        return false;
    if (m_settings.IsDisabled() || (m_litchcraft.IsActive() && !GuidedResumeActive()))
        return false;
    if (!runtime::CanSafelyPersistChessInteractionState(
            m_stateMachine.GetChessInteractionModel()) ||
        m_duckUndoRelocationPending || m_duckRedoRelocationPending ||
        m_stateMachine.IsUndoPromptActive())
        return false;
    if (!QuiesceAllThinking())
        return false;
    if (physicalEmpty) m_stateMachine.RetireEmptyBoardCorrectionForPlacement();
    CancelSetupPresentationEvents();
    m_guidedWasPaused = m_gameClock.IsPaused();
    m_gameClock.SetPaused(true);
    const auto& interaction = m_stateMachine.GetChessInteractionModel();
    m_guidedReturnOccupancy = runtime::ProjectPhysicalOccupancyForInteractionProgress(
        interaction.acknowledged, interaction.phase);
    m_stateMachine.SetGuidedSetupHold(true, m_guidedReturnOccupancy);
    return true;
}

Reason GamePersistenceCoordinator::SuspendGameForCraft(uint32_t request, bool physicalEmpty) {
    if (!FreezeGuidedResume(physicalEmpty)) {
        SetGuidedPhase(m_guidedPhase, Reason::Busy);
        return Reason::Busy;
    }
    m_guidedRequest = {};
    m_guidedRequest.id = request;
    m_guidedReturnPhase = Phase::Reconcile;
    SetGuidedPhase(Phase::Reconcile);
    if (!SaveGuidedMarker(Phase::Craft)) {
        SetGuidedPhase(m_guidedPhase, Reason::Storage);
        return Reason::Storage;
    }
    return Reason::None;
}

bool GamePersistenceCoordinator::SaveGuidedMarker(Phase next) {
    if (m_settings.IsDisabled() || m_guidedSaveGeneration == UINT32_MAX)
        return false;
    m_guidedSnapshotPending = true;
    ++m_guidedSaveGeneration;
    m_guidedSavedPhase = next;
    SetGuidedPhase(Phase::Saving);
    m_guidedRetryElapsed.Reset();
    if (!PersistSnapshot(false, false))
        return false;
    m_guidedSnapshotPending = false;
    SetGuidedPhase(Phase::Saving);
    m_settings.MarkMustSaveDirty();
    if (m_settings.SaveNow() && !m_settings.HasAsyncSaveRequestCallback())
        OnDurableGuidedSnapshot(m_settings.Doc());
    return true;
}

void GamePersistenceCoordinator::OnDurableGuidedSnapshot(const JsonDocument& document) {
    const auto marker = document[guided_resume::HOLD_KEY].as<JsonArrayConst>();
    if (marker.size() != 4 || !marker[3].is<uint32_t>()) {
        return;
    }
    const uint32_t saved = marker[3].as<uint32_t>();
    // The storage worker reports only immutable documents it actually saved.
    // Ignore a future/invalid receipt, and never let an older completion erase
    // acknowledgement of a newer generation before the main loop observes it.
    if (saved == 0 || saved > m_guidedSaveGeneration.load(std::memory_order_acquire)) {
        return;
    }
    if (IsDiscardReceipt(marker) && marker[0].as<uint32_t>() == m_heldDiscardRequest.load(std::memory_order_acquire)) {
        // Only the worker's committed new-game root can release the old
        // engine. A later save after this game has started is not that root.
        GameHistoryPersistenceState history;
        if (!ReadGameHistoryPersistenceState(document, history) || !history.present ||
            !history.valid || history.currentPly != 0 || history.lineRevision != 1 ||
            history.captureIncomplete) return;
        uint32_t seen = m_heldDiscardDurableGeneration.load(std::memory_order_relaxed);
        while (seen < saved && !m_heldDiscardDurableGeneration.compare_exchange_weak(
                   seen, saved, std::memory_order_release, std::memory_order_relaxed)) {}
    }
    uint32_t durable = m_guidedDurableGeneration.load(std::memory_order_relaxed);
    while (durable < saved &&
           !m_guidedDurableGeneration.compare_exchange_weak(
               durable, saved, std::memory_order_release, std::memory_order_relaxed)) {
    }
}

void GamePersistenceCoordinator::UpdateGuidedResume() {
    if (m_heldDiscard != HeldDiscard::None) {
        UpdateHeldDiscard();
        return;
    }
    if (m_guidedPhase == Phase::Saving && m_guidedSnapshotPending &&
        m_guidedRetryElapsed.HasElapsed(100U))
        (void)SaveGuidedMarker(m_guidedSavedPhase);
    if (m_guidedPhase == Phase::Saving) {
        const Phase next = m_guidedSavedPhase;
        const bool durable = m_guidedDurableGeneration.load(std::memory_order_acquire) == m_guidedSaveGeneration;
        const bool releasing = next == Phase::Committed || next == Phase::Idle;
        // A lift during the storage write keeps placement in charge until it settles again.
        if (durable && (!releasing || (m_runtimeHealthClocksAllowed && m_stateMachine.GuidedSetupReady()))) {
            SetGuidedPhase(next);
            if (next == Phase::Setup)
                m_stateMachine.SetGuidedSetupHold(
                    true, guided_resume::Occupancy(m_guidedRequest.position));
            else if (next == Phase::Craft) {
                if (!EnterLitchcraftForResume())
                    SetGuidedPhase(m_guidedReturnPhase, Reason::Busy);
            } else if (next == Phase::Committed || next == Phase::Idle) {
                m_stateMachine.SetGuidedSetupHold(false, 0);
                if (!m_guidedWasPaused)
                    m_gameClock.SetPaused(false);
                QueueSetupReady();
            }
        } else if (!durable && m_settings.HasTerminalSaveFailure()) {
            if (m_guidedReason != Reason::Storage)
                SetGuidedPhase(Phase::Saving, Reason::Storage);
        }
    }
    const bool ready = m_stateMachine.GuidedSetupReady();
    if (ready != m_guidedReady) {
        m_guidedReady = ready;
        if (++m_guidedRevision == 0)
            ++m_guidedRevision;
    }
}

void GamePersistenceCoordinator::RestoreGuidedResume() {
    m_guidedImportedBranch = m_settings.Doc()[guided_resume::BRANCH_KEY] | false;
    const auto marker = m_settings.Doc()[guided_resume::HOLD_KEY].as<JsonArrayConst>();
    if (marker.size() != 4 || !marker[0].is<uint32_t>() || !marker[3].is<uint32_t>())
        return;
    m_guidedRequest.id = marker[0].as<uint32_t>();
    m_guidedWasPaused = marker[2].as<bool>();
    m_guidedSaveGeneration = marker[3].as<uint32_t>();
    m_guidedDurableGeneration.store(m_guidedSaveGeneration.load(), std::memory_order_release);
    const auto phase = static_cast<Phase>(marker[1].as<uint8_t>());
    if (phase == Phase::Committed || phase == Phase::Idle) {
        // Loading a completed placement is not a new placement. A discarded
        // game, however, still has its ordinary first setup ahead of it.
        if (!IsDiscardReceipt(marker)) m_standardSetupWasComplete = true;
        SetGuidedPhase(phase);
        return;
    }
    const auto& interaction = m_stateMachine.GetChessInteractionModel();
    m_guidedReturnOccupancy = runtime::ProjectPhysicalOccupancyForInteractionProgress(
        interaction.acknowledged, interaction.phase);
    m_stateMachine.SetGuidedSetupHold(true, m_guidedReturnOccupancy);
    m_gameClock.SetPaused(true);
    // Uncommitted staging is deliberately not replayed after restart. The
    // durable current game/partial action is restored by its existing owner.
    SetGuidedPhase(Phase::Reconcile);
}

bool GamePersistenceCoordinator::OnGuidedLitchcraftExited(uint64_t occupancy) {
    if (!GuidedResumeActive())
        return false;
    if (m_guidedPhase != Phase::Craft)
        return true;
    // The handoff and following Hall scan share the same sequence owner.
    // Incrementing the model directly can make that first real scan look stale.
    auto observation = runtime::AppEvent::MakeBoardObservation(fxe::Millis(),
        occupancy ^ m_stateMachine.GetPhysicalOccupancyMask(), occupancy);
    observation.seq = m_stateMachine.GetLastBoardObservationSequence() + 1U;
    m_eventIngress.DispatchInPlace(observation);
    SetGuidedPhase(m_guidedReturnPhase);
    m_stateMachine.SetGuidedSetupHold(true, m_guidedReturnPhase == Phase::Setup
                                                ? guided_resume::Occupancy(m_guidedRequest.position)
                                                : m_guidedReturnOccupancy);
    return true;
}

Reason GamePersistenceCoordinator::CompleteGuidedPlacement() {
    if (!m_runtimeHealthClocksAllowed || m_litchcraft.IsActive())
        return Reason::Busy;
    if (!m_stateMachine.GuidedSetupReady())
        return Reason::Mismatch;
    if (m_settings.IsDisabled() || m_settings.HasTerminalSaveFailure() ||
        m_guidedSaveGeneration == UINT32_MAX)
        return Reason::Storage;
    if (m_guidedPhase == Phase::Reconcile)
        return SaveGuidedMarker(Phase::Idle) ? Reason::None : Reason::Storage;
    if (m_guidedPhase != Phase::Setup)
        return Reason::Busy;
    const Reason admission = CheckGuidedReplacementAdmission(m_guidedRequest);
    if (admission != Reason::None)
        return admission;
    if (!ApplyGuidedPosition())
        return Reason::Invalid;
    // The engine now owns this branch. Keep it held until its exact snapshot is durable.
    return SaveGuidedMarker(Phase::Committed) ? Reason::None : Reason::Storage;
}

Reason GamePersistenceCoordinator::CommandGuidedResume(uint32_t request,
                                                       Operation op,
                                                       uint8_t flags) {
    if (!guided_resume::ValidCommand(static_cast<uint8_t>(op), flags)) return Reason::Invalid;
    const bool confirmed = (flags & 1U) != 0U;
    if (op == Operation::Probe)
        return Reason::None;
    if (op == Operation::DiscardHeldGame) return CommandHeldDiscard(request, flags);
    if (m_heldDiscard != HeldDiscard::None) return Reason::Busy;
    auto reject = [this](Reason reason) {
        SetGuidedPhase(m_guidedPhase, reason);
        return reason;
    };
    if (!request)
        return reject(Reason::Invalid);
    if (op == Operation::Cancel && m_guidedPhase == Phase::Idle) {
        m_guidedRequest = {};
        m_guidedRequest.id = request;
        SetGuidedPhase(Phase::Idle);
        return Reason::None;
    }
    if (op == Operation::Craft &&
        (m_guidedPhase == Phase::Idle || m_guidedPhase == Phase::Committed)) {
        if (request == m_guidedRequest.id)
            return reject(Reason::Stale);
        return SuspendGameForCraft(request, false);
    }
    if (request != m_guidedRequest.id)
        return reject(Reason::Stale);
    if (op == Operation::Begin &&
        (m_guidedPhase == Phase::Setup ||
         (m_guidedPhase == Phase::Saving && m_guidedSavedPhase == Phase::Setup))) {
        // A replay cannot upgrade the authorization of a staged legacy request.
        return confirmed == m_guidedAutomaticSetup ? Reason::None : reject(Reason::Stale);
    }
    if (m_guidedPhase == Phase::Saving &&
        ((op == Operation::Commit && m_guidedSavedPhase == Phase::Committed) ||
         (op == Operation::ConfirmReturn && m_guidedSavedPhase == Phase::Idle) ||
         (op == Operation::Craft && m_guidedSavedPhase == Phase::Craft)))
        return Reason::None;
    if (op == Operation::Begin) {
        if (m_guidedPhase == Phase::Committed ||
            (m_guidedPhase == Phase::Saving && m_guidedSavedPhase == Phase::Committed))
            return Reason::None;
        if (m_guidedPhase != Phase::Prepared)
            return reject(Reason::Busy);
        const Reason admission = CheckGuidedReplacementAdmission(m_guidedRequest);
        if (admission != Reason::None)
            return reject(admission);
        if (!FreezeGuidedResume())
            return reject(Reason::Busy);
        m_guidedAutomaticSetup = confirmed;
        SetGuidedPhase(Phase::Reconcile);
        if (!SaveGuidedMarker(Phase::Setup))
            return reject(Reason::Storage);
    } else if (op == Operation::Commit) {
        if (m_guidedPhase == Phase::Committed)
            return Reason::None;
        if (m_guidedPhase != Phase::Setup)
            return reject(Reason::Busy);
        if (!confirmed)
            return reject(Reason::IdentityRequired);
        const auto result = CompleteGuidedPlacement();
        if (result != Reason::None)
            return reject(result);
    } else if (op == Operation::Cancel) {
        if (m_guidedPhase == Phase::Prepared) {
            SetGuidedPhase(Phase::Idle);
            return Reason::None;
        }
        if (m_guidedPhase != Phase::Setup)
            return reject(Reason::Busy);
        SetGuidedPhase(Phase::Reconcile);
        m_stateMachine.SetGuidedSetupHold(true, m_guidedReturnOccupancy);
    } else if (op == Operation::ConfirmReturn) {
        if (m_guidedPhase == Phase::Idle)
            return Reason::None;
        if (m_guidedPhase != Phase::Reconcile)
            return reject(Reason::Busy);
        if (!confirmed)
            return reject(Reason::IdentityRequired);
        const auto result = CompleteGuidedPlacement();
        if (result != Reason::None)
            return reject(result);
    } else if (op == Operation::Craft) {
        if (m_guidedPhase == Phase::Craft)
            return Reason::None;
        if (m_guidedPhase != Phase::Setup && m_guidedPhase != Phase::Reconcile)
            return reject(Reason::Busy);
        m_guidedReturnPhase = m_guidedPhase;
        if (!SaveGuidedMarker(Phase::Craft))
            return reject(Reason::Storage);
    } else if (op == Operation::Return) {
        if (m_guidedPhase != Phase::Craft)
            return reject(Reason::Busy);
        if (!ExitLitchcraftForResume())
            return reject(Reason::Busy);
    } else
        return reject(Reason::Unsupported);
    return Reason::None;
}

Reason GamePersistenceCoordinator::CheckHeldDiscardAdmission(uint64_t occupancy, ReplacementKind kind) const {
    if (!m_runtimeHealthClocksAllowed || m_litchcraft.IsActive() ||
        (m_guidedHoldAdmissionCallback && !m_guidedHoldAdmissionCallback(m_guidedHoldAdmissionContext)))
        return Reason::Busy;
    if (m_settings.IsDisabled() || m_settings.HasTerminalSaveFailure() || m_guidedSaveGeneration == UINT32_MAX)
        return Reason::Storage;
    if (!m_stateMachine.GuidedOccupancyReady(occupancy)) return Reason::Mismatch;
    const auto& doc = m_settings.Doc();
    const auto marker = doc[guided_resume::HOLD_KEY].as<JsonArrayConst>();
    GameHistoryPersistenceState saved;
    const auto source = static_cast<Phase>(marker[1].as<uint8_t>());
    if (marker.size() != 4 || !marker[0].is<uint32_t>() || !marker[3].is<uint32_t>() ||
        (source != Phase::Craft && source != Phase::Setup && source != Phase::Reconcile) ||
        marker[0].as<uint32_t>() != m_guidedRequest.id || marker[3].as<uint32_t>() == 0 ||
        marker[3].as<uint32_t>() != m_guidedDurableGeneration.load(std::memory_order_acquire) ||
        !ReadGameHistoryPersistenceState(doc, saved) || !saved.valid || !saved.present ||
        !m_gameHistoryPersistence.valid || !m_gameHistoryPersistence.present ||
        saved.gameId != m_gameHistoryPersistence.gameId || saved.currentPly != m_gameHistoryPersistence.currentPly ||
        saved.lineRevision != m_gameHistoryPersistence.lineRevision) return Reason::Stale;
    return AdmissionReason(CheckReplacementAdmission(kind));
}

Reason GamePersistenceCoordinator::CommandHeldDiscard(uint32_t request, uint8_t flags) {
    if (!request || request != m_guidedRequest.id) return Reason::Stale;
    if (m_heldDiscard != HeldDiscard::None) return m_guidedReason;
    if (m_guidedPhase == Phase::Idle) {
        const auto marker = m_settings.Doc()[guided_resume::HOLD_KEY].as<JsonArrayConst>();
        return IsDiscardReceipt(marker) && marker[0].as<uint32_t>() == request &&
               marker[3].as<uint32_t>() == m_guidedDurableGeneration.load(std::memory_order_acquire)
                   ? Reason::None : Reason::Stale;
    }
    const bool currentPlacement = (flags & guided_resume::DISCARD_AT_CURRENT_PLACEMENT) != 0U;
    if (m_guidedPhase != Phase::Reconcile && !(currentPlacement && m_guidedPhase == Phase::Setup))
        return Reason::Busy;
    if (flags == 0U) return Reason::None;
    const uint64_t occupancy = currentPlacement ? m_stateMachine.GetPhysicalOccupancyMask() : 0U;
    const auto kind = currentPlacement ? ReplacementKind::HeldNewGame : ReplacementKind::NewGame;
    const Reason admission = CheckHeldDiscardAdmission(occupancy, kind);
    if (admission != Reason::None || (flags & 1U) == 0U) return admission;
    m_heldDiscardOccupancy = occupancy;
    m_heldDiscardKind = kind;
    m_heldDiscardSource = m_guidedPhase;
    m_heldDiscard = HeldDiscard::AwaitingScan;
    m_guidedRetryElapsed.Reset();
    SetGuidedPhase(Phase::Saving);
    return Reason::None;
}

void GamePersistenceCoordinator::UpdateHeldDiscard() {
    if (m_heldDiscard != HeldDiscard::Saving) {
        Reason reason = Reason::Busy;
        if (!m_guidedRetryElapsed.HasElapsed(DISCARD_SCAN_WINDOW_MS)) {
            if (m_heldDiscard == HeldDiscard::AwaitingScan) return;
            reason = CheckHeldDiscardAdmission(m_heldDiscardOccupancy, m_heldDiscardKind);
            if (reason == Reason::None && QuiesceAllThinking()) {
                if (StageHeldDiscardSnapshot()) {
                    m_settings.MarkMustSaveDirty();
                    if (m_settings.SaveNow() && !m_settings.HasAsyncSaveRequestCallback())
                        OnDurableGuidedSnapshot(m_settings.Doc());
                    return;
                }
                reason = Reason::Storage;
            } else if (reason == Reason::None) {
                reason = Reason::Busy;
            }
        }
        m_heldDiscard = HeldDiscard::None;
        SetGuidedPhase(m_heldDiscardSource, reason);
        return;
    }
    if (m_heldDiscardDurableGeneration.load(std::memory_order_acquire) != m_guidedSaveGeneration.load()) {
        if (m_settings.HasTerminalSaveFailure() && m_guidedReason != Reason::Storage)
            SetGuidedPhase(Phase::Saving, Reason::Storage);
        return;
    }
    // Use the same complete game/clock/interaction restore as a power cycle.
    // Preserve the actual sensor observation, including pieces placed since
    // commitment. Ordinary artwork entry still makes its own empty-board check.
    const uint64_t occupancy = m_stateMachine.GetPhysicalOccupancyMask();
    m_stateMachine.SetGuidedSetupHold(false, 0);
    m_engine.Reset();
    m_guidedImportedBranch = false;
    m_gameHistoryPersistence = {};
    m_stateMachine.ResetForExternalEngineMutation();
    if (!LoadOrInitialize()) {
        m_stateMachine.SetGuidedSetupHold(true, m_guidedReturnOccupancy);
        SetGuidedPhase(Phase::Saving, Reason::Storage);
        return;
    }
    m_stateMachine.ApplyPhysicalOccupancySnapshot(occupancy);
    if (!m_stateMachine.IsPhysicalOccupancyConsistentWithInteraction())
        (void)m_stateMachine.ForceEnterPlacementMode();
    m_heldDiscardRequest.store(0, std::memory_order_release);
    m_heldDiscard = HeldDiscard::None;
}

std::array<uint8_t, 10> GamePersistenceCoordinator::GuidedResumeState() const {
    std::array<uint8_t, 10> b{};
    fxe::WriteU32LE(m_guidedRequest.id, b.data());
    b[4] = static_cast<uint8_t>(m_guidedPhase);
    b[5] = static_cast<uint8_t>(m_guidedReason);
    const bool target = m_guidedPhase == Phase::Prepared || m_guidedPhase == Phase::Setup ||
                        (m_guidedPhase == Phase::Craft && m_guidedReturnPhase == Phase::Setup);
    b[6] = (!GuidedResumeInCraft() && m_stateMachine.GuidedSetupReady() ? 1 : 0) |
           ((m_guidedPhase == Phase::Setup && !m_guidedAutomaticSetup) ? 2 : 0) | (target ? 4 : 0) | (m_guidedRequest.balances ? 8 : 0) |
           (GuidedResumeInCraft() ? 16 : 0);
    b[7] = target ? static_cast<uint8_t>(m_guidedRequest.variant) : (IsDuckGame() ? 2 : 1);
    fxe::WriteU16LE(target ? m_guidedRequest.sourcePly : m_gameHistoryPersistence.currentPly,
                    b.data() + 8);
    return b;
}
}  // namespace modules
