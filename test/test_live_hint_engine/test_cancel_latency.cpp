#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include <litch_max/fen_constants.hpp>
#include "modules/async_think_worker.hpp"
#include "modules/engine_benchmark.hpp"
#include "modules/litch_max_engine.hpp"

namespace {

using Clock = std::chrono::steady_clock;

bool CancelDuringSearch(modules::LitchMaxEngine& engine, modules::AsyncThinkWorker& worker,
                        const uint8_t caseId, const uint32_t targetNodes, const uint32_t request,
                        long long& cancelMicroseconds) {
    const auto& position = *modules::GetEngineBenchmarkCase(caseId);
    char before[litch_max::FEN_BUFFER_CAPACITY]{};
    if (!engine.SetFen(position.fen) || !engine.GetFen(before, sizeof(before))) return false;

    modules::ThinkConfig config;
    config.continuousAnalysis = true;
    config.maxThinkMs = 5000U;
    config.reversibleHalfmoves = position.reversibleHalfmoves;
    worker.PrepareDiagnostics(request, modules::ThinkRequestKind::Hint, config,
                              engine.GetSideToMove(), false, 255U);
    config.candidateObserver = worker.PrepareCandidateObserver();
    config.progressObserver = worker.PrepareProgressObserver(true);
    if (!engine.StartThink(config) || !worker.Start(engine)) return false;

    // Only count cancellation after the production worker has published search work.
    while (worker.IsActive() && worker.PublishedNodeCount() < targetNodes) {
        std::this_thread::yield();
    }
    const bool activeAtThreshold = worker.IsActive() && worker.PublishedNodeCount() >= targetNodes;
    const auto cancelStart = Clock::now();
    while (!worker.CancelAndJoin(engine)) std::this_thread::yield();
    cancelMicroseconds = std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now() - cancelStart).count();

    modules::ThinkDiagnostics diagnostic;
    modules::ThinkCandidate stale;
    char after[litch_max::FEN_BUFFER_CAPACITY]{};
    return activeAtThreshold && worker.TryGetDiagnostics(diagnostic) &&
           diagnostic.requestId == request && diagnostic.finalValid && diagnostic.quiescentValid &&
           diagnostic.state == modules::ThinkState::Canceled && worker.PublishedNodeCount() == 0U &&
           !worker.TryGetPublishedCandidate(stale) && engine.GetFen(after, sizeof(after)) &&
           std::strcmp(before, after) == 0;
}

} // namespace

int RunClassicCancelLatencyPanel() {
    constexpr std::array<uint8_t, 4> cases{1U, 2U, 3U, 6U};
    constexpr std::array<uint32_t, 3> targets{128U, 2048U, 8192U};
    constexpr size_t repeats = 2U;
    std::array<long long, cases.size() * targets.size() * repeats> samples{};
    modules::LitchMaxEngine engine;
    modules::AsyncThinkWorker worker;
    engine.Reset();
    size_t sample = 0U;
    for (size_t repeat = 0U; repeat < repeats; ++repeat) {
        for (const uint8_t caseId : cases) {
            for (const uint32_t target : targets) {
                if (!CancelDuringSearch(engine, worker, caseId, target,
                                        static_cast<uint32_t>(sample + 1U), samples[sample])) {
                    std::fprintf(stderr, "Classic cancellation failed at case %u, target %u, repeat %zu\n",
                                 static_cast<unsigned>(caseId), static_cast<unsigned>(target), repeat);
                    return 1;
                }
                ++sample;
            }
        }
    }
    std::sort(samples.begin(), samples.end());
    // Nearest-rank percentiles. Host scheduling and thread joining are part of each observation.
    std::printf("[CLASSIC_CANCEL] host_samples=%zu median_us=%lld p95_us=%lld max_us=%lld\n",
                samples.size(), samples[(sample - 1U) / 2U], samples[(95U * sample - 1U) / 100U],
                samples.back());
    return 0;
}
