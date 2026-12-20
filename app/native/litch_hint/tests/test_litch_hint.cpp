#include "litch_hint.h"
#include "classic_chess_fen.hpp"
#include "litch_max/chess_notation.hpp"
#include "litch_max/duck_chess_rules.hpp"
#include "modules/classic_cpu_timing.hpp"
#include "modules/classic_novice_move.hpp"

#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using Handle = std::unique_ptr<litch_hint_engine, decltype(&litch_hint_destroy)>;
constexpr const char* Initial = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
void Check(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
litch_hint_request Request(uint64_t id, uint32_t purpose = LITCH_HINT_MANUAL) {
    litch_hint_request r{};
    r.abi_version = LITCH_HINT_ABI_VERSION; r.struct_size = sizeof(r); r.request_id = id;
    r.purpose = purpose; r.phase = LITCH_HINT_CLASSIC;
    r.selected_level = r.effective_level = 11; r.duck_origin = 255;
    r.budget_ms = 600; r.minimum_calculation_ms = purpose == LITCH_HINT_CPU ? 0 : 500;
    r.rng_seed = 1; r.reversible_halfmoves = 0;
    std::strcpy(r.fen, Initial);
    return r;
}
litch_hint_result Poll(litch_hint_engine* engine, uint64_t id) {
    litch_hint_result result{}; result.struct_size = sizeof(result);
    Check(litch_hint_poll(engine, id, &result) == LITCH_HINT_OK, "poll failed");
    Check(result.request_id == id && result.abi_version == LITCH_HINT_ABI_VERSION, "snapshot identity mismatch");
    return result;
}
litch_hint_result Done(litch_hint_engine* engine, uint64_t id) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    for (;;) {
        const auto r = Poll(engine, id);
        if (r.status != LITCH_HINT_QUEUED && r.status != LITCH_HINT_SEARCHING) return r;
        Check(Clock::now() < deadline, "worker failed to quiesce");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
void Legal(const litch_hint_request& request, const litch_hint_result& result) {
    mcumax_struct storage{}; mcumax_position position{};
    Check(litch_max::classic_chess::internal::TryParseFen(request.fen, storage)
          && mcumax_position_import(&position, &storage), "fixture root invalid");
    litch_max::UciMove text;
    Check(litch_max::TryFormatUciMove(result.from, result.to, static_cast<char>(result.promotion), text), "output cannot format");
    mcumax_position_iterator iterator{}; mcumax_position_iterator_init(&iterator);
    mcumax_position_move move{}; bool found = false;
    while (mcumax_position_iterator_next_legal(&position, &iterator, &move)) {
        const unsigned from = (move.from >> 4U) * 8U + (move.from & 7U);
        const unsigned to = (move.to >> 4U) * 8U + (move.to & 7U);
        found = found || (from == result.from && to == result.to
            && modules::ClassicPromotionSuffix(move.promotion) == static_cast<char>(result.promotion));
    }
    Check(found, "native result is not legal");
}
void HintPublicationAndCancellation(litch_hint_engine* engine) {
    auto r = Request(1);
    Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "hint submit");
    for (;;) {
        const auto s = Poll(engine, 1);
        if (s.candidate_available) {
            Check(s.elapsed_ms >= 500 && s.score_kind != LITCH_HINT_SCORE_NONE && s.completed_depth > 0,
                  "Hint published early or without a scored completed root");
            break;
        }
        if (s.status != LITCH_HINT_QUEUED && s.status != LITCH_HINT_SEARCHING) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto done = Done(engine, 1);
    Check(done.status == LITCH_HINT_DONE && done.candidate_available, "hint should complete"); Legal(r, done);
    Check(done.candidate_source == 0 && done.pre_root_history_supported == 0, "search provenance wrong");
    Check(litch_hint_stop(engine, 1) == LITCH_HINT_OK, "stop finished result");
    const auto cancelled = Poll(engine, 1);
    Check(cancelled.status == LITCH_HINT_CANCELLED && !cancelled.candidate_available, "cancel failed to retire mailbox");

    r.request_id = 2; Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "second hint submit");
    Check(litch_hint_stop(engine, 2) == LITCH_HINT_OK, "cancel active request");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Check(Poll(engine, 2).status == LITCH_HINT_CANCELLED && !Poll(engine, 2).candidate_available,
          "worker republished after cancellation");

    for (uint64_t id = 3; id <= 60; ++id) {
        r.request_id = id;
        Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "replace mailbox");
    }
    Check(litch_hint_stop(engine, 3) == LITCH_HINT_STALE_REQUEST, "stale stop should not cancel newer work");
    litch_hint_result old{}; old.struct_size = sizeof(old);
    Check(litch_hint_poll(engine, 3, &old) == LITCH_HINT_STALE_REQUEST && !old.candidate_available,
          "superseded result leaked");
    Check(Done(engine, 60).status == LITCH_HINT_DONE, "latest pending request was lost");
}
void ProgressivePublication() {
    Handle owner(litch_hint_create(), litch_hint_destroy);
    Check(bool(owner), "progressive owner");
    auto request = Request(1);
    std::strcpy(request.fen, "r1bqkb1r/pppp1ppp/2n2n2/4p3/2B1P3/5N2/PPPP1PPP/RNBQK2R w KQkq - 4 4");
    request.reversible_halfmoves = 4;
    request.budget_ms = 1500;
    request.minimum_calculation_ms = 250;
    Check(litch_hint_submit(owner.get(), &request) == LITCH_HINT_INVALID_ARGUMENT, "v1 accepted long analysis");
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK, "progressive Hint submit");
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    litch_hint_result first{};
    litch_hint_result last{};
    for (;;) {
        last = Poll(owner.get(), 1);
        if (last.candidate_available) {
            Check(last.elapsed_ms >= 250 && last.completed_depth > 0 && last.score_kind != LITCH_HINT_SCORE_NONE,
                  "unscored or premature progressive Hint");
            if (!first.candidate_available) first = last;
        }
        if (last.status != LITCH_HINT_QUEUED && last.status != LITCH_HINT_SEARCHING) break;
        Check(Clock::now() < deadline, "progressive search did not finish");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::cout << "progressive first status/ms/sequence/depth/nodes " << first.status << "/"
              << first.elapsed_ms << "/" << first.sequence << "/" << first.completed_depth << "/"
              << first.completed_nodes << ", terminal " << last.status << "/" << last.elapsed_ms << "/"
              << last.sequence << "/" << last.completed_depth << "/" << last.total_nodes << "\n";
    Check(first.status == LITCH_HINT_SEARCHING && last.status == LITCH_HINT_DONE &&
          last.sequence > first.sequence && last.total_nodes > first.completed_nodes,
          "one continuous search did not progress after first completed root");
    Legal(request, first); Legal(request, last);
    request = Request(2, LITCH_HINT_CPU);
    request.budget_ms = 251;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_INVALID_ARGUMENT, "oversized v2 CPU");
    request.budget_ms = 250;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK, "250ms v2 CPU");
    const auto cpu = Done(owner.get(), 2);
    Check(cpu.status == LITCH_HINT_DONE && cpu.candidate_available, "250ms CPU result missing");
    Legal(request, cpu);
    request = Request(3, LITCH_HINT_COACHING);
    request.budget_ms = 5001; request.minimum_calculation_ms = 250;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_INVALID_ARGUMENT, "oversized v2 coaching");
    request.budget_ms = 5000;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK &&
          litch_hint_stop(owner.get(), 3) == LITCH_HINT_OK &&
          Poll(owner.get(), 3).status == LITCH_HINT_CANCELLED, "5s analysis cancellation");

    request = Request(4);
    request.phase = LITCH_HINT_DUCK_COMPOUND; request.duck_origin = 36;
    request.budget_ms = 1500; request.minimum_calculation_ms = 250;
    std::strcpy(request.fen, "8/8/8/8/8/8/k7/R6K w - - 0 1");
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK, "v2 Duck submit");
    const auto duck = Done(owner.get(), 4);
    Check(duck.status == LITCH_HINT_DONE && duck.captured_king &&
          duck.duck_destination == 255 && duck.root_kind == LITCH_HINT_ROOT_DUCK_COMPOUND &&
          duck.completed_depth > 0 && duck.score_kind == LITCH_HINT_SCORE_DUCK_PAWN_1000 &&
          duck.elapsed_ms >= 250, "progressive Duck completed root");
}
void CpuAndSeedPolicy(litch_hint_engine* engine) {
    auto request = Request(61, LITCH_HINT_CPU);
    request.effective_level = request.selected_level = 1;
    request.quick_classic = 1; request.max_depth = 1; request.max_nodes = 256;
    request.first_root_node_reserve = 256; request.rng_seed = 1;
    Check(litch_hint_submit(engine, &request) == LITCH_HINT_OK, "CPU submit");
    const auto result = Done(engine, 61);
    Check(result.status == LITCH_HINT_DONE && result.completed_depth == 1, "CPU did not retain selected one-ply policy");
    Legal(request, result);
    mcumax_struct storage{}; mcumax_position root{};
    Check(litch_max::classic_chess::internal::TryParseFen(request.fen, storage)
        && mcumax_position_import(&root, &storage), "CPU fixture parse");
    modules::ThinkConfig config; config.difficulty = 1; config.rngSeed = 1;
    const auto sampled = modules::SampleClassicNoviceMove(root, config);
    const bool expectedSample = sampled.fromSquare < 64 && sampled.toSquare < 64;
    Check(bool(result.novice_choice_used) == expectedSample, "native CPU sampling diverged from board helper");
    if (expectedSample) Check(result.from == sampled.fromSquare && result.to == sampled.toSquare
        && result.promotion == static_cast<unsigned char>(sampled.promotion), "CPU selected different sampled move");
    Check(result.analyzed_from < 64 && result.analyzed_to < 64 && result.score_kind != LITCH_HINT_SCORE_NONE,
          "sampled CPU choice lost separate scored analysis");
}
void CpuLevel11BoardWorkAndTimeout() {
    Handle owner(litch_hint_create(), litch_hint_destroy);
    Check(bool(owner), "bounded CPU worker creation failed");
    auto request = Request(1, LITCH_HINT_CPU);
    request.budget_ms = LITCH_HINT_V2_CPU_BUDGET_MS;
    request.max_nodes = modules::CLASSIC_LEVEL11_BOARD_NODE_LIMIT;
    request.max_depth = 16U;
    request.first_root_node_reserve = 16384U;
    request.quick_classic = 1U;
    request.canonical_start = 1U;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK,
          "Level 11 board-work submit");
    const auto capped = Done(owner.get(), request.request_id);
    std::cout << "Level 11 work probe nodes=" << capped.total_nodes
              << " depth=" << capped.completed_depth
              << " elapsed_ms=" << capped.elapsed_ms
              << " interrupted=" << capped.interrupted
              << " candidate=" << capped.candidate_available << "\n";
    if (capped.candidate_available) {
        Check(capped.status == LITCH_HINT_DONE && capped.total_nodes <= request.max_nodes &&
              capped.completed_depth > 0U &&
              (!capped.interrupted || capped.total_nodes >= request.max_nodes ||
               capped.completed_depth == request.max_depth),
              "Level 11 CPU returned a move before completing its board-issued work");
        Legal(request, capped);
    } else {
        Check(capped.status == LITCH_HINT_NO_RESULT && capped.interrupted != 0U &&
              capped.total_nodes < request.max_nodes && capped.completed_depth == 0U,
              "incomplete Level 11 CPU work must use the board fallback");
    }

    request.request_id = 2U;
    request.budget_ms = 10U;
    request.max_nodes = modules::CLASSIC_LEVEL11_BOARD_NODE_LIMIT;
    request.max_depth = 16U;
    request.first_root_node_reserve = 16384U;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK,
          "short-clock Level 11 work submit");
    const auto timed = Done(owner.get(), request.request_id);
    std::cout << "Level 11 short-clock probe nodes=" << timed.total_nodes
              << " elapsed_ms=" << timed.elapsed_ms
              << " interrupted=" << timed.interrupted
              << " candidate=" << timed.candidate_available << "\n";
    if (timed.candidate_available) {
        Check(timed.status == LITCH_HINT_DONE && timed.total_nodes <= request.max_nodes &&
              (timed.total_nodes >= request.max_nodes ||
               timed.completed_depth == request.max_depth),
              "early Level 11 clock expiry returned partial work before its cap");
        Legal(request, timed);
    } else {
        Check(timed.status == LITCH_HINT_NO_RESULT && timed.interrupted != 0U &&
              timed.total_nodes < request.max_nodes && timed.completed_depth == 0U,
              "early Level 11 clock expiry must use board fallback");
    }

    request.request_id = 3U;
    request.budget_ms = LITCH_HINT_V2_CPU_BUDGET_MS;
    request.max_nodes = 1800000U;
    request.max_depth = 16U;
    request.first_root_node_reserve = 16384U;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK,
          "legacy Level 11 work submit");
    const auto legacy = Done(owner.get(), request.request_id);
    std::cout << "Level 11 legacy-cap probe nodes=" << legacy.total_nodes
              << " depth=" << legacy.completed_depth
              << " elapsed_ms=" << legacy.elapsed_ms
              << " interrupted=" << legacy.interrupted
              << " candidate=" << legacy.candidate_available << "\n";
    if (legacy.candidate_available) {
        Check(legacy.status == LITCH_HINT_DONE && legacy.total_nodes < request.max_nodes &&
              legacy.completed_depth > 0U,
              "legacy 1.8M-node profile changed its prior partial-result behavior");
        Legal(request, legacy);
    } else {
        Check(legacy.status == LITCH_HINT_NO_RESULT,
              "legacy timeout without a root must use the board's existing fallback");
    }

    request.request_id = 4U;
    request.max_nodes = modules::CLASSIC_LEVEL11_BOARD_NODE_LIMIT;
    request.max_depth = 16U;
    request.first_root_node_reserve = 16384U;
    Check(litch_hint_submit_v2(owner.get(), &request) == LITCH_HINT_OK,
          "current Level 11 board-work submit");
    const auto current = Done(owner.get(), request.request_id);
    if (current.candidate_available) {
        Check(current.status == LITCH_HINT_DONE && current.total_nodes <= request.max_nodes &&
              current.completed_depth > 0U &&
              (!current.interrupted || current.total_nodes >= request.max_nodes ||
               current.completed_depth == request.max_depth),
              "current Level 11 work finished outside its node/depth ceilings");
        Legal(request, current);
    } else {
        Check(current.status == LITCH_HINT_NO_RESULT && current.interrupted != 0U &&
              current.total_nodes < request.max_nodes && current.completed_depth == 0U,
              "current Level 11 work returned neither a complete result nor fallback");
    }
}
void DuckCases(litch_hint_engine* engine) {
    auto r = Request(62, LITCH_HINT_CPU); r.phase = LITCH_HINT_DUCK_COMPOUND; r.duck_origin = 36;
    r.max_nodes = 4096; r.max_depth = 1;
    std::strcpy(r.fen, "8/8/8/8/8/8/k7/R6K w - - 0 1");
    Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "Duck submit");
    const auto turn = Done(engine, 62);
    Check(turn.status == LITCH_HINT_DONE && turn.captured_king && turn.duck_destination == 255,
          "Duck king capture was not a complete terminal turn");
    Check(turn.score_kind == LITCH_HINT_SCORE_DUCK_PAWN_1000 && turn.completed_depth >= 1,
          "Duck score/depth semantics wrong");
    litch_max::UciMove text;
    Check(litch_max::TryFormatUciMove(turn.from, turn.to, static_cast<char>(turn.promotion), text), "Duck move format");
    litch_max::DuckChessMoveResult applied;
    Check(litch_max::TryApplyDuckMove(r.fen, r.duck_origin, text.CStr(), applied) && applied.capturedKing,
          "Duck move is not legal king capture");

    r = Request(63, LITCH_HINT_CPU); r.phase = LITCH_HINT_DUCK_PLACEMENT; r.duck_origin = 28;
    r.max_nodes = 128;
    std::strcpy(r.fen, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq - 0 1");
    Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "placement submit");
    const auto placement = Done(engine, 63);
    Check(placement.status == LITCH_HINT_DONE && placement.from == 255 && placement.to == 255
        && placement.duck_destination < 64 && placement.duck_destination != r.duck_origin
        && placement.score_kind == LITCH_HINT_SCORE_NONE && placement.completed_depth == 0,
        "placement invented a chess move/score or invalid destination");
    r.request_id = 64; r.max_nodes = 1;
    Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK, "partial placement submit");
    const auto partial = Done(engine, 64);
    Check(partial.status == LITCH_HINT_DONE && partial.total_nodes == 1 && partial.duck_destination < 64
        && partial.score_kind == LITCH_HINT_SCORE_NONE && partial.completed_depth == 0,
        "bounded partial placement invented completed-root evidence");
    r.request_id = 65;
    Check(litch_hint_submit(engine, &r) == LITCH_HINT_OK && litch_hint_stop(engine, 65) == LITCH_HINT_OK,
          "placement explicit stop");
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    Check(Poll(engine, 65).status == LITCH_HINT_CANCELLED && !Poll(engine, 65).candidate_available,
          "cancelled placement was published");
}
void ValidationAndIndependentOwners(litch_hint_engine* engine) {
    auto invalid = Request(66); invalid.fen[0] = '\0';
    Check(litch_hint_submit(engine, &invalid) == LITCH_HINT_INVALID_ARGUMENT, "empty FEN accepted");
    invalid = Request(66); invalid.budget_ms = 601;
    Check(litch_hint_submit(engine, &invalid) == LITCH_HINT_INVALID_ARGUMENT, "unbounded budget accepted");
    invalid = Request(66); std::strcpy(invalid.fen, "not a FEN");
    Check(litch_hint_submit(engine, &invalid) == LITCH_HINT_OK, "async malformed FEN admission");
    Check(Done(engine, 66).status == LITCH_HINT_ERROR, "bad FEN did not produce isolated async error");
    Handle other(litch_hint_create(), litch_hint_destroy); Check(bool(other), "second handle create");
    auto first = Request(67, LITCH_HINT_CPU); first.max_depth = 1; first.max_nodes = 256;
    first.effective_level = first.selected_level = 1; first.quick_classic = 1;
    auto second = first; second.request_id = 1;
    std::strcpy(second.fen, "7k/8/8/8/8/8/8/R3K3 w - - 0 1");
    Check(litch_hint_submit(engine, &first) == LITCH_HINT_OK && litch_hint_submit(other.get(), &second) == LITCH_HINT_OK,
          "concurrent independent submit");
    Legal(first, Done(engine, 67)); Legal(second, Done(other.get(), 1));
    first.request_id = 68; first.purpose = LITCH_HINT_MANUAL; first.minimum_calculation_ms = 500;
    Check(litch_hint_submit(engine, &first) == LITCH_HINT_OK, "active destruction fixture submit");
}
} // namespace
int main() {
    try {
        Check(litch_hint_abi_version() == 1 && litch_hint_policy_id()[0], "missing ABI metadata");
        Handle engine(litch_hint_create(), litch_hint_destroy); Check(bool(engine), "worker creation failed");
        HintPublicationAndCancellation(engine.get()); CpuAndSeedPolicy(engine.get());
        CpuLevel11BoardWorkAndTimeout(); DuckCases(engine.get());
        ProgressivePublication();
        ValidationAndIndependentOwners(engine.get());
        engine.reset(); // Joins an active cancelled request before releasing workspace.
        for (unsigned i = 0; i < 128; ++i) {
            Handle idle(litch_hint_create(), litch_hint_destroy);
            Check(bool(idle), "idle-owner stress creation");
            if (i & 1U) std::this_thread::sleep_for(std::chrono::microseconds(10));
            // Exercises both startup and already-waiting worker destruction.
        }
        std::cout << "Native bridge lifecycle, policy, Duck and cancellation fixtures passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
