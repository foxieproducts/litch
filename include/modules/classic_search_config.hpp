#pragma once
#include <algorithm>
#include <limits>
#include <litch_max/classic_chess_evaluation.hpp>
#include <litch_max/classic_chess_search.hpp>
#include "modules/vs_cpu_difficulty.hpp"
namespace modules {
inline constexpr uint8_t CLASSIC_MIN_HINT_PLIES = 1U;
#if defined(LITCH_CLASSIC_NNUE) && LITCH_CLASSIC_NNUE
inline constexpr auto CLASSIC_EVALUATOR = litch_max::classic_chess::EvaluationBackend::Nnue;
inline constexpr const char* CLASSIC_EVALUATOR_NAME = "nnue";
#else
inline constexpr auto CLASSIC_EVALUATOR = litch_max::classic_chess::EvaluationBackend::Handcrafted;
inline constexpr const char* CLASSIC_EVALUATOR_NAME = "handcrafted";
#endif
#if defined(LITCH_CLASSIC_SEARCH_1_1) && LITCH_CLASSIC_SEARCH_1_1
inline constexpr bool CLASSIC_MAJOR_PIECE_CONVERSION = true;
#else
inline constexpr bool CLASSIC_MAJOR_PIECE_CONVERSION = false;
#endif
#if defined(LITCH_CLASSIC_REVERSE_FUTILITY) && LITCH_CLASSIC_REVERSE_FUTILITY
inline constexpr bool CLASSIC_REVERSE_FUTILITY = true;
#else
inline constexpr bool CLASSIC_REVERSE_FUTILITY = false;
#endif
#if defined(LITCH_CLASSIC_RUST_SEARCH) && LITCH_CLASSIC_RUST_SEARCH
inline constexpr bool CLASSIC_RUST_SEARCH = true;
#else
inline constexpr bool CLASSIC_RUST_SEARCH = false;
#endif
#if defined(LITCH_CLASSIC_MATE_THREAT) && LITCH_CLASSIC_MATE_THREAT
inline constexpr bool CLASSIC_MATE_THREAT = true;
#else
inline constexpr bool CLASSIC_MATE_THREAT = false;
#endif
static_assert(!CLASSIC_MATE_THREAT || CLASSIC_RUST_SEARCH, "Mate-threat verification requires the Rust search port");
static_assert((!CLASSIC_MAJOR_PIECE_CONVERSION && !CLASSIC_REVERSE_FUTILITY && !CLASSIC_RUST_SEARCH) ||
              CLASSIC_EVALUATOR == litch_max::classic_chess::EvaluationBackend::Nnue,
              "The 1.1 search experiments require the NNUE evaluator");
inline constexpr const char* CLASSIC_SEARCH_POLICY_ID = CLASSIC_RUST_SEARCH
    ? (CLASSIC_MATE_THREAT ? "esp32-rust-search-mate-threat-v1" : "esp32-rust-search-v1")
    : CLASSIC_MAJOR_PIECE_CONVERSION ? (CLASSIC_REVERSE_FUTILITY ? "classic-major-piece-rfp-v1" : "classic-major-piece-v1")
                                    : (CLASSIC_REVERSE_FUTILITY ? "classic-rfp-v1" : "classic-original");
inline litch_max::classic_chess::SearchConfig ClassicEvaluationConfig(const uint16_t reversibleHalfmoves) {
    litch_max::classic_chess::SearchConfig config;
#if defined(LITCH_CLASSIC_RUST_SEARCH) && LITCH_CLASSIC_RUST_SEARCH
    config.algorithm = litch_max::classic_chess::SearchAlgorithm::Esp32RustChess;
#endif
#if defined(LITCH_CLASSIC_MATE_THREAT) && LITCH_CLASSIC_MATE_THREAT
    config.mateThreatExtension = true;
#endif
    config.evaluationBackend = CLASSIC_EVALUATOR;
    config.majorPieceConversion = CLASSIC_MAJOR_PIECE_CONVERSION;
    config.reverseFutility = CLASSIC_REVERSE_FUTILITY;
    config.reversibleHalfmoves = reversibleHalfmoves;
    return config;
}
inline litch_max::classic_chess::SearchConfig ResolveClassicSearchConfig(const ThinkConfig& config) {
    auto profile = MakeThinkConfigForVsCpuLevel(
        config.difficulty == 0U ? 1U : config.difficulty, config.rngSeed);
    // Unspecified engine requests retain the legacy general-purpose defaults.
    if (config.difficulty == 0U) { profile.maxNodes = 180000U; profile.maxDepth = 3U; }
    auto search = ClassicEvaluationConfig(config.reversibleHalfmoves);
    search.maxNodes = config.maxNodes != 0U ? config.maxNodes :
        (config.continuousAnalysis ? std::numeric_limits<uint32_t>::max() : profile.maxNodes);
    const uint32_t depth = config.maxDepth != 0U ? config.maxDepth :
        (config.continuousAnalysis ? 31U : profile.maxDepth);
    search.maxDepth = static_cast<uint8_t>(std::min<uint32_t>(depth, 31U));
    search.minimumDepth = config.continuousAnalysis ? CLASSIC_MIN_HINT_PLIES : 1U;
    search.firstRootNodeReserve = config.continuousAnalysis ? 0U : config.firstRootNodeReserve;
    search.recaptureOrdering = config.continuousAnalysis;
    search.preliminaryRoot = config.continuousAnalysis && config.minimumCalculationMs != 0U;
    search.staticLeafOnly = !config.continuousAnalysis &&
        config.difficulty >= 1U && config.difficulty <= (config.quickClassicProfile ? 10U : 2U);
    return search;
}
} // namespace modules
