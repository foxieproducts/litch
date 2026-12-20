// Opt-in private-history probe. No recorded games are part of this source.
// Input: G game turnCount duck initialFen; then T from to duckFrom duckTo promotion afterFen.
// Squares use a8=0. A dash means no promotion. See tools/qa/duck_hint_history.py.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "bounded_hint_engine.hpp"
#include "foxie_embedded/logger.hpp"
#include "hardware/board_led_output_mapping.hpp"
#include "litch_max/chess_notation.hpp"
#include "litch_max/chess_strings.hpp"
#include "litch_max/duck_chess_rules.hpp"
#include "modules/duck_game_persistence.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/settings_store.hpp"

namespace modules {
// Existing read-only diagnostic friendship, confined to this opt-in executable.
struct DiagnosticSnapshotTestAccess {
    static uint8_t PendingDestination(const GamePersistenceCoordinator& coordinator) {
        return coordinator.m_pendingDuckTurn.requiredDuckDestination;
    }
    static bool Pending(const GamePersistenceCoordinator& coordinator) {
        return coordinator.m_pendingDuckTurn.valid;
    }
};
} // namespace modules

namespace {
using Board = runtime::VirtualLitchSession;
using Button = runtime::VirtualLitchPhysicalButton;
constexpr uint8_t INVALID = 255U;
struct Position { std::string fen; uint8_t duck = INVALID; };
struct Turn {
    uint8_t from, to, duckFrom, duckTo;
    char promotion;
    Position after;
};
struct Snapshot {
    std::string fen;
    uint8_t duck = INVALID, phase = 0U;
    uint8_t requiredDestination = INVALID;
    bool pending = false;
    modules::ThinkDiagnostics diagnostics{};
    bool diagnosticsValid = false;
};

Snapshot Inspect(Board& board) {
    Snapshot snapshot;
    board.RunControlIngress([](void* raw, modules::SettingsStore&, modules::ControlMutationService&,
                              modules::GamePersistenceCoordinator& coordinator) {
        auto& out = *static_cast<Snapshot*>(raw);
        out.fen = coordinator.GetAuthoritativeFen();
        out.duck = coordinator.GetDuckSquare();
        out.phase = static_cast<uint8_t>(coordinator.GetDuckTurnPhase());
        out.requiredDestination = modules::DiagnosticSnapshotTestAccess::PendingDestination(coordinator);
        out.pending = modules::DiagnosticSnapshotTestAccess::Pending(coordinator);
        out.diagnosticsValid = coordinator.TryGetThinkDiagnostics(modules::ThinkRequestKind::Hint, out.diagnostics);
    }, &snapshot);
    return snapshot;
}

std::string_view RuleFields(std::string_view fen) {
    size_t offset = 0;
    for (unsigned field = 0; field < 4U; ++field) {
        const size_t split = fen.find(' ', offset);
        if (split == std::string_view::npos) return {};
        offset = split + 1U;
    }
    return fen.substr(0, offset - 1U);
}

uint64_t Occupancy(const Position& position) {
    uint64_t occupied = position.duck < 64U ? UINT64_C(1) << position.duck : 0U;
    for (uint8_t square = 0; square < 64U; ++square) {
        char piece = '\0';
        if (litch_max::TryGetFenPieceAtSquare(position.fen.c_str(), square, piece)) occupied |= UINT64_C(1) << square;
    }
    return occupied;
}

uint8_t Owner(const Position& position) {
    const auto offset = position.fen.find(' ');
    return offset != std::string::npos && position.fen[offset + 1U] == 'b'
        ? VIRTUAL_LITCH_OWNER_P2 : VIRTUAL_LITCH_OWNER_P1;
}

bool Press(Board& board, uint8_t owner, Button button) {
    return board.SetButtonDown(owner, button, true) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK &&
           board.SetButtonDown(owner, button, false) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK;
}

bool Set(Board& board, const char* key, const char* value) {
    modules::ControlMutationOutcome outcome;
    return board.MutateSettingJson(1U, key, value, outcome) == VIRTUAL_LITCH_OK &&
        (outcome.status == modules::ControlMutationStatus::Applied || outcome.status == modules::ControlMutationStatus::Noop);
}

bool SamePosition(Board& board, const Position& position) {
    const auto current = Inspect(board);
    return RuleFields(current.fen) == RuleFields(position.fen) && current.duck == position.duck &&
        board.State().physical_occupied_mask == Occupancy(position);
}

class Journey {
public:
    explicit Journey(bool coaching) : fixture(Config()), board(fixture.session), coaching(coaching) {}
    bool Restore(const Position& position) {
        if (board.Reset() != VIRTUAL_LITCH_OK ||
            board.ObserveHallMask(UINT64_C(0xffff00000000ffff) | (UINT64_C(1) << position.duck)) != VIRTUAL_LITCH_OK ||
            board.Advance(200U) != VIRTUAL_LITCH_OK) return false;
        struct Request { const Position& position; bool ok = false; } request{position};
        board.RunControlIngress([](void* raw, modules::SettingsStore& settings, modules::ControlMutationService&,
                                  modules::GamePersistenceCoordinator& coordinator) {
            auto& request = *static_cast<Request*>(raw);
            modules::GamePersistenceState state;
            if (!state.fen.Assign(request.position.fen.c_str())) return;
            state.undoBaseFen = state.fen;
            modules::DuckGameDurableState duck;
            duck.variant = modules::GameVariant::Duck;
            duck.duckSquare = request.position.duck;
            char encoded[32]{};
            request.ok = modules::EncodeDuckGameDurableState(duck, encoded, sizeof(encoded)) &&
                state.variantState.Assign(encoded) && modules::WriteGamePersistenceState(settings.Doc(), state) &&
                coordinator.LoadOrInitialize();
        }, &request);
        occupancy = Occupancy(position);
        return request.ok && Set(board, "MOVE_CONFIRM", "\"settle_2s\"") &&
            Set(board, "PROMOTION_MODE", "\"choose\"") &&
            Set(board, "P1_AUTO_HINTS", coaching ? "true" : "false") &&
            Set(board, "P2_AUTO_HINTS", coaching ? "true" : "false") &&
            Observe() && board.Advance(2500U) == VIRTUAL_LITCH_OK && SamePosition(board, position);
    }
    bool Prime(const Position& before, bool prime, uint8_t& from, uint8_t& to) {
        from = to = INVALID;
        if (!prime && !coaching) {
            return !board.HintDisplayRequested() || Press(board, Owner(before), Button::O);
        }
        if (!coaching && !board.HintDisplayRequested() && !Press(board, Owner(before), Button::O)) return false;
        for (unsigned poll = 0; poll < 40U; ++poll) {
            if (board.HintDisplayRequested() && board.TryGetHintMoveSquares(from, to)) return true;
            if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
        }
        return false;
    }
    bool Stage(const Position& before, const Turn& turn, litch_max::DuckChessMoveResult& applied) {
        modules::UciMove uci;
        if (!litch_max::TryFormatUciMove(turn.from, turn.to, turn.promotion, uci) ||
            !litch_max::TryApplyDuckMove(before.fen.c_str(), before.duck, uci.CStr(), applied)) return false;
        if (!Hall(turn.from, false) || (applied.captureSquareValid && !Hall(applied.captureSquare, false)) ||
            !Hall(turn.to, true)) return false;
        char mover = '\0';
        if (!litch_max::TryGetFenPieceAtSquare(before.fen.c_str(), turn.from, mover)) return false;
        if ((mover == 'k' || mover == 'K') && std::abs(int(turn.to) - int(turn.from)) == 2) {
            const bool kingSide = turn.to > turn.from;
            const uint8_t rookFrom = turn.from / 8U * 8U + (kingSide ? 7U : 0U);
            const uint8_t rookTo = kingSide ? turn.to - 1U : turn.to + 1U;
            if (!Hall(rookFrom, false) || !Hall(rookTo, true)) return false;
        }
        bool promotionChosen = turn.promotion == '\0';
        for (unsigned poll = 0; poll < 60U; ++poll) {
            if (!promotionChosen && board.PromotionActive()) {
                modules::PromotionPiece wanted = modules::PromotionPiece::Queen;
                if (turn.promotion == 'r') wanted = modules::PromotionPiece::Rook;
                if (turn.promotion == 'b') wanted = modules::PromotionPiece::Bishop;
                if (turn.promotion == 'n') wanted = modules::PromotionPiece::Knight;
                for (unsigned tap = 0; tap < 4U && board.PromotionSelection() != wanted; ++tap)
                    if (!Press(board, Owner(before), Button::Right)) return false;
                if (board.PromotionSelection() != wanted || !Press(board, Owner(before), Button::O)) return false;
                promotionChosen = true;
            }
            if (board.HomeStateSnapshot().action == modules::HomeStateAction::Duck) return true;
            if (applied.capturedKing && RuleFields(Inspect(board).fen) == RuleFields(turn.after.fen)) return true;
            if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
        }
        return false;
    }
    bool RevealPlacement(const Position& before, const litch_max::DuckChessMoveResult& applied,
                         uint8_t& destination, bool& tuple, bool& projection, bool& led, bool& inputOk) {
        inputOk = false;
        // Request while Duck is still on its origin. During a placed/settling
        // physical plan Circle may instead own confirmation.
        if (!coaching && !board.HintDisplayRequested() && !Press(board, Owner(before), Button::O)) return false;
        if (!Hall(before.duck, false) || board.Advance(0U) != VIRTUAL_LITCH_OK) return false;
        inputOk = true;
        uint8_t from = INVALID;
        destination = INVALID;
        tuple = board.TryGetHintMoveSquares(from, destination) && from == before.duck &&
            destination < 64U && destination != before.duck;
        char piece = '\0';
        tuple = tuple && !litch_max::TryGetFenPieceAtSquare(applied.resultingFen.CStr(), destination, piece);
        const auto assistance = board.HomeStateSnapshot().assistance;
        projection = board.HintDisplayRequested() && assistance.valid && assistance.hintRequested &&
            assistance.presentation == modules::HomeAssistancePresentation::DuckRelocation &&
            assistance.duckFromSquare == before.duck && assistance.duckToSquare == destination;
        const auto yellow = [](virtual_litch_color c) { return c.r && c.r == c.g && !c.b && !c.w; };
        led = destination < 64U && yellow(board.SemanticFrame().board[destination][1U]);
        if (destination < 64U) {
            const auto targets = hardware::MapSemanticSquareLedTargets(hardware::BoardRevision::V3_3S3,
                destination, hardware::SquareLedSlot::Piece, false);
            led = led && targets.count > 0U;
            for (uint8_t i = 0; i < targets.count; ++i) led = led && yellow(board.PhysicalFrame().pixels[targets.indices[i]]);
        }
        return tuple && projection && led;
    }
    bool UndoStaged(const Position& before, const Turn& turn, const litch_max::DuckChessMoveResult& applied) {
        if (!Hall(before.duck, true) || !Press(board, Owner(before), Button::X) || !board.IsUndoActionPending()) return false;
        if (!Hall(turn.to, false) || !Hall(turn.from, true)) return false;
        char mover = '\0';
        (void)litch_max::TryGetFenPieceAtSquare(before.fen.c_str(), turn.from, mover);
        if ((mover == 'k' || mover == 'K') && std::abs(int(turn.to) - int(turn.from)) == 2) {
            const bool kingSide = turn.to > turn.from;
            if (!Hall(kingSide ? turn.to - 1U : turn.to + 1U, false) ||
                !Hall(turn.from / 8U * 8U + (kingSide ? 7U : 0U), true)) return false;
        }
        if (applied.captureSquareValid && !Hall(applied.captureSquare, true)) return false;
        for (unsigned poll = 0; poll < 60U; ++poll) {
            if (!board.IsUndoActionPending() && board.HomeStateSnapshot().action == modules::HomeStateAction::Idle)
                return SamePosition(board, before);
            if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
        }
        return false;
    }
    bool Finish(const Turn& turn, bool capturedKing) {
        if (!capturedKing && !Hall(turn.duckTo, true)) return false;
        for (unsigned poll = 0; poll < 60U; ++poll) {
            if (SamePosition(board, turn.after) && (capturedKing ||
                board.HomeStateSnapshot().action == modules::HomeStateAction::Idle)) return true;
            if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
        }
        return false;
    }
    bool Hall(uint8_t square, bool place) {
        if (place) occupancy |= UINT64_C(1) << square;
        else occupancy &= ~(UINT64_C(1) << square);
        return Observe();
    }
    bool Observe() { return board.ObserveHallMask(occupancy) == VIRTUAL_LITCH_OK; }
    static virtual_litch_config Config() {
        virtual_litch_config config{};
        virtual_litch_default_config(&config);
        config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
        config.first_player_is_p2 = false;
        config.board_rotate = false;
        config.history_capacity = 256U;
        return config;
    }
    test_support::BoundedHintSession fixture;
    Board& board;
    bool coaching;
    uint64_t occupancy = 0;
};

void Report(const char* kind, unsigned game, unsigned ply, const char* path, bool coaching,
            bool prime, Journey& journey, bool ready, uint8_t destination, bool tuple, bool projection, bool led,
            uint8_t priorFrom, uint8_t priorTo, const Turn& turn) {
    const auto snapshot = Inspect(journey.board);
    const auto& state = journey.board.State();
    uint8_t renderFrom = INVALID, renderTo = INVALID;
    const bool renderValid = journey.board.TryGetHintMoveSquares(renderFrom, renderTo);
    std::printf("%s {\"game\":%u,\"ply\":%u,\"path\":\"%s\",\"coaching\":%s,\"prime\":%s,"
        "\"ready\":%s,\"destination\":%u,\"tuple\":%s,\"projection\":%s,\"led\":%s,"
        "\"priorFrom\":%u,\"priorTo\":%u,\"playedFrom\":%u,\"playedTo\":%u,\"phase\":%u,"
        "\"duckPhase\":%u,\"action\":%u,\"token\":%u,\"history\":%u,\"requested\":%s,"
        "\"publications\":%u,\"roots\":%u,\"accepted\":%s,\"searchState\":%u,\"stopReason\":%u,"
        "\"pending\":%s,\"requiredDestination\":%u,\"renderValid\":%s,\"renderFrom\":%u,\"renderTo\":%u,\"diagnosticsValid\":%s}\n",
        kind, game, ply, path, coaching ? "true" : "false", prime ? "true" : "false",
        ready ? "true" : "false", destination, tuple ? "true" : "false", projection ? "true" : "false", led ? "true" : "false",
        priorFrom, priorTo, turn.from, turn.to, state.interaction_phase, snapshot.phase, state.required_action,
        state.pending_action_token, journey.board.UndoHistoryMoveCount(), journey.board.HintDisplayRequested() ? "true" : "false",
        snapshot.diagnostics.publicationCount, snapshot.diagnostics.completedRootCount,
        snapshot.diagnostics.firstAcceptedHintValid ? "true" : "false", unsigned(snapshot.diagnostics.state), unsigned(snapshot.diagnostics.stopReason),
        snapshot.pending ? "true" : "false", snapshot.requiredDestination, renderValid ? "true" : "false", renderFrom, renderTo,
        snapshot.diagnosticsValid ? "true" : "false");
}

bool RunTurn(Journey& journey, unsigned game, unsigned ply, const char* path, const Position& before,
             const Turn& turn, bool prime, unsigned& failures) {
    const auto infrastructureFailure = [&](const char* reason) {
        std::fprintf(stderr, "DUCK_HINT_INFRA game=%u ply=%u path=%s reason=%s home=%s\n",
            game, ply, path, reason, journey.board.HomeStateLine().CStr());
        return false;
    };
    if (!SamePosition(journey.board, before)) return infrastructureFailure("before-position");
    uint8_t priorFrom = INVALID, priorTo = INVALID;
    if (!journey.Prime(before, prime, priorFrom, priorTo)) return infrastructureFailure("prime-hint");
    litch_max::DuckChessMoveResult applied;
    if (!journey.Stage(before, turn, applied)) return infrastructureFailure("stage-chess");
    if (applied.capturedKing) {
        // A king capture finishes without a Duck placement. Emit an explicit
        // exemption, never pretend the absent Hint/LED assertions passed.
        Report("DUCK_HINT_TERMINAL", game, ply, path, journey.coaching, prime, journey, false, INVALID,
            false, false, false, priorFrom, priorTo, turn);
        return journey.Finish(turn, true) || infrastructureFailure("finish-king-capture");
    }
    Report("DUCK_HINT_STAGED", game, ply, path, journey.coaching, prime, journey, false, INVALID,
        false, false, false, priorFrom, priorTo, turn);
    // Keep the ordinary coordinator polling boundary between staging and the
    // manual request: do not assume installing the target and revealing it are
    // one atomic UI operation. This is virtual elapsed time, not search timing.
    if (journey.board.Advance(100U) != VIRTUAL_LITCH_OK) return infrastructureFailure("post-stage-poll");
    Report("DUCK_HINT_BEFORE_REQUEST", game, ply, path, journey.coaching, prime, journey, false, INVALID,
        false, false, false, priorFrom, priorTo, turn);
    uint8_t destination = INVALID;
    bool tuple = false, projection = false, led = false, inputOk = false;
    const bool ready = journey.RevealPlacement(before, applied, destination, tuple, projection, led, inputOk);
    if (!inputOk) return infrastructureFailure("reveal-input");
    Report("DUCK_HINT_RESULT", game, ply, path, journey.coaching, prime, journey, ready, destination,
        tuple, projection, led, priorFrom, priorTo, turn);
    if (!ready) {
        ++failures;
        if (!journey.UndoStaged(before, turn, applied)) return infrastructureFailure("undo-staged-failure");
        litch_max::DuckChessMoveResult replay;
        if (!journey.Stage(before, turn, replay)) return infrastructureFailure("replay-chess");
        const bool recovered = journey.RevealPlacement(before, replay, destination, tuple, projection, led, inputOk);
        if (!inputOk) return infrastructureFailure("replay-reveal-input");
        Report("DUCK_HINT_RECOVERY", game, ply, path, journey.coaching, prime, journey, recovered,
            destination, tuple, projection, led, INVALID, INVALID, turn);
    }
    return journey.Finish(turn, false) || infrastructureFailure("finish-duck");
}
} // namespace

int main(int argc, char** argv) {
    bool coaching = false, prime = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--coaching") == 0) coaching = true;
        else if (std::strcmp(argv[i], "--no-prime") == 0) prime = false;
        else return 2;
    }
    fxe::SetMinLevel(fxe::Level::ERROR);
    std::puts("DUCK_HINT_CONFIG {\"version\":1,\"engine\":\"production_bounded\",\"duckNodes\":4096,"
        "\"minimumCalculationMs\":0,\"timingEvidence\":false,\"async\":false,\"confirmation\":\"settle_2s\","
        "\"hardware\":\"V3_3S3\",\"rotation\":false,\"historyCapacity\":256,\"postStagePollMs\":100}");
    char line[512]{};
    unsigned failures = 0U, executed = 0U;
    while (std::fgets(line, sizeof(line), stdin)) {
        unsigned game = 0, count = 0, duck = INVALID;
        int consumed = 0;
        if (std::sscanf(line, "G %u %u %u %n", &game, &count, &duck, &consumed) != 3 || duck >= 64U || !count) return 2;
        line[std::strcspn(line, "\r\n")] = '\0';
        Position before{line + consumed, static_cast<uint8_t>(duck)};
        Journey hot(coaching);
        if (!hot.Restore(before)) { std::fprintf(stderr, "DUCK_HINT_INFRA game=%u reason=hot-restore\n", game); return 2; }
        for (unsigned ply = 0; ply < count; ++ply) {
            if (!std::fgets(line, sizeof(line), stdin)) return 2;
            unsigned from, to, duckFrom, duckTo;
            char promotion = '-';
            consumed = 0;
            if (std::sscanf(line, "T %u %u %u %u %c %n", &from, &to, &duckFrom, &duckTo, &promotion, &consumed) != 5 ||
                from >= 64U || to >= 64U || duckFrom != before.duck || duckTo >= 64U ||
                (promotion != '-' && std::strchr("qrbn", promotion) == nullptr)) return 2;
            line[std::strcspn(line, "\r\n")] = '\0';
            Turn turn{static_cast<uint8_t>(from), static_cast<uint8_t>(to), static_cast<uint8_t>(duckFrom),
                static_cast<uint8_t>(duckTo), promotion == '-' ? '\0' : promotion,
                {line + consumed, static_cast<uint8_t>(duckTo)}};
            if (!RunTurn(hot, game, ply, "hot", before, turn, prime, failures)) return 2;
            ++executed;
            Journey cold(coaching);
            if (!cold.Restore(before) || !RunTurn(cold, game, ply, "cold", before, turn, prime, failures)) return 2;
            ++executed;
            before = turn.after;
        }
    }
    std::printf("DUCK_HINT_SUMMARY {\"executed\":%u,\"failures\":%u}\n", executed, failures);
    return std::ferror(stdin) ? 2 : failures ? 1 : executed ? 0 : 2;
}
