#include "hint_work_player.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <string>

#include <foxie_embedded/millis.hpp>
#include <litch_max/chess_notation.hpp>
#include "modules/classic_search_config.hpp"

namespace {
constexpr uint32_t SAMPLE_MS = 5000U;
constexpr uint32_t WINDOW_MS = 90000U;
constexpr uint32_t RELEASE_MS = 500U;
constexpr uint32_t CLOCK_START = 1U;

struct Sample {
    modules::LitchMaxEngine& engine;
    uint32_t work;
    uint32_t progress = 0U;
    uint32_t lastInBudgetProgress = 0U;
    uint32_t acceptedPublications = 0U;
    bool invalidPublication = false;
    std::array<uint64_t, 64> legal{};
    modules::ThinkCandidate displayed{};
    modules::ThinkCandidate published{};
    modules::ThinkCandidate completed{};

    // The production coordinator caches every mover's destinations before
    // worker start and consumes publications from immutable candidate metadata.
    bool PrepareLegality() {
        const auto side = engine.GetSideToMove() == modules::SideToMove::White
            ? modules::LitchMaxEngine::PieceSide::White : modules::LitchMaxEngine::PieceSide::Black;
        for (uint8_t from = 0U; from < legal.size(); ++from) {
            if (engine.GetPieceSideAtSquare(from) == side &&
                !engine.GetLegalDestinationsMask(from, legal[from])) return false;
        }
        return true;
    }

    static void Progress(void* context, uint32_t nodes) {
        auto& sample = *static_cast<Sample*>(context);
        sample.progress = nodes;
        if (nodes > sample.work) {
            sample.engine.CancelThink();
            return;
        }
        sample.lastInBudgetProgress = nodes;
        // This player selects only the snapshot at five seconds. At that
        // instant the 500ms release hold has elapsed. Opening that hold for
        // all eligible roots below this work boundary yields the same latest
        // root for an unheld stable display; it does not model first-cue time.
        fxe::ManualMillis::SetNowMs(CLOCK_START + SAMPLE_MS);
    }

    static void Completed(void* context, const modules::ThinkCandidate& root) {
        auto& sample = *static_cast<Sample*>(context);
        if (root.scoreValid && root.completedNodes <= sample.work) sample.completed = root;
    }

    static void Published(void* context, const modules::ThinkCandidate& candidate) {
        auto& sample = *static_cast<Sample*>(context);
        if (sample.progress > sample.work) return;
        sample.published = candidate;
        if (candidate.isDuck || candidate.source != modules::ThinkCandidateSource::Search ||
            !candidate.IsAvailable() || !candidate.scoreValid || candidate.replayed ||
            ((sample.legal[candidate.fromSquare] >> candidate.toSquare) & 1U) == 0U) {
            sample.invalidPublication = true;
            return;
        }
        ++sample.acceptedPublications;
        sample.displayed = candidate;
    }
};

std::string Move(const modules::ThinkCandidate& candidate) {
    modules::UciMove move;
    if (!candidate.IsAvailable() ||
        !litch_max::TryFormatUciMove(candidate.fromSquare, candidate.toSquare, candidate.promotion, move)) return {};
    return move.CStr();
}

void PrintRoot(const char* name, const modules::ThinkCandidate& candidate) {
    std::cout << ",\"" << name << "_move\":\"" << Move(candidate)
              << "\",\"" << name << "_depth\":" << unsigned(candidate.completedDepth)
              << ",\"" << name << "_score\":" << candidate.score
              << ",\"" << name << "_score_valid\":" << candidate.scoreValid
              << ",\"" << name << "_root_nodes\":" << candidate.completedNodes
              << ",\"" << name << "_root_kind\":" << unsigned(candidate.rootKind)
              << ",\"" << name << "_perspective\":\"" <<
                 (candidate.scorePerspective == modules::SideToMove::White ? "white" : "black") << '"';
}
} // namespace

void RunColdHintWorkSample(modules::LitchMaxEngine& engine, modules::ThinkConfig config, uint32_t work) {
    char fen[litch_max::FEN_BUFFER_CAPACITY]{};
    Sample sample{engine, work};
    // Repeated go on the same root must be cold as well. UCI history and the
    // known halfmove clock arrived in config before clearing retained analysis.
    const bool preflight = engine.GetFen(fen, sizeof(fen)) && engine.SetFen(fen) && sample.PrepareLegality();
    config.maxThinkMs = WINDOW_MS;
    config.minimumCalculationMs = RELEASE_MS;
    config.continuousAnalysis = true;
    config.maxNodes = 0U;
    config.maxDepth = 0U;
    config.progressObserver = {&Sample::Progress, &sample};
    config.candidateObserver = {&Sample::Published, &sample, &Sample::Completed};
    fxe::ScopedMillisProviderOverride clock(&fxe::ManualMillisProvider);
    fxe::ManualMillis::SetNowMs(CLOCK_START);
    const bool started = preflight && engine.StartThink(config);
    modules::UciMove finalCompute;
    uint8_t progress = 0U;
    const auto state = started ? engine.PollThinkProgress(progress, finalCompute) : modules::ThinkState::Error;
    modules::ThinkStats stats;
    if (started) engine.GetLastThinkStats(stats);
    const auto displayMove = Move(sample.displayed);
    const auto used = std::min(work, stats.nodeCount);
    std::cout << std::boolalpha
              << "info string {\"hint_sample\":true,\"hint_policy\":\"cold-classic-hint-5s-v1\""
              << ",\"sample_ms\":" << SAMPLE_MS << ",\"min_calculation_ms\":" << config.minimumCalculationMs
              << ",\"max_think_ms\":" << config.maxThinkMs << ",\"max_nodes\":" << config.maxNodes
              << ",\"max_depth\":" << config.maxDepth << ",\"requested_nodes\":" << work << ",\"nodes\":" << used
              << ",\"last_observed_nodes\":" << sample.lastInBudgetProgress
              << ",\"final_nodes\":" << stats.nodeCount << ",\"stack_limited_nodes\":" << stats.stackLimitedNodes
              << ",\"evaluation_backend\":\"" << modules::CLASSIC_EVALUATOR_NAME
              << "\",\"search_policy\":\"" << modules::CLASSIC_SEARCH_POLICY_ID
              << "\",\"cold\":true,\"continuous\":" << config.continuousAnalysis << ",\"seed\":" << config.rngSeed
              << ",\"opening_history\":" << config.openingPrefix.fromCanonicalStart
              << ",\"opening_plies\":" << unsigned(config.openingPrefix.moveCount)
              << ",\"reversible_halfmoves\":" << config.reversibleHalfmoves
              << ",\"preflight\":" << preflight << ",\"search_started\":" << started
              << ",\"state\":" << unsigned(state) << ",\"stop_reason\":" << unsigned(stats.stopReason)
              << ",\"invalid_publication\":" << sample.invalidPublication
              << ",\"publications_through_cutoff\":" << sample.acceptedPublications
              << ",\"displayable_move\":\"" << displayMove
              << "\",\"displayable_squares\":\"" << displayMove.substr(0, 4)
              << "\",\"played_source\":\"" << (displayMove.empty() ? "unavailable" : "search")
              << "\",\"best_score\":" << sample.displayed.score << ",\"best_score_valid\":" << sample.displayed.scoreValid
              << ",\"completed_root_depth\":" << unsigned(sample.completed.completedDepth);
    PrintRoot("published", sample.published);
    PrintRoot("completed", sample.completed);
    std::cout << "}\nbestmove " << (displayMove.empty() ? "0000" : displayMove) << '\n' << std::flush;
}
