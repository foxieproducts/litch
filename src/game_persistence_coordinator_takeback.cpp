#include "modules/game_persistence_coordinator.hpp"

#include "modules/takeback_grace_setting.hpp"
#include "litch_max/chess_notation.hpp"
#include "runtime/app_event_dispatch.hpp"

namespace modules {
namespace {

uint64_t SquareMask(const uint8_t square) {
    return square < 64U ? (1ULL << square) : 0ULL;
}

bool IsBoardEvent(const runtime::AppEventType type) {
    return type == runtime::AppEventType::BoardObservation ||
           type == runtime::AppEventType::SensorDelta;
}

bool ReadBoardRotate(const SettingsStore& settings) {
    return settings.ReadValue(
               "BOARD_ROTATE", static_cast<uint32_t>(0U)) != 0U;
}

bool ReadFirstPlayerIsP2(const SettingsStore& settings) {
    return settings.ReadValue(
               "GAME_FIRST_PLAYER", static_cast<uint32_t>(1U)) == 2U;
}

// A sliding piece can cross several sensors between scans. Only a single
// square strictly between its latest observed location and its origin counts.
uint8_t ReturnTransitSquare(const uint8_t current, const uint8_t origin,
                            const uint64_t extra) {
    const int rows = origin / 8 - current / 8;
    const int files = origin % 8 - current % 8;
    if (rows != 0 && files != 0 && rows != files && rows != -files) {
        return runtime::CHESS_INTERACTION_INVALID_SQUARE;
    }
    const int step = 8 * ((rows > 0) - (rows < 0)) +
                     ((files > 0) - (files < 0));
    for (int square = current + step; square != origin; square += step) {
        if (extra == SquareMask(static_cast<uint8_t>(square))) {
            return static_cast<uint8_t>(square);
        }
    }
    return runtime::CHESS_INTERACTION_INVALID_SQUARE;
}

} // namespace

uint32_t GamePersistenceCoordinator::ReadTakebackGraceSeconds() const {
    return takeback_grace_setting::ReadSeconds(m_settings);
}

void GamePersistenceCoordinator::ClearTakebackGrace() {
    if (m_takebackGrace.hintOwned) {
        m_stateMachine.ClearHintMove();
    }
    m_takebackGrace = TakebackGraceState{};
}

bool GamePersistenceCoordinator::TakebackGraceSettingsMatch() const {
    return ReadTimerSetting() == m_takebackGrace.timerSetting &&
           takeback_grace_setting::ToDurationMs(ReadTakebackGraceSeconds()) ==
               m_takebackGrace.durationMs &&
           m_settings.ReadValue("VS_CPU_LEVEL", static_cast<uint32_t>(0U)) ==
               m_takebackGrace.vsCpuLevel &&
           m_settings.ReadValue("VS_CPU_PLAYER", static_cast<uint32_t>(2U)) ==
               m_takebackGrace.vsCpuPlayer &&
           ReadBoardRotate(m_settings) == m_takebackGrace.boardRotate &&
           ReadFirstPlayerIsP2(m_settings) ==
               m_takebackGrace.firstPlayerIsP2;
}

void GamePersistenceCoordinator::
    RefreshPreparedTakebackGraceClockSnapshot() {
    if (m_takebackGrace.prepared) {
        m_takebackGrace.beforeClock = m_gameClock.CaptureState();
    }
}

void GamePersistenceCoordinator::PrepareTakebackGrace(
    const runtime::PhysicalTransitionPlan& move) {
    ClearTakebackGrace();
    if (move.source != runtime::PhysicalTransitionSource::Human ||
        move.moveFrom >= 64U || move.moveTo >= 64U) {
        return;
    }

    TakebackGraceState prepared;
    prepared.prepared = true;
    prepared.from = move.moveFrom;
    prepared.to = move.moveTo;
    if (move.kind == runtime::PhysicalTransitionKind::Castling &&
        move.relocationCount == 2U &&
        move.relocations[1].from < 64U &&
        move.relocations[1].to < 64U) {
        prepared.secondaryFrom = move.relocations[1].from;
        prepared.secondaryTo = move.relocations[1].to;
    }
    if (move.removalRequired && move.removalSquare < 64U) {
        prepared.restorationSquare = move.removalSquare;
    }
    prepared.timerSetting = ReadTimerSetting();
    prepared.vsCpuLevel = m_settings.ReadValue(
        "VS_CPU_LEVEL", static_cast<uint32_t>(0U));
    prepared.vsCpuPlayer = m_settings.ReadValue(
        "VS_CPU_PLAYER", static_cast<uint32_t>(2U));
    prepared.boardRotate = ReadBoardRotate(m_settings);
    prepared.firstPlayerIsP2 = ReadFirstPlayerIsP2(m_settings);
    prepared.historyFieldCountBefore = m_undoHistoryFieldCount;
    prepared.historyRevisionBefore = m_undoHistoryRevision;
    prepared.beforeClock = m_gameClock.CaptureState();
    prepared.beforeRngSeed = m_vsCpuRngSeed;
    prepared.beforeMovedSquares =
        m_stateMachine.GetMovedSquaresMaskBeforeLastAcknowledgedHumanMove();
    m_takebackGrace = prepared;
}

void GamePersistenceCoordinator::ArmPreparedTakebackGrace(
    const bool requiresDuckFirst,
    const uint8_t duckFrom,
    const uint8_t duckTo) {
    if (!m_takebackGrace.prepared) {
        return;
    }

    const uint16_t expectedHistoryCount =
        m_takebackGrace.historyFieldCountBefore ==
                UNDO_HISTORY_FIELD_CAPACITY
            ? UNDO_HISTORY_FIELD_CAPACITY
            : static_cast<uint16_t>(
                  m_takebackGrace.historyFieldCountBefore +
                  UNDO_HISTORY_FIELDS_PER_MOVE);
    const uint32_t expectedHistoryRevision =
        m_takebackGrace.historyRevisionBefore + 1U;
    const uint32_t durationMs = takeback_grace_setting::ToDurationMs(
        ReadTakebackGraceSeconds());
    if (durationMs == 0U ||
        m_undoHistoryFieldCount != expectedHistoryCount ||
        m_undoHistoryRevision != expectedHistoryRevision ||
        (requiresDuckFirst &&
         (duckFrom >= 64U || duckTo >= 64U ||
          duckFrom == duckTo))) {
        ClearTakebackGrace();
        return;
    }

    m_takebackGrace.prepared = false;
    m_takebackGrace.armed = true;
    m_takebackGrace.requiresDuckFirst = requiresDuckFirst;
    m_takebackGrace.duckFrom = duckFrom;
    m_takebackGrace.duckTo = duckTo;
    m_takebackGrace.armedAtMs = fxe::Millis();
    m_takebackGrace.durationMs = durationMs;
    m_takebackGrace.historyFieldCountAfter =
        m_undoHistoryFieldCount;
    m_takebackGrace.historyRevisionAfter =
        m_undoHistoryRevision;
    m_takebackGrace.afterOccupiedMask =
        m_stateMachine.GetExpectedOccupancyMask();
    m_takebackGrace.afterClock = m_gameClock.CaptureState();
    m_takebackGrace.afterRngSeed = m_vsCpuRngSeed;
    m_takebackGrace.afterMovedSquares =
        m_stateMachine.GetMovedSquaresMask();
}

void GamePersistenceCoordinator::RestoreTakebackGraceSnapshots(
    const bool forward) {
    if (!m_takebackGrace.undoInProgress) {
        return;
    }
    if (forward && m_takebackGrace.reseatCancelPending) {
        if (ReadTimerSetting() == m_takebackGrace.timerSetting) {
            m_gameClock.RestoreState(m_takebackGrace.reseatClock);
        }
    } else {
        m_gameClock.RestoreState(
            forward ? m_takebackGrace.afterClock
                    : m_takebackGrace.beforeClock);
    }
    m_vsCpuRngSeed = forward ? m_takebackGrace.afterRngSeed
                             : m_takebackGrace.beforeRngSeed;
    m_stateMachine.SetMovedSquaresMask(
        forward ? m_takebackGrace.afterMovedSquares
                : m_takebackGrace.beforeMovedSquares);
}

bool GamePersistenceCoordinator::BeginTakebackGraceUndo(
    const runtime::AppEvent& event,
    const bool observationAlreadyApplied) {
    if (!m_takebackGrace.armed) {
        return false;
    }

    const bool duckUndo = m_takebackGrace.requiresDuckFirst;
    if (m_takebackGrace.hintOwned) {
        m_stateMachine.ClearHintMove();
        m_takebackGrace.hintOwned = false;
    }
    if (m_takebackGrace.cpuResponseQueued) {
        // The validated UCI includes both squares and any promotion. En
        // passant needs the actual victim square as well.
        m_takebackGrace.queuedCpuMoveUci = m_pendingCpuMoveUci;
        m_takebackGrace.queuedCpuCaptureSquare = m_pendingCpuMoveCaptureSquareValid
            ? m_pendingCpuMoveCaptureSquare : runtime::CHESS_INTERACTION_INVALID_SQUARE;
        // Transfer ownership to Undo before retiring the selected reply.
        m_takebackGrace.cpuResponseQueued = false;
        m_stateMachine.CancelQueuedCpuMove();
        ClearPendingCpuMoveSelection();
    } else if (m_takebackGrace.ambiguousCapture) {
        m_stateMachine.CancelMovePreviewForUndo();
    }
    // Keep the ordinary cancel-Undo snapshot unchanged. A physical reseat has
    // its own live clock snapshot so it can retain time consumed before pickup.
    m_takebackGrace.reseatClock = m_gameClock.CaptureState();
    RequestCancelAllThinking();
    (void)m_stateMachine.CancelCompletedSettleForUndo();

    const bool began = duckUndo
                           ? BeginDuckUndoIfNeeded(
                                 1U, UndoCommandOrigin::GraceTakeback)
                           : BeginNextUndo(UndoCommandOrigin::GraceTakeback);
    if (!began) {
        ClearTakebackGrace();
        return false;
    }

    m_takebackGrace.armed = false;
    m_takebackGrace.ambiguousCapture = false;
    m_takebackGrace.duckChessFirstGuidance = false;
    m_takebackGrace.duckInverseSelected = false;
    m_takebackGrace.undoInProgress = true;
    // Chess-first recovery already applied the original observation through
    // Correction. Do not replay its chess placement into the new Duck plan.
    if (!observationAlreadyApplied) {
        runtime::DispatchAppEventToStateMachine(m_stateMachine, event);
    }
    return true;
}

bool GamePersistenceCoordinator::ValidateTakebackGraceBoardEvent(
    const runtime::AppEvent& event) {
    if (!IsBoardEvent(event.type) ||
        m_takebackGrace.prepared ||
        m_takebackGrace.undoInProgress ||
        !m_takebackGrace.armed) {
        return false;
    }
    if (m_undoHistoryFieldCount !=
            m_takebackGrace.historyFieldCountAfter ||
        m_undoHistoryRevision !=
            m_takebackGrace.historyRevisionAfter ||
        !TakebackGraceSettingsMatch()) {
        ClearTakebackGrace();
        return false;
    }

    if (m_takebackGrace.cpuResponseQueued) {
        const auto& phase = m_stateMachine.GetChessInteractionModel().phase;
        const auto& plan = phase.plan;
        const auto& progress = plan.progress;
        // Taking the shared victim off is the sole ambiguous first action.
        // Moving the computer's piece relinquishes grace to the real reply.
        if (!m_stateMachine.HasQueuedCpuMove() || !m_pendingCpuMoveUciValid ||
            phase.tag != runtime::ChessInteractionPhase::ExecutingPlan ||
            !runtime::IsCpuDirectedTransition(plan) ||
            plan.beforeOccupiedMask != m_takebackGrace.afterOccupiedMask ||
            plan.moveFrom != m_pendingCpuMoveFrom ||
            plan.moveTo != m_pendingCpuMoveTo ||
            plan.removalRequired != m_pendingCpuMoveCaptureSquareValid ||
            (plan.removalRequired &&
             plan.removalSquare != m_pendingCpuMoveCaptureSquare) ||
            progress.relocationsLiftedMask || progress.relocationsPlacedMask ||
            progress.actionAcknowledged ||
            progress.removalComplete != m_takebackGrace.ambiguousCapture) {
            ClearTakebackGrace();
            return false;
        }
    }

    const uint32_t elapsed =
        event.tMs - m_takebackGrace.armedAtMs;
    if (!m_takebackGrace.ambiguousCapture && m_takebackGrace.returnVia >= 64U &&
        !m_takebackGrace.duckChessFirstGuidance &&
        elapsed >= m_takebackGrace.durationMs) {
        ClearTakebackGrace();
        return false;
    }

    return true;
}

void GamePersistenceCoordinator::ShowTakebackGraceDuckGuidance(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    RequestCancelAllThinking();
    m_stateMachine.ClearHintMove();
    m_takebackGrace.hintOwned = false;
    m_stateMachine.CancelMovePreviewForUndo();
    m_stateMachine.HandleGuidedBoardObservation(
        changedMask, occupiedMask, event.tMs, event.seq);
    m_stateMachine.ReconcileUndoOccupancy();
}

bool GamePersistenceCoordinator::ContinueTakebackGraceDuckGuidance(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    const uint64_t inverseOrigins = SquareMask(m_takebackGrace.from) |
                                    SquareMask(m_takebackGrace.secondaryFrom);
    if ((changedMask & occupiedMask & inverseOrigins) != 0ULL) {
        m_takebackGrace.duckInverseSelected = true;
    }
    m_stateMachine.HandleBoardObservation(
        changedMask, occupiedMask, event.tMs, event.seq);
    if (occupiedMask == m_takebackGrace.afterOccupiedMask &&
        m_stateMachine.GetChessInteractionModel().phase.tag ==
            runtime::ChessInteractionPhase::Idle) {
        m_takebackGrace.duckChessFirstGuidance = false;
        if (m_takebackGrace.duckInverseSelected) {
            (void)BeginTakebackGraceUndo(event, true);
        }
    }
    return true;
}

bool GamePersistenceCoordinator::HandleTakebackGraceDuckFirst(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    const uint64_t removed = changedMask & ~occupiedMask;
    const uint64_t placed = changedMask & occupiedMask;
    const uint64_t primaryDestination =
        SquareMask(m_takebackGrace.to);
    const uint64_t secondaryDestination =
        SquareMask(m_takebackGrace.secondaryTo);
    const uint64_t inverseOrigins =
        SquareMask(m_takebackGrace.from) |
        SquareMask(m_takebackGrace.secondaryFrom);
    const uint64_t duckDestination =
        SquareMask(m_takebackGrace.duckTo);

    if ((removed & duckDestination) != 0ULL &&
        (changedMask & ~(duckDestination |
                         SquareMask(m_takebackGrace.duckFrom))) == 0ULL) {
        return BeginTakebackGraceUndo(event);
    }
    if (TryStageTakebackGraceCaptureAmbiguity(
            m_stateMachine.GetChessInteractionModel(), removed, placed)) {
        return false;
    }
    if (!IsTakebackGraceControlledChange(
            changedMask, primaryDestination | secondaryDestination)) {
        ClearTakebackGrace();
        return false;
    }
    if ((removed & (primaryDestination |
                    secondaryDestination)) != 0ULL ||
        (placed & inverseOrigins) != 0ULL) {
        m_takebackGrace.duckChessFirstGuidance = true;
        m_takebackGrace.duckInverseSelected = (placed & inverseOrigins) != 0ULL;
        ShowTakebackGraceDuckGuidance(
            event, changedMask, occupiedMask);
        return true;
    }
    ClearTakebackGrace();
    return false;
}

bool GamePersistenceCoordinator::HandleTakebackGraceCaptureAmbiguity(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    const auto& model = m_stateMachine.GetChessInteractionModel();
    const auto& phase = model.phase;
    const bool ownerMatches = m_takebackGrace.ambiguousCapture
        ? phase.tag == runtime::ChessInteractionPhase::CaptureStaged &&
          phase.selectedSquare == m_takebackGrace.to
        : phase.tag == runtime::ChessInteractionPhase::Idle;
    const uint8_t current = m_takebackGrace.returnVia < 64U
                                ? m_takebackGrace.returnVia : m_takebackGrace.to;
    const uint64_t base = m_takebackGrace.afterOccupiedMask &
                          ~SquareMask(m_takebackGrace.to);
    const uint64_t prior = model.board.occupiedMask;
    if ((!m_takebackGrace.cpuResponseQueued && !ownerMatches) ||
        (prior != base && prior != (base | SquareMask(current))) ||
        (occupiedMask & base) != base) {
        ClearTakebackGrace();
        return false;
    }

    const uint64_t extra = occupiedMask & ~base;
    const uint64_t origin = SquareMask(m_takebackGrace.from);
    const uint64_t restored = SquareMask(m_takebackGrace.restorationSquare);
    if (extra == origin || extra == (origin | restored)) {
        if (m_takebackGrace.requiresDuckFirst) {
            m_takebackGrace.duckChessFirstGuidance = true;
            m_takebackGrace.duckInverseSelected = true;
            ShowTakebackGraceDuckGuidance(event, changedMask, occupiedMask);
            return true;
        }
        return BeginTakebackGraceUndo(event);
    }

    if (extra != 0ULL) {
        const uint8_t via = ReturnTransitSquare(current, m_takebackGrace.from, extra);
        if (via >= 64U) {
            ClearTakebackGrace();
            return false;
        }
        m_takebackGrace.returnVia = via;
    }
    // Preserve the staged victim or unstarted CPU plan. A transit square and
    // its subsequent lift are real observations, not other moves or errors.
    m_stateMachine.HandleGuidedBoardObservation(
        changedMask, occupiedMask, event.tMs, event.seq);
    return true;
}

bool GamePersistenceCoordinator::TryStageTakebackGraceCaptureAmbiguity(
    const runtime::ChessInteractionModel& model,
    const uint64_t removedMask,
    const uint64_t placedMask) {
    const uint64_t destination = SquareMask(m_takebackGrace.to);
    if (removedMask != destination || placedMask != 0ULL ||
        IsGameOverVariantAware()) {
        return false;
    }
    // A queued move has one particular victim. Other theoretically legal
    // captures are irrelevant to the physical instructions being displayed.
    if (m_takebackGrace.cpuResponseQueued) {
        const auto& plan = model.phase.plan;
        if (!plan.removalRequired || plan.removalSquare != m_takebackGrace.to) {
            return false;
        }
    } else {
        const auto& position = model.acknowledged;
        const bool regularCapture = position.legalCaptureTargetsValid &&
            (position.legalCaptureTargetsMask & destination) != 0ULL;
        const bool enPassantCapture = position.enPassantTargetSquare < 64U &&
            position.enPassantCaptureSquare == m_takebackGrace.to;
        if (!regularCapture && !enPassantCapture) {
            return false;
        }
        m_stateMachine.SetHintMoveSquares(m_takebackGrace.to, m_takebackGrace.from);
        m_takebackGrace.hintOwned = true;
    }
    m_takebackGrace.ambiguousCapture = true;
    return true;
}

bool GamePersistenceCoordinator::IsTakebackGraceControlledChange(
    const uint64_t changedMask,
    const uint64_t destinationMask) const {
    const uint64_t inverseOrigins =
        SquareMask(m_takebackGrace.from) |
        SquareMask(m_takebackGrace.secondaryFrom);
    const uint64_t controlled =
        destinationMask | inverseOrigins |
        SquareMask(m_takebackGrace.restorationSquare);
    return (changedMask & ~controlled) == 0ULL;
}

bool GamePersistenceCoordinator::HandleTakebackGraceIdleInverse(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    const runtime::ChessInteractionModel& model =
        m_stateMachine.GetChessInteractionModel();
    if ((!m_takebackGrace.cpuResponseQueued &&
         model.phase.tag != runtime::ChessInteractionPhase::Idle) ||
        model.board.occupiedMask !=
            m_takebackGrace.afterOccupiedMask) {
        ClearTakebackGrace();
        return false;
    }

    const uint64_t removed = changedMask & ~occupiedMask;
    const uint64_t placed = changedMask & occupiedMask;
    const uint64_t primaryDestination =
        SquareMask(m_takebackGrace.to);
    const uint64_t secondaryDestination =
        SquareMask(m_takebackGrace.secondaryTo);
    const uint64_t destinations =
        primaryDestination | secondaryDestination;
    if ((removed & destinations) == 0ULL) {
        ClearTakebackGrace();
        return false;
    }

    if (TryStageTakebackGraceCaptureAmbiguity(
            model, removed, placed)) {
        return false;
    }
    if (!IsTakebackGraceControlledChange(
            changedMask, destinations)) {
        if (removed == primaryDestination && secondaryDestination == 0ULL) {
            // The first scan can already include a landing on the return ray.
            return HandleTakebackGraceCaptureAmbiguity(
                event, changedMask, occupiedMask);
        }
        ClearTakebackGrace();
        return false;
    }
    return BeginTakebackGraceUndo(event);
}

bool GamePersistenceCoordinator::TryHandleTakebackGraceBoardEvent(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    if (m_takebackGrace.undoInProgress) {
        return TryCancelTakebackGraceOnReseat(
            event, changedMask, occupiedMask);
    }
    if (!ValidateTakebackGraceBoardEvent(event)) {
        return false;
    }
    const auto& board = m_stateMachine.GetChessInteractionModel().board;
    if (event.seq != 0U && event.seq <= board.sequence) {
        return false;
    }
    if ((board.occupiedMask ^ occupiedMask) != changedMask) {
        ClearTakebackGrace();
        return false;
    }
    if (changedMask == 0ULL) return false;
    if (m_takebackGrace.duckChessFirstGuidance) {
        return ContinueTakebackGraceDuckGuidance(
            event, changedMask, occupiedMask);
    }
    if (m_takebackGrace.ambiguousCapture || m_takebackGrace.returnVia < 64U) {
        return HandleTakebackGraceCaptureAmbiguity(
            event, changedMask, occupiedMask);
    }
    if (m_takebackGrace.requiresDuckFirst) {
        return HandleTakebackGraceDuckFirst(
            event, changedMask, occupiedMask);
    }
    return HandleTakebackGraceIdleInverse(
        event, changedMask, occupiedMask);
}

bool GamePersistenceCoordinator::TryCancelTakebackGraceOnReseat(
    const runtime::AppEvent& event,
    const uint64_t changedMask,
    const uint64_t occupiedMask) {
    if (!m_takebackGrace.undoInProgress ||
        !m_stateMachine.IsUndoPromptActive() ||
        m_takebackGrace.requiresDuckFirst ||
        m_takebackGrace.duckChessFirstGuidance ||
        m_takebackGrace.duckInverseSelected ||
        occupiedMask != m_takebackGrace.afterOccupiedMask) {
        return false;
    }

    const auto& board = m_stateMachine.GetChessInteractionModel().board;
    if (event.seq != 0U && event.seq <= board.sequence) return false;
    const uint64_t destinations =
        SquareMask(m_takebackGrace.to) |
        SquareMask(m_takebackGrace.secondaryTo);
    const uint64_t missingDestinations =
        (m_takebackGrace.afterOccupiedMask & ~board.occupiedMask) &
        destinations;
    if (missingDestinations == 0ULL ||
        board.occupiedMask !=
            (m_takebackGrace.afterOccupiedMask & ~missingDestinations) ||
        changedMask != missingDestinations) {
        return false;
    }

    // Keep the exact reseat owned until Update has consumed any cancellation
    // request and its normal engine cleanup, including queued-search cleanup.
    m_takebackGrace.reseatCancelPending = true;
    if (!ApplyUndoRequest(1U)) {
        m_takebackGrace.reseatCancelPending = false;
        return false;
    }
    if (m_pendingUndoCommand.kind == UndoCommandKind::None) {
        m_takebackGrace.undoInProgress = false;
    }
    m_stateMachine.HandleGuidedBoardObservation(
        changedMask, occupiedMask, event.tMs, event.seq);
    return true;
}

void GamePersistenceCoordinator::CompleteTakebackGraceReseat() {
    auto& grace = m_takebackGrace;
    const auto& model = m_stateMachine.GetChessInteractionModel();
    if (m_undoHistoryFieldCount != grace.historyFieldCountAfter ||
        model.board.occupiedMask != grace.afterOccupiedMask ||
        model.phase.tag != runtime::ChessInteractionPhase::Idle ||
        !TakebackGraceSettingsMatch()) {
        ClearTakebackGrace();
        return;
    }

    // Expiry limits the next pickup, never restoration of this played turn.
    grace.armed = fxe::Millis() - grace.armedAtMs < grace.durationMs;
    grace.undoInProgress = false;
    grace.reseatCancelPending = false;
    grace.returnVia = runtime::CHESS_INTERACTION_INVALID_SQUARE;
    grace.historyRevisionAfter = m_undoHistoryRevision;
    if (grace.queuedCpuMoveUci.Empty()) {
        if (!grace.armed) ClearTakebackGrace();
        return;
    }

    litch_max::ParsedUciMove parsed;
    if (!litch_max::TryParseUciMove(grace.queuedCpuMoveUci.CStr(), parsed)) {
        ClearTakebackGrace();
        return;
    }
    const bool capture = grace.queuedCpuCaptureSquare < 64U;
    m_pendingCpuMoveUciValid = true;
    m_pendingCpuMoveUci = grace.queuedCpuMoveUci;
    m_pendingCpuMoveFrom = parsed.fromSquare;
    m_pendingCpuMoveTo = parsed.toSquare;
    m_pendingCpuMoveCaptureSquareValid = capture;
    m_pendingCpuMoveCaptureSquare = capture ? grace.queuedCpuCaptureSquare : 0U;
    grace.queuedCpuMoveUci.Clear();
    if (!QueueLiveCpuMove(parsed.fromSquare, parsed.toSquare, capture,
                          m_pendingCpuMoveCaptureSquare,
                          parsed.hasPromotion ? parsed.promotionSuffixLower : '\0')) {
        ClearPendingCpuMoveSelection();
        ClearTakebackGrace();
    } else if (!grace.armed) {
        ClearTakebackGrace();
    }
}

} // namespace modules
