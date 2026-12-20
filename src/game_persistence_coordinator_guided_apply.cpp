#include <algorithm>

#include "foxie_embedded/byte_order.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "trace/trace_recorder.hpp"
namespace modules {

bool GamePersistenceCoordinator::ApplyGuidedPosition() {
    FenString decoded;
    uint8_t duck = 255;
    if (!game_history::DecodePosition(m_guidedRequest.position, m_guidedRequest.variant, decoded,
                                      duck))
        return false;
    game_history::GameId identity;
    if (!m_gameHistoryIdentityGenerator ||
        !m_gameHistoryIdentityGenerator(m_gameHistoryIdentityContext, identity) ||
        !game_history::IsValidGameId(identity))
        return false;
    const char* fen = decoded.CStr();
    if (!m_engine.SetFen(fen)) {
        return false;
    }
    m_guidedImportedBranch = true;
    ResetImportedPositionRuntime(m_guidedRequest.variant == game_history::Variant::Duck
                                     ? GameVariant::Duck
                                     : GameVariant::Classic,
                                 duck);
    if (IsDuckGame()) {
        bool whiteKing = false, blackKing = false;
        for (unsigned sq = 0; sq < 64; ++sq) {
            const auto piece = (m_guidedRequest.position.bytes[sq / 2] >> ((sq % 2) * 4)) & 15;
            whiteKing |= piece == 6;
            blackKing |= piece == 12;
        }
        if (!whiteKing || !blackKing)
            m_variantOutcome = {VariantOutcomeReason::KingCaptured,
                                whiteKing ? GameWinner::White : GameWinner::Black};
    }
    m_gameHistoryPersistence = {};
    m_gameHistoryPersistence.present = true;
    m_gameHistoryPersistence.gameId = identity;
    m_gameHistoryPersistence.lineRevision = 1;
    m_gameHistoryPersistence.currentPly = 0;
    m_gameHasAcceptedMove = true;
    m_halfmoveClockPlies = static_cast<uint16_t>(
        std::min<uint32_t>(65535, fxe::ReadU32LE(m_guidedRequest.position.bytes.data() + 34)));
    (void)m_undoBaseFen.Assign(fen);
    (void)m_cachedFen.Assign(fen);
    m_undoBaseMovedSquaresMask = 0ULL;
    ApplyEngineFenToStateMachineExpected(m_cachedFen.CStr());

    if (m_traceRecorder != nullptr && m_traceRecorder->IsActive()) {
        m_traceRecorder->RecordCheckpointEngine(m_cachedFen.CStr());
    }
    (void)m_stateMachine.TryEnterPlacementMode();
    m_engineDerived.RefreshFromEngine(m_engine);
    ClearClockTerminalOutcome();
    SeedFenHistoryFromCurrentFen();
    RefreshDrawStateFromTracking();
    m_settings.Doc()["TIMER"] = m_guidedRequest.timer;
    m_settings.NotifyDocChanged();
    m_cachedTimerSetting = m_guidedRequest.timer;
    m_gameClock.ResetFromTimerSetting(m_cachedTimerSetting,
                                      m_engineDerived.sideToMove == SideToMove::Black
                                          ? runtime::ClockSide::Black
                                          : runtime::ClockSide::White);
    if (m_guidedRequest.balances) {
        auto clock = m_gameClock.CaptureState();
        clock.remainingMsWhite = m_guidedRequest.whiteMs;
        clock.remainingMsBlack = m_guidedRequest.blackMs;
        m_gameClock.RestoreState(clock);
    }
    m_clockSessionStarted = false;
    if (m_gameClock.IsEnabled() && !IsGameOverVariantAware()) {
        m_gameClock.Start();
        m_gameClock.SetPaused(true);
        m_clockSessionStarted = true;
    }
    m_guidedWasPaused = false;
    RecordVariantTraceCheckpoint();
    m_stateMachine.SetGuidedSetupHold(true, guided_resume::Occupancy(m_guidedRequest.position));
    return true;
}
}  // namespace modules
