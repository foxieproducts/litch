// Optional native oracle for tools/qa/displayed_hint_oracle.py. The engine and
// board own every decision. The harness supplies raw Hall and button inputs.
#include <cstdio>
#include <cstring>
#include <string_view>

#include "bounded_hint_engine.hpp"
#include "foxie_embedded/logger.hpp"
#include "hardware/board_led_output_mapping.hpp"
#include "litch_max/chess_notation.hpp"
#include "litch_max/chess_strings.hpp"
#include "litch_max/duck_chess_rules.hpp"
#include "modules/classic_search_config.hpp"
#include "modules/duck_game_persistence.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/player_end_palette.hpp"
#include "modules/settings_store.hpp"
#include "modules/ui_color_wheel.hpp"

namespace {
using Session = runtime::VirtualLitchSession;
using Button = runtime::VirtualLitchPhysicalButton;
using Presentation = modules::HomeAssistancePresentation;
constexpr uint8_t NO_DUCK = modules::INVALID_DUCK_SQUARE;

struct Position {
    const char* fen;
    uint8_t duck;
    bool restored = false;
};

void Restore(void* context, modules::SettingsStore& settings, modules::ControlMutationService&,
             modules::GamePersistenceCoordinator& coordinator) {
    auto& position = *static_cast<Position*>(context);
    modules::GamePersistenceState saved;
    if (!saved.fen.Assign(position.fen)) return;
    saved.undoBaseFen = saved.fen;
    modules::DuckGameDurableState variant;
    variant.variant = position.duck == NO_DUCK ? modules::GameVariant::Classic : modules::GameVariant::Duck;
    variant.duckSquare = position.duck;
    char encoded[32]{};
    position.restored = modules::EncodeDuckGameDurableState(variant, encoded, sizeof(encoded)) &&
        saved.variantState.Assign(encoded) && modules::WriteGamePersistenceState(settings.Doc(), saved) &&
        coordinator.LoadOrInitialize();
}

std::string_view RuleFields(std::string_view fen) {
    // Saved-game imports derive the halfmove clock from retained history.
    size_t offset = 0;
    for (unsigned field = 0; field < 4U; ++field) {
        const size_t split = fen.find(' ', offset);
        if (split == std::string_view::npos) return {};
        offset = split + 1U;
    }
    return fen.substr(0, offset - 1U);
}

bool Press(Session& board, uint8_t owner, Button button) {
    return board.SetButtonDown(owner, button, true) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK &&
           board.SetButtonDown(owner, button, false) == VIRTUAL_LITCH_OK &&
           board.Advance(20U) == VIRTUAL_LITCH_OK;
}

bool AwaitShownMove(Session& board, uint8_t& from, uint8_t& to) {
    for (unsigned poll = 0; poll < 40U; ++poll) {
        const auto hint = board.HomeStateSnapshot().assistance;
        if (board.HintDisplayRequested() && board.TryGetHintMoveSquares(from, to) &&
            hint.valid && hint.hintRequested && hint.fromSquare == from && hint.toSquare == to &&
            (hint.presentation == Presentation::HintReady || hint.presentation == Presentation::HintRefreshing ||
             hint.presentation == Presentation::DuckCompound))
            return board.PhysicalFrame().frame_sequence && board.PhysicalFrame().led_count;
        if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
    }
    return false;
}

bool ConfirmUnderpromotion(Session& board, uint8_t owner, char suffix) {
    modules::PromotionPiece piece;
    switch (suffix) {
        case 'r': piece = modules::PromotionPiece::Rook; break;
        case 'b': piece = modules::PromotionPiece::Bishop; break;
        case 'n': piece = modules::PromotionPiece::Knight; break;
        default: return false;
    }
    for (unsigned tap = 0; tap < 4U && board.PromotionSelection() != piece; ++tap)
        if (!Press(board, owner, Button::Right)) return false;
    return board.PromotionSelection() == piece && Press(board, owner, Button::O);
}

bool Yellow(virtual_litch_color color) {
    return color.r && color.r == color.g && color.b == 0U && color.w == 0U;
}

bool ShowRelocation(Session& board, const Position& position, const modules::DuckThinkResult& result,
                    const litch_max::ParsedUciMove& move, uint8_t owner, uint64_t occupancy) {
    litch_max::DuckChessMoveResult applied;
    if (!litch_max::TryApplyDuckMove(position.fen, position.duck, result.chessMove.CStr(), applied)) return false;
    const auto hall = [&](uint8_t square, bool place) {
        if (place) occupancy |= UINT64_C(1) << square;
        else occupancy &= ~(UINT64_C(1) << square);
        return board.ObserveHallMask(occupancy) == VIRTUAL_LITCH_OK;
    };
    const bool underpromotion = move.hasPromotion && move.promotionSuffixLower != 'q';
    if (underpromotion) {
        // Auto Queen would correctly select a new Duck continuation. Follow
        // the engine's original compound suggestion through the Choose UI.
        modules::ControlMutationOutcome outcome;
        if (board.MutateSettingJson(1U, "PROMOTION_MODE", "\"choose\"", outcome) != VIRTUAL_LITCH_OK ||
            board.Advance(0U) != VIRTUAL_LITCH_OK) return false;
    }
    if (!hall(move.fromSquare, false) || (applied.captureSquareValid && !hall(applied.captureSquare, false)) ||
        !hall(move.toSquare, true)) return false;
    char mover = '\0';
    if (!litch_max::TryGetFenPieceAtSquare(position.fen, move.fromSquare, mover)) return false;
    if ((mover == 'k' || mover == 'K') &&
        (move.fromSquare + 2U == move.toSquare || move.toSquare + 2U == move.fromSquare)) {
        const bool kingSide = move.toSquare > move.fromSquare;
        const uint8_t rookFrom = move.fromSquare / 8U * 8U + (kingSide ? 7U : 0U);
        const uint8_t rookTo = kingSide ? move.toSquare - 1U : move.toSquare + 1U;
        if (!hall(rookFrom, false) || !hall(rookTo, true)) return false;
    }
    for (unsigned poll = 0; poll < 5U && board.HomeStateSnapshot().action != modules::HomeStateAction::Duck; ++poll) {
        if (board.Advance(2200U) != VIRTUAL_LITCH_OK ||
            (underpromotion && board.PromotionActive() && !ConfirmUnderpromotion(board, owner, move.promotionSuffixLower)))
            return false;
    }
    if (board.HomeStateSnapshot().action != modules::HomeStateAction::Duck || !hall(position.duck, false) ||
        board.Advance(0U) != VIRTUAL_LITCH_OK) return false;
    uint8_t from = NO_DUCK, to = NO_DUCK;
    const auto hint = board.HomeStateSnapshot().assistance;
    const auto target = result.duckDestination;
    if (!board.HintDisplayRequested() || !board.TryGetHintMoveSquares(from, to) ||
        from != position.duck || to != target || hint.presentation != Presentation::DuckRelocation ||
        hint.duckFromSquare != from || hint.duckToSquare != to || !Yellow(board.SemanticFrame().board[to][1U]))
        return false;
    const auto pixels = hardware::MapSemanticSquareLedTargets(
        hardware::BoardRevision::V3_3S3, to, hardware::SquareLedSlot::Piece, false);
    for (uint8_t index = 0; index < pixels.count; ++index)
        if (!Yellow(board.PhysicalFrame().pixels[pixels.indices[index]])) return false;
    return pixels.count > 0U;
}

bool SourcePixelsMatch(Session& board, uint8_t from, uint8_t to) {
    const auto mapped = hardware::MapSemanticSquareLedTargets(
        hardware::BoardRevision::V3_3S3, from, hardware::SquareLedSlot::Piece, false);
    const auto lit = [](virtual_litch_color c) { return c.r || c.g || c.b || c.w; };
    const auto frameMatches = [&](bool on) {
        uint8_t displayedFrom = NO_DUCK, displayedTo = NO_DUCK;
        if (!board.HintDisplayRequested() || !board.TryGetHintMoveSquares(displayedFrom, displayedTo) ||
            displayedFrom != from || displayedTo != to || !mapped.count ||
            lit(board.SemanticFrame().board[from][1U]) != on) return false;
        for (uint8_t i = 0; i < mapped.count; ++i)
            if (lit(board.PhysicalFrame().pixels[mapped.indices[i]]) != on) return false;
        return true;
    };
    const uint32_t now = board.State().now_ms;
    const uint32_t off = (now / 800U + 1U) * 800U + 650U;
    return board.Advance(off - now) == VIRTUAL_LITCH_OK && frameMatches(false) &&
           board.Advance(200U) == VIRTUAL_LITCH_OK && frameMatches(true);
}

bool HeldDestinationMatches(Session& board, const Position& position, uint64_t occupancy,
                            uint8_t from, uint8_t to) {
    using Slot = hardware::SquareLedSlot;
    const auto slotMatches = [&](uint8_t square, Slot slot, auto colorMatches) {
        if (!colorMatches(board.SemanticFrame().board[square][static_cast<unsigned>(slot)])) return false;
        const auto targets = hardware::MapSemanticSquareLedTargets(
            hardware::BoardRevision::V3_3S3, square, slot, false);
        for (uint8_t i = 0; i < targets.count; ++i)
            if (!colorMatches(board.PhysicalFrame().pixels[targets.indices[i]])) return false;
        return targets.count > 0U;
    };
    const auto awaitFrame = [&](unsigned samples, auto matches) {
        for (unsigned i = 0; i < samples; ++i) {
            if (matches()) return true;
            if (board.Advance(100U) != VIRTUAL_LITCH_OK) return false;
        }
        return false;
    };
    char mover = 0, target = 0;
    if (!litch_max::TryGetFenPieceAtSquare(position.fen, from, mover)) return false;
    uint8_t victim = NO_DUCK;
    if (litch_max::TryGetFenPieceAtSquare(position.fen, to, target)) {
        victim = to;
    } else if ((mover == 'p' || mover == 'P') && from % 8U != to % 8U) {
        victim = (from / 8U) * 8U + to % 8U;  // en passant
    }

    uint64_t held = occupancy & ~(UINT64_C(1) << from);
    if (board.ObserveHallMask(held) != VIRTUAL_LITCH_OK || board.Advance(50U) != VIRTUAL_LITCH_OK ||
        board.State().selected_square != from ||
        !(board.State().valid_destination_mask & (UINT64_C(1) << to))) return false;

    const auto lit = [](virtual_litch_color c) { return c.r || c.g || c.b || c.w; };
    if (victim != NO_DUCK) {
        const auto amber = [](virtual_litch_color c) { return c.r > c.g && c.g && !c.b && !c.w; };
        char victimPiece = 0;
        if (!litch_max::TryGetFenPieceAtSquare(position.fen, victim, victimPiece)) return false;
        const bool victimBlack = victimPiece >= 'a' && victimPiece <= 'z';
        const auto expectedColor = modules::ui_color_wheel::WheelToRgb(victimBlack
            ? modules::player_end_palette::P2_END_DEFAULT_WHEEL
            : modules::player_end_palette::P1_END_DEFAULT_WHEEL);
        const auto ownerColor = [&](virtual_litch_color c) {
            if (!lit(c)) return false;
            const uint8_t expected[]{expectedColor.r,expectedColor.g,expectedColor.b};
            const uint8_t actual[]{c.r,c.g,c.b};
            uint8_t expectedDominant=0U,actualDominant=0U;
            for (uint8_t i=1U;i<3U;++i) {
                if (expected[i]>expected[expectedDominant]) expectedDominant=i;
                if (actual[i]>actual[actualDominant]) actualDominant=i;
            }
            return expectedDominant==actualDominant;
        };
        if (!awaitFrame(21U, [&] {
                return slotMatches(victim, Slot::Square0, amber) &&
                       slotMatches(victim, Slot::Square2, amber);
            }) || !awaitFrame(21U, [&] { return slotMatches(victim, Slot::Piece, ownerColor); }))
            return false;
        held &= ~(UINT64_C(1) << victim);
        if (board.ObserveHallMask(held) != VIRTUAL_LITCH_OK) return false;
    }
    if (!awaitFrame(70U, [&] { return slotMatches(to, Slot::Piece, lit); })) return false;

    // Restore the pickup so the compound-turn check can play this same Hint.
    if (victim != NO_DUCK && board.ObserveHallMask(held | (UINT64_C(1) << victim)) != VIRTUAL_LITCH_OK)
        return false;
    return board.ObserveHallMask(occupancy) == VIRTUAL_LITCH_OK && board.Advance(100U) == VIRTUAL_LITCH_OK;
}

bool Check(unsigned game, unsigned ply, Position position, bool verifySource, bool verifyEndpoints) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    config.first_player_is_p2 = false;
    config.board_rotate = false;
    config.history_capacity = 1;
    test_support::BoundedHintSession fixture(config, nullptr, 1U);
    auto& board = fixture.session;
    const auto fail = [&](const char* reason) {
        std::fprintf(stderr, "game=%u ply=%u duck=%u %s fen=%s home=%s\n", game, ply, position.duck, reason,
                     position.fen, board.HomeStateLine().CStr());
        return false;
    };
    const bool duck = position.duck != NO_DUCK;
    uint64_t occupancy = duck ? UINT64_C(1) << position.duck : 0U;
    for (uint8_t square = 0; square < 64U; ++square) {
        char piece;
        if (litch_max::TryGetFenPieceAtSquare(position.fen, square, piece)) occupancy |= UINT64_C(1) << square;
    }
    const auto* side = std::strchr(position.fen, ' ');
    if (!side || (side[1] != 'w' && side[1] != 'b')) return fail("invalid side");
    const uint8_t owner = side[1] == 'w' ? VIRTUAL_LITCH_OWNER_P1 : VIRTUAL_LITCH_OWNER_P2;
    const uint64_t opening = UINT64_C(0xffff00000000ffff) | (duck ? UINT64_C(1) << 24U : 0U);
    if (board.Reset() != VIRTUAL_LITCH_OK || board.ObserveHallMask(opening) != VIRTUAL_LITCH_OK ||
        board.Advance(200U) != VIRTUAL_LITCH_OK) return fail("initialization");
    board.RunControlIngress(Restore, &position);
    if (!position.restored || board.ObserveHallMask(occupancy) != VIRTUAL_LITCH_OK ||
        board.Advance(2500U) != VIRTUAL_LITCH_OK) return fail("restoration");
    const auto initial = board.HomeStateSnapshot();
    if (!initial.fen || RuleFields(initial.fen) != RuleFields(position.fen) || initial.occupiedMask != occupancy ||
        (duck && board.DuckSquare() != position.duck)) return fail("initial position differs");
    uint8_t from = NO_DUCK, to = NO_DUCK, duckFrom = NO_DUCK, duckTo = NO_DUCK;
    if (!Press(board, owner, Button::O) || !AwaitShownMove(board, from, to)) return fail("no matching shown Hint");
    if (verifySource && !SourcePixelsMatch(board, from, to)) return fail("source-piece LED cadence");
    if (verifyEndpoints && !HeldDestinationMatches(board, position, occupancy, from, to))
        return fail("capture removal or held destination cue");
    const bool hasDuck = board.TryGetHintDuckMoveSquares(duckFrom, duckTo);
    modules::UciMove uci;
    if (duck) {
        modules::DuckThinkResult result;
        litch_max::ParsedUciMove move;
        if (!fixture.engine.GetLastDuckThinkResult(result) || !litch_max::TryParseUciMove(result.chessMove.CStr(), move) ||
            move.fromSquare != from || move.toSquare != to || hasDuck == result.capturedKing)
            return fail("Duck result differs from shown Hint");
        uci = result.chessMove;
        if (hasDuck && (duckFrom != position.duck || duckTo != result.duckDestination ||
                        !ShowRelocation(board, position, result, move, owner, occupancy))) return fail("Duck relocation");
    } else {
        modules::ClassicThinkResult result;
        if (!fixture.engine.GetLastClassicThinkResult(result) || !result.candidateCount || hasDuck ||
            result.candidates[0].fromSquare != from || result.candidates[0].toSquare != to ||
            !litch_max::TryFormatUciMove(from, to, result.candidates[0].promotion, uci))
            return fail("Classic result differs from shown Hint");
    }
    std::printf("H %u %u %u %s %u %u %u%s%s\n", game, ply, position.duck, uci.CStr(), hasDuck ? duckFrom : NO_DUCK,
                hasDuck ? duckTo : NO_DUCK, board.PhysicalFrame().frame_sequence, verifySource ? " source-leds" : "",
                verifyEndpoints ? " held-target" : "");
    return true;
}
} // namespace

int main(int argc, char** argv) {
    // The driver reads the H records; detailed failure context goes to stderr.
    fxe::SetMinLevel(fxe::Level::ERROR);
    if (argc == 2 && std::strcmp(argv[1], "--identity") == 0) {
        std::printf("%s %s\n", modules::CLASSIC_EVALUATOR_NAME, modules::CLASSIC_SEARCH_POLICY_ID);
        return 0;
    }
    const bool verifyEndpoints = argc == 2 && std::strcmp(argv[1], "--endpoints") == 0;
    const bool verifySource = verifyEndpoints || (argc == 2 && std::strcmp(argv[1], "--source-leds") == 0);
    if (argc != 1 && !verifySource) return 2;
    char line[256];
    while (std::fgets(line, sizeof(line), stdin)) {
        unsigned game = 0, ply = 0, duck = NO_DUCK;
        int consumed = 0;
        if (std::sscanf(line, "%u %u %u %n", &game, &ply, &duck, &consumed) != 3 || (duck >= 64 && duck != NO_DUCK))
            return 2;
        char* fen = line + consumed;
        fen[std::strcspn(fen, "\r\n")] = '\0';
        if (!Check(game, ply, {fen, static_cast<uint8_t>(duck)}, verifySource, verifyEndpoints)) return 1;
    }
    return std::ferror(stdin) ? 2 : 0;
}
