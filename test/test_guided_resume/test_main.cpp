#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include "../test_duck_coordinator_integration/duck_coordinator_test_support.hpp"
#include "bounded_hint_engine.hpp"
#include "foxie_embedded/byte_order.hpp"
#include "modules/game_persistence.hpp"
#include "modules/game_history_snapshot_reader.hpp"
#include "runtime/runtime_health.hpp"
using duck_coordinator_test::Harness;
using modules::guided_resume::Operation;
using modules::guided_resume::Phase;
using modules::guided_resume::Reason;
namespace {
int failures = 0;
void Check(bool ok, const char* message) {
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", message);
    }
}
bool Identity(void*, modules::game_history::GameId& id) {
    static unsigned next = 1;
    id.bytes.fill(0);
    id.bytes[0] = next++;
    return true;
}
void Init(Harness& h) {
    h.coordinator.SetGameHistoryIdentityGenerator(Identity, nullptr);
    Check(h.LoadFresh(), "load");
    h.stateMachine.ApplyPhysicalOccupancySnapshot(duck_coordinator_test::INITIAL_OCCUPANCY);
}
std::array<uint8_t, 85> Request(Harness& h, const char* fen, uint32_t id = 111, bool duck = false) {
    std::array<uint8_t, 85> b{};
    b[0] = 1;
    b[1] = duck ? 2 : 1;
    fxe::WriteU32LE(id, b.data() + 3);
    auto live = h.coordinator.GetGameHistoryPersistenceState();
    std::copy(live.gameId.bytes.begin(), live.gameId.bytes.end(), b.begin() + 7);
    for (unsigned i = 0; i < 8; ++i)
        b[23 + i] = live.lineRevision >> (8 * i);
    modules::game_history::Position p;
    Check(modules::game_history::EncodePosition(
              fen,
              duck ? modules::game_history::Variant::Duck : modules::game_history::Variant::Classic,
              duck ? 24 : 255, p),
          "encode");
    std::copy(p.bytes.begin(), p.bytes.end(), b.begin() + 33);
    return b;
}
uint8_t PhaseOf(Harness& h) {
    return h.coordinator.GuidedResumeState()[4];
}
void Update(Harness& h) {
    h.coordinator.Update();
    h.stateMachine.Tick();
}
constexpr const char* TARGET = "r3k2r/ppp2ppp/2n5/3pP3/8/8/PPP2PPP/R3K2R w KQkq d6 37 42";
constexpr const char* TIMED_REPLACEMENT =
    "8/8/8/8/8/8/3P4/4K2k w - - 0 1";
void PhysicalToggle(Harness& h, uint64_t freshSample = 0U) {
    const auto edge = [&](modules::UserButton button, fxe::Button::Event event) {
        modules::ButtonEvent input{button, event, modules::UiOwner::P1, fxe::Millis(), true};
        if (h.coordinator.HandleGuidedPlacementButton(input)) return;
        if (h.coordinator.Litchcraft().IsActive()) h.coordinator.ObserveLitchcraftButton(input);
        else (void)h.coordinator.ObserveLitchcraftEntryButton(input, fxe::Millis());
    };
    edge(modules::UserButton::P1X, fxe::Button::Event::Press);
    fxe::ManualMillis::AdvanceMs(25U);
    edge(modules::UserButton::P1O, fxe::Button::Event::Press);
    fxe::ManualMillis::AdvanceMs(1700U);
    edge(modules::UserButton::P1X, fxe::Button::Event::Release);
    h.coordinator.ObserveFreshAcceptedBoardScan(freshSample);
    Update(h);
    edge(modules::UserButton::P1O, fxe::Button::Event::Release);
    h.coordinator.ObserveFreshAcceptedBoardScan(freshSample);
    Update(h);
}
void ClearedStagedPlacementToggles() {
    Harness h("/private/tmp/litch-guided-staged-toggle.json");
    Init(h);
    const uint32_t id = 850U;
    const auto before = h.coordinator.GetGameHistoryPersistenceState();
    const auto request = Request(h, TARGET, id);
    Check(h.coordinator.PrepareGuidedResume(request.data(), request.size()) &&
              h.coordinator.CommandGuidedResume(id, Operation::Begin, 0) == Reason::None,
          "legacy placement begins its original staged request");
    Update(h);
    h.stateMachine.HandleBoardObservation(~0ULL, 0U, fxe::Millis(), 30U);
    PhysicalToggle(h, 4U);
    Check(PhaseOf(h) == uint8_t(Phase::Setup) && !h.coordinator.Litchcraft().IsActive(),
          "a fresh occupied Hall scan overrides a cached empty staged board");
    PhysicalToggle(h);
    Check(PhaseOf(h) == uint8_t(Phase::Craft) && h.coordinator.Litchcraft().IsActive(),
          "a verified empty staged setup can visit artwork");
    PhysicalToggle(h);
    const auto state = h.coordinator.GuidedResumeState();
    Check(PhaseOf(h) == uint8_t(Phase::Setup) && fxe::ReadU32LE(state.data()) == id &&
              (state[6] & 2U) != 0U && h.coordinator.GetStagedGuidedPlacement() != nullptr &&
              h.coordinator.GetGameHistoryPersistenceState().gameId == before.gameId,
          "physical exit returns to the exact legacy staged target and its confirmation policy");
}
// Models the firmware's existing provisional-image acceptance boundary.
struct BootAcceptance {
    bool awaiting = true;
    bool accepted = false;
    static bool Admit(void* context) {
        const auto& boot = *static_cast<BootAcceptance*>(context);
        return !boot.awaiting || boot.accepted;
    }
};
void ProvisionalHoldAdmission() {
    {
        BootAcceptance boot;
        Harness fresh("/private/tmp/litch-guided-ota-ordinary.json");
        Init(fresh);
        fresh.coordinator.SetGuidedHoldAdmissionCallback(BootAcceptance::Admit, &boot);
        fresh.stateMachine.ApplyPhysicalOccupancySnapshot(0);
        Check(fresh.coordinator.CanEnterLitchcraft() &&
                  fresh.coordinator.CanEnterLitchcraftFromBoardControls(),
              "provisional boot preserves ordinary empty-board Craft admission");
    }
    for (const bool craft : {false, true}) {
        Harness h(craft ? "/private/tmp/litch-guided-ota-craft.json"
                        : "/private/tmp/litch-guided-ota-setup.json");
        Init(h);
        BootAcceptance boot;
        h.coordinator.SetGuidedHoldAdmissionCallback(BootAcceptance::Admit, &boot);
        auto wire = Request(h, TARGET, 901);
        if (!craft)
            Check(h.coordinator.PrepareGuidedResume(wire.data(), wire.size()),
                  "provisional image may stage a nondurable target");
        const auto before = h.coordinator.GetGameHistoryPersistenceState();
        const auto cancels = h.engine.cancelThinkCalls;
        const bool paused = h.coordinator.GetGameClock().IsPaused();
        std::string document;
        serializeJson(h.settings.Doc(), document);
        const auto operation = craft ? Operation::Craft : Operation::Begin;
        Check(h.coordinator.CommandGuidedResume(901, operation, false) == Reason::Busy,
              "provisional image refuses a new durable hold");
        std::string after;
        serializeJson(h.settings.Doc(), after);
        Check(document == after && h.engine.cancelThinkCalls == cancels &&
                  h.coordinator.GetGameClock().IsPaused() == paused &&
                  !h.coordinator.GuidedResumeActive() &&
                  h.coordinator.GetGameHistoryPersistenceState().gameId == before.gameId &&
                  h.coordinator.GetGameHistoryPersistenceState().lineRevision == before.lineRevision,
              "refusal changes no settings, clock, search or game authority");
        Check(h.coordinator.CommandGuidedResume(901, Operation::Probe, false) == Reason::None,
              "provisional probe remains available");
        boot.accepted = true;
        Check(h.coordinator.CommandGuidedResume(901, operation, false) == Reason::None,
              "same request succeeds after runtime acceptance");
        Update(h);
        Check(h.coordinator.GuidedResumeActive(), "accepted image creates hold");
        // A restored hold must remain recoverable even on another pending image.
        Harness restored(craft ? "/private/tmp/litch-guided-ota-craft.json"
                               : "/private/tmp/litch-guided-ota-setup.json", false);
        restored.coordinator.SetGuidedHoldAdmissionCallback(BootAcceptance::Admit, &boot);
        boot.accepted = false;
        Check(restored.LoadExisting(), "restore hold during provisional boot");
        restored.stateMachine.ApplyPhysicalOccupancySnapshot(duck_coordinator_test::INITIAL_OCCUPANCY);
        Update(restored);
        Check(PhaseOf(restored) == uint8_t(Phase::Reconcile), "restored hold is retained");
        Check(restored.coordinator.CommandGuidedResume(901, Operation::Craft, false) == Reason::None,
              "existing reconciliation may enter Craft while provisional");
        Update(restored);
        Check(restored.coordinator.CommandGuidedResume(901, Operation::Return, false) == Reason::None,
              "existing Craft may return while provisional");
        Update(restored);
        Check(restored.coordinator.CommandGuidedResume(901, Operation::ConfirmReturn, true) == Reason::None,
              "existing hold may be resolved while provisional");
        Update(restored);
        Check(!restored.coordinator.GuidedResumeActive(), "recovery releases existing hold");
        boot.awaiting = false;
        Check(restored.coordinator.CommandGuidedResume(902, Operation::Craft, false) == Reason::None,
              "normal valid boot does not require an OTA acceptance event");
    }
}
void StageCancelCommit() {
    Harness h("/private/tmp/litch-guided-main.json");
    Init(h);
    auto before = h.coordinator.GetGameHistoryPersistenceState();
    auto b = Request(h, TARGET);
    Check(h.coordinator.PrepareGuidedResume(b.data(), b.size()), "prepare");
    Check(!strcmp(h.engine.Fen(), modules::INITIAL_FEN), "prepare does not mutate game");
    Check(h.coordinator.CommandGuidedResume(111, Operation::Begin, false) == Reason::None,
          "explicit begin");
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup), "setup waits for durable receipt");
    h.stateMachine.HandleBoardObservation(
        1ULL << 52, duck_coordinator_test::INITIAL_OCCUPANCY ^ (1ULL << 52), fxe::Millis(), 10);
    Update(h);
    Check(h.engine.applyMoveCalls == 0, "setup lift cannot become a move");
    Check(h.coordinator.CommandGuidedResume(111, Operation::Commit, true) == Reason::Mismatch,
          "mismatched occupancy refuses");
    Check(h.coordinator.CommandGuidedResume(111, Operation::Cancel, false) == Reason::None,
          "cancel preserves old game");
    Check(!strcmp(h.engine.Fen(), modules::INITIAL_FEN), "cancel old fen");
    h.stateMachine.HandleBoardObservation(~0ULL, duck_coordinator_test::INITIAL_OCCUPANCY,
                                          fxe::Millis(), 11);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(111, Operation::ConfirmReturn, false) ==
              Reason::IdentityRequired,
          "the legacy ConfirmReturn command still requires its confirmation flag");
    Check(h.coordinator.CommandGuidedResume(111, Operation::ConfirmReturn, true) == Reason::None,
          "confirm old identities");
    Update(h);
    b = Request(h, TARGET, 112);
    Check(h.coordinator.PrepareGuidedResume(b.data(), b.size()), "prepare again");
    Check(h.coordinator.CommandGuidedResume(112, Operation::Begin, false) == Reason::None,
          "begin again");
    Update(h);
    Check(h.coordinator.CommandGuidedResume(112, Operation::Begin, true) == Reason::Stale,
          "a replay cannot change legacy Setup into an automatic replacement");
    const auto occ = duck_coordinator_test::FenOccupancy(TARGET);
    h.stateMachine.HandleBoardObservation(~0ULL, occ, fxe::Millis(), 12);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(112, Operation::Commit, false) ==
              Reason::IdentityRequired,
          "matching target cannot prove colors/types");
    Check((h.coordinator.GuidedResumeState()[6] & 2U) != 0 && !h.coordinator.GuidedPlacementNeedsScan(),
          "a legacy Begin retains the final confirmation in its app");
    h.coordinator.HandleGuidedPlacementButton({modules::UserButton::P1O, fxe::Button::Event::Press});
    h.coordinator.HandleGuidedPlacementButton({modules::UserButton::P1O, fxe::Button::Event::Release});
    h.coordinator.ObserveFreshAcceptedBoardScan(occ);
    Check(PhaseOf(h) == uint8_t(Phase::Setup) && !h.coordinator.GuidedPlacementNeedsScan() &&
              h.coordinator.GetGameHistoryPersistenceState().gameId == before.gameId,
          "holding Circle cannot import or discard a staged saved position");
    Check(h.coordinator.CommandGuidedResume(112, Operation::Commit, true) == Reason::None,
          "confirmed commit");
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Committed), "committed");
    Check(!strcmp(h.engine.Fen(), TARGET), "all six FEN fields preserved");
    const auto after = h.coordinator.GetGameHistoryPersistenceState();
    Check(after.gameId != before.gameId && after.currentPly == 0 && !after.captureIncomplete,
          "new complete root branch");
    Check(h.coordinator.CommandGuidedResume(112, Operation::Commit, true) == Reason::None,
          "idempotent commit");
    Check(h.coordinator.GetGameHistoryPersistenceState().gameId == after.gameId,
          "replay cannot branch again");
    Harness reboot("/private/tmp/litch-guided-main.json", false);
    reboot.coordinator.SetGameHistoryIdentityGenerator(Identity, nullptr);
    Check(reboot.LoadExisting(), "reload committed branch");
    Check(!strcmp(reboot.engine.Fen(), TARGET), "reboot preserves all FEN fields");
}

void TimedOutDrawCanBeReplacedByGuidedPosition() {
    constexpr uint64_t timedRootOccupancy =
        (1ULL << 52U) | (1ULL << 60U) | (1ULL << 63U);
    constexpr uint64_t replacementOccupancy =
        (1ULL << 51U) | (1ULL << 60U) | (1ULL << 63U);
    const char* const settingsPath =
        "/private/tmp/litch-guided-timeout-replacement.json";
    duck_coordinator_test::RemoveSettingsFiles(settingsPath);
    auto settingsConfig = duck_coordinator_test::MakeSettingsConfig(settingsPath);
    modules::SettingsStore settings(settingsConfig);
    Check(settings.Load(), "timed replacement settings load");
    settings.Doc()["TIMER"] = 1U;
    runtime::GameStateMachineConfig stateConfig =
        duck_coordinator_test::MakeStateMachineConfig();
    runtime::GameStateMachine stateMachine(stateConfig);
    stateMachine.Reset();
    test_support::BoundedHintEngine engine;
    engine.Reset();
    modules::GamePersistenceCoordinator coordinator(settings, engine, stateMachine);
    coordinator.SetGameHistoryIdentityGenerator(Identity, nullptr);
    Check(coordinator.LoadOrInitialize(), "timed replacement coordinator init");
    Check(coordinator.LoadExternalFen(
              "8/8/8/8/8/8/4P3/4K2k w - - 0 1"),
          "timed replacement loads a root with Black bare king");
    stateMachine.ApplyPhysicalOccupancySnapshot(timedRootOccupancy);
    stateMachine.Tick();
    coordinator.Update();
    fxe::ManualMillis::AdvanceMs(750U);
    coordinator.Update();
    stateMachine.HandleSensorChange(52U, false);
    coordinator.Update();
    Check(coordinator.GetGameClock().IsRunning(),
          "guided replacement timeout uses a running physical clock");
    fxe::ManualMillis::AdvanceMs(60000U);
    stateMachine.Tick();
    coordinator.Update();
    const auto timedHistory = coordinator.GetGameHistoryPersistenceState();
    Check(coordinator.HasClockTerminalOutcome() &&
              coordinator.GetClockTerminalWinner() == modules::GameWinner::Draw &&
              coordinator.GetGameClock().HasTimedOut(),
          "real timeout against a bare king records the draw to replace");

    std::array<uint8_t, 85> wire{};
    wire[0U] = 1U;
    wire[1U] = 1U;
    constexpr uint32_t requestId = 450U;
    fxe::WriteU32LE(requestId, wire.data() + 3U);
    const auto beforeImport = coordinator.GetGameHistoryPersistenceState();
    std::copy(beforeImport.gameId.bytes.begin(), beforeImport.gameId.bytes.end(),
              wire.begin() + 7U);
    for (unsigned i = 0U; i < 8U; ++i)
        wire[23U + i] = static_cast<uint8_t>(beforeImport.lineRevision >> (8U * i));
    modules::game_history::Position targetPosition;
    Check(modules::game_history::EncodePosition(
              TIMED_REPLACEMENT, modules::game_history::Variant::Classic,
              modules::game_history::INVALID_SQUARE, targetPosition),
          "guided replacement target encodes");
    std::copy(targetPosition.bytes.begin(), targetPosition.bytes.end(), wire.begin() + 33U);
    wire[2] = 1U;
    Check(coordinator.PrepareGuidedResume(wire.data(), wire.size()) &&
              coordinator.CommandGuidedResume(requestId, Operation::Begin, false) ==
                  Reason::None,
          "guided replacement stages after timeout draw");
    coordinator.Update();
    stateMachine.HandleBoardObservation(~0ULL, replacementOccupancy,
                                        fxe::Millis(), requestId);
    coordinator.Update();
    stateMachine.ApplyPhysicalOccupancySnapshot(replacementOccupancy);
    stateMachine.ExitPlacementMode();
    Check(coordinator.CommandGuidedResume(requestId, Operation::Commit, true) ==
              Reason::None,
          "guided replacement commits the accepted playable position");
    Check(!coordinator.GetEngineDerivedState().inDraw &&
              coordinator.GetEngineDerivedState().drawReason ==
                  modules::DrawReason::None,
          "guided replacement clears the old derived timeout draw immediately");
    coordinator.Update();
    const auto replacementHistory = coordinator.GetGameHistoryPersistenceState();
    Check(!coordinator.HasClockTerminalOutcome() &&
              !coordinator.GetGameClock().HasTimedOut() &&
              coordinator.GetGameClock().IsEnabled() &&
              replacementHistory.gameId != timedHistory.gameId &&
              replacementHistory.currentPly == 0U &&
              settings.Doc()["TIMER"].as<uint32_t>() == 1U &&
              coordinator.GetGameClock().GetRemainingMs(
                  runtime::ClockSide::White) == 60000U &&
              coordinator.GetGameClock().GetRemainingMs(
                  runtime::ClockSide::Black) == 60000U,
          "guided replacement starts with a fresh timer and history");
    // Commit re-applies the imported position and enters setup placement mode;
    // model the accepted post-commit full scan that releases that mode.
    stateMachine.ApplyPhysicalOccupancySnapshot(replacementOccupancy);
    stateMachine.ExitPlacementMode();
    coordinator.ObserveFreshAcceptedBoardScan(replacementOccupancy);
    coordinator.Update();
    fxe::ManualMillis::AdvanceMs(750U);
    coordinator.Update();
    coordinator.UpdateLegalDestinationsMask();
    uint64_t guidedDestinations = 0U;
    const bool guidedMoveLegal = engine.GetLegalDestinationsMask(51U, guidedDestinations);
    Check(guidedMoveLegal && (guidedDestinations & (1ULL << 43U)) != 0U,
          "guided imported d2 pawn has legal d3 destination");
    stateMachine.HandleSensorChange(51U, false);
    coordinator.Update();
    coordinator.UpdateLegalDestinationsMask();
    Check(coordinator.GetGameClock().IsRunning(),
          "guided position starts its fresh clock at first legal pickup");
    stateMachine.HandleSensorChange(43U, true);
    coordinator.Update();
    fxe::ManualMillis::AdvanceMs(11U);
    stateMachine.Tick();
    coordinator.Update();
    fxe::ManualMillis::AdvanceMs(11U);
    coordinator.Update();

    const auto afterFirstMove = coordinator.GetGameHistoryPersistenceState();
    Check(afterFirstMove.gameId == replacementHistory.gameId &&
              afterFirstMove.currentPly == 1U &&
              !strcmp(coordinator.GetAuthoritativeFen(),
                      "8/8/8/8/8/3P4/8/4K2k b - - 0 1") &&
              !coordinator.HasClockTerminalOutcome() &&
              coordinator.GetGameClock().IsRunning() &&
              coordinator.GetGameClock().GetActiveSide() ==
                  runtime::ClockSide::Black &&
              coordinator.GetGameClock().GetRemainingMs(
                  runtime::ClockSide::Black) < 60000U &&
              !coordinator.GetGameClock().HasTimedOut() &&
              !coordinator.GetEngineDerivedState().inDraw,
          "guided replacement commits d2-d3 and starts Black's clock");
    Check(settings.SaveNow(),
          "guided replacement persists the new position and fresh clock");
    modules::GamePersistenceState persisted;
    Check(modules::ReadGamePersistenceState(settings.Doc(), persisted) &&
              !persisted.clockState.clock.timedOut &&
              persisted.gameHistory.gameId == replacementHistory.gameId &&
              persisted.gameHistory.currentPly == 1U &&
              persisted.clockState.clock.running &&
              persisted.clockState.clock.activeSide == runtime::ClockSide::Black,
          "guided durable state contains the move and running Black clock");
}
void DurabilityAndAdmission() {
    Harness h("/private/tmp/litch-guided-async.json");
    Init(h);
    h.coordinator.SetReplacementAdmissionCallback(
        [](void*, const modules::GameHistoryPersistenceState&,
           modules::GamePersistenceCoordinator::ReplacementKind) {
            return modules::ControlCoordinatorResult::ArchiveRequired;
        },
        nullptr);
    auto b = Request(h, TARGET, 300);
    const auto cancels = h.engine.cancelThinkCalls;
    Check(!h.coordinator.PrepareGuidedResume(b.data(), b.size()),
          "unarchived current line refuses replacement");
    Check(h.engine.cancelThinkCalls == cancels && !h.coordinator.GuidedResumeActive(),
          "archive refusal never freezes active game");
    h.coordinator.SetReplacementAdmissionCallback(nullptr, nullptr);
    Check(h.coordinator.PrepareGuidedResume(b.data(), b.size()), "archive then retry");
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> queued;
    h.settings.SetAsyncSaveRequestCallback([&queued](const JsonDocument& doc) {
        queued.set(doc);
        return true;
    });
    Check(h.coordinator.CommandGuidedResume(300, Operation::Begin, false) == Reason::None,
          "async begin queued");
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving), "queue acceptance is not durable success");
    StaticJsonDocument<128> stale;
    auto marker = stale[modules::guided_resume::HOLD_KEY].to<JsonArray>();
    marker.add(299);
    marker.add(2);
    marker.add(false);
    marker.add(99);
    h.coordinator.OnDurableGuidedSnapshot(stale);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving), "old durable receipt cannot release setup");
    h.coordinator.OnDurableGuidedSnapshot(queued);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup), "exact saved document releases setup");
    Check(h.coordinator.RequestControlNewGame(1) == modules::ControlCoordinatorResult::Busy,
          "normal NewGame cannot queue behind hold");
}
void LateCanceledUpload() {
    Harness h("/private/tmp/litch-guided-late.json");
    Init(h);
    auto b = Request(h, TARGET, 400);
    Check(h.coordinator.CommandGuidedResume(400, Operation::Cancel, false) == Reason::None,
          "cancel uncertain idle request");
    Check(!h.coordinator.PrepareGuidedResume(b.data(), b.size()),
          "late canceled upload cannot prepare");
    Check(!h.coordinator.PrepareGuidedResume(b.data(), b.size()),
          "rejection reason cannot make retired ID reusable");
}
void TerminalDuckRoot() {
    Harness h("/private/tmp/litch-guided-terminal.json");
    Init(h);
    const char* fen = "8/8/8/8/8/8/8/4K3 b - - 0 42";
    auto b = Request(h, fen, 500, true);
    Check(h.coordinator.PrepareGuidedResume(b.data(), b.size()),
          "captured-king Duck root prepares");
    Check(h.coordinator.CommandGuidedResume(500, Operation::Begin, false) == Reason::None,
          "terminal begin");
    Update(h);
    h.stateMachine.HandleBoardObservation(~0ULL, (1ULL << 60) | (1ULL << 24), fxe::Millis(), 21);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(500, Operation::Commit, true) == Reason::None,
          "terminal commit");
    Update(h);
    Check(h.coordinator.GetVariantOutcome().reason == modules::VariantOutcomeReason::KingCaptured,
          "terminal Duck outcome derives from missing king");
    modules::GamePersistenceState saved;
    Check(modules::ReadGamePersistenceState(h.settings.Doc(), saved),
          "terminal branch snapshot reads");
    modules::game_history::GameHistorySnapshotReader reader(saved);
    modules::game_history::GameHistoryCaptureSnapshot capture;
    Check(reader.Build(capture) && capture.basePly == 0 && capture.transitionCount == 0,
          "terminal branch does not invent capture history");
    const auto original = h.coordinator.GetGameHistoryPersistenceState();
    h.stateMachine.HandleBoardObservation(~0ULL, 0U, fxe::Millis(), 22U);
    PhysicalToggle(h);
    Check(PhaseOf(h) == uint8_t(Phase::Craft) && h.coordinator.Litchcraft().IsActive(),
          "a completed game with an empty physical board visits artwork");
    PhysicalToggle(h);
    h.stateMachine.HandleBoardObservation(~0ULL, (1ULL << 60) | (1ULL << 24), fxe::Millis(), 99U);
    fxe::ManualMillis::AdvanceMs(350U);
    h.coordinator.ObserveFreshAcceptedBoardScan((1ULL << 60) | (1ULL << 24));
    Update(h);
    const auto restored = h.coordinator.GetGameHistoryPersistenceState();
    Check(PhaseOf(h) == uint8_t(Phase::Idle) && restored.gameId == original.gameId &&
              restored.lineRevision == original.lineRevision && !h.coordinator.GetGameClock().IsRunning() &&
              h.coordinator.GetVariantOutcome().reason == modules::VariantOutcomeReason::KingCaptured,
          "restoring the terminal position preserves the result, history and stopped clock");
}
bool KnightDuckTurn(Harness& h, uint64_t& occupancy, uint16_t turn) {
    const uint8_t from[] = {62, 6, 45, 21};
    const uint8_t to[] = {45, 21, 62, 6};
    const uint8_t cycle = turn % 4;
    const uint8_t duckFrom = (turn % 2) ? 25 : 24;
    const uint8_t duckTo = (turn % 2) ? 24 : 25;
    auto observe = [&](uint8_t square, bool present) {
        if (present)
            occupancy |= UINT64_C(1) << square;
        else
            occupancy &= ~(UINT64_C(1) << square);
        duck_coordinator_test::Observe(h.stateMachine, UINT64_C(1) << square, occupancy);
    };
    observe(from[cycle], false);
    h.coordinator.UpdateLegalDestinationsMask();
    observe(to[cycle], true);
    uint32_t elapsed = 0, duration = 0;
    if (h.stateMachine.TryGetSettleElapsedAndDurationMs(elapsed, duration)) {
        fxe::ManualMillis::AdvanceMs(duration - elapsed);
    }
    h.stateMachine.Tick();
    h.coordinator.Update();
    if (h.coordinator.GetDuckTurnPhase() != modules::DuckTurnPhase::DuckRelocation)
        return false;
    observe(duckFrom, false);
    observe(duckTo, true);
    h.coordinator.Update();
    return h.coordinator.GetDuckTurnPhase() == modules::DuckTurnPhase::ChessMove &&
           h.coordinator.GetDuckSquare() == duckTo;
}
void ImportedCounterBoundaries() {
    const char* paths[] = {"/private/tmp/litch-guided-rolling.json",
                           "/private/tmp/litch-guided-max.json"};
    const char* roots[] = {"6nk/8/8/8/8/8/8/6NK w - - 37 42",
                           "6nk/8/8/8/8/8/8/6NK w - - 4294967295 4294967295"};
    const char* expected[] = {"6nk/8/8/8/8/5N2/8/7K b - - 166 106",
                              "7k/8/5n2/8/8/5N2/8/7K w - - 4294967295 4294967295"};
    for (unsigned n = 0; n < 2; ++n) {
        Harness h(paths[n]);
        Init(h);
        auto wire = Request(h, roots[n], 600 + n, true);
        Check(h.coordinator.PrepareGuidedResume(wire.data(), wire.size()),
              "full uint32 root accepted");
        Check(h.coordinator.CommandGuidedResume(600 + n, Operation::Begin, false) == Reason::None,
              "counter begin");
        Update(h);
        uint64_t occupancy = duck_coordinator_test::FenOccupancy(roots[n]) | (UINT64_C(1) << 24);
        h.stateMachine.HandleBoardObservation(~0ULL, occupancy, fxe::Millis(), 50);
        Update(h);
        Check(h.coordinator.CommandGuidedResume(600 + n, Operation::Commit, true) == Reason::None,
              "counter commit");
        Update(h);
        fxe::ManualMillis::AdvanceMs(20);
        Update(h);
        for (uint16_t turn = 0; turn < (n ? 2 : 129); ++turn) {
            if (!KnightDuckTurn(h, occupancy, turn)) {
                std::printf("counter fixture=%u turn=%u placement=%u phase=%u\n", n, turn,
                            h.stateMachine.IsPlacementModeActive(),
                            unsigned(h.coordinator.GetDuckTurnPhase()));
                Check(false, "real compound turns cross imported counter boundary");
                return;
            }
        }
        Check(!strcmp(h.coordinator.GetHomePresentationFen(), expected[n]),
              "rolled/saturated exact counters");
        Check(h.settings.SaveNow(), "save rolling branch");
        modules::GamePersistenceState saved;
        Check(modules::ReadGamePersistenceState(h.settings.Doc(), saved), "read rolling branch");
        if (!n) {
            Check(h.coordinator.GetUndoHistoryMoveCount() == 128,
                  "bounded Undo rolls one full ply");
            Check(!strcmp(saved.undoBaseFen.CStr(), "6nk/8/8/8/8/5N2/8/7K b - - 38 42"),
                  "rolled root carries discarded quiet halfmove");
        }
        Harness reboot(paths[n], false);
        Check(reboot.LoadExisting(), "reload rolling/counter-limit branch");
        Check(!strcmp(reboot.coordinator.GetHomePresentationFen(), expected[n]),
              "reboot keeps rolling/saturated counters");
        const auto identity = reboot.coordinator.GetGameHistoryPersistenceState().gameId;
        Check(reboot.coordinator.CommandGuidedResume(600 + n, Operation::Commit, true) ==
                  Reason::None,
              "durable commit replay harmless after later moves");
        Check(identity == reboot.coordinator.GetGameHistoryPersistenceState().gameId,
              "terminal request cannot allocate another game");
        Check(reboot.coordinator.CommandGuidedResume(600 + n, Operation::Craft, false) ==
                  Reason::Stale,
              "terminal request cannot begin Craft again");
    }
}
void SaveGenerationExhaustion() {
    const char* path = "/private/tmp/litch-guided-generation.json";
    Harness h(path);
    Init(h);
    auto marker = h.settings.Doc()[modules::guided_resume::HOLD_KEY].to<JsonArray>();
    marker.add(800);
    marker.add(static_cast<uint8_t>(Phase::Idle));
    marker.add(false);
    marker.add(UINT32_MAX - 1U);
    Check(h.settings.SaveNow(), "seed last available transaction generation");
    Harness restored(path, false);
    restored.coordinator.SetGameHistoryIdentityGenerator(Identity, nullptr);
    Check(restored.LoadExisting(), "load generation boundary");
    restored.stateMachine.ApplyPhysicalOccupancySnapshot(duck_coordinator_test::INITIAL_OCCUPANCY);
    const auto before = restored.coordinator.GetGameHistoryPersistenceState().gameId;
    auto wire = Request(restored, TARGET, 801);
    Check(restored.coordinator.PrepareGuidedResume(wire.data(), wire.size()),
          "prepare before generation exhaustion");
    Check(restored.coordinator.CommandGuidedResume(801, Operation::Begin, false) == Reason::None,
          "last generation can save held old game");
    Update(restored);
    restored.stateMachine.HandleBoardObservation(~0ULL, duck_coordinator_test::FenOccupancy(TARGET),
                                                 fxe::Millis(), 70);
    Update(restored);
    Check(restored.coordinator.CommandGuidedResume(801, Operation::Commit, true) == Reason::Storage,
          "generation exhaustion refuses before replacing old game");
    Update(restored);
    Check(PhaseOf(restored) == uint8_t(Phase::Setup) &&
              restored.coordinator.GetGameHistoryPersistenceState().gameId == before &&
              !strcmp(restored.engine.Fen(), modules::INITIAL_FEN),
          "old durable receipt cannot acknowledge an unsaved branch");
}
void DelayedStorageFailure() {
    Harness h("/private/tmp/litch-guided-retry.json");
    Init(h);
    auto wire = Request(h, TARGET, 700);
    Check(h.coordinator.PrepareGuidedResume(wire.data(), wire.size()), "retry prepare");
    using Admission = modules::SettingsStore::AsyncSaveAdmission;
    Admission admission = Admission::Deferred;
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> queued;
    h.settings.SetAsyncSaveAdmissionCallback([&](const JsonDocument& doc) {
        if (admission == Admission::Accepted)
            queued.set(doc);
        return admission;
    });
    Check(h.coordinator.CommandGuidedResume(700, Operation::Begin, false) == Reason::None,
          "deferred save retains admitted begin");
    for (unsigned i = 0; i < 3; ++i) {
        fxe::ManualMillis::AdvanceMs(150);
        h.settings.Update();
        Update(h);
    }
    Check(PhaseOf(h) == uint8_t(Phase::Saving) && h.coordinator.GuidedResumeActive(),
          "deferred saves hold input");
    admission = Admission::Rejected;
    Check(!h.settings.SaveNow(), "queue rejection recorded");
    admission = Admission::Accepted;
    Check(h.settings.SaveNow(), "retry eventually accepted");
    h.settings.ReportAsyncSaveFailure(fxe::SettingsStoreError::WriteFailed,
                                      modules::SettingsStore::StorageFailureEvidence::Confirmed);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving) &&
              h.coordinator.GuidedResumeState()[5] == uint8_t(Reason::Storage),
          "late writer failure cannot release setup");
    h.settings.ReportAsyncSaveSuccess(100, 1);
    h.coordinator.OnDurableGuidedSnapshot(queued);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup), "actual retry receipt releases setup");
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> old;
    old.set(queued);
    h.stateMachine.HandleBoardObservation(~0ULL, duck_coordinator_test::FenOccupancy(TARGET),
                                          fxe::Millis(), 60);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(700, Operation::Commit, true) == Reason::None,
          "commit queues newer generation");
    Check(PhaseOf(h) == uint8_t(Phase::Saving), "commit waits for real durable callback");
    h.coordinator.OnDurableGuidedSnapshot(queued);
    h.coordinator.OnDurableGuidedSnapshot(old);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Committed),
          "older late receipt cannot erase newer durable acknowledgement");
}
void StaleAndDuck() {
    Harness h("/private/tmp/litch-guided-duck.json");
    Init(h);
    auto b = Request(h, modules::INITIAL_FEN, 200, true);
    auto stale = b;
    stale[23]++;
    Check(!h.coordinator.PrepareGuidedResume(stale.data(), stale.size()), "stale base refused");
    Check(h.coordinator.PrepareGuidedResume(b.data(), b.size()), "duck prepare");
    Check(h.coordinator.CommandGuidedResume(200, Operation::Begin, false) == Reason::None,
          "duck begin");
    Update(h);
    Harness reboot("/private/tmp/litch-guided-duck.json", false);
    reboot.coordinator.SetGameHistoryIdentityGenerator(Identity, nullptr);
    Check(reboot.LoadExisting(), "reload staged transaction");
    Check(PhaseOf(reboot) == uint8_t(Phase::Reconcile), "reboot retains old game held");
    Check(!strcmp(reboot.engine.Fen(), modules::INITIAL_FEN), "uncommitted target not replayed");
    h.stateMachine.HandleBoardObservation(
        ~0ULL, duck_coordinator_test::INITIAL_OCCUPANCY | (1ULL << 24), fxe::Millis(), 20);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(200, Operation::Commit, true) == Reason::None,
          "duck commit");
    Update(h);
    Check(h.coordinator.IsDuckGame(), "duck variant retained");
}

void AutomaticPlacementAfterExplicitBegin() {
    Harness h("/private/tmp/litch-guided-automatic-setup.json");
    Init(h);
    constexpr auto occupancy = duck_coordinator_test::INITIAL_OCCUPANCY;
    auto wire = Request(h, modules::INITIAL_FEN, 711);
    const auto before = h.coordinator.GetGameHistoryPersistenceState();
    const auto state = h.coordinator.GuidedResumeState();
    const auto revision = h.coordinator.GuidedResumeRevision();
    Check(modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 1) &&
              modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 4) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 5) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 6) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 7) &&
              h.coordinator.CommandGuidedResume(0, Operation::Probe, 4) == Reason::None &&
              modules::guided_resume::ValidCommand(uint8_t(Operation::Begin), 1) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Return), 1) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Begin), 2) &&
              h.coordinator.CommandGuidedResume(0, Operation::Probe, true) == Reason::None &&
              state == h.coordinator.GuidedResumeState() && revision == h.coordinator.GuidedResumeRevision(),
          "the automatic-placement probe is read-only and unrelated flags stay reserved");
    Check(h.coordinator.PrepareGuidedResume(wire.data(), wire.size()), "prepare automatic setup");
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Prepared), "matching occupancy cannot begin a prepared import");
    Check(h.coordinator.CommandGuidedResume(711, Operation::Begin, true) == Reason::None,
          "explicit Begin authorizes automatic setup");
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup) && !(h.coordinator.GuidedResumeState()[6] & 2U),
          "durable automatic Setup waits for a physical scan without prompting for identity");
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy ^ 1U);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup), "a mismatched fresh scan cannot use cached placement");
    runtime::RuntimeHealthSnapshot health;
    health.advice.clocksAllowed = false;
    h.coordinator.SetRuntimeHealthSnapshot(health);
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy);
    Check(!h.coordinator.GuidedPlacementNeedsScan() && PhaseOf(h) == uint8_t(Phase::Setup),
          "an unhealthy board cannot automatically accept the position");
    health.advice.clocksAllowed = true;
    h.coordinator.SetRuntimeHealthSnapshot(health);
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> queued;
    h.settings.SetAsyncSaveRequestCallback([&queued](const JsonDocument& doc) {
        queued.set(doc);
        return true;
    });
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy);
    Update(h);
    const auto branch = h.coordinator.GetGameHistoryPersistenceState();
    Check(PhaseOf(h) == uint8_t(Phase::Saving), "automatic Setup keeps input held until its exact receipt");
    h.stateMachine.HandleBoardObservation(1U, occupancy ^ 1U, fxe::Millis(), 31);
    h.coordinator.OnDurableGuidedSnapshot(queued);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving), "a lift during storage waits for the corrected position");
    h.stateMachine.HandleBoardObservation(1U, occupancy, fxe::Millis(), 32);
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Committed) && branch.gameId != before.gameId &&
              branch.currentPly == 0 && branch.lineRevision == 1,
          "a fresh unchanged matched scan commits the explicitly begun branch without another command");
    h.coordinator.ObserveFreshAcceptedBoardScan(occupancy);
    Update(h);
    Check(h.coordinator.CommandGuidedResume(711, Operation::Begin, true) == Reason::None &&
              h.coordinator.GetGameHistoryPersistenceState().gameId == branch.gameId,
          "repeated matching samples cannot create a second branch");
}

void ColdBootDuringHeldDuckTurn() {
    constexpr char path[] = "/private/tmp/litch-guided-boot-duck-turn.json";
    constexpr uint64_t duck = UINT64_C(1) << 24;
    constexpr uint64_t e2 = UINT64_C(1) << 52, e4 = UINT64_C(1) << 36;
    const uint64_t opening = duck_coordinator_test::INITIAL_OCCUPANCY | duck;
    const uint64_t staged = (opening & ~e2) | e4;
    Harness live(path);
    Init(live);
    live.stateMachine.ApplyPhysicalOccupancySnapshot(opening);
    fxe::ManualMillis::AdvanceMs(200);
    Update(live);
    duck_coordinator_test::Observe(live.stateMachine, e2, opening & ~e2);
    live.coordinator.UpdateLegalDestinationsMask();
    duck_coordinator_test::Observe(live.stateMachine, e4, staged);
    fxe::ManualMillis::AdvanceMs(10);
    live.stateMachine.Tick();
    live.coordinator.Update();
    Check(live.coordinator.GetDuckTurnPhase() == modules::DuckTurnPhase::DuckRelocation,
          "the human chess move is staged before suspending the Duck turn");
    Check(live.coordinator.CommandGuidedResume(501, Operation::Craft, false) == Reason::None,
          "suspend the staged Duck turn");
    Update(live);
    Check(live.settings.SaveNow(), "save the held Duck turn");

    Harness restored(path, false);
    Check(restored.LoadExisting() && PhaseOf(restored) == uint8_t(Phase::Reconcile),
          "cold boot restores the held Duck turn");
    const auto id = restored.coordinator.GetGameHistoryPersistenceState().gameId;
    restored.coordinator.CancelSetupPresentationEvents();
    const auto phase = restored.stateMachine.GetChessInteractionModel().phase;
    Check(phase.tag == runtime::ChessInteractionPhase::DuckRelocation &&
              phase.plan.progress.relocationsLiftedMask == 0,
          "the saved neutral piece still awaits its original pickup");
    const uint64_t onBoot = staged & ~duck;
    restored.stateMachine.ApplyPhysicalOccupancySnapshot(onBoot);
    if (!restored.stateMachine.IsPhysicalOccupancyConsistentWithInteraction() &&
        !restored.coordinator.ShouldDeferInitialPlacementForVariantDetection(onBoot))
        (void)restored.stateMachine.ForceEnterPlacementMode();
    Update(restored);
    const auto observed = restored.stateMachine.GetChessInteractionModel().phase;
    Check(observed.tag == phase.tag && observed.selectedSquare == phase.selectedSquare &&
              observed.plan.progress.relocationsLiftedMask == phase.plan.progress.relocationsLiftedMask &&
              restored.stateMachine.GetPlacementMissingMask() == duck,
          "the first boot scan guides the missing Duck without taking its pickup for the saved turn");
    duck_coordinator_test::Observe(restored.stateMachine, duck, staged);
    restored.coordinator.ObserveFreshAcceptedBoardScan(staged);
    Update(restored);
    Check(PhaseOf(restored) == uint8_t(Phase::Idle),
          "the restored Duck half-turn resumes on its matched scan without confirmation");
    modules::SetupPresentationEvent ready;
    Check(restored.coordinator.TryTakeSetupPresentationEvent(ready) &&
              ready == modules::SetupPresentationEvent::Ready,
          "durable held return emits the normal setup-complete event");
    restored.coordinator.CommandGuidedResume(501, Operation::ConfirmReturn, true);
    restored.coordinator.ObserveFreshAcceptedBoardScan(staged);
    Update(restored);
    Check(!restored.coordinator.TryTakeSetupPresentationEvent(ready),
          "late confirmation and stationary scans cannot replay the ready animation");
    duck_coordinator_test::Observe(restored.stateMachine, duck, onBoot);
    const uint64_t destination = UINT64_C(1) << 25;
    duck_coordinator_test::Observe(restored.stateMachine, destination, onBoot | destination);
    Update(restored);
    Check(restored.coordinator.GetDuckTurnPhase() == modules::DuckTurnPhase::ChessMove &&
              restored.coordinator.GetDuckSquare() == 25 &&
              restored.coordinator.GetGameHistoryPersistenceState().gameId == id &&
              restored.coordinator.GetUndoHistoryMoveCount() == 1,
          "a real subsequent Duck placement completes the original compound move once");
}
void DiscardRebootedHold() {
    constexpr char path[] = "/private/tmp/litch-guided-discard-held.json";
    constexpr uint32_t hold = 720;
    constexpr auto discard = static_cast<Operation>(7);
    Harness original(path);
    Init(original);
    auto branch = Request(original, TARGET, 719);
    Check(original.coordinator.PrepareGuidedResume(branch.data(), branch.size()) &&
          original.coordinator.CommandGuidedResume(719, Operation::Begin, false) == Reason::None,
          "prepare a noninitial game to suspend");
    Update(original);
    original.stateMachine.HandleBoardObservation(~0ULL, duck_coordinator_test::FenOccupancy(TARGET),
                                                fxe::Millis(), 91);
    Check(original.coordinator.CommandGuidedResume(719, Operation::Commit, true) == Reason::None,
          "install noninitial game");
    Update(original);
    original.settings.Doc()["P1_PIECE_WHEEL"] = 83;
    Check(original.coordinator.CommandGuidedResume(hold, Operation::Craft, false) == Reason::None,
          "suspend current game with its own hold id");
    Update(original);
    const auto old = original.coordinator.GetGameHistoryPersistenceState().gameId;
    Harness h(path, false);
    h.coordinator.SetGameHistoryIdentityGenerator(Identity);
    Check(h.LoadExisting() && PhaseOf(h) == uint8_t(Phase::Reconcile) &&
          !strcmp(h.engine.Fen(), TARGET), "reboot restores the previously held position");
    h.stateMachine.ApplyPhysicalOccupancySnapshot(UINT64_C(1));
    Check(h.coordinator.CommandGuidedResume(hold, discard, false) == Reason::None &&
          h.coordinator.CommandGuidedResume(hold + 1U, discard, true) == Reason::Stale &&
          h.coordinator.CommandGuidedResume(hold, discard, true) == Reason::Mismatch,
          "capability is read-only; wrong hold or occupied sensors cannot discard");
    h.stateMachine.ApplyPhysicalOccupancySnapshot(0);
    h.coordinator.CommandGuidedResume(hold, discard, false);
    Check(h.coordinator.GetGameHistoryPersistenceState().gameId == old &&
          PhaseOf(h) == uint8_t(Phase::Reconcile), "empty-board probe keeps same game and phase");
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> queued;
    unsigned writes = 0;
    h.settings.SetAsyncSaveRequestCallback([&](const JsonDocument& doc) {
        ++writes;
        return queued.set(doc);
    });
    Check(h.coordinator.CommandGuidedResume(hold, discard, true) == Reason::None,
          "authorize a fresh physical sample");
    h.coordinator.ObserveFreshAcceptedBoardScan(UINT64_C(1));
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Reconcile) && writes == 0 &&
          h.coordinator.GetGameHistoryPersistenceState().gameId == old,
          "a piece arriving at the post-confirm scan cancels discard before any write");
    Check(h.coordinator.CommandGuidedResume(hold, discard, true) == Reason::None &&
          h.coordinator.CommandGuidedResume(hold, discard, true) == Reason::None,
          "one confirmed discard with lost reply accepts the same request twice");
    h.coordinator.ObserveFreshAcceptedBoardScan(0);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving) && writes == 1 &&
          h.coordinator.GetGameHistoryPersistenceState().gameId == old &&
          !strcmp(h.engine.Fen(), TARGET) && !h.coordinator.CanEnterLitchcraft(),
          "one candidate write holds original gameplay until its storage receipt");
    StaticJsonDocument<fxe::SETTINGS_STORE_JSON_CAPACITY> other;
    other.set(queued);
    other[modules::guided_resume::HOLD_KEY][0] = hold + 1;
    h.coordinator.OnDurableGuidedSnapshot(other);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving) &&
          h.coordinator.GetGameHistoryPersistenceState().gameId == old,
          "a receipt for another hold cannot publish the staged game even at the same generation");
    h.settings.ReportAsyncSaveFailure(fxe::SettingsStoreError::WriteFailed,
                                      modules::SettingsStore::StorageFailureEvidence::Confirmed);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Saving) &&
          h.coordinator.GuidedResumeState()[5] == uint8_t(Reason::Storage) &&
          h.coordinator.GetGameHistoryPersistenceState().gameId == old,
          "a terminal write failure cannot release or replace the held runtime");
    Harness powerLoss(path, false);
    Check(powerLoss.LoadExisting() && PhaseOf(powerLoss) == uint8_t(Phase::Reconcile) &&
          powerLoss.coordinator.GetGameHistoryPersistenceState().gameId == old &&
          !strcmp(powerLoss.engine.Fen(), TARGET), "power loss before commit keeps old game and hold");
    h.settings.SetAsyncSaveRequestCallback(nullptr);
    h.settings.ReportAsyncSaveSuccess(100, 1);
    Check(h.settings.SaveNow(), "store complete fresh candidate");
    h.coordinator.OnDurableGuidedSnapshot(queued);
    Update(h);
    const auto fresh = h.coordinator.GetGameHistoryPersistenceState();
    Check(PhaseOf(h) == uint8_t(Phase::Idle) && fresh.gameId != old &&
          fresh.currentPly == 0 && fresh.lineRevision == 1 && !fresh.captureIncomplete &&
          !strcmp(h.engine.Fen(), modules::INITIAL_FEN) && h.coordinator.GetUndoHistoryMoveCount() == 0 &&
          h.settings.Doc()["P1_PIECE_WHEEL"] == 83 && h.coordinator.CanEnterLitchcraft(),
          "durable confirmed discard creates exactly one new ordinary empty Setup");
    Harness after(path, false);
    after.coordinator.SetGameHistoryIdentityGenerator(Identity);
    Check(after.LoadExisting() && PhaseOf(after) == uint8_t(Phase::Idle) &&
          after.coordinator.CommandGuidedResume(hold, discard, false) == Reason::None &&
          after.coordinator.CommandGuidedResume(hold, discard, true) == Reason::None &&
          after.coordinator.GetGameHistoryPersistenceState().gameId == fresh.gameId,
          "after reboot the discarded hold has its own receipt and replay cannot reset again");
    after.stateMachine.ApplyPhysicalOccupancySnapshot(0);
    Check(after.coordinator.ResetEngine() &&
          after.coordinator.CommandGuidedResume(hold, discard, false) != Reason::None &&
          after.coordinator.CanEnterLitchcraft(), "ordinary unheld New Game remains independently eligible");
}

void DiscardAtCurrentPlacement() {
    Harness h("/private/tmp/litch-guided-new-game.json");
    Init(h);
    constexpr uint32_t id = 721U;
    constexpr auto op = Operation::DiscardHeldGame;
    constexpr uint64_t partial = 1U;
    const auto old = h.coordinator.GetGameHistoryPersistenceState().gameId;
    auto wire = Request(h, TARGET, id);
    Check(h.coordinator.PrepareGuidedResume(wire.data(), wire.size()) &&
              h.coordinator.CommandGuidedResume(id, Operation::Begin, false) == Reason::None,
          "hold a staged position with its own identity");
    Update(h);
    h.stateMachine.ApplyPhysicalOccupancySnapshot(partial);
    const auto revision = h.coordinator.GuidedResumeRevision();
    Check(modules::guided_resume::ValidCommand(uint8_t(op), 2) &&
              modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 2) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Probe), 3) &&
              h.coordinator.CommandGuidedResume(0, Operation::Probe, 2) == Reason::None &&
              modules::guided_resume::ValidCommand(uint8_t(op), 3) &&
              !modules::guided_resume::ValidCommand(uint8_t(op), 4) &&
              !modules::guided_resume::ValidCommand(uint8_t(Operation::Return), 3) &&
              h.coordinator.CommandGuidedResume(id, op, 2) == Reason::None &&
              h.coordinator.GuidedResumeRevision() == revision &&
              h.coordinator.CommandGuidedResume(id + 1U, op, 3) == Reason::Stale &&
              h.coordinator.CommandGuidedResume(id, op, 1) == Reason::Busy,
          "negotiation is read-only and scoped to the selected hold and operation");
    h.coordinator.SetReplacementAdmissionCallback(
        [](void*, const modules::GameHistoryPersistenceState&, modules::GamePersistenceCoordinator::ReplacementKind kind) {
            return kind == modules::GamePersistenceCoordinator::ReplacementKind::HeldNewGame
                ? modules::ControlCoordinatorResult::ArchiveRequired : modules::ControlCoordinatorResult::Applied;
        }, nullptr);
    Check(h.coordinator.CommandGuidedResume(id, op, 2) == Reason::ArchiveRequired &&
              h.coordinator.CommandGuidedResume(id, op, 3) == Reason::ArchiveRequired &&
              h.coordinator.GetGameHistoryPersistenceState().gameId == old && PhaseOf(h) == uint8_t(Phase::Setup),
          "the current line stays held until the archive owner admits replacement");
    h.coordinator.SetReplacementAdmissionCallback(nullptr, nullptr);
    Check(h.coordinator.CommandGuidedResume(id, op, 3) == Reason::None, "confirm current settled placement");
    h.coordinator.ObserveFreshAcceptedBoardScan(partial | 2U);
    Update(h);
    Check(PhaseOf(h) == uint8_t(Phase::Setup) && h.coordinator.GetGameHistoryPersistenceState().gameId == old &&
              h.coordinator.GetStagedGuidedPlacement() != nullptr,
          "a changed fresh scan cancels replacement and preserves the staged target");
    Check(h.coordinator.CommandGuidedResume(id, op, 3) == Reason::None, "reconfirm the same held position");
    h.coordinator.ObserveFreshAcceptedBoardScan(partial);
    Update(h);
    Update(h);
    const auto fresh = h.coordinator.GetGameHistoryPersistenceState().gameId;
    Check(PhaseOf(h) == uint8_t(Phase::Idle) && fresh != old &&
              h.stateMachine.GetPhysicalOccupancyMask() == partial &&
              h.coordinator.CommandGuidedResume(id, op, 2) == Reason::None &&
              h.coordinator.CommandGuidedResume(id, op, 3) == Reason::None &&
              h.coordinator.GetGameHistoryPersistenceState().gameId == fresh,
          "a stable partial setup yields one durable ordinary game and the same terminal receipt on replay");
}

void CraftWithPlayerTwoAtWhiteEnd() {
    Harness h("/private/tmp/litch-guided-p2.json");
    Init(h);
    h.settings.Doc()["GAME_FIRST_PLAYER"] = 2U;
    h.stateMachine.ApplyPhysicalOccupancySnapshot(UINT64_C(1) << 52);
    constexpr uint32_t id = 722;
    Check(h.coordinator.CommandGuidedResume(id, Operation::Craft, 0) == Reason::None,
          "pause with the second end selected");
    Update(h);
    auto& art = h.coordinator.Litchcraft();
    Check(art.IsActive() && art.Occupancy() == (UINT64_C(1) << 11),
          "the initial current mask uses the artwork's physical orientation");
    art.ObserveOccupancy(0);
    art.ObserveOccupancy(UINT64_C(1) << 8);
    Check(h.coordinator.CommandGuidedResume(id, Operation::Return, 0) == Reason::None &&
              h.stateMachine.GetPhysicalOccupancyMask() == (UINT64_C(1) << 55),
          "the first Play placement uses the same physical piece in chess orientation");
}
}  // namespace
int RunGuidedRealEngineTests();
int main() {
    fxe::ScopedMillisProviderOverride clock(&fxe::ManualMillisProvider);
    fxe::ManualMillis::SetNowMs(1000);
    ProvisionalHoldAdmission();
    StageCancelCommit();
    TimedOutDrawCanBeReplacedByGuidedPosition();
    StaleAndDuck();
    AutomaticPlacementAfterExplicitBegin();
    ColdBootDuringHeldDuckTurn();
    DiscardRebootedHold();
    DiscardAtCurrentPlacement();
    CraftWithPlayerTwoAtWhiteEnd();
    ClearedStagedPlacementToggles();
    DurabilityAndAdmission();
    LateCanceledUpload();
    TerminalDuckRoot();
    ImportedCounterBoundaries();
    DelayedStorageFailure();
    SaveGenerationExhaustion();
    failures += RunGuidedRealEngineTests();
    std::printf("guided resume failures=%d\n", failures);
    return failures ? 1 : 0;
}
