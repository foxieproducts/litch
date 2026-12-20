#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <unistd.h>
#include "bounded_hint_engine.hpp"
#include "modules/edge_led_constants.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/orientation.hpp"
#include "modules/ui_color_keys.hpp"
#include "virtual_litch_session.hpp"

namespace {
using Session = runtime::VirtualLitchSession;
using Game = modules::GamePersistenceCoordinator;
using namespace modules::guided_resume;
constexpr uint64_t opening = UINT64_C(0xffff00000000ffff);
constexpr uint64_t e2Lifted = opening & ~(UINT64_C(1) << 52);
constexpr uint64_t afterE4 = e2Lifted | (UINT64_C(1) << 36);
constexpr uint32_t firstRequest = 41U, secondRequest = 42U;
unsigned failures = 0;

void Check(bool passed, const char* message) {
    if (!passed) {
        std::printf("[FAIL] %s\n", message);
        ++failures;
    }
}

struct State {
    modules::GameHistoryPersistenceState history;
    std::string fen;
    uint32_t whiteMs = 0, blackMs = 0;
    bool paused = false, running = false;
    Phase phase = Phase::Idle;
    bool ready = false;
};

State Read(Session& board) {
    State s;
    board.RunControlIngress([](void* ctx, modules::SettingsStore&,
            modules::ControlMutationService&, Game& game) {
        auto& s = *static_cast<State*>(ctx);
        const auto state = game.GuidedResumeState();
        s.phase = static_cast<Phase>(state[4]);
        s.ready = (state[6] & 1U) != 0;
        s.history = game.GetGameHistoryPersistenceState();
        s.fen = game.GetAuthoritativeFen();
        const auto& clock = game.GetGameClock();
        s.whiteMs = clock.GetRemainingMs(runtime::ClockSide::White);
        s.blackMs = clock.GetRemainingMs(runtime::ClockSide::Black);
        s.running = clock.IsRunning();
        s.paused = clock.IsPaused();
    }, &s);
    return s;
}

bool SameGame(const State& a, const State& b) {
    return a.fen == b.fen && a.history.present && b.history.present &&
        a.history.gameId == b.history.gameId && a.history.lineRevision == b.history.lineRevision &&
        a.history.currentPly == b.history.currentPly;
}

Reason Send(Session& board, uint32_t id, Operation op, uint8_t flags = 0U) {
    struct Request {
        uint32_t id;
        Operation op;
        uint8_t flags;
        Reason reason;
    } request{id, op, flags, Reason::Invalid};
    board.RunControlIngress([](void* ctx, modules::SettingsStore&,
            modules::ControlMutationService&, Game& game) {
        auto& r = *static_cast<Request*>(ctx);
        r.reason = game.CommandGuidedResume(r.id, r.op, r.flags);
    }, &request);
    return request.reason;
}

void StartIdentifiedGame(Session& board, unsigned& identities) {
    auto& settings = board.SettingsForPersistenceTest();
    settings.Doc()[modules::ui_color_keys::P1_END_PIECE_WHEEL] = 85U;
    settings.Doc()[modules::ui_color_keys::P2_END_PIECE_WHEEL] = 170U;
    settings.NotifyDocChanged();
    board.RunControlIngress([](void* ctx, modules::SettingsStore&,
            modules::ControlMutationService&, Game& game) {
        game.SetGameHistoryIdentityGenerator([](void* counter, modules::game_history::GameId& id) {
            id = {};
            id.bytes[0] = static_cast<uint8_t>(++*static_cast<unsigned*>(counter));
            return true;
        }, ctx);
        Check(game.ResetEngine(), "native board creates an identified game");
    }, &identities);
    modules::ControlMutationOutcome timer;
    Check(board.MutateSettingJson(1, "TIMER", "1", timer) == VIRTUAL_LITCH_OK &&
          (timer.status == modules::ControlMutationStatus::Applied ||
           timer.status == modules::ControlMutationStatus::Noop), "timer is enabled for the game");
    board.ObserveBootHallMask(e2Lifted);
    board.Advance(3000);
    board.ObserveHallMask(opening);
    board.Advance(199);
    Check(board.PlacementModeActive() && board.EdgeCueIntent().kind != modules::EdgeLedCueKind::SetupComplete,
          "ordinary opening waits for its final piece to settle");
    board.Advance(1);
    Check(!board.PlacementModeActive() && board.EdgeCueIntent().kind == modules::EdgeLedCueKind::SetupComplete,
          "the settled opening presents the setup-complete cue");
    board.Advance(2000);
    board.ObserveHallMask(e2Lifted);
    board.ObserveHallMask(afterE4);
    board.Advance(2200);
}

void CompletePlacement(Session& board, uint32_t id, const State& original, bool holdButton) {
    Check(Read(board).phase == Phase::Reconcile && board.PlacementModeActive(),
          "return enters held placement for the original game");
    Check(Send(board, id, Operation::ConfirmReturn, true) == Reason::Mismatch,
          "identity confirmation alone cannot accept the mismatched physical board");
    constexpr uint8_t missingSquare = 36, extraSquare = 35;
    const auto displaced = (afterE4 & ~(UINT64_C(1) << missingSquare)) | (UINT64_C(1) << extraSquare);
    board.ObserveHallMask(displaced);
    board.Advance(400);
    Check(board.State().physical_occupied_mask == displaced,
          "the first full Hall observation after each Craft visit reaches held placement");
    const auto pixel = [&](uint8_t square, uint8_t slot) {
        const bool rotate = modules::ComputeSquareRotate(board.BoardRotate(), board.FirstPlayerIsP2());
        return board.PhysicalFrame().pixels[modules::MapSquareToPhysical(square, rotate) * 4U +
                                             (rotate ? (slot + 2U) % 4U : slot)];
    };
    const auto sideColor = [&](const auto& light, bool white) {
        const bool green = white != board.FirstPlayerIsP2();
        return green ? light.g > light.r && light.g > light.b : light.b > light.r && light.b > light.g;
    };
    const auto missingCenter = pixel(missingSquare, 1);
    Check(sideColor(pixel(missingSquare, 0), true) && sideColor(pixel(missingSquare, 2), true) &&
              !(missingCenter.r || missingCenter.g || missingCenter.b || missingCenter.w),
          "the missing White pawn has its player's color on both square lights and a dark center");
    Check(sideColor(pixel(51, 1), true) && sideColor(pixel(12, 1), false),
          "the occupied White and Black pawns show their players' colors on the piece lights");
    Check(!board.State().human_illegal_mask && !board.State().cpu_illegal_mask &&
              !board.HintDisplayRequested() && SameGame(Read(board), original),
          "guided lifts are placement observations and cannot start chess or Hint");
    if (holdButton) {
        board.SetButtonDown(VIRTUAL_LITCH_OWNER_P2, runtime::VirtualLitchPhysicalButton::O, true);
        board.Advance(50);
    }
    board.ObserveHallMask(afterE4);
    board.Advance(50);
    Check(Read(board).phase == Phase::Reconcile, "a brief match is still settling");
    board.ObserveHallMask(displaced);
    board.Advance(550);
    Check(Read(board).phase == Phase::Reconcile && Read(board).paused,
          "lifting the last piece again cancels the unsettled match");
    board.ObserveHallMask(afterE4);
    board.Advance(199);
    Check(Read(board).phase == Phase::Reconcile && board.PlacementModeActive(),
          "restored placement keeps the same last unstable millisecond as opening setup");
    board.Advance(1);
    const State resumed = Read(board);
    Check(resumed.phase == Phase::Idle && resumed.running && !resumed.paused &&
              SameGame(resumed, original) && !board.PlacementModeActive() &&
              board.UndoHistoryMoveCount() == 1,
          "the stationary board resumes the same game, clock and turn after durable release");
    Check(board.EdgeCueIntent().kind == modules::EdgeLedCueKind::SetupComplete,
          "the real board presents the normal setup-complete cue after a durable return");
    Check(Send(board, id, Operation::ConfirmReturn, true) == Reason::None &&
              SameGame(Read(board), original),
          "a late legacy confirmation is an idempotent receipt for the same return");
    if (holdButton) {
        board.SetButtonDown(VIRTUAL_LITCH_OWNER_P2, runtime::VirtualLitchPhysicalButton::O, false);
        board.Advance(50);
        Check(!board.HintDisplayRequested(), "releasing a button pressed during placement cannot request Hint");
    }
}

void Run(const std::string& path) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3;
    State original, beforeReboot;
    unsigned identities = 0;
    {
        test_support::BoundedHintEngine engine;
        bool allowNewHold = false;
        Session board(config, engine, path.c_str());
        StartIdentifiedGame(board, identities);
        original = Read(board);
        Check(original.history.present && original.history.currentPly == 1 &&
                  board.UndoHistoryMoveCount() == 1 && original.running && !original.paused,
              "a real e2-e4 commits once and starts Black's clock");
        board.RunControlIngress([](void* ctx, modules::SettingsStore&,
                modules::ControlMutationService&, Game& game) {
            game.SetGuidedHoldAdmissionCallback([](void* allowed) {
                return *static_cast<bool*>(allowed);
            }, ctx);
        }, &allowNewHold);
        std::string beforeSettings;
        serializeJson(board.SettingsForPersistenceTest().Doc(), beforeSettings);
        Check(Send(board, firstRequest, Operation::Craft) == Reason::Busy,
              "provisional image refuses new suspension of a running game");
        std::string afterSettings;
        serializeJson(board.SettingsForPersistenceTest().Doc(), afterSettings);
        const State refused = Read(board);
        Check(SameGame(refused, original) && refused.running && !refused.paused &&
                  refused.whiteMs == original.whiteMs && refused.blackMs == original.blackMs &&
                  !board.Litchcraft().IsActive() && beforeSettings == afterSettings,
              "refused suspension preserves real game, clock, Craft and durable settings");
        allowNewHold = true;
        Check(Send(board, firstRequest, Operation::Craft) == Reason::None,
              "explicit suspension accepts the live occupied game");
        board.Advance(100);
        State frozen = Read(board);
        Check(frozen.phase == Phase::Craft && board.Litchcraft().IsActive() &&
                  board.Litchcraft().Occupancy() == afterE4 && board.Litchcraft().IsWaitingForLift(),
              "durable suspension transfers the live Hall baseline to Craft");
        auto& art = board.Litchcraft();
        const auto beforeClearing = art.CanvasGeneration();
        art.EndConnection();
        const uint64_t brush = UINT64_C(1) << 35;
        board.ObserveHallMask(brush | (UINT64_C(1) << 4));
        board.ObserveHallMask(brush);
        Check(art.IsWaitingForGuidedClear() && art.IsWaitingForLift() &&
                  art.CanvasGeneration() == beforeClearing && art.Occupancy() == brush,
              "moving the last piece off its starting square keeps the whole canvas protected");
        board.ObserveHallMask(0);
        Check(!art.IsWaitingForGuidedClear() && !art.IsWaitingForLift(),
              "the first empty Hall observation admits the editor");
        board.ObserveHallMask(brush);
        board.Advance(100);
        board.ObserveHallMask(0);
        board.Advance(3700);
        art.BeginConnection();
        const auto painted = art.CanvasGeneration();
        Check(painted != beforeClearing && !art.IsWaitingForGuidedClear(),
              "the first deliberate brush after clearing paints normally");
        State offline = Read(board);
        Check(offline.paused && offline.whiteMs == frozen.whiteMs && offline.blackMs == frozen.blackMs &&
                  SameGame(offline, original) && board.UndoHistoryMoveCount() == 1,
              "offline brushing leaves both balances, the FEN, archive identity and history intact");
        Check(Send(board, firstRequest, Operation::Return) == Reason::None,
              "return from Craft accepts the same transaction");
        const uint64_t partial = UINT64_C(1) << 4;
        board.ObserveHallMask(partial);
        Check(Send(board, firstRequest, Operation::Craft) == Reason::None,
              "partial placement can return to the same held artwork");
        board.Advance(100);
        Check(art.IsWaitingForGuidedClear() && art.Occupancy() == partial,
              "a nonempty return visit asks to clear the current pieces");
        board.ObserveHallMask(0);
        Check(Send(board, firstRequest, Operation::Return) == Reason::None,
              "a second Play visit continues the same transaction");
        board.ObserveHallMask(partial);
        board.ObserveHallMask(0);
        Check(Send(board, firstRequest, Operation::Craft) == Reason::None,
              "a cleared partial placement can immediately revisit Craft");
        board.Advance(100);
        Check(art.IsActive() && !art.IsWaitingForGuidedClear() && art.CanvasGeneration() == painted &&
                  SameGame(Read(board), original),
              "a now-empty board resumes the same artwork and game without a clearing prompt");
        Check(Send(board, firstRequest, Operation::Return) == Reason::None,
              "final Play visit hands the empty board back to placement");
        CompletePlacement(board, firstRequest, original, false);
        const auto active = Read(board);
        board.Advance(600);
        Check(Read(board).blackMs < active.blackMs && Read(board).whiteMs == active.whiteMs,
              "elapsed play again charges only Black");
        modules::ControlMutationOutcome animation;
        Check(board.MutateSettingJson(2, "MINIMAL_ANIMATIONS", "true", animation) == VIRTUAL_LITCH_OK &&
                  animation.status == modules::ControlMutationStatus::Applied,
              "the second return uses the saved Minimal Animations preference");
        Check(Send(board, secondRequest, Operation::Craft) == Reason::None,
              "a fresh explicit request can re-enter Craft");
        board.Advance(90);
        board.ObserveHallMask(0);
        board.Advance(2000);
        beforeReboot = Read(board);
        Check(beforeReboot.phase == Phase::Craft && beforeReboot.paused &&
                  board.SettingsForPersistenceTest().SaveNow(), "persist the active Craft and suspended game");
    }
    {
        test_support::BoundedHintEngine engine;
        Session board(config, engine, path.c_str());
        board.ObserveBootHallMask(0);
        board.Advance(3100);
        State recovered = Read(board);
        Check(!board.Litchcraft().IsActive() && SameGame(recovered, original) && recovered.paused &&
                  recovered.whiteMs == beforeReboot.whiteMs && recovered.blackMs == beforeReboot.blackMs,
              "cold restart recovers the same suspended game and balances before any new move");
        CompletePlacement(board, secondRequest, original, true);
        const uint64_t lifted = afterE4 & ~(UINT64_C(1) << 12);
        board.ObserveHallMask(lifted);
        board.ObserveHallMask(lifted | (UINT64_C(1) << 28));
        board.Advance(2100);
        const auto played = Read(board);
        Check(played.history.gameId == original.history.gameId && played.history.currentPly == 2 &&
                  played.history.lineRevision > original.history.lineRevision && board.UndoHistoryMoveCount() == 2,
              "one e7-e5 extends the same game after cold recovery");
    }
    Check(identities == 1, "suspend, restore, and resume never allocate a new game identity");
}

void DeliberateNewGame(const std::string& path) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3;
    test_support::BoundedHintEngine engine;
    Session board(config, engine, path.c_str());
    unsigned identities = 0;
    StartIdentifiedGame(board, identities);
    const auto original = Read(board);
    Check(Send(board, firstRequest, Operation::Craft) == Reason::None, "pause for the board controls journey");
    board.Advance(100);
    board.ObserveHallMask(0);
    constexpr uint64_t partial = UINT64_C(1) << 4;
    board.ObserveHallMask(partial);
    using Button = runtime::VirtualLitchPhysicalButton;
    const auto edge = [&](unsigned owner, Button button, bool down) {
        board.SetButtonDown(owner, button, down);
        board.Advance(50);
    };
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, true);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, true);
    board.Advance(2300);
    Check(Read(board).phase == Phase::Craft && SameGame(Read(board), original),
          "an editor chord never resets the held game while down");
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, false);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, false);
    Check(Read(board).phase == Phase::Craft && SameGame(Read(board), original),
          "a brush resting on the artwork refuses physical exit");
    board.ObserveHallMask(0);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, true);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, true);
    board.Advance(1600);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, false);
    board.Advance(100);
    board.ObserveHallMask(partial);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, true);
    board.Advance(2400);
    Check(Read(board).phase == Phase::Reconcile && SameGame(Read(board), original),
          "the Craft exit chord cannot become New game by re-pressing one button");
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, false);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::X, false);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, true);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, true);
    board.Advance(2300);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, false);
    edge(VIRTUAL_LITCH_OWNER_P1, Button::O, false);
    Check(SameGame(Read(board), original), "opposite ends cannot confirm a new game");
    Check(Send(board, firstRequest, Operation::DiscardHeldGame, 1) == Reason::Mismatch &&
              Send(board, firstRequest, Operation::DiscardHeldGame, 2) == Reason::None &&
              SameGame(Read(board), original), "partial placement needs separate read-only negotiation");
    const auto setupLights = board.SemanticFrame().board_hash;
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, true);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, true);
    board.Advance(950);
    const auto& half = board.SemanticFrame();
    const auto intensity = [&](modules::UiOwner owner, uint8_t slot) {
        const auto& pixel = half.status[modules::PlayerHomeLedIndex(owner, slot)];
        return pixel.r + pixel.g + pixel.b;
    };
    Check(intensity(modules::UiOwner::P2, 0) > intensity(modules::UiOwner::P2, 7) &&
              intensity(modules::UiOwner::P1, 0) == 0 && half.board_hash == setupLights,
          "hold progress fills the initiating end and preserves the placement squares");
    board.Advance(999);
    board.SetButtonDown(VIRTUAL_LITCH_OWNER_P2, Button::X, false);
    board.Advance(500);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, false);
    Check(SameGame(Read(board), original) && Read(board).phase == Phase::Reconcile &&
              !board.EdgeCueIntent().IsActive(), "a release one millisecond short cancels even when serviced late");
    board.RunControlIngress([](void*, modules::SettingsStore&, modules::ControlMutationService&, Game& game) {
        game.SetReplacementAdmissionCallback([](void*, const modules::GameHistoryPersistenceState&, Game::ReplacementKind) {
            return modules::ControlCoordinatorResult::ArchiveRequired;
        }, nullptr);
    }, nullptr);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, true);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, true);
    board.Advance(2000);
    const auto refused = board.EdgeCueIntent();
    Check(SameGame(Read(board), original) && refused.kind == modules::EdgeLedCueKind::Unavailable &&
              refused.owner == modules::UiOwner::P2 && board.SemanticFrame().board_hash == setupLights,
          "archive refusal nudges the requesting end and preserves game and setup colors");
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, false);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, false);
    board.RunControlIngress([](void*, modules::SettingsStore&, modules::ControlMutationService&, Game& game) {
        game.SetReplacementAdmissionCallback(nullptr, nullptr);
    }, nullptr);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, true);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, true);
    board.Advance(2300);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::O, false);
    edge(VIRTUAL_LITCH_OWNER_P2, Button::X, false);
    const auto fresh = Read(board);
    Check(fresh.phase == Phase::Idle && fresh.history.gameId != original.history.gameId &&
              fresh.history.currentPly == 0 && fresh.history.lineRevision == 1 &&
              board.UndoHistoryMoveCount() == 0 && board.PlacementModeActive() && identities == 2,
          "fresh two-second same-end hold durably starts a single ordinary game at partial setup");
    Check(Send(board, firstRequest, Operation::DiscardHeldGame, 3) == Reason::None &&
              SameGame(Read(board), fresh), "replayed scoped confirmation returns the same receipt");
}
void EmptyBoardToggle(const std::string& path) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3;
    test_support::BoundedHintEngine engine;
    Session board(config, engine, path.c_str());
    unsigned identities = 0;
    StartIdentifiedGame(board, identities);
    const auto original = Read(board);
    using Button = runtime::VirtualLitchPhysicalButton;
    const auto edge = [&](Button button, bool down) {
        board.SetButtonDown(VIRTUAL_LITCH_OWNER_P2, button, down);
        board.Advance(50);
    };
    const auto press = [&] {
        edge(Button::X, true);
        edge(Button::O, true);
    };
    const auto release = [&] {
        edge(Button::X, false);
        edge(Button::O, false);
        board.Advance(200);
    };
    const auto toggle = [&] {
        press();
        board.Advance(1650);
        release();
    };
    board.ObserveHallMask(0);
    board.Advance(400);
    press();
    constexpr uint64_t partial = UINT64_C(1) << 4;
    board.ObserveHallMask(partial);
    board.ObserveHallMask(0);
    board.Advance(2200);
    release();
    Check(!board.Litchcraft().IsActive() && SameGame(Read(board), original),
          "changing occupancy during the empty Play hold consumes the chord without reset");
    toggle();
    const auto frozen = Read(board);
    Check(board.Litchcraft().IsActive() && frozen.phase == Phase::Craft && frozen.paused &&
              SameGame(frozen, original),
          "clearing an ordinary live board then holding X+Circle durably suspends the same game");
    if (!board.Litchcraft().IsActive()) return;
    board.ObserveHallMask(partial);
    board.ObserveHallMask(0);
    const auto art = board.Litchcraft().CanvasGeneration();
    press();
    board.ObserveHallMask(partial << 1);
    board.Advance(1700);
    release();
    Check(board.Litchcraft().IsActive() && board.Litchcraft().CanvasGeneration() == art,
          "an occupied Craft exit keeps the canvas and suppresses chord-time painting");
    board.ObserveHallMask(0);
    toggle();
    Check(!board.Litchcraft().IsActive() && Read(board).phase == Phase::Reconcile &&
              Read(board).paused, "empty physical exit returns to the held live position");
    board.ObserveHallMask(partial);
    press();
    board.ObserveHallMask(0);
    board.ObserveHallMask(partial);
    board.Advance(2250);
    release();
    Check(SameGame(Read(board), frozen) && Read(board).phase == Phase::Reconcile,
          "an occupied New game hold cannot survive lifting and replacing its last piece");
    board.ObserveHallMask(0);
    toggle();
    Check(board.Litchcraft().IsActive() && board.Litchcraft().CanvasGeneration() == art,
          "lifting a partial return and pressing the same chord reopens the same artwork");
    toggle();
    board.ObserveHallMask(afterE4);
    board.Advance(400);
    auto resumed = Read(board);
    Check(resumed.phase == Phase::Idle && SameGame(resumed, original) && resumed.running &&
              resumed.whiteMs == frozen.whiteMs && resumed.blackMs <= frozen.blackMs &&
              frozen.blackMs - resumed.blackMs <= 400U && identities == 1,
          "restoring the final piece resumes the saved line, turn and clock");
}
} // namespace

int main() {
    // The embedded settings store also bounds its native backup/tmp paths.
    std::string directory = "/tmp/litch-craft-XXXXXX";
    if (mkdtemp(directory.data()) == nullptr) return 1;
    Run((std::filesystem::path(directory) / "settings.json").string());
    EmptyBoardToggle((std::filesystem::path(directory) / "toggle.json").string());
    DeliberateNewGame((std::filesystem::path(directory) / "reset.json").string());
    std::filesystem::remove_all(directory);
    std::printf("[GUIDED_CRAFT_GAME] failures=%u\n", failures);
    return failures ? 1 : 0;
}
