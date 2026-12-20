#if defined(LITCH_S3_CALIBRATION) && LITCH_S3_CALIBRATION
#include <chrono>
#include <string>
#include <thread>
#include <ArduinoJson.h>
#include "foxie_embedded/test_support/test_assert.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/litch_max_engine.hpp"
#include "virtual_litch_session.hpp"

void CheckParkedCpuCalibration(fxe::test_support::TestResults& results) {
    modules::LitchMaxEngine engine;
    modules::AsyncThinkWorker worker;
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    runtime::VirtualLitchSession session(config, engine, worker);
    struct Cleanup {
        modules::LitchMaxEngine& engine;
        modules::AsyncThinkWorker& worker;
        ~Cleanup() { while (!worker.CancelAndJoin(engine)) std::this_thread::yield(); }
    } cleanup{engine, worker};

    constexpr uint64_t occupied = (UINT64_C(1) << 4U) | (UINT64_C(1) << 15U) |
                                  (UINT64_C(1) << 48U) | (UINT64_C(1) << 60U);
    modules::ControlMutationOutcome outcome;
    session.Reset();
    session.LoadExternalFen("4k3/7p/8/8/8/8/P7/4K3 w - - 0 1");
    session.ObserveHallMask(occupied);
    session.Advance(200U);
    session.MutateSettingJson(201U, "P1_AUTO_HINTS", "false", outcome);
    session.MutateSettingJson(202U, "P2_AUTO_HINTS", "false", outcome);
    session.MutateSettingJson(203U, "VS_CPU_PLAYER", "1", outcome);
    session.MutateSettingJson(204U, "VS_CPU_LEVEL", "1", outcome);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!session.HomeStateSnapshot().physicalMoveValid && std::chrono::steady_clock::now() < until) {
        session.Advance(worker.IsActive() ? 0U : 20U);
        std::this_thread::yield();
    }
    const auto cue = session.HomeStateSnapshot();
    results.Check(cue.physicalMoveValid && session.UndoHistoryMoveCount() == 0U,
                  "actual CPU search produces an untouched physical move cue");
    if (!cue.physicalMoveValid) return;
    std::string before;
    serializeJson(session.SettingsForPersistenceTest().Doc(), before);
    modules::GamePersistenceCoordinator* coordinator = nullptr;
    session.RunControlIngress([](void* context, modules::SettingsStore&, modules::ControlMutationService&,
                                 modules::GamePersistenceCoordinator& owner) {
        *static_cast<modules::GamePersistenceCoordinator**>(context) = &owner;
    }, &coordinator);
    if (!coordinator) return results.Check(false, "control ingress exposes its coordinator");
    results.Check(coordinator->StartBenchmark(1U, 11U, true), "calibration admits the untouched CPU cue");
    modules::EngineBenchmarkStatus status;
    results.Check(coordinator->TryGetBenchmarkStatus(status) && status.diagnostics.requested.maxNodes == 65536U,
                  "fixed-work calibration requests its advertised node ceiling");
    const auto activeCue = session.HomeStateSnapshot();
    results.Check(activeCue.physicalMoveValid && activeCue.physicalFromSquare == cue.physicalFromSquare &&
                  activeCue.physicalToSquare == cue.physicalToSquare, "compute leaves the directed move visible");
    session.ObserveHallMask(occupied & ~(UINT64_C(1) << cue.physicalFromSquare));
    const auto stopped = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (coordinator->IsBenchmarkActive() && std::chrono::steady_clock::now() < stopped) {
        session.Advance(0U);
        std::this_thread::yield();
    }
    std::string after;
    serializeJson(session.SettingsForPersistenceTest().Doc(), after);
    results.Check(coordinator->TryGetBenchmarkStatus(status) && status.cancelRequested &&
                  !coordinator->IsBenchmarkActive() && !coordinator->StartBenchmark(1U, 1U),
                  "the first Hall lift releases the worker and blocks admission during placement");
    results.Check(before == after && session.UndoHistoryMoveCount() == 0U,
                  "calibration preserves the game, settings and unexecuted CPU move");
}
#endif
