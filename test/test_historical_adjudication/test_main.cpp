#include "bounded_hint_engine.hpp"
#include "modules/draw_rules.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include <litch_max/chess_notation.hpp>

#include <cstdio>
#include <cstring>
#include <string>

// Production coordinator adjudication, complementary to the independent Python
// legal-move oracle. Litch's documented casual policy automatically ends at
// threefold/100 reversible plies; this suite does not claim FIDE claim-button or
// automatic fivefold/150-ply behavior.
namespace {
constexpr uint64_t Bit(uint8_t square) { return UINT64_C(1) << square; }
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

virtual_litch_config Config() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    return config;
}

char PieceAt(const char* fen, uint8_t target) {
    unsigned square = 0U;
    for (const char* p = fen; p && *p && *p != ' '; ++p) {
        if (*p == '/') continue;
        if (*p >= '1' && *p <= '8') { square += unsigned(*p - '0'); continue; }
        if (square == target) return *p;
        ++square;
    }
    return 0;
}

struct Board {
    test_support::BoundedHintSession fixture{Config(), nullptr, 1U};
    runtime::VirtualLitchSession& session = fixture.session;
    modules::GamePersistenceCoordinator* coordinator = nullptr;

    bool Begin(const char* fen) {
        if (session.Reset() != VIRTUAL_LITCH_OK) return false;
        session.RunControlIngress([](void* p, modules::SettingsStore&,
                modules::ControlMutationService&, modules::GamePersistenceCoordinator& owner) {
            static_cast<Board*>(p)->coordinator = &owner;
            owner.SetGameHistoryIdentityGenerator([](void*, modules::game_history::GameId& id) {
                id.bytes[0] = 91U;
                return true;
            });
        }, this);
        const auto setting = [&](const char* key, const char* value) {
            modules::ControlMutationOutcome out;
            return session.MutateSettingJson(1910U, key, value, out) == VIRTUAL_LITCH_OK &&
                (out.status == modules::ControlMutationStatus::Applied ||
                 out.status == modules::ControlMutationStatus::Noop);
        };
        return coordinator && setting("MOVE_CONFIRM", "\"settle_2s\"") &&
            setting("TAKEBACK_GRACE_SECONDS", "0") && session.Advance(0U) == VIRTUAL_LITCH_OK &&
            session.LoadExternalFen(fen) &&
            session.ObserveHallMask(session.State().expected_occupied_mask) == VIRTUAL_LITCH_OK &&
            session.Advance(2400U) == VIRTUAL_LITCH_OK;
    }

    const modules::EngineDerivedState& Facts() const { return coordinator->GetEngineDerivedState(); }

    bool Counters(unsigned halfmove, unsigned fullmove) const {
        char placement[96]{}, side[2]{}, rights[8]{}, ep[4]{};
        unsigned actualHalfmove = 0U, actualFullmove = 0U;
        const char* fen = session.HomeStateSnapshot().fen;
        return fen && std::sscanf(fen, "%95s %1s %7s %3s %u %u", placement, side, rights, ep,
                                 &actualHalfmove, &actualFullmove) == 6 &&
            actualHalfmove == halfmove && actualFullmove == fullmove &&
            Facts().halfmoveClockPlies == halfmove;
    }

    bool Reload() {
        return coordinator->PrepareSettingsSnapshotForLifecycle() && coordinator->LoadOrInitialize() &&
            session.ObserveHallMask(session.State().expected_occupied_mask) == VIRTUAL_LITCH_OK &&
            session.Advance(1U) == VIRTUAL_LITCH_OK;
    }

    bool Play(const char* uci) {
        uint8_t from = 0, to = 0;
        if (!litch_max::TryParseUciSquare(uci, from) ||
            !litch_max::TryParseUciSquare(uci + 2, to)) return false;
        const char piece = PieceAt(coordinator->GetAuthoritativeFen(), from);
        uint64_t occupancy = session.State().physical_occupied_mask;
        const uint8_t history = session.UndoHistoryMoveCount();
        const bool capture = (occupancy & Bit(to)) != 0;
        occupancy &= ~Bit(from);
        if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK ||
            (session.State().valid_destination_mask & Bit(to)) == 0U) return false;
        if (capture) {
            occupancy &= ~Bit(to);
            if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK) return false;
        } else if ((piece == 'P' || piece == 'p') && (from % 8U != to % 8U)) {
            const uint8_t victim = piece == 'P' ? to + 8U : to - 8U;
            occupancy &= ~Bit(victim);
            if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK) return false;
        }
        occupancy |= Bit(to);
        if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK) return false;
        if ((piece == 'K' || piece == 'k') && (from > to ? from - to : to - from) == 2U) {
            const uint8_t rookFrom = uint8_t((from / 8U) * 8U + (to > from ? 7U : 0U));
            const uint8_t rookTo = to > from ? to - 1U : to + 1U;
            occupancy &= ~Bit(rookFrom);
            if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK) return false;
            occupancy |= Bit(rookTo);
            if (session.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK) return false;
        }
        // Historical replay only promotes to queen, the explicit default.
        // Underpromotion interaction has its existing dedicated journey suite.
        if (uci[4] != '\0' && uci[4] != 'q') return false;
        return session.Advance(2200U) == VIRTUAL_LITCH_OK && session.Advance(1U) == VIRTUAL_LITCH_OK &&
            session.UndoHistoryMoveCount() == history + 1U &&
            session.State().physical_occupied_mask == occupancy &&
            session.State().expected_occupied_mask == occupancy;
    }
};

void Material(const char* id, const char* fen, bool insufficient) {
    const Case run(id);
    Board board;
    if (!run.Check(board.Begin(fen), "load supplied material position through production owner")) return;
    const auto& facts = board.Facts();
    run.Check(!facts.inCheckmate && !facts.inStalemate &&
              facts.inDraw == insufficient &&
              facts.drawReason == (insufficient ? modules::DrawReason::InsufficientMaterial : modules::DrawReason::None),
              "production material adjudication matches independently established mating possibility");
    run.Check(board.session.HomeStateSnapshot().classicResult ==
              (insufficient ? modules::HomeClassicResult::Draw : modules::HomeClassicResult::Ongoing),
              "app-visible result agrees with the adjudicator");
}

void CustomStartRepetition() {
    const Case run("STATE-CUSTOM-START-THREEFOLD");
    Board board;
    if (!run.Check(board.Begin("4k3/8/8/8/8/4P3/8/4K3 w - - 0 1"), "load exact LIB-007 custom root")) return;
    const char* moves[] = {"e1d2", "e8d7", "d2e1", "d7e8", "e1f2", "e8f7", "f2e1", "f7e8"};
    for (unsigned ply = 0; ply < 8U; ++ply) {
        if (!run.Check(board.Play(moves[ply]), "historical king move commits via Hall input")) return;
        run.Check(board.Facts().inDraw == (ply == 7U), "no early draw; third root occurrence is counted");
    }
    run.Check(board.Facts().threefoldRepetitionCount == 3U &&
              board.Facts().drawReason == modules::DrawReason::ThreefoldRepetition &&
              board.session.HomeStateSnapshot().classicResult == modules::HomeClassicResult::Draw,
              "initial custom root participates in production repetition and Home result");
}

void PinnedEpRepetition() {
    const Case run("STATE-PINNED-EP-THREEFOLD");
    Board board;
    // Original RULE-001 used halfmove7 with an EP target, which the strict
    // import rejects: a just-completed pawn double push resets that clock.
    // Normalize only that counter to0 for this reconstructed history test.
    if (!run.Check(board.Begin("5kbq/3Q2n1/6p1/r3PpKn/2n5/8/8/q7 w - f6 0 4"),
                   "load counter-normalized RULE-001 pinned en passant root")) return;
    // First seven plies are the issue's exact history. The last f7-f8 is the
    // reported PV move, added explicitly to reach the third occurrence.
    const char* moves[] = {"d7c8", "f8f7", "c8d7", "f7f8", "d7d8", "f8f7", "d8d7", "f7f8"};
    for (unsigned ply = 0; ply < 8U; ++ply) {
        if (!run.Check(board.Play(moves[ply]), "reported queen/king move commits")) return;
        run.Check(board.Facts().inDraw == (ply == 7U), "unusable EP target does not split repeated position identity");
    }
    run.Check(board.Facts().threefoldRepetitionCount == 3U &&
              board.Facts().drawReason == modules::DrawReason::ThreefoldRepetition &&
              !board.Facts().inCheckmate, "third occurrence is a production draw, not a search mate");
}

void HistoricalFalseDraw() {
    const Case run("STATE-CHESSUP-FALSE-DRAW-106");
    Board board;
    if (!run.Check(board.Begin("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"),
                   "load original start position")) return;
    // CHESSUP-010 original long algebraic tokens converted mechanically to UCI;
    // its mistaken move number '2.' at move12 does not change move order.
    const char* moves[] = {
        "d2d3", "d7d6", "c1f4", "g8f6", "f2f3", "g7g6", "g2g4", "f8g7",
        "e2e4", "e7e5", "f4e3", "e8g8", "g1e2", "f8e8", "a2a4", "c7c6",
        "b2b4", "c8d7", "c2c4", "b8a6", "d1b3", "c6c5", "b4b5", "a6b4",
        "h2h4", "d8a5", "e1d1", "a7a6", "g4g5", "f6h5", "b5a6", "a8a6",
        "f1h3", "d7c6", "b1a3", "c6a4", "a3c2", "a4b3", "a1a5", "a6a5",
        "e3c5", "a5a1", "e2c1", "b3c2", "d1d2", "d6c5", "h3d7", "e8d8",
        "d7h3", "h5f4", "h3g4", "d8d3", "c1d3", "a1h1", "d3b4", "c5b4",
        "d2c2", "h1a1", "g4d7", "a1a3", "d7g4", "b4b3", "c2c3", "f4e2",
        "c3d2", "e2d4", "c4c5", "g7f8", "f3f4", "e5f4", "g4c8", "f8c5",
        "c8b7", "d4f3", "d2c3", "c5d4", "c3b4", "d4b2", "b7c6", "f3d4",
        "c6d7", "a3a7", "d7g4", "a7b7", "b4a5", "b2c3", "a5a6", "b7e7",
        "a6b6", "e7e4", "b6a7", "b3b2", "g4f5", "e4e7", "a7b6", "d4f5",
        "b6c6", "e7e6", "c6c7", "c3a5", "c7d7", "b2b1q", "d7c8", "e6e8",
        "c8d7", "e8e6",
    };
    static_assert(sizeof(moves) / sizeof(moves[0]) == 106U, "retain entire historical game");
    for (unsigned ply = 0U; ply < 106U; ++ply) {
        if (!board.Play(moves[ply])) {
            std::printf("[HISTORICAL_REPLAY_FAILURE] id=%s ply=%u move=%s fen=%s\n",
                        run.id, ply + 1U, moves[ply], board.coordinator->GetAuthoritativeFen());
            run.Check(false, "every historical ply must physically commit exactly once");
            return;
        }
        run.Check(!board.Facts().inDraw && !board.Facts().inCheckmate && !board.Facts().inStalemate,
                  "original game remains live through each historical checkpoint");
    }
    run.Check(board.session.UndoHistoryMoveCount() == 106U && board.Facts().threefoldRepetitionCount < 3U &&
              board.session.HomeStateSnapshot().classicResult == modules::HomeClassicResult::Ongoing,
              "final historical false-draw position remains live in firmware and app projection");
}

void HundredPlyBoundary(const char* id, const char* move, bool mate) {
    const Case run(id);
    Board board;
    if (!run.Check(board.Begin("k7/n1K5/8/8/2N5/8/8/8 w - - 99 51"), "restore live halfmove99 root")) return;
    run.Check(board.Counters(99U, 51U) && !board.Facts().inDraw,
              "import retains both FEN counters in adjudication and Home projection");
    if (!run.Check(board.Play(move), "100th reversible ply commits through production input")) return;
    const auto& facts = board.Facts();
    run.Check(board.Counters(100U, 51U) && facts.inCheckmate == mate && facts.inDraw != mate &&
              facts.drawReason == (mate ? modules::DrawReason::None : modules::DrawReason::FiftyMoveRule),
              "mate takes precedence; nonmating quiet move follows documented 100-ply policy");
    run.Check(board.session.HomeStateSnapshot().classicResult ==
              (mate ? modules::HomeClassicResult::Checkmate : modules::HomeClassicResult::Draw),
              "Home terminal classification matches precedence");
    run.Check(board.Reload() && board.Counters(100U, 51U) &&
              board.Facts().inCheckmate == mate && board.Facts().inDraw != mate,
              "saved-game restoration retains the exact boundary and terminal classification");
}

void StalemateAtHundred() {
    const Case run("STATE-STALEMATE-100");
    Board board;
    if (!run.Check(board.Begin("7k/5Q2/6K1/8/8/8/8/8 b - - 100 51"), "restore simultaneous stalemate/count boundary")) return;
    run.Check(board.Facts().inStalemate && board.Facts().inDraw && !board.Facts().inCheckmate &&
              board.Facts().drawReason == modules::DrawReason::Stalemate &&
              board.session.HomeStateSnapshot().classicResult == modules::HomeClassicResult::Stalemate,
              "stalemate retains its terminal cause across loaded halfmove boundary");
}

void CounterLifecycle() {
    const Case run("STATE-COUNTER-LIFECYCLE");
    Board board;
    if (!run.Check(board.Begin("4k2r/8/8/8/8/8/P7/R3K3 w - - 17 42"), "import nonzero halfmove and fullmove counters")) return;
    run.Check(board.Counters(17U, 42U), "initial Home and adjudicator preserve supplied counters");
    const char* moves[] = {"a1b1", "h8h7", "a2a3", "h7a7", "b1b7", "a7b7"};
    const unsigned halfmoves[] = {18U, 19U, 0U, 1U, 2U, 0U};
    const unsigned fullmoves[] = {42U, 43U, 43U, 44U, 44U, 45U};
    uint64_t beforeCapture = 0U;
    for (unsigned ply = 0U; ply < 6U; ++ply) {
        if (ply == 5U) beforeCapture = board.session.State().physical_occupied_mask;
        if (!run.Check(board.Play(moves[ply]), "quiet/pawn/capture move physically commits")) return;
        run.Check(board.Counters(halfmoves[ply], fullmoves[ply]), "Home and adjudicator apply the same counter transition");
        run.Check(board.Reload() && board.Counters(halfmoves[ply], fullmoves[ply]),
                  "each persisted checkpoint restores identical counters");
    }
    const uint64_t lifted = board.session.State().physical_occupied_mask & ~Bit(9U); // b7
    run.Check(board.coordinator->RequestUndo(1U) && board.session.Advance(1U) == VIRTUAL_LITCH_OK &&
              board.session.ObserveHallMask(lifted) == VIRTUAL_LITCH_OK &&
              board.session.ObserveHallMask(lifted | Bit(8U)) == VIRTUAL_LITCH_OK && // return black rook a7
              board.session.ObserveHallMask(beforeCapture) == VIRTUAL_LITCH_OK &&
              board.session.Advance(1U) == VIRTUAL_LITCH_OK && !board.session.IsUndoActionPending() &&
              board.session.UndoHistoryMoveCount() == 5U && board.Counters(2U, 44U),
              "capture Undo restores both physical pieces and pre-capture counters");
    run.Check(board.Reload() && board.Counters(2U, 44U) && board.session.UndoHistoryMoveCount() == 5U,
              "restoring an undone capture preserves its exact history and counters");
}

void FreshCounterRestore() {
    const Case run("STATE-COUNTER-FRESH-RESTORE");
    for (const unsigned halfmove : {99U, 100U}) {
        Board original;
        char fen[96]{};
        std::snprintf(fen, sizeof(fen), "4k2r/8/8/8/8/8/P7/R3K3 w - - %u 42", halfmove);
        if (!run.Check(original.Begin(fen) && original.Counters(halfmove, 42U),
                       "import a zero-move checkpoint with nonzero counter")) return;
        modules::GamePersistenceState saved;
        if (!run.Check(original.coordinator->PrepareSettingsSnapshotForLifecycle() &&
                       modules::ReadGamePersistenceState(original.coordinator->GetSettings().Doc(), saved) &&
                       saved.undoHistoryCount == 0U, "serialize zero-move checkpoint through production settings schema")) return;

        // A different coordinator owns a different default base. Reusing the
        // original object would mask restoration-order errors in that base.
        Board restored;
        if (!run.Check(restored.Begin("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1") &&
                       modules::WriteGamePersistenceState(restored.coordinator->GetSettings().Doc(), saved) &&
                       restored.coordinator->LoadOrInitialize() &&
                       restored.session.ObserveHallMask(restored.session.State().expected_occupied_mask) == VIRTUAL_LITCH_OK &&
                       restored.session.Advance(1U) == VIRTUAL_LITCH_OK,
                       "deserialize into fresh production session and reconcile Hall occupancy")) return;
        run.Check(restored.Counters(halfmove, 42U) && restored.Facts().inDraw == (halfmove == 100U),
                  "fresh restored owner preserves both counters and immediate fifty-move adjudication");
    }
}
} // namespace

int main() {
    Material("STATE-SAME-BISHOPS-1", "5K2/8/8/1B6/8/k7/6b1/8 w - - 0 39", true);
    Material("STATE-SAME-BISHOPS-2", "8/8/8/4k3/5b2/3K4/8/2B5 w - - 0 33", true);
    Material("STATE-OPPOSITE-BISHOPS", "2b4k/8/8/8/8/8/8/2B1K3 w - - 0 1", false);
    Material("STATE-TWO-KNIGHTS-LIVE", "4k3/8/8/8/8/8/8/1N2K1N1 w - - 0 1", false);
    CustomStartRepetition();
    PinnedEpRepetition();
    HistoricalFalseDraw();
    HundredPlyBoundary("STATE-MATE-100", "c4b6", true);
    HundredPlyBoundary("STATE-FIFTY-100", "c4e5", false);
    StalemateAtHundred();
    CounterLifecycle();
    FreshCounterRestore();
    std::printf("[HISTORICAL_ADJUDICATION] cases=12 assertions=%u failures=%d\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
