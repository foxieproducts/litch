#include <cstdio>
#include <cstring>
#include "bounded_hint_engine.hpp"

#include "foxie_embedded/millis.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/settings_store.hpp"
#include "runtime/game_state_machine.hpp"
#include "runtime/interaction_dispatcher.hpp"

namespace {

int g_failures = 0;

void CheckQueuedQuiet(const bool condition, const char* const message) {
    if (condition) {
        return;
    }
    std::printf("[FAIL] %s\n", message);
    ++g_failures;
}

struct QueuedQuietGame {
    runtime::GameStateMachine stateMachine;
    modules::SettingsStore settings;
    test_support::BoundedHintEngine engine;
    modules::GamePersistenceCoordinator coordinator;
    runtime::InteractionDispatcher dispatcher;
    uint32_t sequence = 1U;
    uint64_t initial = 0ULL;
    uint64_t afterMove = 0ULL;

    explicit QueuedQuietGame(const char* const path,
                             const uint32_t startMs,
                             const uint8_t graceSeconds = 5U)
        : stateMachine([] {
              runtime::GameStateMachineConfig config;
              config.settleDurationMs = 10U;
              config.cpuIdleDelayMs = 20U;
              config.placementStableRequiredMs = 0U;
              return config;
          }()),
          settings([&] {
              modules::SettingsStoreConfig config;
              config.path = path;
              config.deferredSaveDelayMs = 999999U;
              return config;
          }()),
          coordinator(settings, engine, stateMachine),
          dispatcher(stateMachine, coordinator) {
        fxe::ManualMillis::SetNowMs(startMs);
        CheckQueuedQuiet(settings.Load(), "queued quiet: settings load");
        settings.Doc()["TAKEBACK_GRACE_SECONDS"] = graceSeconds;
        settings.Doc()["VS_CPU_LEVEL"] = 1U;
        settings.Doc()["VS_CPU_PLAYER"] = 2U;
        settings.NotifyDocChanged();
        CheckQueuedQuiet(coordinator.LoadOrInitialize(),
                         "queued quiet: coordinator load");
        initial = stateMachine.GetExpectedOccupancyMask();
        stateMachine.DebugSetPhysicalOccupancyMask(initial);
        const uint64_t lifted = initial & ~(1ULL << 52U);
        Observe(initial, lifted);
        Observe(lifted, lifted | (1ULL << 36U));
        fxe::ManualMillis::AdvanceMs(11U);
        stateMachine.Tick();
        coordinator.Update();
        afterMove = stateMachine.GetExpectedOccupancyMask();
        moveCommittedAt = fxe::Millis();
    }

    void Observe(const uint64_t before, const uint64_t after) {
        dispatcher.DispatchBoardObservation(runtime::BoardObservationEvent{
            fxe::Millis(), sequence++, before ^ after, after});
    }

    void TickFor(const uint32_t elapsedMs) {
        fxe::ManualMillis::AdvanceMs(elapsedMs);
        stateMachine.Tick();
        coordinator.Update();
    }

    bool QueueIsUntouched() const {
        char fen[160] = {};
        return stateMachine.HasQueuedCpuMove() &&
               stateMachine.GetPhysicalOccupancyMask() == afterMove &&
               coordinator.GetUndoHistoryMoveCount() == 1U &&
               engine.GetFen(fen, sizeof(fen)) &&
               std::strcmp(fen,
                           "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1") == 0;
    }

    bool ReplyStillQueued() const {
        char fen[160] = {};
        return stateMachine.HasQueuedCpuMove() &&
               coordinator.GetUndoHistoryMoveCount() == 1U &&
               engine.GetFen(fen, sizeof(fen)) &&
               std::strcmp(fen,
                           "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1") == 0;
    }

    void LiftAndReturnAt(const uint32_t liftElapsedMs,
                         const uint32_t returnDelayMs,
                         const char* const label) {
        const uint32_t currentElapsedMs = fxe::Millis() - moveCommittedAt;
        if (liftElapsedMs > currentElapsedMs) {
            TickFor(liftElapsedMs - currentElapsedMs);
        }
        CheckQueuedQuiet(QueueIsUntouched(), label);
        const uint64_t lifted = afterMove & ~(1ULL << 36U);
        Observe(afterMove, lifted);
        CheckQueuedQuiet(stateMachine.IsUndoPromptActive() &&
                             coordinator.HasPendingUndoCommand() &&
                             !stateMachine.HasQueuedCpuMove() &&
                             !stateMachine.HasCpuIllegal() &&
                             stateMachine.GetPhysicalOccupancyMask() == lifted,
                         "queued quiet: e4 lift takes over before any CPU illegal marker");
        coordinator.Update();
        if (returnDelayMs != 0U) {
            TickFor(returnDelayMs);
        }
        const uint64_t restored = initial;
        Observe(lifted, restored);
        coordinator.Update();
        char fen[160] = {};
        CheckQueuedQuiet(engine.GetFen(fen, sizeof(fen)) &&
                             std::strcmp(fen,
                                         "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1") == 0 &&
                             coordinator.GetUndoHistoryMoveCount() == 0U &&
                             !stateMachine.HasQueuedCpuMove() &&
                             !coordinator.HasPendingUndoCommand() &&
                             !stateMachine.IsUndoPromptActive() &&
                             stateMachine.GetExpectedOccupancyMask() == initial &&
                             stateMachine.GetPhysicalOccupancyMask() == initial &&
                             stateMachine.GetHumanIllegalMask() == 0ULL &&
                             !stateMachine.HasCpuIllegal(),
                         label);
    }

    uint32_t moveCommittedAt = 0U;
};

void TestQueuedReplyStaysQuietAndAllowsFiveSecondTakeback() {
    (void)std::remove("build/test_queued_cpu_quiet_2s.json");
    QueuedQuietGame game("build/test_queued_cpu_quiet_2s.json", 120000U);
    game.TickFor(21U);
    CheckQueuedQuiet(game.QueueIsUntouched(),
                     "queued quiet: level 1 reply waits without moving pieces");
    game.LiftAndReturnAt(2000U, 200U,
                         "queued quiet: +2s inverse restores the initial game");
}

void TestReseatingE4KeepsTheQueuedReply() {
    for (const bool acknowledgeUndoBeforeReseat : {false, true}) {
        const char* const path = acknowledgeUndoBeforeReseat
            ? "build/test_queued_cpu_reseat_after_ack.json"
            : "build/test_queued_cpu_reseat_before_ack.json";
        (void)std::remove(path);
        QueuedQuietGame game(
            path, acknowledgeUndoBeforeReseat ? 161000U : 160000U);
        game.TickFor(21U);
        uint8_t queuedFrom = 64U;
        uint8_t queuedTo = 64U;
        uint8_t queuedCaptureSquare = 64U;
        bool queuedCapture = false;
        const bool queuedBeforeLift = game.stateMachine.TryGetQueuedCpuMove(
            queuedFrom, queuedTo, queuedCapture, queuedCaptureSquare);
        CheckQueuedQuiet(queuedBeforeLift && game.QueueIsUntouched(),
                         "queued reseat: capture the untouched reply first");
        if (!queuedBeforeLift) {
            continue;
        }

        game.TickFor(250U);
        const uint64_t lifted = game.afterMove & ~(1ULL << 36U);
        game.Observe(game.afterMove, lifted);
        CheckQueuedQuiet(game.stateMachine.IsUndoPromptActive() &&
                             game.coordinator.HasPendingUndoCommand(),
                         "queued reseat: lift selects takeback before reply starts");
        if (acknowledgeUndoBeforeReseat) {
            game.coordinator.Update();
        }
        game.Observe(lifted, game.afterMove);
        game.coordinator.Update();

        uint8_t finalFrom = 64U;
        uint8_t finalTo = 64U;
        uint8_t finalCaptureSquare = 64U;
        bool finalCapture = false;
        const bool finalQueued = game.stateMachine.TryGetQueuedCpuMove(
            finalFrom, finalTo, finalCapture, finalCaptureSquare);
        char fen[160] = {};
        CheckQueuedQuiet(finalQueued && finalFrom == queuedFrom &&
                             finalTo == queuedTo &&
                             finalCapture == queuedCapture &&
                             finalCaptureSquare == queuedCaptureSquare &&
                             game.engine.GetFen(fen, sizeof(fen)) &&
                             std::strcmp(fen,
                                 "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1") == 0 &&
                             game.coordinator.GetUndoHistoryMoveCount() == 1U &&
                             !game.stateMachine.IsUndoPromptActive() &&
                             !game.coordinator.HasPendingUndoCommand() &&
                             game.stateMachine.GetExpectedOccupancyMask() ==
                                 game.afterMove &&
                             game.stateMachine.GetPhysicalOccupancyMask() ==
                                 game.afterMove &&
                             !game.stateMachine.HasCpuIllegal(),
                         acknowledgeUndoBeforeReseat
                             ? "queued reseat: acknowledged inverse restores the exact reply"
                             : "queued reseat: pending inverse preserves the exact reply");

        const uint64_t liftedAgain = game.afterMove & ~(1ULL << 36U);
        game.Observe(game.afterMove, liftedAgain);
        CheckQueuedQuiet(game.stateMachine.IsUndoPromptActive() &&
                             game.coordinator.HasPendingUndoCommand() &&
                             !game.stateMachine.HasQueuedCpuMove() &&
                             !game.stateMachine.HasCpuIllegal(),
                         "queued reseat: a second lift uses the original remaining grace");
    }
}

void TestQueuedReplyCanSeatAfterGraceExpiry() {
    (void)std::remove("build/test_queued_cpu_quiet_4_9s.json");
    QueuedQuietGame game("build/test_queued_cpu_quiet_4_9s.json", 130000U);
    game.TickFor(21U);
    game.LiftAndReturnAt(4900U, 200U,
                         "queued quiet: +4.9s inverse completes after five seconds");
}

void TestQueuedReplyExpiresAtBoundaryAndWhenDisabled() {
    (void)std::remove("build/test_queued_cpu_quiet_expiry.json");
    QueuedQuietGame game("build/test_queued_cpu_quiet_expiry.json", 140000U);
    game.TickFor(21U);
    const uint32_t elapsedMs = fxe::Millis() - game.moveCommittedAt;
    game.TickFor(5000U - elapsedMs);
    const uint64_t lifted = game.afterMove & ~(1ULL << 36U);
    game.Observe(game.afterMove, lifted);
    game.coordinator.Update();
    CheckQueuedQuiet(!game.stateMachine.IsUndoPromptActive() &&
                         !game.coordinator.HasPendingUndoCommand() &&
                         game.ReplyStillQueued(),
                     "queued quiet: exact five-second boundary rejects takeback");
}

void TestQueuedReplyRespectsDisabledGrace() {
    (void)std::remove("build/test_queued_cpu_quiet_disabled.json");
    QueuedQuietGame game("build/test_queued_cpu_quiet_disabled.json", 150000U, 0U);
    game.TickFor(21U);
    game.TickFor(1U);
    const uint64_t lifted = game.afterMove & ~(1ULL << 36U);
    game.Observe(game.afterMove, lifted);
    game.coordinator.Update();
    CheckQueuedQuiet(game.ReplyStillQueued() &&
                         !game.stateMachine.IsUndoPromptActive() &&
                         !game.coordinator.HasPendingUndoCommand(),
                     "queued quiet: disabled grace does not admit queued-reply undo");
}

} // namespace

int RunPostSettleTakebackQueuedQuietTests() {
    TestQueuedReplyStaysQuietAndAllowsFiveSecondTakeback();
    TestReseatingE4KeepsTheQueuedReply();
    TestQueuedReplyCanSeatAfterGraceExpiry();
    TestQueuedReplyExpiresAtBoundaryAndWhenDisabled();
    TestQueuedReplyRespectsDisabledGrace();
    return g_failures;
}
