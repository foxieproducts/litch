#include "bounded_hint_engine.hpp"
#include <cstdio>
#include <cstring>

#include "foxie_embedded/millis.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/litch_max_engine.hpp"
#include "modules/move_confirm_setting.hpp"
#include "modules/settings_store.hpp"
#include "runtime/game_state_machine.hpp"
#include "runtime/interaction_dispatcher.hpp"

int RunPostSettleTakebackClockAndCastlingTests();
int RunPostSettleTakebackOrientationTests();
int RunPostSettleTakebackCpuQueueTests();
int RunPostSettleTakebackQueuedCpuTests();
int RunPostSettleTakebackQueuedQuietTests();
int RunPostSettleTakebackTerminalTests();

namespace {

int g_failures = 0;

void Check(const bool condition, const char* const message) {
    if (condition) {
        return;
    }
    std::printf("[FAIL] %s\n", message);
    ++g_failures;
}

runtime::GameStateMachineConfig MakeConfig() {
    runtime::GameStateMachineConfig config;
    config.settleDurationMs = 10U;
    config.cpuIdleDelayMs = 999999U;
    config.placementStableRequiredMs = 0U;
    return config;
}

void ApplyInstantMoveConfirmation(modules::SettingsStore& settings,
                                  runtime::GameStateMachine& stateMachine) {
    settings.Doc()["MOVE_CONFIRM"] = "no_settling";
    modules::move_confirm_setting::Apply(stateMachine, settings);
}

void DispatchObservation(runtime::InteractionDispatcher& dispatcher,
                         uint32_t& sequence,
                         const uint64_t before,
                         const uint64_t after) {
    dispatcher.DispatchBoardObservation(runtime::BoardObservationEvent{
        fxe::Millis(), sequence++, before ^ after, after});
}

void CommitQuietMove(runtime::GameStateMachine& stateMachine,
                     modules::GamePersistenceCoordinator& coordinator,
                     runtime::InteractionDispatcher& dispatcher,
                     uint32_t& sequence,
                     const uint8_t from,
                     const uint8_t to) {
    const uint64_t start = stateMachine.GetExpectedOccupancyMask();
    stateMachine.ApplyPhysicalOccupancySnapshot(start);
    const uint64_t lifted = start & ~(1ULL << from);
    DispatchObservation(dispatcher, sequence, start, lifted);
    const uint64_t placed = lifted | (1ULL << to);
    DispatchObservation(dispatcher, sequence, lifted, placed);
    fxe::ManualMillis::AdvanceMs(11U);
    dispatcher.DispatchTick(fxe::Millis());
    coordinator.Update();
}

void TestDefaultGraceAcceptsInverseBeforeOneSecond() {
    constexpr const char* path =
        "build/test_post_settle_takeback_grace.json";
    (void)std::remove(path);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "grace: settings load");
    ApplyInstantMoveConfirmation(settings, stateMachine);
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "grace: coordinator load");
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence = 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    Check(coordinator.GetUndoHistoryMoveCount() == 1U,
          "grace: forward move committed");
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    Check(stateMachine.GetPhysicalOccupancyMask() == forward,
          "grace: physical board matches committed move");

    fxe::ManualMillis::AdvanceMs(999U);
    const uint64_t lifted = forward & ~(1ULL << 44U);
    DispatchObservation(dispatcher, sequence, forward, lifted);

    Check(stateMachine.IsUndoPromptActive(),
          "grace: destination relift opens the semantic undo prompt");
    Check(coordinator.HasPendingUndoCommand(),
          "grace: inverse engine command waits behind prompt frame");
    Check(stateMachine.GetChessInteractionModel().phase.tag !=
              runtime::ChessInteractionPhase::Correction,
          "grace: immediate takeback never flashes invalid correction");

    coordinator.Update();
    const uint64_t restored = lifted | (1ULL << 52U);
    DispatchObservation(dispatcher, sequence, lifted, restored);
    coordinator.Update();

    char fen[160] = {};
    Check(engine.GetFen(fen, sizeof(fen)), "grace: read rewound FEN");
    Check(std::strcmp(
              fen,
              "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1") == 0,
          "grace: physical inverse rewinds the authoritative position");
    Check(coordinator.GetUndoHistoryMoveCount() == 0U,
          "grace: exact takeback consumes one history entry");
    Check(stateMachine.GetMovedSquaresMask() == 0ULL,
          "grace: exact takeback restores the pre-move setup lifecycle");
}

void TestReseatingPlayedSquareCancelsAutomaticTakeback() {
    const auto run = [](const char* const path,
                        const uint32_t startMs,
                        const bool acknowledgeUndoBeforeReseat,
                        const uint32_t elapsedBeforeLiftMs = 500U,
                        const uint32_t delayAfterLiftMs = 0U,
                        const bool expectGraceAfterReseat = true) {
        (void)std::remove(path);
        fxe::ManualMillis::SetNowMs(startMs);

        modules::SettingsStoreConfig settingsConfig;
        settingsConfig.path = path;
        settingsConfig.deferredSaveDelayMs = 999999U;
        runtime::GameStateMachine stateMachine(MakeConfig());
        modules::SettingsStore settings(settingsConfig);
        test_support::BoundedHintEngine engine;
        Check(settings.Load(), "reseat: settings load");
        ApplyInstantMoveConfirmation(settings, stateMachine);
        settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
        settings.Doc()["TIMER"] = 2U;
        modules::GamePersistenceCoordinator coordinator(
            settings, engine, stateMachine);
        Check(coordinator.LoadOrInitialize(), "reseat: coordinator load");
        stateMachine.ApplyPhysicalOccupancySnapshot(
            stateMachine.GetExpectedOccupancyMask());
        stateMachine.Tick();
        coordinator.Update();
        fxe::ManualMillis::AdvanceMs(750U);
        coordinator.Update();
        runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
        uint32_t sequence = 1U;

        CommitQuietMove(
            stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
        coordinator.Update();
        const runtime::GameClock& clock = coordinator.GetGameClock();
        const uint32_t forwardWhite = clock.GetRemainingMs(
            runtime::ClockSide::White);
        const uint32_t forwardBlack = clock.GetRemainingMs(
            runtime::ClockSide::Black);
        Check(clock.GetActiveSide() == runtime::ClockSide::Black,
              "reseat: e4 starts the opponent clock");
        char forwardFen[160] = {};
        Check(engine.GetFen(forwardFen, sizeof(forwardFen)),
              "reseat: capture committed FEN");
        const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
        fxe::ManualMillis::AdvanceMs(elapsedBeforeLiftMs);
        coordinator.Update();
        const uint32_t blackAfterThinking = clock.GetRemainingMs(
            runtime::ClockSide::Black);
        Check(blackAfterThinking < forwardBlack,
              "reseat: opponent time is consumed before the physical lift");

        const uint64_t lifted = forward & ~(1ULL << 36U);
        DispatchObservation(dispatcher, sequence, forward, lifted);
        Check(stateMachine.IsUndoPromptActive() &&
                  coordinator.HasPendingUndoCommand(),
              "reseat: e4 lift starts the automatic takeback");
        if (acknowledgeUndoBeforeReseat) {
            coordinator.Update();
            char rewoundFen[160] = {};
            Check(engine.GetFen(rewoundFen, sizeof(rewoundFen)) &&
                      std::strcmp(
                          rewoundFen,
                          "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1") == 0,
                  "reseat: coordinator update acknowledges the inverse");
        }
        if (delayAfterLiftMs != 0U) {
            fxe::ManualMillis::AdvanceMs(delayAfterLiftMs);
        }

        const uint64_t reseated = lifted | (1ULL << 36U);
        DispatchObservation(dispatcher, sequence, lifted, reseated);
        coordinator.Update();

        char finalFen[160] = {};
        Check(engine.GetFen(finalFen, sizeof(finalFen)) &&
                  std::strcmp(finalFen, forwardFen) == 0,
              acknowledgeUndoBeforeReseat
                  ? "reseat: post-ack e4 landing restores the committed move"
                  : "reseat: pre-ack e4 landing cancels the pending inverse");
        Check(coordinator.GetUndoHistoryMoveCount() == 1U &&
                  !stateMachine.IsUndoPromptActive() &&
                  !coordinator.HasPendingUndoCommand(),
              acknowledgeUndoBeforeReseat
                  ? "reseat: acknowledged inverse is canceled cleanly"
                  : "reseat: pending inverse is canceled cleanly");
        Check(stateMachine.GetPhysicalOccupancyMask() == forward &&
                  stateMachine.GetExpectedOccupancyMask() == forward &&
                  stateMachine.GetHumanIllegalMask() == 0ULL,
              "reseat: forward board is restored without correction residue");
        Check(clock.GetActiveSide() == runtime::ClockSide::Black &&
                  clock.GetRemainingMs(runtime::ClockSide::White) == forwardWhite &&
                  clock.GetRemainingMs(runtime::ClockSide::Black) ==
                      blackAfterThinking,
              "reseat: resume the consumed clock without adding another increment");
        const uint64_t nextLift = forward & ~(1ULL << 36U);
        DispatchObservation(dispatcher, sequence, forward, nextLift);
        Check(stateMachine.IsUndoPromptActive() == expectGraceAfterReseat &&
                  coordinator.HasPendingUndoCommand() ==
                      expectGraceAfterReseat,
              expectGraceAfterReseat
                  ? "reseat: original remaining grace admits a second takeback"
                  : "reseat: expired grace does not restart after reseat");
    };

    run("build/test_post_settle_reseat_before_ack.json", 51000U, false);
    run("build/test_post_settle_reseat_after_ack.json", 61000U, true);
    run("build/test_post_settle_reseat_expired.json", 71000U, true,
        4900U, 200U, false);
}

void TestExactDeadlineBelongsToOrdinaryMoveHandling() {
    constexpr const char* path =
        "build/test_post_settle_takeback_deadline.json";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(10000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "deadline: settings load");
    ApplyInstantMoveConfirmation(settings, stateMachine);
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "deadline: coordinator load");
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence = 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    fxe::ManualMillis::AdvanceMs(1000U);
    DispatchObservation(
        dispatcher, sequence, forward,
        forward & ~(1ULL << 44U));

    Check(!stateMachine.IsUndoPromptActive() &&
              !coordinator.HasPendingUndoCommand(),
          "deadline: exact grace boundary does not auto-undo");
    Check(coordinator.GetUndoHistoryMoveCount() == 1U,
          "deadline: ordinary input leaves history untouched");
}

void TestInverseAfterGraceWindowIsOrdinaryInput() {
    constexpr const char* path =
        "build/test_post_settle_takeback_after_deadline.json";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(15000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "after deadline: settings load");
    ApplyInstantMoveConfirmation(settings, stateMachine);
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "after deadline: coordinator load");
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence = 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    fxe::ManualMillis::AdvanceMs(1001U);
    DispatchObservation(
        dispatcher, sequence, forward,
        forward & ~(1ULL << 44U));

    Check(!stateMachine.IsUndoPromptActive() &&
              !coordinator.HasPendingUndoCommand(),
          "after deadline: instant move inverse is ordinary input");
    Check(coordinator.GetUndoHistoryMoveCount() == 1U,
          "after deadline: history remains committed");
}

void TestZeroSecondsDisablesAutomaticTakeback() {
    constexpr const char* path =
        "build/test_post_settle_takeback_disabled.json";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(20000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "disabled: settings load");
    ApplyInstantMoveConfirmation(settings, stateMachine);
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 0U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "disabled: coordinator load");
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence = 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    DispatchObservation(
        dispatcher, sequence, forward,
        forward & ~(1ULL << 44U));

    Check(!stateMachine.IsUndoPromptActive() &&
              !coordinator.HasPendingUndoCommand(),
          "disabled: immediate inverse remains ordinary board input");
    Check(coordinator.GetUndoHistoryMoveCount() == 1U,
          "disabled: setting zero leaves history untouched");
}

void TestTargetFirstCaptureWaitsForInverseEvidence() {
    constexpr const char* path =
        "build/test_post_settle_takeback_ambiguous.json";
    constexpr const char* fen =
        "k7/8/8/8/3p4/8/4P3/7K w - - 0 1";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(30000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "ambiguous: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 3U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "ambiguous: coordinator load");
    Check(coordinator.LoadExternalFen(fen), "ambiguous: fixture FEN load");
    stateMachine.ApplyPhysicalOccupancySnapshot(
        stateMachine.GetExpectedOccupancyMask());
    stateMachine.Tick();
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence =
        stateMachine.GetLastBoardObservationSequence() + 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    const uint64_t targetLifted = forward & ~(1ULL << 44U);
    DispatchObservation(
        dispatcher, sequence, forward, targetLifted);

    Check(!stateMachine.IsUndoPromptActive() &&
              stateMachine.GetChessInteractionModel().phase.tag ==
                  runtime::ChessInteractionPhase::CaptureStaged,
          "ambiguous: legal target-first capture remains discoverable");
    Check(!coordinator.HasPendingUndoCommand(),
          "ambiguous: target lift alone does not guess takeback intent");

    const uint64_t sourceRestored = targetLifted | (1ULL << 52U);
    DispatchObservation(
        dispatcher, sequence, targetLifted, sourceRestored);
    Check(stateMachine.IsUndoPromptActive() &&
              coordinator.HasPendingUndoCommand(),
          "ambiguous: old-source placement resolves to takeback");
    coordinator.Update();
    Check(coordinator.GetUndoHistoryMoveCount() == 0U,
          "ambiguous: resolved takeback rewinds history");
}

void TestDoubleStepTakebackSurvivesReturnPathSamples() {
    const auto run = [](const char* const path,
                        const bool split,
                        const uint32_t liftAtMs,
                        const uint32_t waitAfterLiftMs,
                        const bool expectsTakeback) {
        (void)std::remove(path);
        fxe::ManualMillis::SetNowMs(split ? 35000U : 33000U);

        modules::SettingsStoreConfig settingsConfig;
        settingsConfig.path = path;
        settingsConfig.deferredSaveDelayMs = 999999U;
        runtime::GameStateMachine stateMachine(MakeConfig());
        modules::SettingsStore settings(settingsConfig);
        test_support::BoundedHintEngine engine;
        Check(settings.Load(), "double-step return: settings load");
        settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
        modules::GamePersistenceCoordinator coordinator(
            settings, engine, stateMachine);
        Check(coordinator.LoadOrInitialize(),
              "double-step return: coordinator load");
        runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
        uint32_t sequence = 1U;

        CommitQuietMove(
            stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
        const uint64_t afterWhite = stateMachine.GetExpectedOccupancyMask();
        CommitQuietMove(
            stateMachine, coordinator, dispatcher, sequence, 11U, 27U);
        const uint32_t blackMoveCommittedAt = fxe::Millis();
        const uint64_t afterBlack = stateMachine.GetExpectedOccupancyMask();
        Check(coordinator.GetUndoHistoryMoveCount() == 2U,
              "double-step return: both forward plies committed");

        const uint32_t sinceCommit =
            fxe::Millis() - blackMoveCommittedAt;
        if (sinceCommit < liftAtMs) {
            fxe::ManualMillis::AdvanceMs(liftAtMs - sinceCommit);
        }
        // Black's d7-d5 is a legal target for the white e4 pawn. The sensed
        // return can report the d6 transit as its own placement before d7.
        const uint64_t d5Lifted = afterBlack & ~(1ULL << 27U);
        const uint64_t d6Occupied = d5Lifted | (1ULL << 19U);
        if (split) {
            DispatchObservation(
                dispatcher, sequence, afterBlack, d5Lifted);
            Check(stateMachine.GetChessInteractionModel().phase.tag ==
                      runtime::ChessInteractionPhase::CaptureStaged &&
                      coordinator.GetUndoHistoryMoveCount() == 2U,
                  "double-step return: target lift stays ambiguous");
            if (waitAfterLiftMs != 0U) {
                fxe::ManualMillis::AdvanceMs(waitAfterLiftMs);
                coordinator.Update();
            }
            DispatchObservation(
                dispatcher, sequence, d5Lifted, d6Occupied);
        } else {
            // Same accepted scan contains the target removal and midpoint
            // placement, as can happen when the sensor coalesces changes.
            DispatchObservation(
                dispatcher, sequence, afterBlack, d6Occupied);
        }
        Check(stateMachine.GetPhysicalOccupancyMask() == d6Occupied &&
                  stateMachine.GetChessInteractionModel().board.occupiedMask ==
                      d6Occupied &&
                  coordinator.GetUndoHistoryMoveCount() == 2U &&
                  !coordinator.HasPendingUndoCommand(),
              "double-step return: midpoint observation stays visible and never undoes alone");
        if (!expectsTakeback) {
            Check(!coordinator.HasPendingUndoCommand() &&
                      coordinator.GetUndoHistoryMoveCount() == 2U,
                  "double-step return: exact grace boundary stays ordinary input");
            return;
        }
        const uint64_t d7Occupied = d6Occupied & ~(1ULL << 19U) |
                                    (1ULL << 11U);
        DispatchObservation(
            dispatcher, sequence, d6Occupied, d7Occupied);
        coordinator.Update();

        Check(coordinator.GetUndoHistoryMoveCount() == 1U,
              split ? "double-step return: split midpoint return rewinds only d5"
                    : "double-step return: atomic midpoint return rewinds only d5");
        Check(stateMachine.GetExpectedOccupancyMask() == afterWhite &&
                  stateMachine.GetPhysicalOccupancyMask() == afterWhite,
              "double-step return: inverse restores exact e4 board");
        Check(stateMachine.GetHumanIllegalMask() == 0ULL,
              "double-step return: no stale illegal-square residue");
        char fen[160] = {};
        const bool fenOk = engine.GetFen(fen, sizeof(fen));
        Check(fenOk &&
                  std::strcmp(
                      fen,
                      "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1") == 0,
              "double-step return: exact authoritative FEN is retained");
    };

    run("build/test_post_settle_double_step_atomic.json", false,
        0U, 0U, true);
    run("build/test_post_settle_double_step_split.json", true,
        0U, 0U, true);
    run("build/test_post_settle_double_step_crosses_deadline.json", true,
        4900U, 600U, true);
    run("build/test_post_settle_double_step_deadline.json", true,
        5000U, 0U, false);
}

void TestSliderTakebackSurvivesMultipleRaySamples() {
    constexpr const char* path =
        "build/test_post_settle_slider_takeback_ray.json";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(37000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "slider return: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(),
          "slider return: coordinator load");
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence = 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 8U, 16U);
    const uint64_t beforeBishop = stateMachine.GetExpectedOccupancyMask();
    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 61U, 25U);
    Check(coordinator.GetUndoHistoryMoveCount() == 3U,
          "slider return: legal bishop move committed");

    const uint64_t afterBishop = stateMachine.GetExpectedOccupancyMask();
    DispatchObservation(
        dispatcher, sequence, afterBishop,
        afterBishop & ~(1ULL << 25U));
    Check(stateMachine.GetChessInteractionModel().phase.tag ==
              runtime::ChessInteractionPhase::CaptureStaged,
          "slider return: attacked bishop lift stays ambiguous");

    uint64_t occupied = afterBishop & ~(1ULL << 25U);
    for (const uint8_t square : {34U, 43U, 52U}) {
        const uint64_t next = occupied | (1ULL << square);
        DispatchObservation(dispatcher, sequence, occupied, next);
        occupied = next;
        Check(stateMachine.GetPhysicalOccupancyMask() == occupied &&
                  stateMachine.GetChessInteractionModel().board.occupiedMask ==
                      occupied &&
                  coordinator.GetUndoHistoryMoveCount() == 3U &&
                  !coordinator.HasPendingUndoCommand(),
              "slider return: each ray landing remains visible without early undo");
        const uint64_t lifted = occupied & ~(1ULL << square);
        DispatchObservation(dispatcher, sequence, occupied, lifted);
        occupied = lifted;
        Check(stateMachine.GetPhysicalOccupancyMask() == occupied &&
                  stateMachine.GetChessInteractionModel().board.occupiedMask ==
                      occupied &&
                  coordinator.GetUndoHistoryMoveCount() == 3U &&
                  !coordinator.HasPendingUndoCommand(),
              "slider return: each ray lift remains visible without early undo");
    }
    const uint64_t restored = occupied | (1ULL << 61U);
    DispatchObservation(dispatcher, sequence, occupied, restored);
    coordinator.Update();

    Check(coordinator.GetUndoHistoryMoveCount() == 2U,
          "slider return: exact f1 return rewinds only bishop move");
    Check(stateMachine.GetExpectedOccupancyMask() == beforeBishop &&
              stateMachine.GetPhysicalOccupancyMask() == beforeBishop,
          "slider return: exact board is restored");
    Check(stateMachine.GetHumanIllegalMask() == 0ULL,
          "slider return: no stale correction residue");
}

void TestWhiteDoubleStepTakebackSurvivesMidpoint() {
    constexpr const char* path =
        "build/test_post_settle_white_double_step_takeback.json";
    constexpr const char* startFen =
        "7k/8/8/3p4/8/8/4P3/K7 w - - 0 1";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(39000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "white double-step return: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(),
          "white double-step return: coordinator load");
    Check(coordinator.LoadExternalFen(startFen),
          "white double-step return: capture-ready FEN load");
    stateMachine.ApplyPhysicalOccupancySnapshot(
        stateMachine.GetExpectedOccupancyMask());
    stateMachine.Tick();
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence =
        stateMachine.GetLastBoardObservationSequence() + 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
    const uint64_t afterE4 = stateMachine.GetExpectedOccupancyMask();
    Check(stateMachine.GetChessInteractionModel().acknowledged
              .legalCaptureTargetsValid &&
              (stateMachine.GetChessInteractionModel().acknowledged
                   .legalCaptureTargetsMask & (1ULL << 36U)) != 0ULL,
          "white double-step return: black pawn can legally capture e4");

    const uint64_t e4Lifted = afterE4 & ~(1ULL << 36U);
    DispatchObservation(dispatcher, sequence, afterE4, e4Lifted);
    const uint64_t e3Occupied = e4Lifted | (1ULL << 44U);
    DispatchObservation(dispatcher, sequence, e4Lifted, e3Occupied);
    Check(stateMachine.GetPhysicalOccupancyMask() == e3Occupied &&
              stateMachine.GetChessInteractionModel().board.occupiedMask ==
                  e3Occupied &&
              coordinator.GetUndoHistoryMoveCount() == 1U &&
              !coordinator.HasPendingUndoCommand(),
          "white double-step return: e3 transit is visible without early undo");
    const uint64_t e3Lifted = e3Occupied & ~(1ULL << 44U);
    DispatchObservation(dispatcher, sequence, e3Occupied, e3Lifted);
    const uint64_t e2Restored = e3Lifted | (1ULL << 52U);
    DispatchObservation(dispatcher, sequence, e3Lifted, e2Restored);
    coordinator.Update();

    char restoredFen[160] = {};
    Check(engine.GetFen(restoredFen, sizeof(restoredFen)) &&
              std::strcmp(restoredFen, startFen) == 0 &&
              coordinator.GetUndoHistoryMoveCount() == 0U,
          "white double-step return: exact e2 inverse restores starting FEN");
    Check(stateMachine.GetPhysicalOccupancyMask() ==
              stateMachine.GetExpectedOccupancyMask() &&
              stateMachine.GetHumanIllegalMask() == 0ULL,
          "white double-step return: physical board has no illegal residue");
}

void TestTakebackCandidateRejectsOffPathAndExtraSquares() {
    const auto run = [](const char* const path, const bool extra) {
        (void)std::remove(path);
        fxe::ManualMillis::SetNowMs(extra ? 41000U : 40000U);
        modules::SettingsStoreConfig settingsConfig;
        settingsConfig.path = path;
        settingsConfig.deferredSaveDelayMs = 999999U;
        runtime::GameStateMachine stateMachine(MakeConfig());
        modules::SettingsStore settings(settingsConfig);
        test_support::BoundedHintEngine engine;
        Check(settings.Load(), "return guards: settings load");
        settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 5U;
        modules::GamePersistenceCoordinator coordinator(
            settings, engine, stateMachine);
        Check(coordinator.LoadOrInitialize(),
              "return guards: coordinator load");
        runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
        uint32_t sequence = 1U;

        CommitQuietMove(
            stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
        CommitQuietMove(
            stateMachine, coordinator, dispatcher, sequence, 11U, 27U);
        const uint64_t afterBlack = stateMachine.GetExpectedOccupancyMask();
        char expectedFen[160] = {};
        Check(engine.GetFen(expectedFen, sizeof(expectedFen)),
              "return guards: captured post-d5 FEN");
        const uint64_t d5Lifted = afterBlack & ~(1ULL << 27U);
        if (extra) {
            const uint64_t extraLanding = d5Lifted |
                                          (1ULL << 19U) |
                                          (1ULL << 18U);
            DispatchObservation(
                dispatcher, sequence, afterBlack, extraLanding);
            Check(!coordinator.HasPendingUndoCommand() &&
                      coordinator.GetUndoHistoryMoveCount() == 2U,
                  "return guards: extra square rejects compound midpoint candidate");
            return;
        }

        DispatchObservation(
            dispatcher, sequence, afterBlack, d5Lifted);
        const uint64_t offPath = d5Lifted | (1ULL << 18U);
        DispatchObservation(
            dispatcher, sequence, d5Lifted, offPath);
        Check(!coordinator.HasPendingUndoCommand() &&
                  coordinator.GetUndoHistoryMoveCount() == 2U,
              "return guards: off-path placement never chooses Undo");
        DispatchObservation(dispatcher, sequence, offPath, afterBlack);
        coordinator.Update();
        char fen[160] = {};
        Check(engine.GetFen(fen, sizeof(fen)) &&
                  std::strcmp(fen, expectedFen) == 0 &&
                  coordinator.GetUndoHistoryMoveCount() == 2U,
              "return guards: reseating the real position leaves history unchanged");
    };

    run("build/test_post_settle_return_off_path.json", false);
    run("build/test_post_settle_return_extra.json", true);
}

void TestTargetFirstCaptureWinsWhenMoverIsLifted() {
    constexpr const char* path =
        "build/test_post_settle_takeback_new_capture.json";
    constexpr const char* fen =
        "k7/8/8/8/3p4/8/4P3/7K w - - 0 1";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(40000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "new capture: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 3U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "new capture: coordinator load");
    Check(coordinator.LoadExternalFen(fen), "new capture: fixture FEN load");
    stateMachine.ApplyPhysicalOccupancySnapshot(
        stateMachine.GetExpectedOccupancyMask());
    stateMachine.Tick();
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence =
        stateMachine.GetLastBoardObservationSequence() + 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 44U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    const uint64_t targetLifted = forward & ~(1ULL << 44U);
    DispatchObservation(
        dispatcher, sequence, forward, targetLifted);
    const uint64_t moverLifted = targetLifted & ~(1ULL << 35U);
    DispatchObservation(
        dispatcher, sequence, targetLifted, moverLifted);

    const runtime::TaggedInteractionState& capture =
        stateMachine.GetChessInteractionModel().phase;
    Check(!stateMachine.IsUndoPromptActive() &&
              !coordinator.HasPendingUndoCommand(),
          "new capture: current mover pickup revokes grace candidate");
    Check(capture.plan.source ==
                  runtime::PhysicalTransitionSource::Human &&
              capture.plan.kind ==
                  runtime::PhysicalTransitionKind::Capture &&
              capture.plan.moveFrom == 35U && capture.plan.moveTo == 44U,
          "new capture: ordinary target-first capture keeps ownership");

    const uint64_t placed = moverLifted | (1ULL << 44U);
    DispatchObservation(dispatcher, sequence, moverLifted, placed);
    fxe::ManualMillis::AdvanceMs(11U);
    dispatcher.DispatchTick(fxe::Millis());
    coordinator.Update();
    Check(coordinator.GetUndoHistoryMoveCount() == 2U,
          "new capture: completed capture appends instead of rewinding");
}

void TestTargetFirstEnPassantRemainsOrdinaryCapture() {
    constexpr const char* path =
        "build/test_post_settle_takeback_en_passant.json";
    constexpr const char* fen =
        "k7/8/8/8/3p4/8/4P3/7K w - - 0 1";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(45000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "en passant: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 3U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(),
          "en passant: coordinator load");
    Check(coordinator.LoadExternalFen(fen),
          "en passant: fixture FEN load");
    stateMachine.ApplyPhysicalOccupancySnapshot(
        stateMachine.GetExpectedOccupancyMask());
    stateMachine.Tick();
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence =
        stateMachine.GetLastBoardObservationSequence() + 1U;

    CommitQuietMove(
        stateMachine, coordinator, dispatcher, sequence, 52U, 36U);
    const uint64_t forward = stateMachine.GetExpectedOccupancyMask();
    const uint64_t capturedPawnLifted = forward & ~(1ULL << 36U);
    DispatchObservation(
        dispatcher, sequence, forward, capturedPawnLifted);

    Check(!stateMachine.IsUndoPromptActive() &&
              !coordinator.HasPendingUndoCommand(),
          "en passant: captured-pawn-first input does not guess takeback");
    Check(stateMachine.GetChessInteractionModel().phase.tag ==
              runtime::ChessInteractionPhase::CaptureStaged,
          "en passant: captured-pawn-first input remains discoverable");

    const uint64_t moverLifted =
        capturedPawnLifted & ~(1ULL << 35U);
    DispatchObservation(
        dispatcher, sequence, capturedPawnLifted, moverLifted);
    const runtime::TaggedInteractionState& capture =
        stateMachine.GetChessInteractionModel().phase;
    Check(capture.plan.source ==
                  runtime::PhysicalTransitionSource::Human &&
              capture.plan.kind ==
                  runtime::PhysicalTransitionKind::EnPassant &&
              capture.plan.moveFrom == 35U && capture.plan.moveTo == 44U,
          "en passant: mover pickup resolves the ordinary compound capture");
}

void TestCaptureTakebackGuidesCapturedPieceRestoration() {
    constexpr const char* path =
        "build/test_post_settle_takeback_capture.json";
    constexpr const char* fen =
        "k7/8/8/8/8/3p4/4P3/7K w - - 0 1";
    (void)std::remove(path);
    fxe::ManualMillis::SetNowMs(50000U);

    modules::SettingsStoreConfig settingsConfig;
    settingsConfig.path = path;
    settingsConfig.deferredSaveDelayMs = 999999U;
    runtime::GameStateMachine stateMachine(MakeConfig());
    modules::SettingsStore settings(settingsConfig);
    test_support::BoundedHintEngine engine;
    Check(settings.Load(), "capture: settings load");
    settings.Doc()["TAKEBACK_GRACE_SECONDS"] = 3U;
    modules::GamePersistenceCoordinator coordinator(
        settings, engine, stateMachine);
    Check(coordinator.LoadOrInitialize(), "capture: coordinator load");
    Check(coordinator.LoadExternalFen(fen), "capture: fixture FEN load");
    char normalizedFen[160] = {};
    Check(engine.GetFen(normalizedFen, sizeof(normalizedFen)),
          "capture: normalized fixture FEN read");
    stateMachine.ApplyPhysicalOccupancySnapshot(
        stateMachine.GetExpectedOccupancyMask());
    stateMachine.Tick();
    runtime::InteractionDispatcher dispatcher(stateMachine, coordinator);
    uint32_t sequence =
        stateMachine.GetLastBoardObservationSequence() + 1U;

    const uint64_t start = stateMachine.GetExpectedOccupancyMask();
    const uint64_t bothLifted =
        start & ~(1ULL << 52U) & ~(1ULL << 43U);
    DispatchObservation(
        dispatcher, sequence, start, bothLifted);
    const uint64_t captured = bothLifted | (1ULL << 43U);
    DispatchObservation(
        dispatcher, sequence, bothLifted, captured);
    fxe::ManualMillis::AdvanceMs(11U);
    dispatcher.DispatchTick(fxe::Millis());
    coordinator.Update();
    Check(coordinator.GetUndoHistoryMoveCount() == 1U,
          "capture: forward capture committed");

    const uint64_t moverLifted = captured & ~(1ULL << 43U);
    DispatchObservation(
        dispatcher, sequence, captured, moverLifted);
    Check(stateMachine.IsUndoPromptActive(),
          "capture: destination relift opens takeback prompt");
    coordinator.Update();

    const uint64_t moverRestored = moverLifted | (1ULL << 52U);
    DispatchObservation(
        dispatcher, sequence, moverLifted, moverRestored);
    const runtime::TaggedInteractionState& awaitingRestore =
        stateMachine.GetChessInteractionModel().phase;
    Check(awaitingRestore.requiredAction ==
              runtime::RequiredPhysicalAction::RestoreCapture,
          "capture: board gently asks for the captured piece last");
    const uint64_t fullyRestored = moverRestored | (1ULL << 43U);
    DispatchObservation(
        dispatcher, sequence, moverRestored, fullyRestored);
    coordinator.Update();

    char restoredFen[160] = {};
    Check(engine.GetFen(restoredFen, sizeof(restoredFen)) &&
              std::strcmp(restoredFen, normalizedFen) == 0,
          "capture: exact inverse restores captured piece and FEN");
    Check(coordinator.GetUndoHistoryMoveCount() == 0U,
          "capture: exact inverse consumes capture history");
}

} // namespace

int main() {
    std::puts("[POST_SETTLE_TAKEBACK_GRACE] start");
    fxe::ScopedMillisProviderOverride millisGuard(
        &fxe::ManualMillisProvider);
    fxe::ManualMillis::SetNowMs(1000U);

    TestDefaultGraceAcceptsInverseBeforeOneSecond();
    TestReseatingPlayedSquareCancelsAutomaticTakeback();
    TestExactDeadlineBelongsToOrdinaryMoveHandling();
    TestInverseAfterGraceWindowIsOrdinaryInput();
    TestZeroSecondsDisablesAutomaticTakeback();
    TestTargetFirstCaptureWaitsForInverseEvidence();
    TestDoubleStepTakebackSurvivesReturnPathSamples();
    TestSliderTakebackSurvivesMultipleRaySamples();
    TestWhiteDoubleStepTakebackSurvivesMidpoint();
    TestTakebackCandidateRejectsOffPathAndExtraSquares();
    TestTargetFirstCaptureWinsWhenMoverIsLifted();
    TestTargetFirstEnPassantRemainsOrdinaryCapture();
    TestCaptureTakebackGuidesCapturedPieceRestoration();
    g_failures += RunPostSettleTakebackClockAndCastlingTests();
    g_failures += RunPostSettleTakebackOrientationTests();
    g_failures += RunPostSettleTakebackCpuQueueTests();
    g_failures += RunPostSettleTakebackQueuedCpuTests();
    g_failures += RunPostSettleTakebackQueuedQuietTests();
    g_failures += RunPostSettleTakebackTerminalTests();

    if (g_failures == 0) {
        std::puts("[POST_SETTLE_TAKEBACK_GRACE] ok");
        return 0;
    }
    std::printf("[POST_SETTLE_TAKEBACK_GRACE] failures=%d\n", g_failures);
    return 1;
}
