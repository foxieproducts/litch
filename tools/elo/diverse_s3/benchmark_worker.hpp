#pragma once
#include "modules/async_think_worker.hpp"
#include "modules/classic_search_config.hpp"
#include "modules/litch_max_engine.hpp"
#include <chrono>
#include <stdexcept>
#include <thread>

namespace benchmark {
inline void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Observation {
    modules::ThinkDiagnostics diagnostics;
    modules::UciMove move;
};

// Mirror the coordinator's compute-only admission, including imported clocks,
// seed preflight and the actual worker. Only the supplied work ceiling changes.
class Worker {
  public:
    Observation Run(unsigned id, unsigned level, uint32_t cap, bool cancelAfterRoot = false) {
        using namespace modules;
        const auto* item = GetEngineBenchmarkCase(id);
        Require(item && level >= 1 && level <= 11 && cap > 0, "invalid benchmark request");
        auto config = MakeThinkConfigForVsCpuLevel(level, 5U);
        config.maxNodes = cap;
        config.reversibleHalfmoves = item->reversibleHalfmoves;
        const auto side = item->root.side == MCUMAX_BOARD_WHITE ? SideToMove::White : SideToMove::Black;
        worker.PrepareDiagnostics(++request, ThinkRequestKind::Benchmark, config, side, false, 255U);
        config.progressObserver = worker.PrepareProgressObserver();
        config.candidateObserver = worker.PrepareCandidateObserver();
        Require(engine.StartBenchmark(id, config), "benchmark preflight failed");
        worker.RecordPreflight();
        Require(worker.Start(engine), "worker start failed");
        bool stopped = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(70);
        while (worker.IsActive()) {
            ThinkDiagnostics live;
            if (cancelAfterRoot && !stopped && worker.TryGetDiagnostics(live) && live.firstFullRootValid) {
                engine.CancelThink();
                stopped = true;
            }
            Require(std::chrono::steady_clock::now() < deadline, "native worker timeout");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Observation observation;
        auto& d = observation.diagnostics;
        Require(worker.TryGetDiagnostics(d) && d.quiescentValid && !d.active && d.finalValid,
                "missing quiescent worker statistics");
        if (cancelAfterRoot) {
            Require(stopped && d.state == ThinkState::Canceled && d.stopReason == ThinkStopReason::Canceled,
                    "active search did not cancel");
        } else {
            uint8_t progress;
            uint32_t elapsed, nodes;
            const auto state = worker.GetResult(progress, observation.move, elapsed, nodes);
            Require(state == ThinkState::Done && !observation.move.Empty() && d.effectiveValid &&
                    d.finalNodesValid && d.finalNodes == nodes, "native worker result incomplete");
        }
        Require(worker.CancelAndJoin(engine), "worker still owns the search");
        return observation;
    }
  private:
    modules::LitchMaxEngine engine;
    modules::AsyncThinkWorker worker;
    uint32_t request = 0;
};
} // namespace benchmark
