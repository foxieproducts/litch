#include "modules/new_game_guidance.hpp"

namespace modules {

void NewGameRerackSequence::Seed(const uint64_t occupancy, const bool savedGameMismatch) {
    if (occupancy != HOME) {
        phase_ = Phase::Away;
    } else {
        phase_ = savedGameMismatch ? Phase::BootHome : Phase::Idle;
    }
}

bool NewGameRerackSequence::Observe(
    const uint64_t occupancy, const uint32_t nowMs, const bool bootDisplayComplete) {
    if (occupancy != HOME) {
        phase_ = Phase::Away;
    } else if (phase_ == Phase::Away || phase_ == Phase::BootHome) {
        // A return during the splash also needs a new scan after the fade.
        // Keep the timer stopped until the whole cue can be visible.
        if (!bootDisplayComplete) {
            phase_ = Phase::BootHome;
            return false;
        }
        phase_ = Phase::Restored;
        startedMs_ = nowMs;
    } else if (phase_ == Phase::Confirmed && nowMs - startedMs_ >= CONFIRM_MS + FADE_MS) {
        Cancel();
    }
    return Active();
}

std::optional<uint32_t> NewGameRerackSequence::CueStart(const uint32_t nowMs) const {
    if (Active()) {
        // Keep the perimeter filled while an accepted request drains engine work.
        return Complete(nowMs) ? nowMs - CUE_MS : startedMs_ + HOLD_MS;
    }
    if (phase_ == Phase::Confirmed && nowMs - startedMs_ < CONFIRM_MS + FADE_MS)
        return startedMs_ - CUE_MS;
    return std::nullopt;
}

NewGameGuidanceState EvaluateNewGameGuidance(
    const runtime::InteractionModelSnapshot& snapshot) {
    constexpr uint64_t STARTING_ROWS = NewGameRerackSequence::HOME;
    constexpr uint64_t MIDDLE_RANKS = 0x0000FFFFFFFF0000ULL;
    const auto phase = snapshot.interaction.taggedState.tag;
    const bool moveWasAccepted = snapshot.render.whiteLastMoveValid ||
        snapshot.render.blackLastMoveValid;
    const uint64_t extraStartingSquares =
        snapshot.board.physicalOccupiedMask & ~snapshot.board.expectedOccupiedMask &
        STARTING_ROWS;
    const uint64_t missingMiddleSquares =
        snapshot.board.expectedOccupiedMask & ~snapshot.board.physicalOccupiedMask &
        MIDDLE_RANKS;
    const uint8_t selectedSquare = snapshot.interaction.taggedState.selectedSquare;
    const bool illegalSequentialHomeReturn =
        phase == runtime::ChessInteractionPhase::PieceLifted &&
        selectedSquare < 64U &&
        (missingMiddleSquares & (UINT64_C(1) << selectedSquare)) != 0ULL &&
        (snapshot.interaction.humanIllegalMask & extraStartingSquares) != 0ULL;
    const bool bootRecoveredHomeMismatch =
        phase == runtime::ChessInteractionPhase::Idle &&
        snapshot.interaction.placementModeActive &&
        extraStartingSquares != 0ULL && missingMiddleSquares != 0ULL;
    // Lifting opposing pieces during cleanup can stage or start a capture.
    // An ordinary capture ends on an already-occupied square. It cannot
    // account for a complete rack with a newly occupied home square.
    const auto& action = snapshot.interaction.taggedState;
    const bool abandonedCapture =
        snapshot.board.physicalOccupiedMask == STARTING_ROWS &&
        extraStartingSquares != 0ULL && missingMiddleSquares != 0ULL &&
        action.pendingActionToken == 0U &&
        (phase == runtime::ChessInteractionPhase::CaptureStaged ||
         (phase == runtime::ChessInteractionPhase::ExecutingPlan &&
          action.plan.source == runtime::PhysicalTransitionSource::Human &&
          action.plan.kind == runtime::PhysicalTransitionKind::Capture &&
          !action.plan.progress.actionAcknowledged));
    const bool ordinaryMismatch =
        ((phase == runtime::ChessInteractionPhase::Idle ||
          phase == runtime::ChessInteractionPhase::Correction) &&
         !snapshot.interaction.placementModeActive) ||
        illegalSequentialHomeReturn || bootRecoveredHomeMismatch;
    const bool stableMismatch =
        ((ordinaryMismatch && !runtime::HasActivePhysicalPlan(snapshot.interaction)) ||
         abandonedCapture) &&
        !snapshot.interaction.guidedSetupActive &&
        !snapshot.interaction.undoPromptActive &&
        !snapshot.interaction.duckUndoRelocationPending &&
        !snapshot.interaction.kingQueenSwapPromptActive &&
        !snapshot.game.cpuThinking &&
        !snapshot.game.initialVariantValidationActive &&
        !snapshot.system.safeModeActive && !snapshot.system.hardwareTestActive &&
        !snapshot.system.amptestActive && !snapshot.system.otaInProgress;
    const bool ordinaryDuckChess = snapshot.game.variant != GameVariant::Duck ||
        snapshot.game.duckTurnPhase == DuckTurnPhase::ChessMove;
    if (!moveWasAccepted || !stableMismatch || !ordinaryDuckChess ||
        (snapshot.game.variant != GameVariant::Classic &&
         snapshot.game.variant != GameVariant::Duck)) {
        return {};
    }

    NewGameGuidanceState state;
    state.extraStartingSquares = extraStartingSquares;
    state.missingMiddleSquares = missingMiddleSquares;
    state.active = state.extraStartingSquares != 0ULL;
    return state;
}

} // namespace modules
