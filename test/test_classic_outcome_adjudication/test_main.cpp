#include "bounded_hint_engine.hpp"
#include "game_history_memory_storage.hpp"

#include <cstdio>
#include <string>

#include "modules/game_history_snapshot_reader.hpp"
#include "modules/game_persistence.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/draw_rules.hpp"
#include "modules/duck_game_persistence.hpp"
#include "modules/home_state_wire_codec.hpp"
#include "modules/orientation.hpp"
#include "modules/settings_store.hpp"

namespace {
int failures = 0;
bool Check(bool condition, const char* message) {
    if (!condition) { std::printf("[FAIL] CLASSIC_OUTCOME: %s\n", message); ++failures; }
    return condition;
}

bool Observe(runtime::VirtualLitchSession& board, uint64_t logical) {
    const bool rotate = modules::ComputeSquareRotate(board.BoardRotate(), board.FirstPlayerIsP2());
    uint64_t physical = 0ULL;
    for (uint8_t sq = 0U; sq < 64U; ++sq)
        if ((logical & (UINT64_C(1) << sq)) != 0ULL)
            physical |= UINT64_C(1) << modules::MapSquareToPhysical(sq, rotate);
    return board.ObserveHallMask(physical) == VIRTUAL_LITCH_OK;
}

struct Scenario {
    const char* name;
    const char* fen;
    uint8_t from, to, resigningKing;
    bool blackLoses, draw;
};

void OutcomeJourney(const Scenario& scenario, bool resign) {
    std::printf("[CLASSIC_OUTCOME_BEGIN] case=%s cause=%s expected=%s\n", scenario.name,
                resign ? "resignation" : "timeout", scenario.draw ? "draw" : "opponent-wins");
    char path[128];
    std::snprintf(path, sizeof(path), "build/classic_outcome_%s_%u.json", scenario.name, resign);
    (void)std::remove(path);
    (void)std::remove((std::string(path) + ".bak").c_str());
    (void)std::remove((std::string(path) + ".tmp").c_str());
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession fixture(config, path, 1U);
    auto& board = fixture.session;
    if (!Check(board.Reset() == VIRTUAL_LITCH_OK, "production session initializes")) return;
    board.RunControlIngress([](void*, modules::SettingsStore&,
        modules::ControlMutationService&, modules::GamePersistenceCoordinator& coordinator) {
        coordinator.SetGameHistoryIdentityGenerator([](void*, modules::game_history::GameId& id) {
            id.bytes.fill(0x42U);
            return true;
        });
    }, nullptr);
    modules::ControlMutationOutcome timer;
    if (!Check(board.MutateSettingJson(1U, "TIMER", resign ? "0" : "1", timer) == VIRTUAL_LITCH_OK &&
          (timer.status == modules::ControlMutationStatus::Applied || timer.status == modules::ControlMutationStatus::Noop),
          "explicit timer is applied or already current")) return;
    if (!Check(board.LoadExternalFen(scenario.fen), "synthetic position loads through production admission")) return;
    uint64_t occupancy = board.State().expected_occupied_mask;
    if (!Check(Observe(board, occupancy) && board.Advance(1000U) == VIRTUAL_LITCH_OK,
          "complete raw Hall occupancy resolves placement")) return;
    occupancy &= ~(UINT64_C(1) << scenario.from);
    if (!Check(Observe(board, occupancy), "real first move lifts the known source")) return;
    occupancy |= UINT64_C(1) << scenario.to;
    if (!Check(Observe(board, occupancy) && board.Advance(2600U) == VIRTUAL_LITCH_OK &&
          board.Advance(1U) == VIRTUAL_LITCH_OK && board.UndoHistoryMoveCount() == 1U,
          "real legal move commits and establishes the next turn")) return;
    const modules::FenString committed(board.HomeStateSnapshot().fen);
    if (resign) {
        occupancy &= ~(UINT64_C(1) << scenario.resigningKing);
        if (!Check(Observe(board, occupancy) && board.Advance(5000U) == VIRTUAL_LITCH_OK,
              "only a continuous observed king lift arms resignation")) return;
        const bool swap = modules::ComputeControlBankSwap(board.BoardRotate(), board.FirstPlayerIsP2(), false);
        const auto owner = scenario.blackLoses != swap ? VIRTUAL_LITCH_OWNER_P2 : VIRTUAL_LITCH_OWNER_P1;
        if (!Check(board.SetButtonDown(owner, runtime::VirtualLitchPhysicalButton::O, true) == VIRTUAL_LITCH_OK &&
              board.Advance(20U) == VIRTUAL_LITCH_OK &&
              board.SetButtonDown(owner, runtime::VirtualLitchPhysicalButton::O, false) == VIRTUAL_LITCH_OK &&
              board.Advance(20U) == VIRTUAL_LITCH_OK && Observe(board, occupancy),
              "owning Circle plus fresh admitted full scan confirms resignation")) return;
    } else {
        if (!Check(board.GameClock()->IsRunning() && board.Advance(70000U) == VIRTUAL_LITCH_OK,
              "actual running clock crosses zero")) return;
    }
    const auto verify = [&](const char* stage) {
        const auto home = board.HomeStateSnapshot();
        const auto winner = scenario.blackLoses ? modules::GameWinner::White : modules::GameWinner::Black;
        Check(home.action == modules::HomeStateAction::Idle && !home.clockRunning &&
              !home.physicalMoveValid && committed.Equals(home.fen) && board.UndoHistoryMoveCount() == 1U,
              "terminal result preserves committed position/history and clears executable guidance");
        Check(scenario.draw
                  ? home.classicResult == modules::HomeClassicResult::Draw &&
                    home.clockWinner == modules::GameWinner::None && !home.outcome.IsTerminal()
                  : (resign ? home.outcome.reason == modules::VariantOutcomeReason::Resigned && home.outcome.winner == winner
                            : home.clockWinner == winner),
              "FIDE directional mating possibility determines draw or opponent victory");
        if (scenario.draw) {
            modules::home_state_wire::Payload encoded;
            const bool valid = modules::home_state_wire::Encode(home, encoded);
            Check(valid && encoded[3] == 0U && encoded[4] == 0U && encoded[5] == 0U && encoded[71] == 3U,
                  "actual Home encoder uses existing Classic Draw without an unsupported winner");
            if (valid) {
                std::printf("[CLASSIC_OUTCOME_HOME] case=%s cause=%s stage=%s hex=", scenario.name,
                            resign ? "resignation" : "timeout", stage);
                for (const uint8_t byte : encoded) std::printf("%02x", byte);
                std::putchar('\n');
            }
            auto leaked = home;
            leaked.classicResult = modules::HomeClassicResult::Ongoing;
            leaked.outcome = {modules::VariantOutcomeReason::Resigned, modules::GameWinner::Draw};
            Check(!modules::home_state_wire::Encode(leaked, encoded),
                  "raw internal resignation Draw winner cannot leak through the Home codec");
            leaked.outcome = {};
            leaked.clockWinner = modules::GameWinner::Draw;
            Check(!modules::home_state_wire::Encode(leaked, encoded),
                  "raw internal timeout Draw winner cannot leak through the Home codec");
            bool derivedDraw = false;
            board.RunControlIngress([](void* context, modules::SettingsStore&,
                modules::ControlMutationService&, modules::GamePersistenceCoordinator& owner) {
                *static_cast<bool*>(context) = owner.GetEngineDerivedState().inDraw &&
                    owner.GetEngineDerivedState().drawReason == modules::DrawReason::OpponentCannotMate &&
                    (owner.HasClockTerminalOutcome() || owner.HasResignationOutcome());
            }, &derivedDraw);
            Check(derivedDraw, "terminal draw retains its directional reason for physical presentation");
        }
    };
    verify("immediate");
    bool saved = false;
    board.RunControlIngress([](void* context, modules::SettingsStore& settings,
        modules::ControlMutationService&, modules::GamePersistenceCoordinator&) {
        *static_cast<bool*>(context) = settings.SaveNow();
    }, &saved);
    modules::GamePersistenceState durable;
    Check(saved && modules::ReadGamePersistenceState(board.SettingsForPersistenceTest().Doc(), durable),
          "terminal game saves through existing persistence owner");
    if (scenario.draw) {
        Check(durable.gameHistory.shouldSeal && durable.gameHistory.outcome == modules::game_history::Outcome::Draw &&
              durable.gameHistory.winner == modules::game_history::Winner::Draw,
              "durable archive uses the existing completed draw representation");
    }
    modules::game_history::GameHistorySnapshotReader reader(durable);
    modules::game_history::GameHistoryCaptureSnapshot history;
    Check(reader.Build(history), "saved outcome and retained history remain mutually consistent");
    Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, occupancy) &&
          board.Advance(1U) == VIRTUAL_LITCH_OK, "fresh runtime restore retains the terminal decision");
    verify("restored");
    if (scenario.draw && !resign) {
        // Synthetic pre-fix saved game: its completed decisive result is
        // already sealed at this revision. Restore must not rewrite history.
        using namespace modules::game_history;
        auto legacy = durable;
        legacy.gameHistory.outcome = Outcome::Timeout;
        legacy.gameHistory.winner = scenario.blackLoses ? Winner::White : Winner::Black;
        GameHistorySnapshotReader legacyReader(legacy);
        GameHistoryCaptureSnapshot legacySnapshot;
        game_history_test::FakeStorage storage;
        auto journal = storage.Journal();
        GameHistoryCapture capture(journal);
        if (!Check(legacyReader.Build(legacySnapshot) && journal.Open(0x4242U) == JournalOpenResult::Initialized &&
              capture.Reconcile(legacySnapshot) == GameHistoryCaptureResult::Applied,
              "synthetic legacy timeout has a real durable journal seal")) return;
        auto& settings = board.SettingsForPersistenceTest();
        if (!Check(modules::WriteGamePersistenceState(settings.Doc(), legacy) && settings.SaveNow() &&
              board.Reset() == VIRTUAL_LITCH_OK && Observe(board, occupancy),
              "old completed timeout restores through existing persistence owners")) return;
        Check(board.HomeStateSnapshot().clockWinner ==
                  (scenario.blackLoses ? modules::GameWinner::White : modules::GameWinner::Black) &&
              board.HomeStateSnapshot().classicResult == modules::HomeClassicResult::Ongoing,
              "explicit historical timeout decision remains authoritative on Home");
        bool flushed = false;
        board.RunControlIngress([](void* context, modules::SettingsStore&,
            modules::ControlMutationService&, modules::GamePersistenceCoordinator& owner) {
            *static_cast<bool*>(context) = owner.FlushToSettingsNow();
        }, &flushed);
        modules::GamePersistenceState restored;
        Check(flushed && modules::ReadGamePersistenceState(settings.Doc(), restored) &&
              restored.gameHistory.lineRevision == legacy.gameHistory.lineRevision &&
              restored.gameHistory.outcome == Outcome::Timeout &&
              restored.gameHistory.winner == legacy.gameHistory.winner,
              "resaving a historical result preserves its exact seal and revision");
        GameHistorySnapshotReader restoredReader(restored);
        GameHistoryCaptureSnapshot restoredSnapshot;
        Check(restoredReader.Build(restoredSnapshot) &&
              capture.Reconcile(restoredSnapshot) == GameHistoryCaptureResult::NoChange,
              "restored legacy seal reconciles idempotently with the existing journal");
    }
    std::printf("[CLASSIC_OUTCOME] case=%s cause=%s expected=%s\n", scenario.name,
                resign ? "resignation" : "timeout", scenario.draw ? "draw" : "opponent-wins");
}

void MaterialProofs() {
    struct Case { const char* fen; bool white, black; };
    const Case cases[] = {
        {"7k/8/8/8/8/8/Q7/K7 w - - 0 1", false, true},
        {"k7/q7/8/8/8/8/8/7K w - - 0 1", true, false},
        {"7k/8/8/8/8/8/8/KN1N4 w - - 0 1", false, true},
        {"2b4k/8/8/8/8/8/8/K1B5 w - - 0 1", false, false},
        {"7k/7p/8/8/8/8/8/KN6 w - - 0 1", false, false},
        {"6qk/8/8/8/8/8/8/KN6 w - - 0 1", true, false},
        {"6rk/8/8/8/8/8/8/KN6 w - - 0 1", false, false},
        {"6rk/8/8/8/8/8/8/K1B5 w - - 0 1", true, false},
        {"5b1k/8/8/8/8/8/8/K1B5 w - - 0 1", true, true},
        {"7k/8/8/8/8/8/8/KNB5 w - - 0 1", false, true},
    };
    for (const auto& item : cases) {
        Check(modules::IsProvenUnableToMate(item.fen, true) == item.white &&
              modules::IsProvenUnableToMate(item.fen, false) == item.black,
              "directional proof accounts for both sides' potential mating blockers");
    }
    Check(!modules::IsProvenUnableToMate("8/8 w - - 0 1", true),
          "malformed or missing-king positions cannot establish a mating impossibility proof");
    modules::DuckGameDurableState durable;
    durable.variant = modules::GameVariant::Classic;
    durable.outcome = {modules::VariantOutcomeReason::Resigned, modules::GameWinner::Draw};
    char encoded[64]{};
    modules::DuckGameDurableState decoded;
    Check(modules::EncodeDuckGameDurableState(durable, encoded, sizeof(encoded)) &&
          modules::DecodeDuckGameDurableState(encoded, decoded) &&
          decoded.variant == modules::GameVariant::Classic && decoded.outcome.IsTerminal() &&
          decoded.outcome.winner == modules::GameWinner::Draw,
          "Classic resigned draw round-trips through durable outcome validation");
    durable.variant = modules::GameVariant::Duck;
    durable.duckSquare = 24U;
    Check(!modules::EncodeDuckGameDurableState(durable, encoded, sizeof(encoded)),
          "Classic inability-to-mate draw cannot enter Duck durable outcomes");
}
} // namespace

int main() {
    const Scenario scenarios[] = {
        {"white_queen_bare_black", "7k/8/8/8/8/8/Q7/K7 b - - 0 1", 7U, 15U, 56U, false, true},
        {"black_queen_bare_white", "k7/q7/8/8/8/8/8/7K w - - 0 1", 63U, 55U, 0U, true, true},
        {"two_knights_can_mate", "7k/8/8/8/8/8/8/KN1N4 w - - 0 1", 57U, 42U, 7U, true, false},
        {"opposite_bishops_can_mate", "2b4k/8/8/8/8/8/8/K1B5 w - - 0 1", 58U, 51U, 7U, true, false},
        {"knight_with_enemy_pawn", "7k/7p/8/8/8/8/8/KN6 w - - 0 1", 57U, 42U, 7U, true, false},
    };
    for (const auto& scenario : scenarios) {
        OutcomeJourney(scenario, false);
        OutcomeJourney(scenario, true);
    }
    MaterialProofs();
    std::printf("[CLASSIC_OUTCOME] failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
