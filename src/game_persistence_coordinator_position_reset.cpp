#include "modules/game_persistence_coordinator.hpp"

namespace modules {

// Both callers have validated the entire target and quiesced the engine.
// This deliberately does not allocate an identity, choose a clock policy,
// alter the guided transaction, or publish persistence.
void GamePersistenceCoordinator::ResetImportedPositionRuntime(const GameVariant variant,
                                                              const uint8_t duckSquare) {
    ClearPhoneUse();
    ClearPendingCpuMoveSelection();
    m_hintPendingStart = false;
    m_cancelAllThinkingRequested = false;
    m_stateMachine.SetHintDisplayRequested(false);
    m_stateMachine.ClearHintMove();
    ClearCachedHintResults();
    m_hintLastSideToMoveValid = false;

    m_gameVariant = variant;
    m_duckSquare = duckSquare;
    m_duckTurnPhase = DuckTurnPhase::ChessMove;
    m_variantOutcome = VariantOutcome{};
    m_pendingDuckTurn = PendingDuckChessTurn{};
    m_stagedDuckChessUndoPending = false;
    m_externalizedDuckChessActionPending = false;
    m_externalizedDuckRelocationActionPending = false;
    m_externalizedDuckUndoActionPending = false;
    m_externalizedDuckRedoActionPending = false;
    m_externalizedDuckFixedActionValid = false;
    m_externalizedDuckRedoStartPending = false;
    m_externalizedDuckFrom = INVALID_DUCK_SQUARE;
    m_externalizedDuckTo = INVALID_DUCK_SQUARE;
    m_duckUndoRelocationPending = false;
    m_duckRedoRelocationPending = false;
    m_duckUndoRequestedCount = 0U;
    m_variantDetectionArmed = false;

    m_promotionPending = false;
    m_restoredPromotionRequiresChoice = false;
    m_stateMachine.ResetForExternalEngineMutation();
    m_stateMachine.ClearMovedSquares();
    ClearUndoHistory();
    ClearFenHistory();
}

}  // namespace modules
