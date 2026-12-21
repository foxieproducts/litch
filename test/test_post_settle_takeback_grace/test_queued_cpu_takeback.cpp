#include "bounded_hint_engine.hpp"
#include <cstdio>

#include "foxie_embedded/millis.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/settings_store.hpp"
#include "runtime/game_state_machine.hpp"
#include "runtime/interaction_dispatcher.hpp"

namespace {

int g_failures = 0;

void CheckQueuedCpu(const bool condition, const char* const message) {
    if (condition) {
        return;
    }
    std::printf("[FAIL] %s\n", message);
    ++g_failures;
}

void DispatchQueuedCpuObservation(runtime::InteractionDispatcher& dispatcher,
                                  uint32_t& sequence,
                                  const uint64_t before,
                                  const uint64_t after) {
    dispatcher.DispatchBoardObservation(runtime::BoardObservationEvent{
        fxe::Millis(), sequence++, before ^ after, after});
}

void TestQueuedCpuCaptureKeepsTakebackCandidate() {
    constexpr const char* fen =
        "7k/8/6K1/6p1/2B2R2/8/8/8 w - - 0 1";
    const auto run = [](const char* const path,
                        const uint32_t liftAtMs,
                        const uint8_t captureOrder) {
        (void)std::remove(path);
        fxe::ManualMillis::SetNowMs(100000U + liftAtMs);
        modules::SettingsStoreConfig settingsConfig;
        settingsConfig.path = path;
        settingsConfig.deferredSaveDelayMs = 999999U;
        runtime::GameStateMachineConfig stateConfig;
        stateConfig.settleDurationMs = 10U;
        stateConfig.cpuIdleDelayMs = 20U;
        stateConfig.placementStableRequiredMs = 0U;
        runtime::GameStateMachine stateMachine(stateConfig);
        modules::SettingsStore settings(settingsConfig);
        test_support::BoundedHintEngine engine;
        CheckQueuedCpu(settings.Load(), "queued CPU takeback: settings load");
        settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
        settings.Doc()["VS_CPU_LEVEL"] = 1U;
        settings.Doc()["VS_CPU_PLAYER"] = 2U;
        modules::GamePersistenceCoordinator coordinator(
            settings, engine, stateMachine);
        CheckQueuedCpu(coordinator.LoadOrInitialize(),
                       "queued CPU takeback: coordinator load");
        CheckQueuedCpu(coordinator.LoadExternalFen(fen),
                       "queued CPU takeback: forced-capture FEN load");
        stateMachine.ApplyPhysicalOccupancySnapshot(
            stateMachine.GetExpectedOccupancyMask());
        stateMachine.Tick();
        runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
        uint32_t sequence =
            stateMachine.GetLastBoardObservationSequence() + 1U;

        const uint64_t start = stateMachine.GetExpectedOccupancyMask();
        const uint64_t rookLifted = start & ~(1ULL << 37U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, start, rookLifted);
        const uint64_t rookPlaced = rookLifted | (1ULL << 39U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, rookLifted, rookPlaced);
        fxe::ManualMillis::AdvanceMs(11U);
        dispatcher.DispatchTick(fxe::Millis());
        coordinator.Update();
        const uint32_t moveCommittedAt = fxe::Millis();
        CheckQueuedCpu(coordinator.GetUndoHistoryMoveCount() == 1U,
                       "queued CPU takeback: human rook move committed");

        for (uint8_t tick = 0U;
             tick < 30U && !stateMachine.HasQueuedCpuMove(); ++tick) {
            fxe::ManualMillis::AdvanceMs(tick == 0U ? 21U : 10U);
            stateMachine.Tick();
            coordinator.Update();
        }
        uint8_t cpuFrom = 64U;
        uint8_t cpuTo = 64U;
        uint8_t captureSquare = 64U;
        bool capture = false;
        const bool queued = stateMachine.TryGetQueuedCpuMove(
            cpuFrom, cpuTo, capture, captureSquare);
        CheckQueuedCpu(queued && cpuFrom == 30U && cpuTo == 39U &&
                           capture && captureSquare == 39U,
                       "queued CPU takeback: only legal response is g5xh4");
        if (!queued || cpuFrom != 30U || cpuTo != 39U) {
            return;
        }

        const uint32_t elapsed = fxe::Millis() - moveCommittedAt;
        CheckQueuedCpu(elapsed <= liftAtMs,
                       "queued CPU takeback: CPU choice queues before grace sample");
        if (elapsed < liftAtMs) {
            fxe::ManualMillis::AdvanceMs(liftAtMs - elapsed);
        }

        if (captureOrder != 0U && captureOrder != 3U) {
            uint64_t occupied = rookPlaced;
            if (captureOrder == 1U) {
                const uint64_t victimLifted = occupied & ~(1ULL << 39U);
                DispatchQueuedCpuObservation(
                    dispatcher, sequence, occupied, victimLifted);
                occupied = victimLifted;
                coordinator.Update();
                CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                                   !stateMachine.HasCpuIllegal() &&
                                   !stateMachine.IsUndoPromptActive(),
                               "queued CPU capture: victim-first lift keeps reply executable");
            }
            const uint64_t moverLifted = occupied & ~(1ULL << 30U);
            DispatchQueuedCpuObservation(
                dispatcher, sequence, occupied, moverLifted);
            occupied = moverLifted;
            coordinator.Update();
            CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                               !stateMachine.HasCpuIllegal() &&
                               !stateMachine.IsUndoPromptActive(),
                           captureOrder == 1U
                               ? "queued CPU capture: mover follows victim without stale takeback"
                               : "queued CPU capture: mover-first lift remains executable");
            if (captureOrder == 2U) {
                const uint64_t victimLifted = occupied & ~(1ULL << 39U);
                DispatchQueuedCpuObservation(
                    dispatcher, sequence, occupied, victimLifted);
                occupied = victimLifted;
                coordinator.Update();
            }
            const uint64_t captured = occupied | (1ULL << 39U);
            DispatchQueuedCpuObservation(
                dispatcher, sequence, occupied, captured);
            fxe::ManualMillis::AdvanceMs(11U);
            dispatcher.DispatchTick(fxe::Millis());
            coordinator.Update();
            char capturedFen[160] = {};
            const bool fenRead = engine.GetFen(capturedFen, sizeof(capturedFen));
            CheckQueuedCpu(!stateMachine.HasQueuedCpuMove() &&
                               coordinator.GetUndoHistoryMoveCount() == 2U &&
                               stateMachine.GetExpectedOccupancyMask() == captured &&
                               stateMachine.GetPhysicalOccupancyMask() == captured &&
                               stateMachine.GetHumanIllegalMask() == 0ULL &&
                               !stateMachine.HasCpuIllegal() && fenRead &&
                               std::strcmp(capturedFen,
                                   "7k/8/6K1/8/2B4p/8/8/8 w - - 0 1") == 0,
                           captureOrder == 1U
                               ? "queued CPU capture: victim-first order commits the real reply"
                               : "queued CPU capture: mover-first order commits the real reply");
            return;
        }

        const uint64_t cpuTargetLifted = rookPlaced & ~(1ULL << 39U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, rookPlaced, cpuTargetLifted);
        coordinator.Update();
        if (captureOrder == 3U) {
            const uint64_t targetReseated =
                cpuTargetLifted | (1ULL << 39U);
            DispatchQueuedCpuObservation(
                dispatcher, sequence, cpuTargetLifted, targetReseated);
            coordinator.Update();
            CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                               !coordinator.HasPendingUndoCommand() &&
                               !stateMachine.IsUndoPromptActive() &&
                               !stateMachine.HasCpuIllegal() &&
                               !stateMachine.HasHumanIllegal() &&
                               stateMachine.GetExpectedOccupancyMask() ==
                                   rookPlaced &&
                               stateMachine.GetPhysicalOccupancyMask() ==
                                   rookPlaced &&
                               coordinator.GetUndoHistoryMoveCount() == 1U,
                           "queued CPU capture: target reseat releases the staged victim and keeps the reply");
            return;
        }
        CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                           coordinator.GetUndoHistoryMoveCount() == 1U &&
                           !coordinator.HasPendingUndoCommand() &&
                           !stateMachine.HasCpuIllegal() &&
                           stateMachine.GetPhysicalOccupancyMask() ==
                               cpuTargetLifted &&
                           stateMachine.GetChessInteractionModel().board.occupiedMask ==
                               cpuTargetLifted,
                       liftAtMs == 2000U
                           ? "queued CPU takeback: +2s victim lift preserves reply and grace"
                           : "queued CPU takeback: +4.9s victim lift preserves reply and grace");
        if (liftAtMs >= 4900U) {
            fxe::ManualMillis::AdvanceMs(200U);
            coordinator.Update();
            CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                               coordinator.GetUndoHistoryMoveCount() == 1U &&
                               !coordinator.HasPendingUndoCommand() &&
                               !stateMachine.HasCpuIllegal(),
                           "queued CPU takeback: in-window victim lift remains eligible across 5s");
        }

        // Rook returns through g4, with lift and placement observed separately.
        const uint64_t rookOnG4 = cpuTargetLifted | (1ULL << 38U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, cpuTargetLifted, rookOnG4);
        coordinator.Update();
        CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                           !stateMachine.HasCpuIllegal() &&
                           stateMachine.GetPhysicalOccupancyMask() == rookOnG4 &&
                           stateMachine.GetChessInteractionModel().board.occupiedMask ==
                               rookOnG4 &&
                           coordinator.GetUndoHistoryMoveCount() == 1U,
                       "queued CPU takeback: legal ray midpoint stays an observed pending change");
        const uint64_t g4Lifted = rookOnG4 & ~(1ULL << 38U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, rookOnG4, g4Lifted);
        coordinator.Update();
        CheckQueuedCpu(stateMachine.HasQueuedCpuMove() &&
                           !stateMachine.HasCpuIllegal() &&
                           stateMachine.GetPhysicalOccupancyMask() == g4Lifted &&
                           stateMachine.GetChessInteractionModel().board.occupiedMask ==
                               g4Lifted &&
                           coordinator.GetUndoHistoryMoveCount() == 1U,
                       "queued CPU takeback: re-lift keeps the same observed candidate");
        const uint64_t sourceRestored = g4Lifted | (1ULL << 37U);
        DispatchQueuedCpuObservation(
            dispatcher, sequence, g4Lifted, sourceRestored);
        coordinator.Update();

        char restoredFen[160] = {};
        CheckQueuedCpu(!stateMachine.HasQueuedCpuMove() &&
                           coordinator.GetUndoHistoryMoveCount() == 0U,
                       "queued CPU takeback: exact inverse cancels queued capture and rewinds once");
        CheckQueuedCpu(engine.GetFen(restoredFen, sizeof(restoredFen)) &&
                           std::strcmp(restoredFen, fen) == 0 &&
                           stateMachine.GetPhysicalOccupancyMask() == start &&
                           stateMachine.GetHumanIllegalMask() == 0ULL &&
                           !stateMachine.HasCpuIllegal(),
                       "queued CPU takeback: exact position, clock-safe history and clean board restored");
    };

    run("build/test_takeback_queued_cpu_2s.json", 2000U, 0U);
    run("build/test_takeback_queued_cpu_4_9s.json", 4900U, 0U);
    run("build/test_takeback_queued_cpu_victim_first.json", 100U, 1U);
    run("build/test_takeback_queued_cpu_mover_first.json", 100U, 2U);
    run("build/test_takeback_queued_cpu_target_reseat.json", 2000U, 3U);
}

} // namespace

int RunPostSettleTakebackQueuedCpuTests() {
    TestQueuedCpuCaptureKeepsTakebackCandidate();
    return g_failures;
}
