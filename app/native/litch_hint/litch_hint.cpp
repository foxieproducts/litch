#include "litch_hint.h"

#include "classic_chess_fen.hpp"
#include "litch_max/chess_notation.hpp"
#include "litch_max/classic_chess_opening_book.hpp"
#include "litch_max/classic_chess_search.hpp"
#include "litch_max/duck_chess_search.hpp"
#include "modules/classic_search_config.hpp"
#include "modules/classic_cpu_timing.hpp"
#include "modules/classic_novice_move.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace litch_max;
using namespace litch_max::classic_chess;
constexpr uint32_t Absent = 255U;
uint32_t Milliseconds(Clock::duration duration) {
    const auto value = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
    return static_cast<uint32_t>(std::clamp<int64_t>(value, 0, UINT32_MAX));
}
litch_hint_result EmptyResult(uint64_t id = 0) {
    litch_hint_result value{};
    value.abi_version = LITCH_HINT_ABI_VERSION;
    value.struct_size = sizeof(value);
    value.request_id = id;
    value.from = value.to = value.analyzed_from = value.analyzed_to = Absent;
    value.duck_destination = value.candidate_source = Absent;
    return value;
}
bool Validate(const litch_hint_request& r, uint32_t maximumBudgetMs) {
    if (r.abi_version != LITCH_HINT_ABI_VERSION || r.struct_size != sizeof(r)
        || !r.request_id || r.purpose < LITCH_HINT_MANUAL || r.purpose > LITCH_HINT_COACHING
        || r.phase > LITCH_HINT_DUCK_PLACEMENT || r.selected_level > 11U
        || r.effective_level < 1U || r.effective_level > 11U
        || (r.purpose == LITCH_HINT_CPU && r.selected_level == 0U)
        || r.quick_classic > 1U || r.canonical_start > 1U
        || !r.budget_ms || r.budget_ms > maximumBudgetMs
        || r.minimum_calculation_ms > r.budget_ms || r.max_depth > 31U
        || r.first_root_node_reserve > UINT16_MAX || r.reversible_halfmoves > UINT16_MAX
        || r.opening_count > LITCH_HINT_OPENING_MAX_PLIES
        || (!r.canonical_start && r.opening_count != 0U)
        || (r.phase == LITCH_HINT_CLASSIC ? r.duck_origin != Absent : r.duck_origin >= 64U)) return false;
    const char* end = static_cast<const char*>(std::memchr(r.fen, '\0', sizeof(r.fen)));
    if (!end || end == r.fen) return false;
    for (const char* p = r.fen; p != end; ++p)
        if (static_cast<unsigned char>(*p) < 32U || static_cast<unsigned char>(*p) > 126U) return false;
    for (uint32_t i = 0; i < r.opening_count; ++i)
        if (r.opening_from[i] >= 64U || r.opening_to[i] >= 64U) return false;
    return true;
}
modules::ThinkConfig Policy(const litch_hint_request& r) {
    modules::ThinkConfig config;
    config.difficulty = static_cast<uint8_t>(r.effective_level);
    config.maxThinkMs = r.budget_ms;
    config.maxNodes = r.max_nodes;
    config.maxDepth = r.max_depth;
    config.rngSeed = r.rng_seed;
    config.reversibleHalfmoves = static_cast<uint16_t>(r.reversible_halfmoves);
    config.quickClassicProfile = r.quick_classic != 0U;
    config.firstRootNodeReserve = static_cast<uint16_t>(r.first_root_node_reserve);
    config.continuousAnalysis = r.purpose != LITCH_HINT_CPU;
    config.minimumCalculationMs = static_cast<uint16_t>(r.minimum_calculation_ms);
    config.openingPrefix.fromCanonicalStart = r.canonical_start != 0U;
    config.openingPrefix.moveCount = static_cast<uint8_t>(r.opening_count);
    for (uint32_t i = 0; i < r.opening_count; ++i) {
        config.openingPrefix.moves[i].fromSquare = r.opening_from[i];
        config.openingPrefix.moves[i].toSquare = r.opening_to[i];
    }
    return config;
}
bool Book(const mcumax_position& root, const modules::ThinkConfig& config, BookMove& book) {
    if (!config.openingPrefix.fromCanonicalStart) return false;
    static_assert(modules::THINK_OPENING_MAX_PLIES == OPENING_BOOK_MAX_PLIES);
    mcumax_position_move moves[OPENING_BOOK_MAX_PLIES]{};
    for (uint8_t i = 0; i < config.openingPrefix.moveCount; ++i) {
        const auto& move = config.openingPrefix.moves[i];
        moves[i] = {static_cast<uint8_t>((move.fromSquare / 8U) * 16U + move.fromSquare % 8U),
                    static_cast<uint8_t>((move.toSquare / 8U) * 16U + move.toSquare % 8U), 0U};
    }
    const OpeningBookHistory history{moves, config.reversibleHalfmoves,
        static_cast<uint16_t>(1U + config.openingPrefix.moveCount / 2U),
        config.openingPrefix.moveCount, true};
    return TryOpeningBook(root, history, book);
}
struct Job {
    litch_hint_request request{};
    Clock::time_point accepted{};
    bool extendedClassicAnalysis = false;
    bool protocolV2 = false;
};
bool RequiresCompleteLevel11CpuWork(const Job& job) {
    const auto& request = job.request;
    return job.protocolV2 && request.purpose == LITCH_HINT_CPU &&
        request.phase == LITCH_HINT_CLASSIC && request.selected_level == 11U &&
        request.effective_level == 11U &&
        request.max_nodes == modules::CLASSIC_LEVEL11_BOARD_NODE_LIMIT &&
        request.max_depth != 0U;
}
} // namespace

struct litch_hint_engine {
    std::mutex mutex;
    std::condition_variable wake;
    std::atomic<uint64_t> currentId{0};
    std::atomic<bool> cancel{false}, shutdown{false};
    Job pending;
    bool havePending = false;
    litch_hint_result result = EmptyResult();
    Clock::time_point accepted{};
    std::unique_ptr<SearchWorkspace> workspace = std::make_unique<SearchWorkspace>();
    std::thread worker;

    litch_hint_engine() : worker([this] { Loop(); }) {}
    ~litch_hint_engine() {
        {
            // Pair the condition-variable predicate transition with its mutex;
            // otherwise an idle worker could miss shutdown between check/wait.
            std::lock_guard<std::mutex> lock(mutex);
            shutdown.store(true, std::memory_order_release);
            cancel.store(true, std::memory_order_release);
            havePending = false;
        }
        wake.notify_all();
        if (worker.joinable()) worker.join();
    }
    bool Cancelled(uint64_t id) const {
        return shutdown.load(std::memory_order_acquire) || cancel.load(std::memory_order_acquire)
            || currentId.load(std::memory_order_acquire) != id;
    }
    bool CurrentLocked(uint64_t id) const { return result.request_id == id && !Cancelled(id); }

    struct SearchContext {
        litch_hint_engine& owner;
        const Job& job;
        Clock::time_point deadline, publishAfter;
        ThinkCandidate retained;
        bool changed = false;
        bool bookUsed = false;
        uint32_t searchMs = 0;
        uint32_t nodes = 0;
        uint32_t stackLimited = 0;
        bool interrupted = false;
        uint8_t placement = DUCK_CHESS_INVALID_SQUARE;
    };
    static bool Stop(void* opaque) {
        auto& context = *static_cast<SearchContext*>(opaque);
        if (context.owner.Cancelled(context.job.request.request_id)) return true;
        context.owner.Publish(context, false);
        return Clock::now() >= context.deadline;
    }
    static void Candidate(void* opaque, const ThinkCandidate& input) {
        auto& context = *static_cast<SearchContext*>(opaque);
        if (context.owner.Cancelled(context.job.request.request_id)) return;
        auto candidate = input;
        if (candidate.isDuck && candidate.capturedKing && candidate.completedDepth == 0U)
            candidate.completedDepth = 1U;
        if (!candidate.IsAvailable() || candidate.replayed || candidate.source != ThinkCandidateSource::Search
            || !candidate.scoreValid || candidate.completedDepth == 0U) return;
        const auto& retained = context.retained;
        const bool full = candidate.rootKind == ThinkRootKind::ClassicFull;
        const bool retainedFull = retained.rootKind == ThinkRootKind::ClassicFull;
        if (retained.IsAvailable() && ((retainedFull && !full && !candidate.isDuck)
            || (!(full && retained.rootKind == ThinkRootKind::ClassicPreliminary)
                && candidate.completedDepth < retained.completedDepth))) return;
        context.retained = candidate;
        context.changed = true;
        context.owner.Publish(context, false);
    }
    static void CopyCandidate(litch_hint_result& output, const ThinkCandidate& candidate) {
        output.candidate_available = candidate.IsAvailable();
        output.from = output.analyzed_from = candidate.fromSquare;
        output.to = output.analyzed_to = candidate.toSquare;
        output.promotion = output.analyzed_promotion = static_cast<unsigned char>(candidate.promotion);
        output.duck_destination = candidate.isDuck ? candidate.duckDestination : Absent;
        output.captured_king = candidate.capturedKing;
        output.candidate_source = static_cast<uint32_t>(candidate.source);
        output.root_kind = candidate.isDuck ? 3U : candidate.rootKind == ThinkRootKind::ClassicFull
            ? LITCH_HINT_ROOT_FULL : candidate.rootKind == ThinkRootKind::ClassicPreliminary
            ? LITCH_HINT_ROOT_PRELIMINARY : LITCH_HINT_ROOT_NONE;
        output.completed_depth = candidate.completedDepth;
        output.completed_nodes = candidate.completedNodes;
        output.raw_score = candidate.score;
        output.score_perspective = static_cast<uint32_t>(candidate.scorePerspective);
        output.score_kind = LITCH_HINT_SCORE_NONE;
        output.score_value = 0;
        if (candidate.scoreValid && candidate.source != ThinkCandidateSource::Seed) {
            if (candidate.scoreUnits == ThinkScoreUnits::DuckPawn1000) {
                output.score_kind = 3U; output.score_value = candidate.score;
            } else if (candidate.scoreUnits == ThinkScoreUnits::ClassicPawn100) {
                const bool mate = std::abs(candidate.score) > 29500;
                output.score_kind = mate ? LITCH_HINT_SCORE_MATE_PLIES : LITCH_HINT_SCORE_PAWN_100;
                output.score_value = mate ? (candidate.score < 0 ? -1 : 1) * (30000 - std::abs(candidate.score))
                    : candidate.score;
            }
        }
    }
    void Publish(SearchContext& context, bool final) {
        const auto& request = context.job.request;
        if (!context.retained.IsAvailable() || !context.changed || Cancelled(request.request_id)) return;
        if (!final && request.purpose == LITCH_HINT_CPU) return; // Selection happens only after completed work.
        if (request.purpose != LITCH_HINT_CPU && Clock::now() < context.publishAfter) return;
        std::lock_guard<std::mutex> lock(mutex);
        if (!CurrentLocked(request.request_id)) return;
        CopyCandidate(result, context.retained);
        result.book_ordering_used = context.bookUsed;
        result.total_nodes = context.retained.completedNodes;
        ++result.sequence;
        context.changed = false;
    }
    void Run(const Job& job) {
        const auto& request = job.request;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!CurrentLocked(request.request_id)) return;
            result.status = LITCH_HINT_SEARCHING; ++result.sequence;
        }
        const auto config = Policy(request);
        SearchContext context{*this, job, job.accepted + std::chrono::milliseconds(request.budget_ms), {}};
        auto searchStart = Clock::now();
        context.publishAfter = context.deadline + std::chrono::milliseconds(1);
        mcumax_position root{};
        if (request.phase == LITCH_HINT_CLASSIC) {
            // Pure decoder/import: no ClassicGame singleton reads or writes.
            mcumax_struct state{};
            if (!internal::TryParseFen(request.fen, state) || !mcumax_position_import(&root, &state)) {
                Fail(request.request_id, LITCH_HINT_INVALID_ARGUMENT); return;
            }
            auto search = modules::ResolveClassicSearchConfig(config);
            search.extendedMobileRecursion = job.extendedClassicAnalysis;
            BookMove book;
            context.bookUsed = Book(root, config, book);
            // Production Hint (minimum > 0) orders using book; it does not publish it.
            if (context.bookUsed) search.rootPreferred = book.move;
            search.shouldStop = Stop; search.stopContext = &context;
            search.candidateObserver = {Candidate, &context};
            searchStart = Clock::now();
            context.publishAfter = searchStart + std::chrono::milliseconds(request.minimum_calculation_ms);
            if (!Stop(&context)) {
                const auto searched = workspace->Run(root, search);
                context.nodes = searched.nodes;
                context.stackLimited = searched.stackLimitedNodes;
                context.interrupted = searched.interrupted;
            }
        } else {
            DuckChessSearchConfig search;
            search.maxNodes = config.maxNodes; search.rngSeed = config.rngSeed;
            search.difficulty = config.difficulty; search.continuousAnalysis = config.continuousAnalysis;
            search.maxDepth = static_cast<uint8_t>(std::min<uint32_t>(config.maxDepth, 15U));
            search.workspace = workspace.get(); search.candidateObserver = {Candidate, &context};
            DuckChessSearchStats stats;
            searchStart = Clock::now();
            context.publishAfter = searchStart + std::chrono::milliseconds(request.minimum_calculation_ms);
            if (!Stop(&context)) {
                if (request.phase == LITCH_HINT_DUCK_COMPOUND) {
                    DuckChessTurn turn;
                    (void)FindBestDuckChessTurn(request.fen, static_cast<uint8_t>(request.duck_origin),
                        search, turn, stats, Stop, &context);
                } else {
                    uint8_t placement = DUCK_CHESS_INVALID_SQUARE;
                    const bool found = FindBestDuckPlacement(request.fen, static_cast<uint8_t>(request.duck_origin),
                        search, placement, stats, Stop, &context);
                    if (found && placement < 64U) context.placement = placement;
                }
            }
            context.nodes = stats.nodesVisited;
            context.interrupted = stats.canceled;
        }
        context.searchMs = Milliseconds(Clock::now() - searchStart);
        if (Cancelled(request.request_id)) return;
        const bool incompleteLevel11Cpu = RequiresCompleteLevel11CpuWork(job) &&
            context.interrupted && context.nodes < config.maxNodes &&
            context.retained.completedDepth < config.maxDepth;
        if (incompleteLevel11Cpu) {
            // A candidate retained before the phone's short CPU deadline is not
            // evidence that it completed the board-issued node/depth work.
            // Return the established no-result outcome so the board can use its
            // own fallback. A reached node ceiling and a naturally completed
            // search remain valid results.
            std::lock_guard<std::mutex> lock(mutex);
            if (!CurrentLocked(request.request_id)) return;
            const auto sequence = result.sequence + 1U;
            const auto purpose = result.purpose;
            const auto phase = result.phase;
            result = EmptyResult(request.request_id);
            result.sequence = sequence;
            result.purpose = purpose;
            result.phase = phase;
            result.status = LITCH_HINT_NO_RESULT;
            result.total_nodes = context.nodes;
            result.search_ms = context.searchMs;
            result.elapsed_ms = Milliseconds(Clock::now() - job.accepted);
            result.interrupted = 1U;
            return;
        }
        // Finished search can wait without spending more nodes. Only scored
        // completed roots are eligible for Hint/Coaching publication.
        if ((context.retained.IsAvailable() || context.placement < 64U) && request.purpose != LITCH_HINT_CPU
            && Clock::now() < context.publishAfter && context.publishAfter <= context.deadline) {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait_until(lock, context.publishAfter, [&] { return Cancelled(request.request_id); });
        }
        Publish(context, true);
        std::lock_guard<std::mutex> lock(mutex);
        if (!CurrentLocked(request.request_id)) return;
        if (context.placement < 64U && (request.purpose == LITCH_HINT_CPU || Clock::now() >= context.publishAfter)) {
            result.candidate_available = 1U;
            result.duck_destination = context.placement;
            result.root_kind = 4U; // Placement heuristic, explicitly unscored.
        }
        // Novice playing move is separate from the analyzed root used by Coach.
        if (result.candidate_available && request.phase == LITCH_HINT_CLASSIC
            && request.purpose == LITCH_HINT_CPU && config.quickClassicProfile
            && context.retained.source == ThinkCandidateSource::Search) {
            const auto choice = modules::SampleClassicNoviceMove(root, config);
            if (choice.fromSquare < 64U && choice.toSquare < 64U) {
                result.from = choice.fromSquare; result.to = choice.toSquare;
                result.promotion = static_cast<unsigned char>(choice.promotion);
                result.novice_choice_used = 1U;
            }
        }
        result.total_nodes = context.nodes;
        result.search_ms = context.searchMs;
        result.stack_limited_nodes = context.stackLimited;
        result.interrupted = context.interrupted;
        result.book_ordering_used = context.bookUsed;
        result.elapsed_ms = Milliseconds(Clock::now() - job.accepted);
        result.status = result.candidate_available ? LITCH_HINT_DONE : LITCH_HINT_NO_RESULT;
        ++result.sequence;
    }
    void Fail(uint64_t id, int32_t code) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!CurrentLocked(id)) return;
        const auto sequence = result.sequence + 1U;
        const auto purpose = result.purpose, phase = result.phase;
        result = EmptyResult(id); result.sequence = sequence;
        result.purpose = purpose; result.phase = phase;
        result.status = LITCH_HINT_ERROR; result.error_code = code;
        result.elapsed_ms = Milliseconds(Clock::now() - accepted);
    }
    void Loop() noexcept {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [&] { return shutdown.load() || havePending; });
                if (shutdown.load()) return;
                job = pending; havePending = false;
            }
            try { Run(job); }
            catch (...) { Fail(job.request.request_id, LITCH_HINT_INTERNAL_ERROR); }
        }
    }
};

extern "C" {
uint32_t litch_hint_abi_version(void) { return LITCH_HINT_ABI_VERSION; }
const char* litch_hint_policy_id(void) {
    return "board-policy-rust-nnue-mate-quick/embedded/one-worker/v1-600/v2-cpu250-hint5000/mobile-classic-analysis16k";
}
litch_hint_engine* litch_hint_create(void) {
    try { return new litch_hint_engine; } catch (...) { return nullptr; }
}
void litch_hint_destroy(litch_hint_engine* engine) { delete engine; }
static int32_t SubmitWithBudget(litch_hint_engine* engine, const litch_hint_request* request,
                                const uint32_t maximumBudgetMs, const bool extendedClassicAnalysis,
                                const bool protocolV2) {
    if (!engine || !request || !Validate(*request, maximumBudgetMs)) return LITCH_HINT_INVALID_ARGUMENT;
    try {
        std::lock_guard<std::mutex> lock(engine->mutex);
        if (request->request_id <= engine->result.request_id) return LITCH_HINT_STALE_REQUEST;
        engine->pending = {*request, Clock::now(), extendedClassicAnalysis, protocolV2};
        engine->accepted = engine->pending.accepted;
        engine->result = EmptyResult(request->request_id);
        engine->result.status = LITCH_HINT_QUEUED;
        engine->result.purpose = request->purpose;
        engine->result.phase = request->phase;
        engine->result.halfmove_clock_known = request->reversible_halfmoves != UINT16_MAX;
        engine->havePending = true;
        engine->cancel.store(false, std::memory_order_release);
        engine->currentId.store(request->request_id, std::memory_order_release);
        engine->wake.notify_all();
        return LITCH_HINT_OK;
    } catch (...) { return LITCH_HINT_INTERNAL_ERROR; }
}
int32_t litch_hint_submit(litch_hint_engine* engine, const litch_hint_request* request) {
    return SubmitWithBudget(engine, request, LITCH_HINT_BUDGET_MS, false, false);
}
int32_t litch_hint_submit_v2(litch_hint_engine* engine, const litch_hint_request* request) {
    if (!request) return LITCH_HINT_INVALID_ARGUMENT;
    const bool cpu = request->purpose == LITCH_HINT_CPU;
    return SubmitWithBudget(engine, request,
        cpu ? LITCH_HINT_V2_CPU_BUDGET_MS : LITCH_HINT_V2_ANALYSIS_BUDGET_MS,
        !cpu && request->phase == LITCH_HINT_CLASSIC, true);
}
int32_t litch_hint_poll(litch_hint_engine* engine, uint64_t id, litch_hint_result* output) {
    if (!engine || !output || output->struct_size != sizeof(*output)) return LITCH_HINT_INVALID_ARGUMENT;
    try {
        std::lock_guard<std::mutex> lock(engine->mutex);
        if (!id || engine->result.request_id != id) {
            *output = EmptyResult(id); return LITCH_HINT_STALE_REQUEST;
        }
        *output = engine->result;
        if (output->status == LITCH_HINT_QUEUED || output->status == LITCH_HINT_SEARCHING)
            output->elapsed_ms = Milliseconds(Clock::now() - engine->accepted);
        return LITCH_HINT_OK;
    } catch (...) { return LITCH_HINT_INTERNAL_ERROR; }
}
int32_t litch_hint_stop(litch_hint_engine* engine, uint64_t id) {
    if (!engine || !id) return LITCH_HINT_INVALID_ARGUMENT;
    try {
        std::lock_guard<std::mutex> lock(engine->mutex);
        if (engine->result.request_id != id) return LITCH_HINT_STALE_REQUEST;
        engine->cancel.store(true, std::memory_order_release);
        engine->havePending = false;
        const auto sequence = engine->result.sequence + 1U;
        const auto purpose = engine->result.purpose, phase = engine->result.phase;
        engine->result = EmptyResult(id); engine->result.sequence = sequence;
        engine->result.purpose = purpose; engine->result.phase = phase;
        engine->result.status = LITCH_HINT_CANCELLED;
        engine->result.elapsed_ms = Milliseconds(Clock::now() - engine->accepted);
        engine->wake.notify_all();
        return LITCH_HINT_OK;
    } catch (...) { return LITCH_HINT_INTERNAL_ERROR; }
}
}
