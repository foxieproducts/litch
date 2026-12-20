#include "bounded_hint_engine.hpp"
#include <cstdio>
#include "modules/draw_rules.hpp"
#include "modules/game_persistence_coordinator.hpp"

namespace {
int failures = 0;
void Check(bool condition, const char* description) {
    if (!condition) { std::printf("[FAIL] DEAD_POSITION_PROOF: %s\n", description); ++failures; }
}
constexpr const char* WALL = "7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/K7 w - - 0 1";
}

int main() {
    Check(modules::IsProvenDeadPawnPosition(WALL), "closed pawn chains exclude every first structural change");
    Check(!modules::IsInsufficientMaterialDraw(WALL) &&
          modules::IsProvenUnableToMate(WALL, true) && modules::IsProvenUnableToMate(WALL, false),
          "fixed-wall proof is positional, distinct from insufficient material, and applies to both sides");
    struct Unknown { const char* fen; const char* reason; };
    const Unknown controls[] = {
        {"K7/P7/8/8/8/8/8/7k w - - 0 1", "king blocker can move and release a promotion"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/2p1p1p1/P1P1P1P1/K7 w - - 0 1", "one open pawn advance breaks the invariant"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/pKp1p1p1/P1P1P1P1/8 w - - 0 1", "a king can reach the first unprotected pawn capture"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/K7 w - b6 0 1", "en passant authority is outside the proof"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/KN6 w - - 0 1", "a knight can change a locked pawn structure"},
        {"7k/8/8/pp6/PP6/8/8/K7 w - - 0 1", "blocked forward squares do not exclude pawn captures"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/PKP1P1P1/8 w - - 0 1", "a currently pawn-checked king cannot establish this proof"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/K6P w - - 0 1", "back-rank pawn is invalid"},
        {"8/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/Kk6 w - - 0 1", "adjacent kings are invalid"},
        {"7k/8/8/1p1p1p1p/1P1P1P1P/p1p1p1p1/P1P1P1P1/8 w - - 0 1", "missing king is invalid"},
    };
    for (const auto& item : controls) Check(!modules::IsProvenDeadPawnPosition(item.fen), item.reason);
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    test_support::BoundedHintSession fixture(config, nullptr, 1U);
    auto& board = fixture.session;
    if (board.Reset() != VIRTUAL_LITCH_OK || !board.LoadExternalFen(WALL) ||
        board.ObserveHallMask(board.State().expected_occupied_mask) != VIRTUAL_LITCH_OK ||
        board.Advance(1000U) != VIRTUAL_LITCH_OK) {
        std::puts("[FAIL] DEAD_POSITION_PROOF: locked wall production admission");
        return 1;
    }
    Check(board.HomeStateSnapshot().classicResult == modules::HomeClassicResult::Draw,
          "fixed pawns and inaccessible captures produce a Classic Draw through production Home");
    bool correctReason = false;
    board.RunControlIngress([](void* context, modules::SettingsStore&,
        modules::ControlMutationService&, modules::GamePersistenceCoordinator& owner) {
        *static_cast<bool*>(context) = owner.GetEngineDerivedState().drawReason == modules::DrawReason::DeadPosition &&
            !owner.HasClockTerminalOutcome() && !owner.HasResignationOutcome();
    }, &correctReason);
    Check(correctReason, "dead position is adjudicated independently of resignation or timeout");
    std::printf("[DEAD_POSITION_PROOF] failures=%d bounded_board_squares=64 general_solver=false\n", failures);
    return failures == 0 ? 0 : 1;
}
