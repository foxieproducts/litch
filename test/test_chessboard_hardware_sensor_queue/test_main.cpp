#include <cstdio>

#include "hardware/chessboard_hardware.hpp"
#include "hardware/pca9555_board_input.hpp"
#include "runtime/clock.hpp"

namespace {

int g_failures = 0;

void Check(const bool cond, const char* msg) {
    if (cond) {
        return;
    }

    std::printf("[FAIL] %s\n", msg);
    ++g_failures;
}

class StubBoardInput final : public modules::IBoardInput {
  public:
    bool TryReadSnapshot(uint64_t&) override {
        return false;
    }

    bool TryReadDelta(modules::SquareDelta& outDelta) override {
        if (index >= deltaCount) {
            return false;
        }

        outDelta = deltas[index++];
        return true;
    }

    void Resync() override {}

    void Push(const uint8_t square, const bool nowOccupied) {
        if (deltaCount >= 4) {
            return;
        }

        deltas[deltaCount++] = modules::SquareDelta{square, nowOccupied};
    }

  private:
    modules::SquareDelta deltas[4]{};
    uint8_t deltaCount = 0;
    uint8_t index = 0;
};

class AtomicBoardInput final : public modules::IBoardInput {
  public:
    explicit AtomicBoardInput(const uint64_t initialOccupancy)
        : occupancy(initialOccupancy) {}

    bool TryReadSnapshot(uint64_t& outOcc64) override {
        outOcc64 = occupancy;
        return true;
    }

    bool TryReadDelta(modules::SquareDelta&) override { return false; }

    bool TryReadObservation(modules::BoardObservation& outObservation) override {
        if (!pending) {
            return false;
        }

        outObservation = observation;
        occupancy = observation.occupiedMask;
        pending = false;
        return true;
    }

    bool SupportsAtomicObservations() const override { return true; }

    void Resync() override {}

    void PushObservation(const uint64_t changedMask,
                         const uint64_t occupiedMask) {
        observation = modules::BoardObservation{changedMask, occupiedMask};
        pending = true;
    }

  private:
    uint64_t occupancy = 0;
    modules::BoardObservation observation{};
    bool pending = false;
};

class TypedAtomicBoardInput final : public modules::IBoardInput {
  public:
    explicit TypedAtomicBoardInput(const uint64_t initialOccupancy)
        : occupancy(initialOccupancy) {}

    bool TryReadSnapshot(uint64_t& outOcc64) override {
        outOcc64 = occupancy;
        return true;
    }

    modules::BoardScanAttemptResult CaptureScanAttempt() override {
        const modules::BoardScanAttemptResult result = nextResult;
        nextResult = {};
        return result;
    }

    bool TryReadDelta(modules::SquareDelta&) override { return false; }
    bool SupportsAtomicObservations() const override { return true; }
    void Resync() override {}

    void PushSuccessfulScan(const uint64_t rawOccupiedMask) {
        nextResult = {
            modules::BoardScanAttemptStatus::Succeeded,
            rawOccupiedMask,
        };
    }

    void PushFailure() {
        nextResult = {modules::BoardScanAttemptStatus::Failed, 0ULL};
    }

  private:
    uint64_t occupancy = 0ULL;
    modules::BoardScanAttemptResult nextResult{};
};

constexpr uint64_t OPENING_OCCUPANCY = UINT64_C(0xFFFF00000000FFFF);

void ConfigureScanState(runtime::GameStateMachine& state, const bool noSettling) {
    state.Reset();
    state.SetMoveConfirmPolicy(noSettling ? 0U : 300U, false);
    runtime::ChessPositionState position;
    position.occupiedMask = OPENING_OCCUPANCY;
    position.moverOccupiedMask = OPENING_OCCUPANCY;
    state.DebugSetExpectedPositionModel(position);
    state.DebugSetPhysicalOccupancyMask(OPENING_OCCUPANCY);
}

void CheckDebouncedAtomicLanding(const uint8_t from, const uint8_t transient,
                                 const uint8_t to, const char* label) {
    fxc::ScopedMillisProviderOverride time(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(1000U);
    TypedAtomicBoardInput input(OPENING_OCCUPANCY);
    hardware::ChessboardHardware board(input);
    board.Resync();
    runtime::GameStateMachine state;
    ConfigureScanState(state, true);
    runtime::AppEventQueue queue;
    runtime::InteractionDispatcher dispatcher(state, queue);
    Check(state.UsesInstantMoveConfirmation(), label);
    constexpr auto mode =
        hardware::ChessboardHardware::ObservationDispatchMode::DebouncedMoves;
    const auto scan = [&](const uint64_t occupied) {
        input.PushSuccessfulScan(occupied);
        return board.AcceptAndDispatchScan(board.CaptureScanAttempt(), dispatcher, mode);
    };

    const uint64_t sourceLifted = OPENING_OCCUPANCY & ~(UINT64_C(1) << from);
    Check(!scan(sourceLifted), "No Settling requires a second matching source-lift scan");
    runtime::ManualClock clock(1000U);
    clock.AdvanceMs(4U);
    Check(!scan(sourceLifted) && state.GetLastBoardObservationSequence() == 0U,
          "source-lift repeat below 5 ms remains provisional");
    clock.AdvanceMs(1U);
    Check(scan(sourceLifted) && state.GetLastBoardObservationSequence() == 1U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << from) &&
              board.GetSensorChangeCount() == 1U,
          "No Settling accepts the stable source lift once at the 5 ms threshold");

    const uint64_t transientMask = sourceLifted | (UINT64_C(1) << transient);
    const uint64_t landedMask = sourceLifted | (UINT64_C(1) << to);
    Check(!scan(transientMask), "one transient intermediate square is not accepted");
    clock.AdvanceMs(4U);
    Check(!scan(transientMask) && state.GetLastBoardObservationSequence() == 1U,
          "intermediate repeat below 5 ms does not reach game logic");
    Check(!scan(landedMask) && state.GetLastBoardObservationSequence() == 1U,
          "combined intermediate-clear and destination scan starts fresh qualification");
    clock.AdvanceMs(4U);
    Check(!scan(landedMask) && state.GetLastBoardObservationSequence() == 1U,
          "combined landing repeat below 5 ms remains provisional");
    clock.AdvanceMs(1U);
    Check(scan(landedMask) && state.GetLastBoardObservationSequence() == 2U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << to) &&
              state.GetLastBoardObservationOccupancyMask() == landedMask &&
              board.GetSensorChangeCount() == 2U &&
              !board.GetOccupied(transient),
          "stable combined scan reaches game logic without accepting the transient square");
    Check(!scan(landedMask) && state.GetLastBoardObservationSequence() == 2U &&
              board.GetSensorChangeCount() == 2U,
          "unchanged full scan does not dispatch or count phantom changes");
}

void CheckChangedOnlyAtomicAndSplitScans() {
    fxc::ScopedMillisProviderOverride time(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(2000U);
    constexpr uint8_t from = 52U, to = 36U;
    constexpr uint64_t landed =
        (OPENING_OCCUPANCY & ~(UINT64_C(1) << from)) | (UINT64_C(1) << to);
    TypedAtomicBoardInput atomicInput(OPENING_OCCUPANCY);
    hardware::ChessboardHardware atomicBoard(atomicInput);
    atomicBoard.Resync();
    runtime::GameStateMachine atomicState;
    ConfigureScanState(atomicState, false);
    runtime::AppEventQueue atomicQueue;
    runtime::InteractionDispatcher atomicDispatcher(atomicState, atomicQueue);
    Check(!atomicState.UsesInstantMoveConfirmation(),
          "ordinary timed mode uses ChangedOnly scan dispatch");
    atomicInput.PushSuccessfulScan(landed);
    Check(atomicBoard.AcceptAndDispatchScan(atomicBoard.CaptureScanAttempt(),
              atomicDispatcher,
              hardware::ChessboardHardware::ObservationDispatchMode::ChangedOnly) &&
              atomicState.GetLastBoardObservationSequence() == 1U &&
              atomicState.GetLastBoardObservationChangedMask() ==
                  ((UINT64_C(1) << from) | (UINT64_C(1) << to)) &&
              atomicBoard.GetSensorChangeCount() == 2U,
          "one ChangedOnly clear/place scan dispatches its exact atomic pair");
    atomicInput.PushSuccessfulScan(landed);
    Check(!atomicBoard.AcceptAndDispatchScan(atomicBoard.CaptureScanAttempt(),
              atomicDispatcher,
              hardware::ChessboardHardware::ObservationDispatchMode::ChangedOnly) &&
              atomicState.GetLastBoardObservationSequence() == 1U &&
              atomicBoard.GetSensorChangeCount() == 2U,
          "unchanged ChangedOnly scan does not redispatch the accepted move");

    TypedAtomicBoardInput splitInput(OPENING_OCCUPANCY);
    hardware::ChessboardHardware splitBoard(splitInput);
    splitBoard.Resync();
    runtime::GameStateMachine splitState;
    ConfigureScanState(splitState, false);
    runtime::AppEventQueue splitQueue;
    runtime::InteractionDispatcher splitDispatcher(splitState, splitQueue);
    const auto changedOnly = [&](const uint64_t occupied) {
        splitInput.PushSuccessfulScan(occupied);
        return splitBoard.AcceptAndDispatchScan(splitBoard.CaptureScanAttempt(),
            splitDispatcher,
            hardware::ChessboardHardware::ObservationDispatchMode::ChangedOnly);
    };
    Check(changedOnly(OPENING_OCCUPANCY & ~(UINT64_C(1) << from)) &&
              splitState.GetLastBoardObservationSequence() == 1U &&
              splitState.GetLastBoardObservationChangedMask() == (UINT64_C(1) << from) &&
              changedOnly(landed) && splitState.GetLastBoardObservationSequence() == 2U &&
              splitState.GetLastBoardObservationChangedMask() == (UINT64_C(1) << to) &&
              splitBoard.GetSensorChangeCount() == 2U,
          "ordinary timed split clear/place scans dispatch each exact changed square once");
}

void CheckChangedOnlyTransientLanding(const uint8_t from, const uint8_t transient,
                                      const uint8_t to, const char* label) {
    fxc::ScopedMillisProviderOverride time(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(3000U);
    TypedAtomicBoardInput input(OPENING_OCCUPANCY);
    hardware::ChessboardHardware board(input);
    board.Resync();
    runtime::GameStateMachine state;
    ConfigureScanState(state, false);
    runtime::AppEventQueue queue;
    runtime::InteractionDispatcher dispatcher(state, queue);
    Check(!state.UsesInstantMoveConfirmation(), label);
    constexpr auto mode =
        hardware::ChessboardHardware::ObservationDispatchMode::ChangedOnly;
    const auto scan = [&](const uint64_t occupied) {
        input.PushSuccessfulScan(occupied);
        return board.AcceptAndDispatchScan(board.CaptureScanAttempt(), dispatcher, mode);
    };

    const uint64_t sourceLifted = OPENING_OCCUPANCY & ~(UINT64_C(1) << from);
    const uint64_t transientPlaced = sourceLifted | (UINT64_C(1) << transient);
    const uint64_t landed = sourceLifted | (UINT64_C(1) << to);
    Check(scan(sourceLifted) && state.GetLastBoardObservationSequence() == 1U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << from),
          "ChangedOnly records the actual source lift");
    Check(scan(transientPlaced) && state.GetLastBoardObservationSequence() == 2U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << transient),
          "ChangedOnly records the transient intermediate placement");
    Check(scan(landed) && state.GetLastBoardObservationSequence() == 3U &&
              state.GetLastBoardObservationChangedMask() ==
                  ((UINT64_C(1) << transient) | (UINT64_C(1) << to)) &&
              state.GetLastBoardObservationOccupancyMask() == landed &&
              board.GetSensorChangeCount() == 4U && !board.GetOccupied(transient) &&
              board.GetOccupied(to),
          "ChangedOnly atomic intermediate-clear and destination-place reaches game logic");
    Check(!scan(landed) && state.GetLastBoardObservationSequence() == 3U &&
              board.GetSensorChangeCount() == 4U,
          "unchanged ChangedOnly landing does not redispatch");
}

void CheckChangedOnlySplitTransientLanding() {
    fxc::ScopedMillisProviderOverride time(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(4000U);
    constexpr uint8_t from = 52U, transient = 44U, to = 36U;  // e2-e3-e4
    TypedAtomicBoardInput input(OPENING_OCCUPANCY);
    hardware::ChessboardHardware board(input);
    board.Resync();
    runtime::GameStateMachine state;
    ConfigureScanState(state, false);
    runtime::AppEventQueue queue;
    runtime::InteractionDispatcher dispatcher(state, queue);
    constexpr auto mode =
        hardware::ChessboardHardware::ObservationDispatchMode::ChangedOnly;
    const auto scan = [&](const uint64_t occupied) {
        input.PushSuccessfulScan(occupied);
        return board.AcceptAndDispatchScan(board.CaptureScanAttempt(), dispatcher, mode);
    };
    const uint64_t sourceLifted = OPENING_OCCUPANCY & ~(UINT64_C(1) << from);
    const uint64_t transientPlaced = sourceLifted | (UINT64_C(1) << transient);
    const uint64_t transientCleared = sourceLifted;
    const uint64_t landed = sourceLifted | (UINT64_C(1) << to);
    Check(scan(sourceLifted) && state.GetLastBoardObservationSequence() == 1U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << from),
          "split ChangedOnly trace starts with the e2 source lift");
    Check(scan(transientPlaced) && state.GetLastBoardObservationSequence() == 2U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << transient),
          "split ChangedOnly trace records e3 placement");
    Check(scan(transientCleared) && state.GetLastBoardObservationSequence() == 3U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << transient) &&
              !board.GetOccupied(transient),
          "split ChangedOnly trace records e3 removal");
    Check(scan(landed) && state.GetLastBoardObservationSequence() == 4U &&
              state.GetLastBoardObservationChangedMask() == (UINT64_C(1) << to) &&
              state.GetLastBoardObservationOccupancyMask() == landed &&
              board.GetSensorChangeCount() == 4U && board.GetOccupied(to),
          "split ChangedOnly trace records e4 placement as the final board event");
}

void CheckInstantScans(const bool cpu) {
    fxc::ScopedMillisProviderOverride time(&fxc::ManualMillisProvider);
    constexpr uint8_t from = 52U, to = 36U;  // e2-e4
    constexpr uint64_t origin = 1ULL << from, landing = 1ULL << to;
    runtime::ManualClock clock;
    clock.SetNowMs(1000U);
    uint64_t hall = origin;
    bool readOk = true;
    unsigned reads = 0U;
    hardware::Pca9555InputScan expander([&](uint64_t& occupied) {
        ++reads;
        occupied = hall;
        return readOk;
    });
    expander.SetInterruptDriven(true);
    hardware::Pca9555BoardInput input(expander);
    hardware::ChessboardHardware board(input);
    board.Resync();
    runtime::GameStateMachine state;
    state.Reset();
    state.SetMoveConfirmPolicy(0U, false);
    runtime::ChessPositionState position;
    position.occupiedMask = position.moverOccupiedMask = position.pawnMask = origin;
    state.DebugSetExpectedPositionModel(position);
    state.DebugSetPhysicalOccupancyMask(origin);
    runtime::AppEventQueue queue;
    runtime::InteractionDispatcher dispatcher(state, queue);
    auto scan = [&](uint64_t mask) {
        if (mask != hall) {
            hall = mask;
            expander.NotifyAnyInterrupt();
        }
        return board.AcceptAndDispatchScan(board.CaptureScanAttempt(), dispatcher,
            hardware::ChessboardHardware::ObservationDispatchMode::DebouncedMoves);
    };
    if (cpu) Check(state.QueueCpuMove(from, to, false, 0U, '\0'), "CPU prompt queued");
    Check(!scan(0U), "one source-lift scan remains provisional");
    const unsigned firstRead = reads;
    clock.AdvanceMs(5U);
    Check(board.MoveConfirmationScanDue() && scan(0U) && reads == firstRead + 1U,
          "stationary source is reread on the interrupt-driven PCA9555 path after 5 ms");
    if (!cpu) state.SetValidDestMask(landing);
    Check(!scan(landing), "one legal-looking destination cannot commit");
    clock.AdvanceMs(4U);
    expander.NotifyAnyInterrupt();
    Check(!scan(landing) && !state.HasCommittedMovePending(), "early repeat cannot confirm");
    Check(!scan(0U) && !board.MoveConfirmationScanDue(), "transient landing disappears");
    clock.AdvanceMs(250U);
    state.Tick();
    Check(!state.HasCommittedMovePending(), "time alone cannot turn the transient into a move");
    Check(!scan(landing), "real landing starts fresh qualification");
    clock.AdvanceMs(5U);
    readOk = false;
    Check(!scan(landing), "I2C failure cannot corroborate a destination");
    readOk = true;
    Check(!scan(landing), "failed full-board read breaks consecutiveness");
    clock.AdvanceMs(5U);
    Check(scan(landing) && state.HasCommittedMovePending() && !state.IsMoveSettlingActive(),
          "second matching scan makes human or CPU move claimable in that same dispatch");
    runtime::PhysicalTransitionPlan move;
    Check(state.TryClaimPendingInteractionMove(move) && move.moveFrom == from && move.moveTo == to &&
          !state.TryClaimPendingInteractionMove(move), "confirmed move can be claimed exactly once");
}

} // namespace

int main() {
    std::puts("[CHESSBOARD_HARDWARE_SENSOR_QUEUE] start");
    CheckChangedOnlyAtomicAndSplitScans();
    CheckChangedOnlyTransientLanding(62U, 35U, 45U,
        "ordinary g1-d4-f3 sequence uses ChangedOnly scans");
    CheckChangedOnlyTransientLanding(52U, 44U, 36U,
        "ordinary e2-e3-e4 sequence uses ChangedOnly scans");
    CheckChangedOnlySplitTransientLanding();
    CheckDebouncedAtomicLanding(62U, 35U, 45U,
        "g1-d4-f3 scan sequence uses No Settling debounce");
    CheckDebouncedAtomicLanding(52U, 44U, 36U,
        "e2-e3-e4 scan sequence uses No Settling debounce");
    CheckInstantScans(false);
    CheckInstantScans(true);

    runtime::ManualClock clock(1000);
    runtime::GameStateMachineConfig cfg;
    cfg.settleDurationMs = 100;
    cfg.cpuIdleDelayMs = 999999;

    runtime::GameStateMachine sm(cfg);
    sm.Reset();

    StubBoardInput input;
    input.Push(12, false);
    input.Push(20, true);

    hardware::ChessboardHardware hw(input);
    hw.SetFlipSides(false);
    hw.PollAndDispatch(sm);

    Check(hw.GetSensorChangeCount() == 2, "dispatches all queued deltas");
    Check(sm.IsMoveSettlingActive(), "FIFO drain preserves move progression order");
    Check(sm.GetLastSensorSquare() == 20, "last sensor square reflects final queued delta");
    Check(!hw.GetOccupied(12), "pickup updates occupancy after drain");
    Check(hw.GetOccupied(20), "placement updates occupancy after drain");

    StubBoardInput rotatedInput;
    rotatedInput.Push(0, false);
    rotatedInput.Push(7, true);

    runtime::GameStateMachine rotatedSm(cfg);
    rotatedSm.Reset();

    hardware::ChessboardHardware rotatedHw(rotatedInput);
    rotatedHw.SetFlipSides(true);
    rotatedHw.PollAndDispatch(rotatedSm);

    Check(rotatedSm.GetLastSensorSquare() == 56, "queued deltas use logical squares after rotation");
    Check(!rotatedHw.GetOccupied(63), "rotated pickup clears mapped square");
    Check(rotatedHw.GetOccupied(56), "rotated placement sets mapped square");

    const uint64_t queensidePair = (1ULL << 56) | (1ULL << 60);
    AtomicBoardInput atomicInput(queensidePair);
    runtime::GameStateMachine atomicSm(cfg);
    atomicSm.Reset();
    atomicSm.DebugSetPhysicalOccupancyMask(queensidePair);

    runtime::ChessPositionState expected;
    expected.occupiedMask = queensidePair;
    expected.moverOccupiedMask = queensidePair;
    expected.kingMask = (1ULL << 60);
    expected.rookMask = (1ULL << 56);
    atomicSm.DebugSetExpectedPositionModel(expected);

    hardware::ChessboardHardware atomicHw(atomicInput);
    atomicHw.Resync();
    atomicInput.PushObservation(queensidePair, 0);
    atomicHw.PollAndDispatch(atomicSm);

    Check(atomicSm.IsHumanPieceInHand(),
          "hardware forwards same-scan castle pickup atomically");
    Check(atomicSm.GetChessInteractionModel().phase.plan.moveFrom == 60,
          "hardware atomic pickup preserves king origin");
    Check(!atomicSm.HasHumanIllegal(),
          "hardware atomic pickup does not invent rook-first chronology");
    Check(atomicSm.GetLastBoardObservationSequence() == 1,
          "hardware assigns a monotonic atomic observation sequence");
    Check(atomicHw.GetSensorChangeCount() == 2,
          "hardware atomic observation counts both changed squares");

    TypedAtomicBoardInput typedInput(1ULL << 0U);
    hardware::ChessboardHardware typedHw(typedInput);
    typedHw.SetFlipSides(true);
    typedHw.Resync();

    runtime::GameStateMachine typedSm(cfg);
    typedSm.Reset();
    runtime::InteractionDispatcher typedDispatcher(typedSm);

    typedInput.PushSuccessfulScan(1ULL << 7U);
    const modules::BoardScanAttemptResult captured =
        typedHw.CaptureScanAttempt();
    Check(captured.status == modules::BoardScanAttemptStatus::Succeeded,
          "hardware capture exposes fresh typed scan evidence");
    Check(captured.rawOccupiedMask == (1ULL << 7U),
          "hardware capture preserves raw square orientation");
    Check(typedHw.GetOccupied(63U),
          "capture does not mutate accepted rotated occupancy");
    Check(!typedHw.GetOccupied(56U),
          "capture does not expose unaccepted occupancy");
    Check(typedHw.GetSensorChangeCount() == 0U,
          "capture does not advance sensor-change count");
    Check(typedSm.GetLastBoardObservationSequence() == 0U,
          "capture does not reach the interaction dispatcher");

    Check(typedHw.AcceptAndDispatchScan(captured, typedDispatcher),
          "explicit acceptance dispatches changed fresh scan");
    Check(!typedHw.GetOccupied(63U) && typedHw.GetOccupied(56U),
          "explicit acceptance applies 180-degree square mapping");
    Check(typedHw.GetSensorChangeCount() == 2U,
          "explicit acceptance counts relative changed squares");
    Check(typedSm.GetLastBoardObservationSequence() == 1U,
          "explicit acceptance advances observation sequence once");
    Check(typedSm.GetLastBoardObservationChangedMask() ==
              ((1ULL << 63U) | (1ULL << 56U)),
          "explicit acceptance computes changed mask from accepted occupancy");
    Check(typedSm.GetLastBoardObservationOccupancyMask() == (1ULL << 56U),
          "explicit acceptance dispatches mapped complete occupancy");

    Check(!typedHw.AcceptAndDispatchScan(captured, typedDispatcher),
          "changed-only compatibility acceptance suppresses unchanged scan");
    Check(typedSm.GetLastBoardObservationSequence() == 1U,
          "suppressed unchanged scan does not advance sequence");

    Check(typedHw.AcceptAndDispatchScan(
              captured,
              typedDispatcher,
              hardware::ChessboardHardware::ObservationDispatchMode::Always),
          "recovery acceptance dispatches chosen unchanged fresh snapshot");
    Check(typedSm.GetLastBoardObservationSequence() == 2U,
          "forced fresh snapshot dispatch advances sequence exactly once");
    Check(typedSm.GetLastBoardObservationChangedMask() == 0ULL,
          "forced unchanged snapshot carries an empty relative changed mask");
    Check(typedHw.GetSensorChangeCount() == 2U,
          "unchanged recovery dispatch does not invent sensor changes");

    typedInput.PushFailure();
    const auto capturedFailure = typedHw.CaptureScanAttempt();
    Check(capturedFailure.status == modules::BoardScanAttemptStatus::Failed,
          "hardware capture preserves failed-attempt status");
    Check(!typedHw.AcceptAndDispatchScan(
              capturedFailure,
              typedDispatcher,
              hardware::ChessboardHardware::ObservationDispatchMode::Always),
          "failed attempt cannot be accepted or dispatched");
    Check(typedSm.GetLastBoardObservationSequence() == 2U,
          "failed attempt does not advance observation sequence");
    Check(typedHw.GetOccupied(56U),
          "failed attempt preserves last accepted occupancy");

    typedInput.PushSuccessfulScan(1ULL << 8U);
    typedHw.PollAndDispatch(typedDispatcher);
    Check(typedSm.GetLastBoardObservationSequence() == 3U,
          "compatibility polling captures and dispatches a changed scan once");
    Check(typedHw.GetOccupied(55U) && !typedHw.GetOccupied(56U),
          "compatibility polling maps and accepts the changed snapshot");
    typedHw.PollAndDispatch(typedDispatcher);
    Check(typedSm.GetLastBoardObservationSequence() == 3U,
          "compatibility polling ignores no-scan-due result");

    TypedAtomicBoardInput backpressuredInput(1ULL << 2U);
    hardware::ChessboardHardware backpressuredHw(backpressuredInput);
    backpressuredHw.Resync();
    runtime::GameStateMachine backpressuredSm(cfg);
    backpressuredSm.Reset();
    runtime::AppEventQueue fullQueue;
    Check(fullQueue.Push(runtime::AppEvent::MakeTick(1U)),
          "queue-full regression fills the bounded production ingress");
    runtime::InteractionDispatcher backpressuredDispatcher(
        backpressuredSm, fullQueue);

    backpressuredInput.PushSuccessfulScan(1ULL << 3U);
    const modules::BoardScanAttemptResult backpressuredScan =
        backpressuredHw.CaptureScanAttempt();
    Check(!backpressuredHw.AcceptAndDispatchScan(
              backpressuredScan, backpressuredDispatcher),
          "queue-full dispatch is not reported as accepted");
    Check(backpressuredHw.GetOccupied(2U) &&
              !backpressuredHw.GetOccupied(3U),
          "queue-full dispatch preserves the last accepted occupancy");
    Check(backpressuredHw.GetSensorChangeCount() == 0U,
          "queue-full dispatch preserves accepted sensor count");
    Check(backpressuredSm.GetLastBoardObservationSequence() == 0U,
          "queue-full dispatch cannot reach or advance game state");

    runtime::AppEvent queuedEvent;
    Check(fullQueue.TryPop(queuedEvent),
          "queue-full regression releases the occupied ingress slot");
    Check(backpressuredHw.AcceptAndDispatchScan(
              backpressuredScan, backpressuredDispatcher),
          "the exact rejected fresh snapshot remains retryable");
    Check(!backpressuredHw.GetOccupied(2U) &&
              backpressuredHw.GetOccupied(3U),
          "successful retry commits the fresh occupancy exactly once");
    Check(backpressuredHw.GetSensorChangeCount() == 2U,
          "successful retry counts only the actual changed squares");

    clock.AdvanceMs(1);
    (void)clock;

    if (g_failures == 0) {
        std::puts("[CHESSBOARD_HARDWARE_SENSOR_QUEUE] ok");
        return 0;
    }

    std::printf("[CHESSBOARD_HARDWARE_SENSOR_QUEUE] failures=%d\n", g_failures);
    return 1;
}
