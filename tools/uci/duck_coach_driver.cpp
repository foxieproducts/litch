// Offline, cold Duck Coach publication sampler. No game state survives a line.
#include <chrono>
#include <charconv>
#include <iostream>
#include <sstream>
#include <string>

#include "logger.hpp"
#include "modules/chess_strings.hpp"
#include "modules/litch_max_engine.hpp"
#include "modules/vs_cpu_difficulty.hpp"
#include <foxie_embedded/millis.hpp>
#include <litch_max/chess_notation.hpp>
#include <litch_max/duck_chess_rules.hpp>

namespace {
using Clock = std::chrono::steady_clock;

struct Observation {
    Clock::time_point start;
    uint64_t cutoffUs;
    uint32_t firmwareStart;
    uint64_t firstUs = 0;
    uint64_t publishedUs = 0;
    uint32_t firstFirmwareMs = 0;
    uint32_t publishedFirmwareMs = 0;
    unsigned accepted = 0;
    unsigned callbacks = 0;
    unsigned scored = 0;
    unsigned early = 0;
    unsigned late = 0;
    modules::ThinkCandidate candidate{};

    static void Published(void* context, const modules::ThinkCandidate& candidate) {
        auto& self = *static_cast<Observation*>(context);
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - self.start).count();
        const uint32_t firmwareMs = fxe::Millis() - self.firmwareStart;
        ++self.callbacks;
        if (!candidate.isDuck ||
            candidate.source != modules::ThinkCandidateSource::Search || !candidate.IsAvailable() ||
            !candidate.scoreValid || candidate.replayed || candidate.rootKind != modules::ThinkRootKind::DuckCompound) return;
        ++self.scored;
        // The firmware clock quantizes both endpoints to milliseconds. A 500 ms
        // firmware interval may span just over 499 ms on the monotonic clock.
        if (elapsed < 499000 || firmwareMs < 500) { ++self.early; return; }
        if (uint64_t(elapsed) > self.cutoffUs) { ++self.late; return; }
        if (self.accepted++ == 0) { self.firstUs = uint64_t(elapsed); self.firstFirmwareMs = firmwareMs; }
        self.publishedUs = uint64_t(elapsed);
        self.publishedFirmwareMs = firmwareMs;
        self.candidate = candidate;
    }
};

void Error(const char* reason) { std::cout << "{\"error\":\"" << reason << "\"}\n" << std::flush; }

void Run(const std::string& line) {
    std::istringstream input(line);
    std::string msToken, duck, fields[6], extra;
    if (!(input >> msToken >> duck)) return Error("invalid_input");
    for (auto& field : fields) if (!(input >> field)) return Error("invalid_input");
    std::string previous, trailing;
    if (input >> extra) {
        if (extra.compare(0, 5, "prev=") != 0 || extra.size() <= 5 || input >> trailing)
            return Error("invalid_input");
        previous = extra.substr(5);
    }
    unsigned ms = 0;
    const auto result = std::from_chars(msToken.data(), msToken.data() + msToken.size(), ms);
    if (result.ec != std::errc{} || result.ptr != msToken.data() + msToken.size() ||
        ms == 0 || ms > 90000 || duck.size() != 2 || duck[0] < 'a' || duck[0] > 'h' ||
        duck[1] < '1' || duck[1] > '8') return Error("invalid_input");
    const uint8_t duckSq = uint8_t(('8' - duck[1]) * 8 + duck[0] - 'a');
    std::string fen;
    for (const auto& field : fields) { if (!fen.empty()) fen += ' '; fen += field; }
    char occupant = '\0';
    if (litch_max::TryGetFenPieceAtSquare(fen.c_str(), duckSq, occupant) ||
        !litch_max::HasAnyDuckChessMove(fen.c_str(), duckSq)) return Error("invalid_or_terminal_position");

    litch_max::ParsedUciMove prior;
    if (!previous.empty()) {
        char piece = '\0';
        if (!litch_max::TryParseUciMove(previous.c_str(), prior) || prior.hasPromotion ||
            !litch_max::TryGetFenPieceAtSquare(fen.c_str(), prior.fromSquare, piece) || piece == 'P' || piece == 'p' ||
            ((piece == 'K' || piece == 'k') && prior.fromSquare / 8U == prior.toSquare / 8U &&
             (prior.fromSquare % 8U + 2U == prior.toSquare % 8U ||
              prior.toSquare % 8U + 2U == prior.fromSquare % 8U))) return Error("invalid_previous_move");
        // The historical Duck may have been elsewhere, including when the
        // current Duck occupies the historical destination or path.
        bool valid = false;
        for (uint8_t blocker = 0; blocker < 64U && !valid; ++blocker) {
            litch_max::DuckChessMoveResult applied;
            valid = litch_max::TryApplyDuckMove(fen.c_str(), blocker, previous.c_str(), applied) &&
                    !applied.capturedPieceValid;
        }
        if (!valid) return Error("invalid_previous_move");
    }

    modules::LitchMaxEngine engine;
    engine.Reset();
    auto cfg = modules::MakeThinkConfigForVsCpuLevel(11U, 1U);
    // A shorter deadline cannot affect publications before that deadline. The
    // observer independently excludes publications after the requested wall cutoff.
    cfg.maxThinkMs = ms;
    cfg.continuousAnalysis = true;
    cfg.minimumCalculationMs = 500U;
    cfg.maxNodes = 0U;
    cfg.maxDepth = 0U;
    if (!previous.empty()) {
        cfg.duckRepeatedFrom = prior.fromSquare;
        cfg.duckRepeatedTo = prior.toSquare;
    }
    Observation obs{Clock::now(), uint64_t(ms) * 1000U, fxe::Millis()};
    cfg.candidateObserver = {&Observation::Published, &obs};
    if (!engine.StartDuckThink(fen.c_str(), duckSq, cfg)) return Error("start_failed");
    modules::UciMove ignored;
    uint8_t progress = 0;
    const auto state = engine.PollThinkProgress(progress, ignored);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - obs.start).count();
    modules::ThinkStats stats;
    engine.GetLastThinkStats(stats);
    if (state != modules::ThinkState::Done || !obs.accepted) {
        std::cout << "{\"error\":\"no_scored_publication_before_cutoff\",\"callbacks\":" << obs.callbacks
                  << ",\"scored\":" << obs.scored << ",\"early\":" << obs.early << ",\"late\":" << obs.late
                  << ",\"elapsed_us\":" << elapsed << ",\"firmware_elapsed_ms\":"
                  << uint32_t(fxe::Millis() - obs.firmwareStart) << "}\n" << std::flush;
        return;
    }

    const auto& c = obs.candidate;
    modules::UciMove move;
    if (!litch_max::TryFormatUciMove(c.fromSquare, c.toSquare, c.promotion, move)) return Error("invalid_publication");
    litch_max::DuckChessMoveResult applied;
    if (!litch_max::TryApplyDuckMove(fen.c_str(), duckSq, move.CStr(), applied) ||
        applied.capturedKing != c.capturedKing) return Error("illegal_publication");
    char dest[3] = "-";
    if (!c.capturedKing) {
        char piece = '\0';
        if (c.duckDestination >= 64 || c.duckDestination == duckSq ||
            litch_max::TryGetFenPieceAtSquare(applied.resultingFen.CStr(), c.duckDestination, piece))
            return Error("illegal_duck_publication");
        dest[0] = char('a' + c.duckDestination % 8);
        dest[1] = char('8' - c.duckDestination / 8);
    }
    std::cout << "{\"move\":\"" << move.CStr() << "\",\"duck\":\"" << dest
              << "\",\"score\":" << c.score << ",\"depth\":" << unsigned(c.completedDepth)
              << ",\"nodes\":" << c.completedNodes << ",\"first_ms\":" << obs.firstUs / 1000
              << ",\"elapsed_ms\":" << elapsed / 1000 << ",\"captured_king\":" << (c.capturedKing ? "true" : "false")
              << ",\"published_us\":" << obs.publishedUs << ",\"elapsed_us\":" << elapsed
              << ",\"first_firmware_ms\":" << obs.firstFirmwareMs
              << ",\"published_firmware_ms\":" << obs.publishedFirmwareMs
              << ",\"overshoot_us\":" << (elapsed > int64_t(obs.cutoffUs) ? elapsed - int64_t(obs.cutoffUs) : 0)
              << ",\"final_nodes\":" << stats.nodeCount << ",\"publications\":" << obs.accepted
              << ",\"repeated_move\":" << (previous.empty() ? "null" : "\"" + previous + "\"") << "}\n" << std::flush;
}
} // namespace

int RunDuckCoachDriver() {
    logger::SetMinLevel(logger::Level::ERROR);
    logger::SetOutputLineCallback([](const char*) {});
    std::string line;
    while (std::getline(std::cin, line)) Run(line);
    return 0;
}
