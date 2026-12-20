#include "modules/new_game_guidance.hpp"

namespace modules {

NewGameGuidanceState EvaluateNewGameGuidance(
    const runtime::InteractionModelSnapshot& snapshot) {
    constexpr uint64_t STARTING_ROWS = 0xFFFF00000000FFFFULL;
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
    const bool stableMismatch =
        (((phase == runtime::ChessInteractionPhase::Idle ||
           phase == runtime::ChessInteractionPhase::Correction) &&
          !snapshot.interaction.placementModeActive) ||
         illegalSequentialHomeReturn || bootRecoveredHomeMismatch) &&
        !snapshot.interaction.guidedSetupActive &&
        !runtime::HasActivePhysicalPlan(snapshot.interaction) &&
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
