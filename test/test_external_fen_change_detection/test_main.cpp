#include "bounded_hint_engine.hpp"
#include <cstdio>

#include "foxie_embedded/millis.hpp"
#include "modules/guided_resume.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/litch_max_engine.hpp"
#include "modules/settings_store.hpp"
#include "runtime/clock.hpp"
#include "runtime/game_state_machine.hpp"

namespace {

int g_failures = 0;

void Check(const bool cond, const char* msg) {
    if (cond) {
        return;
    }

    std::printf("[FAIL] %s\n", msg);
    ++g_failures;
}

uint8_t g_nextHistoryIdentity = 1U;

bool GenerateHistoryIdentity(
    void*, modules::game_history::GameId& outIdentity) {
    outIdentity = {};
    outIdentity.bytes[0U] = g_nextHistoryIdentity++;
    outIdentity.bytes[15U] = 0xA5U;
    return true;
}

class RecordingThinkConfigEngine final : public modules::IEngine {
public:
    void Reset() override { m_engine.Reset(); }
    bool SetFen(const char* fen) override { return m_engine.SetFen(fen); }
    bool GetFen(char* fen, size_t size) const override { return m_engine.GetFen(fen, size); }
    bool ApplyUciMove(const char* move) override { return m_engine.ApplyUciMove(move); }
    modules::SideToMove GetSideToMove() const override { return m_engine.GetSideToMove(); }
    bool IsInCheck(modules::SideToMove side) const override { return m_engine.IsInCheck(side); }
    bool IsInCheckmate(modules::SideToMove side) const override {
        return m_engine.IsInCheckmate(side);
    }
    bool IsInStalemate(modules::SideToMove side) const override {
        return m_engine.IsInStalemate(side);
    }
    bool GetLegalDestinationsMask(uint8_t from, uint64_t& mask) override {
        return m_engine.GetLegalDestinationsMask(from, mask);
    }
    bool StartThink(const modules::ThinkConfig& config) override {
        lastConfig = config;
        sawThink = true;
        return false;
    }
    void CancelThink() override { m_engine.CancelThink(); }
    modules::ThinkState PollThinkProgress(uint8_t& progress,
                                          modules::UciMove& move) override {
        return m_engine.PollThinkProgress(progress, move);
    }
    bool GetLastThinkStats(modules::ThinkStats& stats) const override {
        return m_engine.GetLastThinkStats(stats);
    }

    modules::ThinkConfig lastConfig{};
    bool sawThink = false;

private:
    modules::LitchMaxEngine m_engine;
};

void GuidedBranchIsRetiredByExternalReplacement() {
    constexpr const char* replacementFen =
        "8/8/8/8/8/8/3P4/4K2k b - - 0 1";

    modules::SettingsStoreConfig config;
    config.path = "build/test_external_fen_guided_branch.json";
    config.deferredSaveDelayMs = 999999;
    (void)std::remove(config.path);
    runtime::GameStateMachineConfig stateConfig;
    stateConfig.settleDurationMs = 10;
    stateConfig.cpuIdleDelayMs = 0;
    stateConfig.placementStableRequiredMs = 0;
    runtime::GameStateMachine stateMachine(stateConfig);
    stateMachine.Reset();
    modules::SettingsStore settings(config);
    Check(settings.Load(), "guided branch settings load");
    // A committed guided import persists this marker so the imported root's
    // FEN counters are not mistaken for an unobserved move prefix.
    settings.Doc()[modules::guided_resume::BRANCH_KEY] = true;
    settings.Doc()["VS_CPU_LEVEL"] = 1U;
    settings.Doc()["VS_CPU_PLAYER"] = 2U;
    RecordingThinkConfigEngine engine;
    engine.Reset();
    modules::GamePersistenceCoordinator coordinator(settings, engine, stateMachine);
    coordinator.SetGameHistoryIdentityGenerator(&GenerateHistoryIdentity);
    Check(coordinator.LoadOrInitialize(), "guided branch coordinator init");
    const auto guidedHistory = coordinator.GetGameHistoryPersistenceState();

    stateMachine.ApplyPhysicalOccupancySnapshot(0xffff00000000ffffULL);
    stateMachine.Tick();
    coordinator.Update();
    Check(engine.SetFen(replacementFen), "external replacement changes guided position");
    coordinator.Update();
    const auto externalHistory = coordinator.GetGameHistoryPersistenceState();
    Check(externalHistory.gameId != guidedHistory.gameId,
          "external position replaces the imported guided branch");
    stateMachine.ApplyPhysicalOccupancySnapshot((1ULL << 51U) |
                                                (1ULL << 60U) |
                                                (1ULL << 63U));
    stateMachine.ExitPlacementMode();
    stateMachine.Tick();
    coordinator.Update();
    Check(engine.sawThink &&
              engine.lastConfig.reversibleHalfmoves == UINT16_MAX,
          "external replacement no longer supplies guided clock authority to search");
}

} // namespace

int main() {
    std::puts("[EXTERNAL_FEN_CHANGE_DETECTION] start");

    fxe::ScopedMillisProviderOverride millisGuard(&fxe::ManualMillisProvider);
    fxe::ManualMillis::SetNowMs(1000);

    modules::SettingsStoreConfig cfg;
    cfg.path = "build/test_external_fen_change_detection.json";
    cfg.deferredSaveDelayMs = 999999;

    (void)std::remove(cfg.path);
    (void)std::remove("build/test_external_fen_change_detection.json.bak");
    (void)std::remove("build/test_external_fen_change_detection.json.tmp");

    runtime::ManualClock clock(1000);
    runtime::GameStateMachineConfig smCfg;
    smCfg.settleDurationMs = 10;
    smCfg.cpuIdleDelayMs = 999999;
    smCfg.placementStableRequiredMs = 0;

    runtime::GameStateMachine sm(smCfg);
    sm.Reset();

    modules::SettingsStore settings(cfg);
    Check(settings.Load(), "settings load");

    test_support::BoundedHintEngine engine;
    engine.Reset();

    modules::GamePersistenceCoordinator coord(settings, engine, sm);
    coord.SetGameHistoryIdentityGenerator(&GenerateHistoryIdentity);
    Check(coord.LoadOrInitialize(), "LoadOrInitialize");
    const modules::GameHistoryPersistenceState firstHistory =
        coord.GetGameHistoryPersistenceState();
    Check(firstHistory.present && firstHistory.gameId.bytes[0U] == 1U &&
              firstHistory.lineRevision == 1U &&
              firstHistory.currentPly == 0U &&
              !firstHistory.captureIncomplete,
          "fresh game receives a persistent archive identity");

    const uint32_t savesBefore = settings.GetSaveCount();

    // Suppress polling while thinking is active (engine GetFen can be transient).
    sm.SetCpuThinkingActive(true);
    Check(engine.SetFen("8/8/8/8/8/8/8/8 w - - 0 1"), "engine SetFen (thinking)");
    coord.Update();
    Check(settings.GetSaveCount() == savesBefore, "no save while cpu thinking active");
    Check(!sm.ConsumeCheckCacheRefreshRequested(), "no refresh while cpu thinking active");
    sm.SetCpuThinkingActive(false);

    // Suppress polling while overlay active.
    sm.SetTextOverlayActive(true);
    sm.SetExpectedOccupancyMask((1ULL << 5) | (1ULL << 10));
    Check(engine.SetFen("8/8/8/8/8/8/8/8 w - - 0 1"), "engine SetFen");
    coord.Update();

    Check(settings.GetSaveCount() == savesBefore, "no save while overlay active");
    Check(!sm.ConsumeCheckCacheRefreshRequested(), "no refresh while overlay active");

    // Allow polling and confirm external mutation is detected.
    sm.SetTextOverlayActive(false);
    coord.Update();

    Check(settings.GetSaveCount() == savesBefore,
          "external mutation queues a debounced save after overlay clears");
    const modules::GameHistoryPersistenceState replacedHistory =
        coord.GetGameHistoryPersistenceState();
    Check(replacedHistory.present &&
              replacedHistory.gameId.bytes[0U] == 2U &&
              replacedHistory.gameId != firstHistory.gameId &&
              replacedHistory.currentPly == 1U &&
              replacedHistory.captureIncomplete,
          "external position replacement starts an explicitly partial archive");
    Check(sm.ConsumeCheckCacheRefreshRequested(), "refresh requested after mutation");
    Check(sm.GetExpectedOccupancyMask() == 0, "external mutation reapplies acknowledged expected occupancy");
    Check(settings.SaveNow(),
          "external mutation reaches storage after debounce simulation");
    Check(settings.GetSaveCount() == savesBefore + 1U,
          "external mutation completes one deferred save");

    sm.ApplyPhysicalOccupancySnapshot(1ULL << 5);
    sm.SetExpectedOccupancyMask((1ULL << 5) | (1ULL << 10));
    sm.SetExpectedSideToMove(modules::PersistedSide::White);
    sm.SetExpectedMoverAndOpponentOccupancyMasks((1ULL << 60), (1ULL << 4));
    sm.SetExpectedKingAndRookOccupancyMasks((1ULL << 60), 0);
    sm.SetHintDisplayRequested(true);
    sm.SetHintMoveSquares(12, 20);
    sm.SetLastMoveForSide(modules::PersistedSide::White, 8, 16);
    sm.SetLastMoveMostRecentSide(modules::PersistedSide::White);
    sm.TriggerAllPiecesFlash(5000);
    Check(sm.StartKingQueenSwapPrompt((1ULL << 4) | (1ULL << 60)), "seed swap prompt before direct reset");

    sm.ResetForExternalEngineMutation();

    Check(sm.GetPhysicalOccupancyMask() == (1ULL << 5), "external reset preserves physical occupancy");
    Check(sm.GetExpectedOccupancyMask() == ((1ULL << 5) | (1ULL << 10)), "external reset preserves expected occupancy");
    uint8_t moverKingSquare = 0;
    Check(sm.TryGetExpectedMoverKingSquare(moverKingSquare) && moverKingSquare == 60,
          "external reset preserves the rest of the acknowledged expected model");
    Check(sm.ConsumeCheckCacheRefreshRequested(), "direct external reset requests refresh");
    Check(!sm.IsHintDisplayRequested(), "external mutation clears hint display request");
    uint8_t hintFrom = 0;
    uint8_t hintTo = 0;
    Check(!sm.TryGetHintMoveSquares(hintFrom, hintTo), "external mutation clears hint move");
    modules::PersistedSide recentSide = modules::PersistedSide::Unknown;
    Check(!sm.TryGetLastMoveMostRecentSide(recentSide), "external mutation clears last-move side");
    Check(!sm.IsAllPiecesFlashActive(), "external mutation clears all-pieces flash");
    Check(!sm.IsKingQueenSwapPromptActive(), "external mutation clears king/queen swap prompt");
    Check(sm.TryEnterPlacementMode(), "external reset preserves immediate placement stability");

    GuidedBranchIsRetiredByExternalReplacement();

    if (g_failures == 0) {
        std::puts("[EXTERNAL_FEN_CHANGE_DETECTION] ok");
        return 0;
    }

    std::printf("[EXTERNAL_FEN_CHANGE_DETECTION] failures=%d\n", g_failures);
    return 1;
}
