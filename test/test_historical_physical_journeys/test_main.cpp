#include "bounded_hint_engine.hpp"
#include "hardware/board_led_output_mapping.hpp"
#include "modules/orientation.hpp"
#include "runtime/chess_interaction_model.hpp"

#include <cstdio>
#include <cstring>
#include <string>

// These are reconstructed/generalized journeys, not claims that the source
// products used these FEN counters, timing values, or sensor event batches.
// Historical provenance and the exact/reconstructed distinction live in
// docs/testing/historical. Native execution cannot establish physical resets,
// actual Hall scan rate, flash durability, or embedded response time.
namespace {
constexpr uint64_t OPENING = UINT64_C(0xffff00000000ffff);
constexpr uint64_t Bit(uint8_t square) { return UINT64_C(1) << square; }
constexpr const char* CIRCLE = "\"press_circle_to_confirm\"";
constexpr const char* TWO_SECONDS = "\"settle_2s\"";
constexpr const char* FIVE_SECONDS = "\"settle_5s\"";
int failures = 0;
unsigned assertions = 0;

struct Case {
    const char* id;
    const int before = failures;
    const unsigned assertionsBefore = assertions;
    explicit Case(const char* value) : id(value) {}
    ~Case() {
        std::printf("[HISTORICAL_CASE] {\"id\":\"%s\",\"status\":\"%s\",\"assertions\":%u}\n",
                    id, failures == before ? "passed" : "failed", assertions - assertionsBefore);
    }
    bool Check(bool okay, const char* message) const {
        ++assertions;
        if (!okay) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", id, message);
        }
        return okay;
    }
};

virtual_litch_config Config(bool rotate = false) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    config.board_rotate = rotate;
    return config;
}

bool Observe(runtime::VirtualLitchSession& board, uint64_t logical) {
    const bool rotate = modules::ComputeSquareRotate(board.BoardRotate(), board.FirstPlayerIsP2());
    uint64_t physical = 0;
    for (uint8_t square = 0; square < 64; ++square)
        if ((logical & Bit(square)) != 0)
            physical |= Bit(modules::MapSquareToPhysical(square, rotate));
    return board.ObserveHallMask(physical) == VIRTUAL_LITCH_OK &&
           board.State().physical_occupied_mask == logical;
}

bool Policy(runtime::VirtualLitchSession& board, const char* value) {
    modules::ControlMutationOutcome outcome;
    return board.MutateSettingJson(1900U, "MOVE_CONFIRM", value, outcome) == VIRTUAL_LITCH_OK &&
           (outcome.status == modules::ControlMutationStatus::Applied ||
            outcome.status == modules::ControlMutationStatus::Noop) &&
           board.Advance(0U) == VIRTUAL_LITCH_OK;
}

std::string Fen(const runtime::VirtualLitchSession& board) {
    return board.HomeStateSnapshot().fen;
}

bool Ready(runtime::VirtualLitchSession& board, const char* fen, uint64_t occupancy,
           const char* policy) {
    return board.Reset() == VIRTUAL_LITCH_OK && Observe(board, OPENING) &&
           board.Advance(200U) == VIRTUAL_LITCH_OK && Policy(board, policy) &&
           board.LoadExternalFen(fen) && Observe(board, occupancy) &&
           board.Advance(200U) == VIRTUAL_LITCH_OK &&
           board.State().interaction_phase == static_cast<uint8_t>(runtime::ChessInteractionPhase::Idle);
}

bool Unchanged(const runtime::VirtualLitchSession& board, const std::string& fen,
               uint64_t occupancy, uint8_t side, uint8_t history = 0U) {
    return Fen(board) == fen && board.State().expected_occupied_mask == occupancy &&
           board.State().side_to_move_black == side && board.UndoHistoryMoveCount() == history &&
           board.HasNormalRuntimeOwners() && !board.HomeStateSnapshot().outcome.IsTerminal();
}

bool Guided(const runtime::VirtualLitchSession& board, uint8_t square) {
    const auto semantic = board.SemanticFrame().board[square][0U];
    const bool rotate = modules::ComputeSquareRotate(board.BoardRotate(), board.FirstPlayerIsP2());
    const auto targets = hardware::MapSemanticSquareLedTargets(
        hardware::BoardRevision::V3_3S3, square, hardware::SquareLedSlot::Square0, rotate);
    bool lit = (semantic.r | semantic.g | semantic.b | semantic.w) != 0U;
    for (uint8_t index = 0U; index < targets.count; ++index) {
        const auto physical = board.PhysicalFrame().pixels[targets.indices[index]];
        lit = lit && ((physical.r | physical.g | physical.b | physical.w) != 0U);
    }
    return lit && targets.count > 0U;
}

bool TapCircle(runtime::VirtualLitchSession& board, bool black = false) {
    const bool swap = modules::ComputeControlBankSwap(board.BoardRotate(), board.FirstPlayerIsP2(), false);
    const uint8_t owner = (black != swap) ? VIRTUAL_LITCH_OWNER_P2 : VIRTUAL_LITCH_OWNER_P1;
    return board.SetButtonDown(owner, runtime::VirtualLitchPhysicalButton::O, true) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK &&
           board.SetButtonDown(owner, runtime::VirtualLitchPhysicalButton::O, false) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK;
}


void IllegalEnPassant(const char* id, bool reversed, const char* policy) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config(reversed), nullptr, 1U);
    auto& board = fixture.session;
    // Original report: blank editor, kings e1/e8, black f4 and white g4,
    // Black to move, no preceding double push. Color reversal reflects ranks,
    // swaps colors/turn, and preserves pawn direction; it is generated coverage.
    const char* fen = reversed ? "4k3/8/8/5Pp1/8/8/8/4K3 w - - 0 1"
                               : "4k3/8/8/8/5pP1/8/8/4K3 b - - 0 1";
    const uint8_t from = reversed ? 29U : 37U;
    const uint8_t to = reversed ? 22U : 46U;
    const uint8_t victim = reversed ? 30U : 38U;
    const uint64_t before = Bit(4) | Bit(60) | Bit(from) | Bit(victim);
    if (!run.Check(Ready(board, fen, before, policy), "load reconstructed editor position")) return;
    const auto committed = Fen(board);
    const uint8_t side = reversed ? 0U : 1U;
    const uint32_t start = board.State().now_ms;
    uint64_t occupancy = before & ~Bit(from);
    run.Check(Observe(board, occupancy), "lift pawn through raw Hall input");
    run.Check((board.State().valid_destination_mask & Bit(to)) == 0U,
              "no en passant destination without historical right");
    occupancy |= Bit(to);
    run.Check(Observe(board, occupancy) && board.Advance(300U) == VIRTUAL_LITCH_OK,
              "place illegal diagonal pawn and cross gentle guidance boundary");
    run.Check(Unchanged(board, committed, before, side) &&
              (board.State().correction_mask | board.State().human_illegal_mask) != 0U && Guided(board, to),
              "illegal placement preserves committed state and provides mapped correction light");
    occupancy &= ~Bit(to);
    run.Check(Observe(board, occupancy) && board.Advance(1U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, side),
              "lifting illegal landing remains recoverable without state reset");
    // An attempted capture removal is an additional adversarial perturbation,
    // not part of the cited original sequence.
    occupancy &= ~Bit(victim);
    run.Check(Observe(board, occupancy) && board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, side), "missing victim cannot silently authorize en passant");
    run.Check(Observe(board, before) && board.Advance(200U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, side) && board.State().correction_mask == 0U &&
              board.State().human_illegal_mask == 0U && board.State().now_ms > start,
              "restore both pawns and retain the same live game");
    run.Check(Observe(board, before & ~Bit(from)) &&
              (board.State().valid_destination_mask & Bit(reversed ? from - 8U : from + 8U)) != 0U,
              "next normal pawn pickup still exposes its legal advance");
    run.Check(Observe(board, before), "return the proof pickup without changing the game");
}

enum class CastleOrder { KingFirst, RookFirst, Atomic };

void NonPawnEnPassantCheck() {
    const Case run("HALL-NONPAWN-EP-CHECK");
    test_support::BoundedHintSession fixture(Config());
    auto& board = fixture.session;
    // Developer's minimal recipe from ChessUp topic 3034, reconstructed here:
    // h2-h4 checks Kg5; Bc8-h3 must not remove that pawn as en passant.
    constexpr uint8_t bishop = 2U, pawn = 55U, pawnTo = 39U, illegalTo = 47U;
    constexpr uint64_t before = Bit(bishop) | Bit(30) | Bit(pawn) | Bit(56);
    if (!run.Check(Ready(board, "2b5/8/8/6k1/8/8/7P/K7 w - - 0 1", before, TWO_SECONDS),
                   "load reconstructed legal checking-pawn history")) return;
    const uint64_t after = (before & ~Bit(pawn)) | Bit(pawnTo);
    run.Check(Observe(board, before & ~Bit(pawn)) && Observe(board, after) &&
              board.Advance(2000U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U &&
              fixture.engine.IsInCheck(modules::SideToMove::Black),
              "real double push gives check and retains one committed move");
    const auto committed = Fen(board);
    const uint64_t held = after & ~Bit(bishop);
    run.Check(Observe(board, held) && (board.State().valid_destination_mask & Bit(illegalTo)) == 0U,
              "non-pawn cannot use en passant target to escape pawn check");
    run.Check(Observe(board, held | Bit(illegalTo)) &&
              Observe(board, (held | Bit(illegalTo)) & ~Bit(pawnTo)) &&
              board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, after, 1U, 1U) &&
              fixture.engine.IsInCheck(modules::SideToMove::Black),
              "physical bishop landing and removed checker cannot corrupt the checked position");
    run.Check(Observe(board, held) && Observe(board, after) &&
              board.Advance(200U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, after, 1U, 1U) &&
              board.State().correction_mask == 0U && board.State().human_illegal_mask == 0U,
              "restore bishop and checking pawn with original turn and history intact");
}

void CastlingRecovery(const char* id, bool black, CastleOrder order) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config(black), nullptr, 1U);
    auto& board = fixture.session;
    const char* fen = black ? "4k2r/8/8/8/8/8/8/4K3 b k - 0 1"
                            : "4k3/8/8/8/8/8/8/4K2R w K - 0 1";
    const uint8_t king = black ? 4U : 60U, rook = black ? 7U : 63U;
    const uint8_t kingTo = black ? 6U : 62U, rookTo = black ? 5U : 61U;
    const uint64_t before = Bit(4) | Bit(60) | Bit(rook);
    if (!run.Check(Ready(board, fen, before, TWO_SECONDS), "load castle position with original rights")) return;
    const auto committed = Fen(board);
    const auto liftBoth = [&]() {
        if (order != CastleOrder::Atomic &&
            !Observe(board, before & ~Bit(order == CastleOrder::KingFirst ? king : rook))) return false;
        return Observe(board, before & ~Bit(king) & ~Bit(rook));
    };
    run.Check(liftBoth() && board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, black), "two held castle pieces cannot commit or freeze logical state");
    run.Check(Observe(board, before) && board.Advance(200U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, black) && board.State().human_illegal_mask == 0U &&
              board.State().correction_mask == 0U, "abandoned castle restores without consuming rights");
    run.Check(liftBoth(), "repeat the same order after cancellation");
    const uint64_t after = (before & ~Bit(king) & ~Bit(rook)) | Bit(kingTo) | Bit(rookTo);
    // Compound castle acknowledgement commits immediately; its retained settle
    // is presentation, as the existing CastleRetainedCircleJourney specifies.
    // Cancellation above is deliberately before either landing acknowledges it.
    run.Check(Observe(board, after) && board.Advance(1999U) == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == after && board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == !black,
              "completed compound castle commits once while retained settle feedback runs");
    run.Check(board.Advance(1U) == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == after && board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == !black && board.State().human_illegal_mask == 0U &&
              board.State().correction_mask == 0U,
              "retained feedback expiry preserves the single compound commit and next owner");
    run.Check(board.Advance(5001U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U &&
              board.State().expected_occupied_mask == after, "continued ticks do not duplicate the compound move");
}

void SlidingBishop(const char* id, const char* policy, uint32_t duration, bool expires) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config());
    auto& board = fixture.session;
    // FIDE's Millennium evaluation described c1-g5 registering f4. The other
    // pieces and times below are explicit reconstructions of that failure class.
    constexpr uint8_t from = 58U, intermediate = 37U, to = 30U;
    constexpr uint64_t before = Bit(4) | Bit(60) | Bit(52) | Bit(from);
    if (!run.Check(Ready(board, "4k3/8/8/8/8/8/4P3/2B1K3 w - - 0 1", before, policy),
                   "load independently legal sliding route")) return;
    if (expires) {
        modules::ControlMutationOutcome grace;
        run.Check(board.MutateSettingJson(1901U, "TAKEBACK_GRACE_SECONDS", "0", grace) == VIRTUAL_LITCH_OK &&
                  (grace.status == modules::ControlMutationStatus::Applied ||
                   grace.status == modules::ControlMutationStatus::Noop) &&
                  board.Advance(0U) == VIRTUAL_LITCH_OK,
                  "expired-slide reconstruction explicitly disables takeback grace");
    }
    const auto initial = Fen(board);
    const uint64_t held = before & ~Bit(from);
    const uint64_t atIntermediate = held | Bit(intermediate);
    run.Check(Observe(board, held) && Observe(board, atIntermediate), "slide bishop through f4");
    if (expires) {
        run.Check(board.Advance(duration) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U &&
                  board.State().expected_occupied_mask == atIntermediate && board.State().side_to_move_black == 1U,
                  "a complete stable legal intermediate landing has the documented commit meaning");
        const auto intermediateFen = Fen(board);
        run.Check(Observe(board, held) && Observe(board, held | Bit(to)) &&
                  board.Advance(300U) == VIRTUAL_LITCH_OK &&
                  Unchanged(board, intermediateFen, atIntermediate, 1U, 1U) &&
                  (board.State().human_illegal_mask | board.State().correction_mask) != 0U,
                  "continuing after expiry requests correction without guessing hidden intent");
        run.Check(Observe(board, atIntermediate) && board.Advance(200U) == VIRTUAL_LITCH_OK &&
                  Unchanged(board, intermediateFen, atIntermediate, 1U, 1U) &&
                  board.State().correction_mask == 0U && board.State().human_illegal_mask == 0U,
                  "restore the committed intermediate move without losing history");
        return;
    }
    run.Check(board.Advance(duration == 0U ? 5001U : duration - 1U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, initial, before, 0U), "intermediate landing remains pending before confirmation");
    run.Check(Observe(board, held) && Observe(board, held | Bit(to)) &&
              Unchanged(board, initial, before, 0U), "relift and continue to intended g5 before commitment");
    if (duration == 0U) run.Check(TapCircle(board), "explicit player confirmation accepts final landing");
    const uint32_t finalDuration = duration == 0U ? 1000U : duration;
    run.Check(board.Advance(finalDuration - 1U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, initial, before, 0U), "final landing owns its full fresh confirmation interval");
    run.Check(board.Advance(1U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U &&
              board.State().expected_occupied_mask == (held | Bit(to)) &&
              board.State().side_to_move_black == 1U &&
              std::strstr(Fen(board).c_str(), "6B1") != nullptr,
              "only intended g5 landing enters history when confirmed in time");
}

void HintLandingAfterStrayCorrection() {
    const Case run("HALL-HINT-LANDING-AFTER-STRAY-CORRECTION");
    test_support::BoundedHintSession fixture(Config(), nullptr, 5U);
    auto& board = fixture.session;
    constexpr uint64_t before = OPENING;
    if (!run.Check(Ready(board,
                         "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                         before, TWO_SECONDS),
                   "load normal opening")) return;
    run.Check(TapCircle(board) && board.HintDisplayRequested(),
              "physical O requests and displays a real Hint");
    uint8_t from = 255U, to = 255U;
    run.Check(board.TryGetHintMoveSquares(from, to) && from < 64U && to < 64U,
              "read the displayed Hint's actual source and destination");
    if (from >= 64U || to >= 64U) return;
    const uint64_t fromMask = Bit(from), toMask = Bit(to);
    uint8_t extra = 255U;
    run.Check(Observe(board, before & ~fromMask) && board.Advance(50U) == VIRTUAL_LITCH_OK,
              "lift the hinted source and expose its real legal destinations");
    for (int dy = -1; dy <= 1 && extra >= 64U; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int file = static_cast<int>(to % 8U) + dx;
            const int rank = static_cast<int>(to / 8U) + dy;
            if (file < 0 || file > 7 || rank < 0 || rank > 7) continue;
            const uint8_t candidate = static_cast<uint8_t>(rank * 8 + file);
            const uint64_t candidateMask = Bit(candidate);
            if ((before & candidateMask) == 0ULL && candidate != from &&
                candidate != to &&
                (board.State().valid_destination_mask & candidateMask) == 0ULL) {
                extra = candidate;
                break;
            }
        }
    }
    run.Check(extra < 64U, "find an empty off-route square next to Hint");
    if (extra >= 64U) return;
    const uint64_t extraMask = Bit(extra);
    const uint64_t intended = (before & ~fromMask) | toMask;
    run.Check(Observe(board, (before & ~fromMask) | extraMask),
              "place one real extra while source remains selected");
    run.Check(Observe(board, intended),
              "clear extra and seat the hinted piece in one accepted observation");
    run.Check(board.Advance(2000U) == VIRTUAL_LITCH_OK &&
              board.State().physical_occupied_mask == intended &&
              board.State().expected_occupied_mask == intended &&
              board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == 1U &&
              board.State().human_illegal_mask == 0ULL &&
              board.State().correction_mask == 0ULL,
              "corrected atomic Hint landing resumes the normal single-move settle path");
}

void HintedTwoStepContinuation(const char* id, bool split, bool expire,
                               bool explicitCircle = false,
                               bool requestHint = true) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config());
    auto& board = fixture.session;
    constexpr uint8_t from = 52U, intermediate = 44U, to = 36U;
    constexpr uint64_t before = Bit(7U) | Bit(34U) | Bit(42U) | Bit(from) | Bit(56U);
    if (!run.Check(Ready(board, "7k/8/8/8/2n5/2n5/4P3/K7 w - - 0 1",
                         before, explicitCircle ? CIRCLE : TWO_SECONDS),
                   "load two-step pawn Hint position")) return;
    if (requestHint) {
        run.Check(TapCircle(board) && board.HintDisplayRequested(),
                  "physical O requests the real pawn Hint");
        uint8_t hintFrom = 255U, hintTo = 255U;
        const bool hasHint = board.TryGetHintMoveSquares(hintFrom, hintTo);
        run.Check(hasHint && hintFrom == from && hintTo == to,
                  "production engine's displayed Hint is e2-e4");
    } else {
        run.Check(!board.HintDisplayRequested(),
                  "same legal destination is exercised without a Hint request");
    }
    const uint64_t fromMask = Bit(from), intermediateMask = Bit(intermediate),
                   toMask = Bit(to);
    const uint64_t lifted = before & ~fromMask;
    run.Check(Observe(board, lifted) &&
              (board.State().valid_destination_mask & intermediateMask) != 0ULL &&
              (board.State().valid_destination_mask & toMask) != 0ULL,
              "both legal e3 and hinted e4 are available for the selected source");
    run.Check(Observe(board, lifted | intermediateMask),
              "seat pawn on legal intermediate e3");
    run.Check(board.Advance(100U) == VIRTUAL_LITCH_OK,
              "e3 remains inside its original unconfirmed settle window");
    if (expire || explicitCircle) {
        if (explicitCircle) {
            run.Check(TapCircle(board) && board.Advance(200U) == VIRTUAL_LITCH_OK &&
                      board.UndoHistoryMoveCount() == 0U,
                      "Circle accepts e3 while its final confirmation animation is active");
            run.Check(Observe(board, lifted | toMask),
                      "try replacing e3 after accepted Circle during its animation");
            run.Check(board.Advance(800U) == VIRTUAL_LITCH_OK &&
                      board.State().expected_occupied_mask == before &&
                      board.UndoHistoryMoveCount() == 0U &&
                      board.State().side_to_move_black == 0U &&
                      board.State().physical_occupied_mask == (lifted | toMask) &&
                      board.State().correction_mask != 0ULL,
                      "accepted Circle cannot replace e3 with late e4; original position remains corrective");
            return;
        }
        run.Check(board.Advance(1900U) == VIRTUAL_LITCH_OK &&
                  board.State().expected_occupied_mask == (lifted | intermediateMask) &&
                  board.UndoHistoryMoveCount() == 1U &&
                  board.State().side_to_move_black == 1U,
                  "stable e3 commits normally at the configured deadline");
        run.Check(Observe(board, lifted | toMask) &&
                  board.Advance(100U) == VIRTUAL_LITCH_OK &&
                  board.State().expected_occupied_mask == (lifted | intermediateMask) &&
                  board.UndoHistoryMoveCount() == 1U &&
                  board.State().side_to_move_black == 1U &&
                  board.State().physical_occupied_mask == (lifted | toMask),
                  "a post-expiry e4 observation cannot replace committed e3");
        return;
    }
    if (split) {
        run.Check(Observe(board, lifted), "separate observation lifts pawn from e3");
    }
    run.Check(Observe(board, lifted | toMask),
              split ? "separate observation seats pawn on hinted e4"
                    : "one accepted observation replaces e3 with hinted e4");
    run.Check(board.Advance(1999U) == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == before &&
              board.UndoHistoryMoveCount() == 0U,
              "e4 receives a fresh full settle after the replacement observation");
    run.Check(board.Advance(1U) == VIRTUAL_LITCH_OK &&
              board.State().physical_occupied_mask == (lifted | toMask) &&
              board.State().expected_occupied_mask == (lifted | toMask) &&
              board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == 1U &&
              board.State().human_illegal_mask == 0ULL &&
              board.State().correction_mask == 0ULL,
              "unconfirmed Hint continuation settles once at e4");
}

void NoHintLegalProgressControl() {
    const Case run("HALL-NO-HINT-LEGAL-PROGRESS-CONTROL");
    test_support::BoundedHintSession fixture(Config(), nullptr, 1U);
    auto& board = fixture.session;
    constexpr uint8_t from = 52U, to = 36U, extra = 19U;
    constexpr uint64_t before = OPENING;
    if (!run.Check(Ready(board,
                         "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                         before, TWO_SECONDS),
                   "load ordinary opening without requesting a Hint")) return;
    const uint64_t lifted = before & ~Bit(from);
    const uint64_t intended = lifted | Bit(to);
    run.Check(Observe(board, lifted) &&
              (board.State().valid_destination_mask & Bit(to)) != 0ULL &&
              board.Advance(50U) == VIRTUAL_LITCH_OK,
              "ordinary selected source exposes the legal e4 destination");
    run.Check(Observe(board, lifted | Bit(extra)), "seat one real off-route extra");
    run.Check(Observe(board, intended),
              "clear extra and seat legal e4 in a single accepted observation");
    run.Check(board.Advance(2000U) == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == intended &&
              board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == 1U &&
              board.State().human_illegal_mask == 0ULL &&
              board.State().correction_mask == 0ULL,
              "legal progress without a Hint uses the same normal settle path");
}

void HintLandingProtectionControl(const char* id, bool overlap, bool genuineExtra) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config());
    auto& board = fixture.session;
    constexpr uint64_t before = OPENING;
    if (!run.Check(Ready(board,
                         "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                         before, TWO_SECONDS),
                   "load opening before protection control")) return;
    run.Check(TapCircle(board) && board.HintDisplayRequested(),
              "request actual displayed Hint with O");
    uint8_t from = 255U, to = 255U;
    run.Check(board.TryGetHintMoveSquares(from, to) && from < 64U && to < 64U,
              "read actual Hint route");
    if (from >= 64U || to >= 64U) return;
    const uint64_t fromMask = Bit(from), toMask = Bit(to);
    const uint64_t held = before & ~fromMask;
    run.Check(Observe(board, held) && board.Advance(50U) == VIRTUAL_LITCH_OK,
              "lift actual Hint source and wait for legal destinations");
    uint8_t extra = 255U;
    for (int dy = -1; dy <= 1 && extra >= 64U; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int file = static_cast<int>(to % 8U) + dx;
            const int rank = static_cast<int>(to / 8U) + dy;
            if (file < 0 || file > 7 || rank < 0 || rank > 7) continue;
            const uint8_t candidate = static_cast<uint8_t>(rank * 8 + file);
            const uint64_t bit = Bit(candidate);
            if ((before & bit) == 0ULL && candidate != from && candidate != to &&
                (board.State().valid_destination_mask & bit) == 0ULL) {
                extra = candidate;
                break;
            }
        }
    }
    run.Check(extra < 64U, "select one empty non-legal square");
    if (extra >= 64U) return;
    const uint64_t extraMask = Bit(extra), final = held | toMask;
    run.Check((board.State().valid_destination_mask & extraMask) == 0ULL &&
              (before & extraMask) == 0ULL,
              "extra is truly empty and outside the live selected-source legal mask");
    if (overlap) {
        run.Check(Observe(board, held | extraMask | toMask),
                  "one accepted observation overlaps real extra and hinted landing");
    } else {
        run.Check(Observe(board, held | extraMask),
                  "place an off-route extra while selected source remains held");
        if (!genuineExtra) {
            run.Check(Observe(board, held), "clear extra in its own accepted observation");
        }
        run.Check(Observe(board, genuineExtra ? held | extraMask | toMask : final),
                  genuineExtra ? "land hinted piece while real extra remains"
                               : "seat hint after the extra's separate clear");
    }
    run.Check(board.Advance(2200U) == VIRTUAL_LITCH_OK &&
              board.UndoHistoryMoveCount() == (overlap || genuineExtra ? 0U : 1U) &&
              board.State().expected_occupied_mask == (overlap || genuineExtra ? before : final) &&
              ((board.State().physical_occupied_mask & toMask) != 0ULL) &&
              ((board.State().physical_occupied_mask & extraMask) != 0ULL) == (overlap || genuineExtra),
              "overlap or genuine extra cannot commit the move or lose physical state");
    if (!overlap && !genuineExtra) return;
    if (genuineExtra) {
        run.Check(Observe(board, final) && board.Advance(1999U) == VIRTUAL_LITCH_OK &&
                  board.UndoHistoryMoveCount() == 0U &&
                  board.State().expected_occupied_mask == before,
                  "after extra removal, corrected landing still receives full settle time");
        run.Check(board.Advance(1U) == VIRTUAL_LITCH_OK &&
                  board.UndoHistoryMoveCount() == 1U &&
                  board.State().expected_occupied_mask == final &&
                  board.State().side_to_move_black == 1U &&
                  board.State().human_illegal_mask == 0ULL &&
                  board.State().correction_mask == 0ULL,
                  "remove the sole extra after a separate legal landing and resume the normal settle");
        return;
    } else if (overlap) {
        run.Check(Observe(board, final) && board.Advance(100U) == VIRTUAL_LITCH_OK,
                  "clear the extra while retaining the coalesced legal landing");
        run.Check(board.UndoHistoryMoveCount() == 0U &&
                  board.State().expected_occupied_mask == before,
                  "ambiguous landing cannot commit before target lift");
        run.Check((board.State().human_illegal_mask & toMask) != 0ULL &&
                  (board.State().human_illegal_mask & extraMask) == 0ULL,
                  "only the still-occupied coalesced legal landing remains marked");
    }
    run.Check(Observe(board, held), "lift the remaining marked legal landing");
    run.Check(board.Advance(50U) == VIRTUAL_LITCH_OK &&
              (board.State().valid_destination_mask & toMask) != 0ULL &&
              board.State().human_illegal_mask == 0ULL,
              "target relift retains the exact selected-source legal destination mask");
    run.Check(Observe(board, final),
              "relift and reseat target after ambiguity is cleared");
    run.Check(board.Advance(1999U) == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == before &&
              board.UndoHistoryMoveCount() == 0U,
              "explicitly reseated landing receives a fresh full settle");
    run.Check(board.Advance(1U) == VIRTUAL_LITCH_OK,
              "fresh ordinary move reaches its normal settle deadline");
    run.Check(board.State().expected_occupied_mask == final &&
              board.UndoHistoryMoveCount() == 1U &&
              board.State().side_to_move_black == 1U,
              "explicitly resolved overlap commits the ordinary move exactly once");
    run.Check(board.State().human_illegal_mask == 0ULL &&
              board.State().correction_mask == 0ULL,
              "explicitly resolved overlap clears correction indicators");
}

void InterruptedDuckPlacement() {
    const Case run("HALL-DUCK-INTERRUPTED");
    test_support::BoundedHintSession fixture(Config(), nullptr, 1U);
    auto& board = fixture.session;
    constexpr uint8_t duck = 24U, target = 25U, pawn = 52U, pawnTo = 36U;
    const uint64_t before = OPENING | Bit(duck);
    if (!run.Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, before) &&
                   board.Advance(200U) == VIRTUAL_LITCH_OK && Policy(board, TWO_SECONDS) &&
                   board.GameVariant() == modules::GameVariant::Duck, "physical extra selects Duck variant")) return;
    uint64_t occupancy = before & ~Bit(pawn);
    run.Check(Observe(board, occupancy), "lift opening pawn");
    occupancy |= Bit(pawnTo);
    run.Check(Observe(board, occupancy) && board.Advance(2000U) == VIRTUAL_LITCH_OK &&
              board.State().side_to_move_black == 0U && board.UndoHistoryMoveCount() == 0U,
              "chess half waits for mandatory Duck relocation without transferring player");
    const auto chessFen = Fen(board);
    occupancy &= ~Bit(duck);
    run.Check(Observe(board, occupancy) && board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              board.State().side_to_move_black == 0U && board.UndoHistoryMoveCount() == 0U &&
              Fen(board) == chessFen, "held Duck preserves committed chess half and turn owner");
    run.Check(Observe(board, occupancy | Bit(duck)) && board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              board.State().side_to_move_black == 0U && board.UndoHistoryMoveCount() == 0U,
              "returning Duck to its original square does not complete the turn");
    run.Check(Observe(board, occupancy) && Observe(board, occupancy | Bit(target)) &&
              board.Advance(1999U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 0U,
              "new Duck landing remains recoverable through the grace interval");
    run.Check(Observe(board, occupancy) && board.Advance(1U) == VIRTUAL_LITCH_OK &&
              board.State().side_to_move_black == 0U && board.UndoHistoryMoveCount() == 0U,
              "relifting just before expiry cancels only pending Duck landing");
    run.Check(Observe(board, occupancy | Bit(target)) && board.Advance(2000U) == VIRTUAL_LITCH_OK &&
              board.DuckSquare() == target && board.State().side_to_move_black == 1U &&
              board.UndoHistoryMoveCount() == 1U && board.State().expected_occupied_mask == (occupancy | Bit(target)),
              "resumed placement commits one compound turn with the relocated Duck");
    run.Check(board.Advance(5001U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U,
              "interrupted compound turn cannot later duplicate history");
}

void PushedCaptureVictim(const char* id, bool moverFirst) {
    const Case run(id);
    test_support::BoundedHintSession fixture(Config(), nullptr, 1U);
    auto& board = fixture.session;
    // ChessUp 1.8.1 acknowledged captures that push the victim onto an adjacent
    // square. Exact pieces/order were not supplied: these are generated cases.
    constexpr uint8_t rook = 52U, victim = 36U, extra = 37U;
    constexpr uint64_t before = Bit(4) | Bit(62) | Bit(rook) | Bit(victim);
    if (!run.Check(Ready(board, "4k3/8/8/8/4q3/8/4R3/6K1 w - - 0 1", before, TWO_SECONDS),
                   "load explicit capture and adjacent empty square")) return;
    const auto committed = Fen(board);
    uint64_t occupancy = before;
    if (moverFirst) {
        occupancy &= ~Bit(rook);
        run.Check(Observe(board, occupancy), "lift capturer before pushing victim aside");
    }
    occupancy = (occupancy & ~Bit(victim)) | Bit(extra);
    run.Check(Observe(board, occupancy) && board.Advance(300U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, 0U), "pushed victim is extra occupancy without a committed move");
    if (!moverFirst) {
        occupancy &= ~Bit(rook);
        run.Check(Observe(board, occupancy), "lift capturer after pushing victim aside");
    }
    occupancy |= Bit(victim);
    run.Check(Observe(board, occupancy) && board.Advance(5001U) == VIRTUAL_LITCH_OK &&
              Unchanged(board, committed, before, 0U) &&
              (board.State().human_illegal_mask | board.State().correction_mask) != 0U,
              "completed landing cannot commit while displaced victim remains on board");
    occupancy &= ~Bit(extra);
    const bool removed = Observe(board, occupancy) && board.Advance(2000U) == VIRTUAL_LITCH_OK;
    if (!moverFirst) {
        // The extra appeared before a mover was selected. Occupancy alone does
        // not establish that the remaining e4 piece is the rook, so recovery
        // correctly asks for the prior board instead of inventing its identity.
        run.Check(removed && Unchanged(board, committed, before, 0U) &&
                  (board.State().correction_mask & Bit(rook)) != 0U && Guided(board, rook),
                  "ambiguous victim-first push retains game and visibly requests original board");
        run.Check(Observe(board, occupancy & ~Bit(victim)) && Observe(board, before) &&
                  board.Advance(200U) == VIRTUAL_LITCH_OK && Unchanged(board, committed, before, 0U) &&
                  board.State().human_illegal_mask == 0U && board.State().correction_mask == 0U,
                  "return both physical pieces to original squares without loss of progress");
        run.Check(Observe(board, before & ~Bit(rook)) &&
                  Observe(board, before & ~Bit(rook) & ~Bit(victim)) &&
                  Observe(board, occupancy) && board.Advance(2000U) == VIRTUAL_LITCH_OK,
                  "replay the intended capture after guided correction");
    }
    run.Check(removed &&
              board.UndoHistoryMoveCount() == 1U && board.State().expected_occupied_mask == occupancy &&
              board.State().side_to_move_black == 1U && board.State().human_illegal_mask == 0U &&
              board.State().correction_mask == 0U,
              "capture commits exactly once after the applicable recovery path");
    run.Check(board.Advance(5001U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U,
              "delayed correction cannot append a duplicate capture");
}
} // namespace

int main() {
    IllegalEnPassant("HALL-EP-BLACK-2S", false, TWO_SECONDS);
    IllegalEnPassant("HALL-EP-BLACK-5S", false, FIVE_SECONDS);
    IllegalEnPassant("HALL-EP-BLACK-CIRCLE", false, CIRCLE);
    IllegalEnPassant("HALL-EP-WHITE-2S", true, TWO_SECONDS);
    IllegalEnPassant("HALL-EP-WHITE-5S", true, FIVE_SECONDS);
    IllegalEnPassant("HALL-EP-WHITE-CIRCLE", true, CIRCLE);
    NonPawnEnPassantCheck();
    CastlingRecovery("HALL-CASTLE-WHITE-KING", false, CastleOrder::KingFirst);
    CastlingRecovery("HALL-CASTLE-WHITE-ROOK", false, CastleOrder::RookFirst);
    CastlingRecovery("HALL-CASTLE-WHITE-ATOMIC", false, CastleOrder::Atomic);
    CastlingRecovery("HALL-CASTLE-BLACK-KING", true, CastleOrder::KingFirst);
    CastlingRecovery("HALL-CASTLE-BLACK-ROOK", true, CastleOrder::RookFirst);
    CastlingRecovery("HALL-CASTLE-BLACK-ATOMIC", true, CastleOrder::Atomic);
    SlidingBishop("HALL-SLIDE-2S", TWO_SECONDS, 2000U, false);
    SlidingBishop("HALL-SLIDE-5S", FIVE_SECONDS, 5000U, false);
    SlidingBishop("HALL-SLIDE-CIRCLE", CIRCLE, 0U, false);
    SlidingBishop("HALL-SLIDE-EXPIRED", TWO_SECONDS, 2000U, true);
    HintLandingAfterStrayCorrection();
    HintedTwoStepContinuation("HALL-HINT-TWOSTEP-ATOMIC", false, false);
    HintedTwoStepContinuation("HALL-HINT-TWOSTEP-SPLIT", true, false);
    HintedTwoStepContinuation("HALL-HINT-TWOSTEP-EXPIRED", false, true);
    HintedTwoStepContinuation("HALL-HINT-TWOSTEP-CIRCLE", false, false, true, false);
    HintedTwoStepContinuation("HALL-NO-HINT-TWOSTEP-ATOMIC", false, false, false, false);
    NoHintLegalProgressControl();
    HintLandingProtectionControl("HALL-HINT-LANDING-SEPARATE-CLEAR", false, false);
    HintLandingProtectionControl("HALL-HINT-LANDING-OVERLAP", true, false);
    HintLandingProtectionControl("HALL-HINT-LANDING-REAL-EXTRA", false, true);
    InterruptedDuckPlacement();
    PushedCaptureVictim("HALL-CAPTURE-PUSHED-VICTIM-FIRST", false);
    PushedCaptureVictim("HALL-CAPTURE-PUSHED-MOVER-FIRST", true);
    std::printf("[HISTORICAL_PHYSICAL] cases=30 assertions=%u failures=%d\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
