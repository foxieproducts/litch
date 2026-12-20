#include "bounded_hint_engine.hpp"
#include <cstdio>
#include <cstring>
#include <chrono>
#include <thread>
#include <initializer_list>
#include "foxie_embedded/millis.hpp"
#include "foxie_embedded/checksum.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/settings_store.hpp"
#include "modules/beginner_mode_policy.hpp"
#include "modules/duck_game_persistence.hpp"
#include "runtime/game_state_machine.hpp"
#include "runtime/interaction_dispatcher.hpp"

namespace modules {
// Enter at the output boundary of TryUsePonder's exact history/profile/root checks.
// The ordinary admission, legality, board queue, worker and receipt code then run.
struct ConnectedSearchTestAccess {
    static ThinkConfig CpuConfig(GamePersistenceCoordinator& game) {
        return game.MakeCpuThinkConfig(11U);
    }
    static bool ApplyGuidedFen(GamePersistenceCoordinator& game, const char* fen) {
        game.SetGameHistoryIdentityGenerator([](void*, game_history::GameId& id) {
            id.bytes.fill(0U);
            id.bytes[0] = 1U;
            return true;
        });
        game.m_guidedRequest = guided_resume::Request{};
        game.m_guidedRequest.id = 1U;
        game.m_guidedRequest.variant = game_history::Variant::Classic;
        return game_history::EncodePosition(fen, game_history::Variant::Classic,
            game_history::INVALID_SQUARE, game.m_guidedRequest.position) &&
            game.ApplyGuidedPosition();
    }
    static void RestoreGuidedBranch(GamePersistenceCoordinator& game, const bool imported) {
        game.m_settings.Doc()[guided_resume::BRANCH_KEY] = imported;
        game.RestoreGuidedResume();
    }
    static void SetOneReversibleClassicHistory(GamePersistenceCoordinator& game) {
        constexpr char before[] = "4k3/8/8/8/8/8/8/R3K3 w - - 0 1";
        constexpr char after[] = "4k3/8/8/8/8/8/8/R4K2 b - - 1 1";
        (void)game.m_undoBaseFen.Assign(before);
        game.m_undoHistoryFields[0] = 0U; // White
        game.m_undoHistoryFields[1] = 'K';
        game.m_undoHistoryFields[2] = 0U;
        game.m_undoHistoryFields[3] = 255U;
        game.m_undoHistoryFields[4] = 0U;
        game.m_undoHistoryFields[5] = 60U;
        game.m_undoHistoryFields[6] = 61U;
        game.m_undoHistoryFieldCount = modules::UNDO_HISTORY_FIELDS_PER_MOVE;
        game.m_fenHistoryStart = 0U;
        game.m_fenHistorySize = 2U;
        (void)game_history::EncodePosition(before, game_history::Variant::Classic,
            game_history::INVALID_SQUARE, game.m_fenHistory[0]);
        (void)game_history::EncodePosition(after, game_history::Variant::Classic,
            game_history::INVALID_SQUARE, game.m_fenHistory[1]);
        game.m_gameHistoryPersistence.valid = true;
        game.m_gameHistoryPersistence.present = true;
        game.m_gameHistoryPersistence.captureIncomplete = false;
        game.m_gameHistoryPersistence.currentPly = 1U;
    }
    static bool HasOneRepetitionKey(GamePersistenceCoordinator& game) {
        litch_max::classic_chess::RepetitionHistory history;
        return game.CopyClassicRepetitionHistory(history, 100U) && history.Size() == 1U;
    }
    static bool HasNoRepetitionKeys(GamePersistenceCoordinator& game) {
        litch_max::classic_chess::RepetitionHistory history;
        return game.CopyClassicRepetitionHistory(history, 100U) && history.Size() == 0U;
    }
    static bool OfferWithCurrentHintContext(GamePersistenceCoordinator& game) {
        game.SetConnectedHintProvider(true);
        return game.BeginConnectedHint(1U, game.MakeHintThinkConfig(), 11U);
    }
    static bool OfferWithDuckWithoutRepeat(GamePersistenceCoordinator& game) {
        return game.BeginConnectedHint(1U, game.MakeHintThinkConfig(), 11U);
    }
    static bool ContextValid(GamePersistenceCoordinator& game) {
        return game.ConnectedHintContextValid();
    }
    static bool DefersLocalSearch(GamePersistenceCoordinator& game) {
        return game.DeferLocalSearch();
    }
    static void SetReversibleSuffix(GamePersistenceCoordinator& game) {
        game.m_undoHistoryFields[0] = 0U;
        game.m_undoHistoryFields[1] = 'N';
        game.m_undoHistoryFields[2] = 0U;
        game.m_undoHistoryFields[3] = 255U;
        game.m_undoHistoryFields[4] = 0U;
        game.m_undoHistoryFields[5] = 57U;
        game.m_undoHistoryFields[6] = 42U;
        game.m_undoHistoryFieldCount = modules::UNDO_HISTORY_FIELDS_PER_MOVE;
    }
    static void MarkClassicHintCached(GamePersistenceCoordinator& game) {
        game.m_connectedHintAccepted = true;
        game.m_connectedPhase = 0U;
        game.m_connectedPositionRevision =
            game.m_stateMachine.GetChessInteractionModel().acknowledged.revision;
        game.m_hintCachedMoveValid = true;
        (void)game.m_hintCachedFen.Assign(game.m_cachedFen.CStr());
    }
    static bool HasAcceptedHint(GamePersistenceCoordinator& game) {
        return game.HasAcceptedConnectedHint();
    }
    static void CancelRequest(GamePersistenceCoordinator& game) {
        game.CancelConnectedHint();
    }
    static bool StableHintRoot(GamePersistenceCoordinator& game) {
        return game.ConnectedProviderReady() && game.IsHintSearchStableIdle();
    }
    static void EnableProvider(GamePersistenceCoordinator& game) {
        game.SetConnectedHintProvider(true);
    }
    static bool OfferWithDuckRepeat(GamePersistenceCoordinator& game) {
        ThinkConfig config = game.MakeHintThinkConfig();
        config.duckRepeatedFrom = 12U;
        config.duckRepeatedTo = 20U;
        return game.BeginConnectedHint(1U, config, 11U);
    }
    static bool OfferAfterPonder(GamePersistenceCoordinator& game, uint8_t depth, bool full) {
        game.CancelConnectedHint();
        game.m_connectedAttempted = false;
        auto config = game.MakeCpuThinkConfig(11U);
        if (depth != 0U) {
            auto& floor = config.completedRootFloor;
            floor.fromSquare = 51U; floor.toSquare = 35U;
            floor.source = ThinkCandidateSource::Search;
            floor.scoreValid = true; floor.completedDepth = depth;
            floor.rootKind = full ? ThinkRootKind::ClassicFull : ThinkRootKind::ClassicPreliminary;
        }
        const bool offered = game.BeginConnectedHint(2U, config, 11U);
        if (depth != 0U) game.PrepareImmediateDecision(config, ThinkRequestKind::Cpu);
        return offered;
    }
};
}
namespace {
int failures = 0;
void Check(bool ok, const char* message) {
    if (!ok) { std::printf("[FAIL] connected engine: %s\n", message); ++failures; }
}
uint32_t Read32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8U |
           uint32_t(bytes[2]) << 16U | uint32_t(bytes[3]) << 24U;
}
struct Fixture {
    static runtime::GameStateMachineConfig StateConfig() {
        runtime::GameStateMachineConfig config;
        config.settleDurationMs = 0U; config.placementStableRequiredMs = 0U;
        config.cpuIdleDelayMs = 0U;
        return config;
    }
    static modules::SettingsStoreConfig SettingsConfig() {
        modules::SettingsStoreConfig config;
        config.path = "/tmp/litch-connected-engine-test.json";
        config.deferredSaveDelayMs = 100000U;
        std::remove(config.path); std::remove("/tmp/litch-connected-engine-test.json.bak");
        std::remove("/tmp/litch-connected-engine-test.json.tmp");
        return config;
    }
    runtime::GameStateMachine state{StateConfig()};
    modules::SettingsStore settings{SettingsConfig()};
    test_support::BoundedHintEngine engine{1U};
    modules::GamePersistenceCoordinator game{settings, engine, state};
    runtime::InteractionDispatcher ingress{state, game};
    explicit Fixture(bool cpu = false, bool duck = false, bool* authority = nullptr,
                     uint8_t version = 1U, uint8_t level = 6U, bool subscribe = false) {
        state.Reset(); Check(settings.Load(), "settings load"); engine.Reset();
        if (cpu) {
            settings.Doc()["VS_CPU_LEVEL"] = level;
            settings.Doc()["VS_CPU_PLAYER"] = 1U;
            settings.Doc()["GAME_FIRST_PLAYER"] = 1U;
            engine.SetPollGate(true);
        }
        if (duck) {
            modules::DuckGameDurableState durable;
            durable.variant = modules::GameVariant::Duck; durable.duckSquare = 32U;
            char encoded[32]{};
            Check(modules::EncodeDuckGameDurableState(durable, encoded, sizeof(encoded)), "Duck durable fixture");
            settings.Doc()[modules::KEY_GAME_VARIANT_V1] = encoded;
        }
        Check(game.LoadOrInitialize(), "game initialize");
        engine.SetPollGate(true);
        const auto mask = state.GetExpectedOccupancyMask();
        (void)ingress.DispatchBoardObservation({fxe::Millis(), 1U, mask, mask});
        if (authority != nullptr) game.SetConnectedHintAuthority([](void* context) {
            return *static_cast<bool*>(context);
        }, authority);
        if (cpu || subscribe) game.SetConnectedHintProvider(true, version, subscribe);
        state.Tick(); game.Update(); state.Tick(); game.Update();
    }
    uint32_t Request(uint8_t* bytes, size_t& length) {
        game.SetConnectedHintProvider(true);
        game.RequestHintToggle(); game.Update();
        Check(game.PeekConnectedHintObject(bytes, 190U, length), "manual request object exists");
        if (length < 31U) return 0U;
        Check(bytes[0] == 1U && bytes[1] == 1U && bytes[6] == 1U && bytes[7] == 0U,
              "Classic/manual origin wire");
        Check(bytes[11] == 255U && bytes[14] == 244U && bytes[15] == 1U,
              "Classic absent Duck and genuine 500ms floor");
        Check(length == 31U + bytes[30] + 2U * bytes[29], "bounded exact object length");
        const uint32_t id = Read32(bytes + 2U);
        game.AcceptConnectedHintObject(id, 1U);
        return id;
    }
};
uint32_t RootCrc(const uint8_t* request) {
    uint8_t root[128]{};
    const uint8_t fenLength = request[30];
    std::memcpy(root, request + 31U, fenLength);
    root[fenLength] = request[11];
    return fxe::Crc32(root, fenLength + 1U);
}

void CheckProgressiveHuman(bool duck, bool subscribe = false) {
    using modules::connected_hint_wire::Action;
    Fixture f(false, duck, nullptr, 2U, 6U, subscribe);
    std::array<uint8_t, 10> receipt{};
    uint8_t object[190]{};
    size_t size = 0U;
    f.game.SetConnectedHintProvider(true, 2U, subscribe);
    f.game.Update();
    const bool offered = f.game.PeekConnectedHintObject(object, sizeof(object), size);
    Check(offered && object[0] == 2U && object[1] == (subscribe ? 3U : 1U) && object[6] == 1U &&
          fxe::ReadU16LE(object + 12U) == 5000U && fxe::ReadU16LE(object + 14U) == 250U,
          "stable human turn starts five-second phone Hint before O with 250 ms first root");
    if (!offered) return;
    const uint32_t id = Read32(object + 2U);
    const uint32_t crc = RootCrc(object);
    const uint8_t firstDuck = duck ? 28U : 255U;
    const uint8_t secondDuck = duck ? 21U : 255U;
    if (subscribe) {
        Check(f.engine.LocalSearchStarts() == 0U && !f.state.IsHintDisplayRequested(),
              "subscribed stable human position precedes first O and any local search");
        f.game.AcceptConnectedHintObject(id, 1U);
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, firstDuck, Action::HintUpdate),
              "a kind1 acknowledgement cannot open a standing position mailbox");
    }
    f.game.AcceptConnectedHintObject(id, object[1]);
    fxe::ManualMillis::AdvanceMs(250U);
    Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, firstDuck, Action::Result),
          "v1 single-result action cannot terminate a v2 progressive request");
    Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, firstDuck, Action::HintUpdate),
          "first scored phone move enters the current human mailbox");
    f.game.Update();
    const auto starts = f.engine.LocalSearchStarts();
    Check(!f.state.IsHintThinkingActive() && f.game.ConnectedHintAcceptedCount() == 1U &&
          !f.state.IsHintDisplayRequested() && f.game.LastPhoneAcceptance(receipt) == 0U,
          "hidden phone choice stops duplicate local work and leaves the board's last shown source alone");
    f.game.SetConnectedHintProvider(true, 2U, subscribe);
    Check(f.game.ConnectedHintRequestId() == id, "duplicate registration retains this position and work");
    f.game.RequestHintToggle();
    f.game.Update();
    Check(f.state.IsHintDisplayRequested() && f.game.LastPhoneAcceptance(receipt) == (id << 4U) &&
          receipt[0] == (duck ? 0x15U : 0x11U) && fxe::ReadU16LE(receipt.data() + 1U) == 250U &&
          Read32(receipt.data() + 3U) == crc, "O reveals remembered first root and its board-accepted latency and CRC");
    const uint32_t firstTuple = 52U | (36U << 6U) | ((duck ? 28U : 64U) << 15U);
    Check((uint32_t(receipt[7]) | uint32_t(receipt[8]) << 8U | uint32_t(receipt[9]) << 16U) == firstTuple,
          "visible provenance retains the full chess and duck tuple");
    fxe::ManualMillis::AdvanceMs(800U);
    Check(f.game.SubmitConnectedHint(id, 51U, 35U, 0U, secondDuck, Action::HintUpdate),
          "changed completed root accepted while board is still idle");
    f.game.Update();
    fxe::ManualMillis::AdvanceMs(350U);
    f.game.Update();
    Check(f.game.LastPhoneAcceptance(receipt) == ((id << 4U) | 1U) &&
          fxe::ReadU16LE(receipt.data() + 1U) == 1050U && f.engine.LocalSearchStarts() == starts,
          "visible refinement gets distinct sequence with actual acceptance time and no restarted fallback");
    Check(f.game.SubmitConnectedHint(id, 51U, 35U, 0U, secondDuck, Action::HintFinal),
          "matching terminal result closes progressive request");
    f.game.Update();
    Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, firstDuck, Action::HintUpdate) &&
          f.game.ConnectedHintAcceptedCount() == 1U, "terminal request stays closed and counts once");
    f.game.SetConnectedHintProvider(false);
    Check(f.game.LastPhoneAcceptance(receipt) == ((id << 4U) | 1U),
          "owner disconnect retains the final visible choice");
    Check(f.game.ResetEngine() && f.game.LastPhoneAcceptance(receipt) == ((id << 4U) | 15U) &&
          receipt[0] == 0x10U, "new game publishes a newer authenticated clear");
}

void CheckCpuProfilesAndFallback() {
    using modules::connected_hint_wire::Action;
    for (bool duck : {false, true}) {
        for (uint8_t level = 1U; level <= 11U; ++level) {
            Fixture f(true, duck, nullptr, 2U, level, true);
            uint8_t body[190]{};
            size_t size = 0U;
            const bool offered = f.game.PeekConnectedHintObject(body, sizeof(body), size);
            Check(offered && size > 31U && body[1] == 1U && body[6] == 2U &&
                  body[7] == (duck ? 1U : 0U) && body[8] == level &&
                  body[9] >= 1U && body[9] <= level &&
                  fxe::ReadU16LE(body + 12U) > 0U && fxe::ReadU16LE(body + 12U) <= 250U &&
                  f.engine.LocalSearchStarts() == 0U, "phone-first CPU uses every selected level before local work");
            if (!offered) continue;
            const auto id = Read32(body + 2U);
            f.game.AcceptConnectedHintObject(id, 1U);
            Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, duck ? 28U : 255U, Action::Result),
                  "all-level CPU result is legal");
            f.game.Update();
            Check(f.state.HasQueuedCpuMove() && f.engine.LocalSearchStarts() == 0U,
                  "physical CPU prompt needs no duplicate board search");
        }
    }
    for (int reason = 0; reason < 4; ++reason) {
        Fixture f(true, false, nullptr, 2U, 11U, true);
        uint8_t body[190]{};
        size_t n = 0U;
        Check(f.game.PeekConnectedHintObject(body, sizeof(body), n), "L11 phone-first fallback has offer");
        const auto id = Read32(body + 2U);
        f.game.AcceptConnectedHintObject(id, 1U);
        if (reason == 0) {
            fxe::ManualMillis::AdvanceMs(849U); f.game.Update();
            Check(f.engine.LocalSearchStarts() == 0U, "no duplicate search during first phone window");
            fxe::ManualMillis::AdvanceMs(1U);
        } else if (reason == 1) {
            Check(f.game.DeclineConnectedHint(id), "decline accepted");
        } else if (reason == 2) {
            Check(!f.game.SubmitConnectedHint(id, 52U, 28U, 0U, 255U), "illegal CPU answer refused");
        } else {
            f.game.SetConnectedHintProvider(false);
        }
        f.state.Tick(); f.game.Update();
        Check(f.engine.LocalSearchStarts() == 1U && !f.state.HasQueuedCpuMove() &&
              f.game.ConnectedHintAcceptedCount() == 0U,
              "silence, decline, illegal result and disconnect promptly give L11 to the board");
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "retired CPU request cannot displace fallback");
    }
}

void CheckStandingRefresh() {
    Fixture f(false, false, nullptr, 2U, 6U, true);
    uint8_t body[190]{};
    size_t n = 0U;
    uint32_t previous = 0U;
    for (int offer = 0; offer < 2; ++offer) {
        Check(f.game.PeekConnectedHintObject(body, sizeof(body), n) && body[1] == 3U &&
              Read32(body + 2U) > previous && !f.state.IsHintDisplayRequested(),
              "standing subscription publishes a fresh hidden position");
        previous = Read32(body + 2U);
        f.game.AcceptConnectedHintObject(previous, 3U);
        Check(f.game.DeclineConnectedHint(previous), "backgrounded phone can decline a position");
        Check(f.game.PeekConnectedHintObject(body, sizeof(body), n) && body[1] == 2U, "missed position canceled");
        f.game.AcceptConnectedHintObject(previous, 2U);
        f.game.SetConnectedHintProvider(true, 2U, true);
        f.game.Update();
    }
    Check(!f.game.PeekConnectedHintObject(body, sizeof(body), n) &&
          f.game.ConnectedHintRequestId() == previous, "repeated subscription cannot spin on an unchanged declined root");
}

void CheckHumanRelocation(bool restore) {
    using modules::connected_hint_wire::Action;
    Fixture f(false, true, nullptr, 2U, 6U, true);
    uint8_t body[190]{};
    size_t n = 0U;
    std::array<uint8_t, 10> receipt{};
    Check(f.game.PeekConnectedHintObject(body, sizeof(body), n) && body[1] == 3U && body[7] == 1U,
          "initial human Duck compound context exists before O");
    const auto compound = Read32(body + 2U);
    f.game.AcceptConnectedHintObject(compound, 3U);
    Check(f.game.SubmitConnectedHint(compound, 51U, 35U, 0U, 28U, Action::HintFinal),
          "accepted hidden compound recommends d2d4");
    f.game.Update();
    uint64_t occupancy = f.state.GetExpectedOccupancyMask();
    auto observe = [&](uint8_t square) {
        occupancy ^= 1ULL << square;
        f.state.HandleBoardObservation(1ULL << square, occupancy, fxe::Millis(),
                                      f.state.GetLastBoardObservationSequence() + 1U);
        fxe::ManualMillis::AdvanceMs(10U);
        f.state.Tick(); f.game.Update();
    };
    observe(52U); observe(36U); // The human plays e2e4 instead.
    auto verify = [&](modules::GamePersistenceCoordinator& game, runtime::GameStateMachine& state) {
        for (int frame = 0; frame < 4; ++frame) { state.Tick(); game.Update(); }
        const bool placement = game.PeekConnectedHintObject(body, sizeof(body), n);
        Check(placement && body[0] == 2U && body[1] == 3U && body[6] == 1U && body[7] == 2U &&
              body[11] == 32U && !state.IsHintDisplayRequested(), "settled human relocation publishes its own position");
        if (!placement || body[7] != 2U) return;
        constexpr char after[] = "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1";
        Check(body[30] == sizeof(after) - 1U && !std::memcmp(body + 31U, after, sizeof(after) - 1U),
              "placement engine receives post-chess FEN");
        const auto id = Read32(body + 2U);
        game.AcceptConnectedHintObject(id, 3U);
        uint8_t crcInput[128]{};
        const auto fen = game.GetHomePresentationFen();
        const size_t len = std::strlen(fen);
        std::memcpy(crcInput, fen, len); crcInput[len] = 32U;
        Check(game.SubmitConnectedHint(id, 255U, 255U, 0U, 44U, Action::HintUpdate),
              "standalone legal e3 suggestion enters the relocation mailbox");
        game.Update();
        Check(game.LastPhoneAcceptance(receipt) == 0U, "hidden placement is not presented as used");
        game.RequestHintToggle(); state.Tick(); game.Update();
        constexpr uint32_t tuple = (1U << 22U) | (44U << 15U) | (36U << 6U) | 52U;
        uint32_t revision = game.LastPhoneAcceptance(receipt);
        Check(revision == (id << 4U) && receipt[0] == 0x15U &&
              Read32(receipt.data() + 3U) == fxe::Crc32(crcInput, len + 1U) &&
              (uint32_t(receipt[7]) | uint32_t(receipt[8]) << 8U | uint32_t(receipt[9]) << 16U) == tuple,
              "visible human placement binds the Home root, staged e2e4, Duck origin and chosen e3");
        const auto& phase = state.GetChessInteractionModel().phase;
        Check(phase.selectedSquare == 255U, "advisory phone placement never fixes the physical destination");
        state.HandleBoardObservation(1ULL << 32U, occupancy & ~(1ULL << 32U), fxe::Millis(),
                                     state.GetLastBoardObservationSequence() + 1U);
        Check(!game.SubmitConnectedHint(id, 255U, 255U, 0U, 45U, Action::HintFinal),
              "physical Duck pickup fences late redirection");
    };
    if (restore) {
        Check(f.game.FlushToSettingsNow(), "pending human chess half saved");
        runtime::GameStateMachine state(Fixture::StateConfig());
        test_support::BoundedHintEngine engine{1U};
        modules::GamePersistenceCoordinator game(f.settings, engine, state);
        state.Reset(); engine.Reset();
        Check(game.LoadOrInitialize(), "pending human turn restored through normal load");
        state.ApplyPhysicalOccupancySnapshot(occupancy);
        game.SetConnectedHintProvider(true, 2U, true);
        verify(game, state);
    } else {
        verify(f.game, f.state);
    }
}

void CheckPonderArbitration(uint8_t floorDepth, bool floorFull, uint8_t phoneDepth,
                            bool phoneFull, bool agrees) {
    using modules::connected_hint_wire::Action;
    Fixture f(true, false, nullptr, 2U, 11U);
    Check(modules::ConnectedSearchTestAccess::OfferAfterPonder(f.game, floorDepth, floorFull),
          "exact partial ponder hit still offers connected CPU while local fallback runs");
    uint8_t request[190]{}; size_t n = 0U;
    Check(f.game.PeekConnectedHintObject(request, sizeof(request), n) && n >= 31U &&
          request[0] == 2U && request[6] == 2U && Read32(request + 16U) == 67759U,
          "v2 CPU offer carries the board's fixed level-11 node ceiling");
    const uint32_t id = Read32(request + 2U);
    f.game.AcceptConnectedHintObject(id, 1U);
    const uint8_t from = agrees ? 51U : 52U, to = agrees ? 35U : 36U;
    fxe::ManualMillis::AdvanceMs(250U);
    Check(f.game.SubmitConnectedHint(id, from, to, 0U, 255U,
              phoneDepth ? Action::CpuRoot : Action::Result, phoneDepth, phoneFull),
          "typed or untyped legal CPU reply reaches floor arbitration");
    f.game.Update();
    uint8_t chosenFrom = 255U, chosenTo = 255U, captureSquare = 255U;
    bool capture = false;
    std::array<uint8_t, 10> receipt{};
    Check(f.state.TryGetQueuedCpuMove(chosenFrom, chosenTo, capture, captureSquare) &&
          chosenFrom == from && chosenTo == to,
          "accepted legal phone move wins at every relative local ponder depth");
    Check(f.game.LastPhoneAcceptance(receipt) == (id << 4U) &&
          f.game.ConnectedHintAcceptedCount() == 1U &&
          std::strcmp(f.game.ConnectedHintLastEvent(), "accepted") == 0,
          "receipt attributes the queued move to the phone");
}

void CheckCoachingAndStepPresentation(bool duck) {
    using modules::connected_hint_wire::Action;
    Fixture f(false, duck);
    f.game.SetCoachingHintActive(true);
    bool forced = false;
    runtime::SyncBeginnerModeHintDisplay(f.state, modules::UiOwner::P1, forced);
    runtime::HintPresentationTuple shown{};
    f.state.SetHintPresentationObserver([](void* context, bool) {
        return *static_cast<runtime::HintPresentationTuple*>(context);
    }, nullptr, &shown);
    f.game.SetConnectedHintProvider(true, 2U);
    f.game.Update();
    uint8_t object[190]{}; size_t n = 0U;
    Check(forced && f.game.PeekConnectedHintObject(object, sizeof(object), n) && object[6] == 3U,
          "actual Coaching visibility owner starts a v2 Coaching request without a tap");
    uint32_t id = Read32(object + 2U);
    f.game.AcceptConnectedHintObject(id, 1U);
    fxe::ManualMillis::AdvanceMs(250U);
    Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, duck ? 28U : 255U, Action::HintUpdate),
          "first scored Coaching recommendation accepted");
    f.game.Update();
    std::array<uint8_t, 10> receipt{};
    Check(f.game.LastPhoneAcceptance(receipt) == 0U, "no State 49 before composer confirms a visible step");
    Check(f.state.IsHintThinkingActive() == !duck, "only the Classic Coaching score lane continues");
    shown = {52U, 36U, 255U, 255U};
    fxe::ManualMillis::AdvanceMs(350U);
    f.game.Update();
    Check(f.game.LastPhoneAcceptance(receipt) == (id << 4U) && receipt[0] == (duck ? 0x17U : 0x13U),
          "visible Coaching chess step attests the chosen root even in a primary-only Duck projection");
    f.game.SetCoachingHintActive(false); f.game.Update();
    Check(!f.state.IsHintThinkingActive(), "retire duplicate work after scored Coaching no longer owns local analysis");
    f.state.SetHintPresentationObserver(nullptr, nullptr, nullptr);
}

void CheckRunningHumanWorker() {
    using modules::connected_hint_wire::Action;
    fxe::ManualMillis::SetNowMs(3000U);
    runtime::GameStateMachine state(Fixture::StateConfig());
    modules::SettingsStore settings(Fixture::SettingsConfig());
    modules::LitchMaxEngine engine;
    modules::AsyncThinkWorker worker;
    modules::GamePersistenceCoordinator game(settings, engine, state, nullptr, &worker);
    state.Reset();
    Check(settings.Load(), "settings for asynchronous manual Hint");
    engine.Reset();
    Check(game.LoadOrInitialize(), "asynchronous human root initialized");
    state.ApplyPhysicalOccupancySnapshot(state.GetExpectedOccupancyMask());
    game.SetConnectedHintProvider(true, 2U);
    auto pump = [&](auto condition) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!condition() && std::chrono::steady_clock::now() < end) {
            state.Tick(); game.Update(); std::this_thread::yield();
        }
        return condition();
    };
    uint8_t request[190]{};
    size_t length = 0U;
    const bool offered = pump([&] { return game.PeekConnectedHintObject(request, sizeof(request), length); });
    Check(offered && !worker.IsActive(), "cold offer owns the first-result window alone");
    fxe::ManualMillis::AdvanceMs(850U);
    const bool ready = pump([&] { return worker.IsActive() && state.IsHintThinkingActive(); });
    Check(ready, "missing initial progress starts the bounded local fallback");
    if (ready) {
        const uint32_t id = Read32(request + 2U);
        game.AcceptConnectedHintObject(id, 1U);
        fxe::ManualMillis::AdvanceMs(250U);
        Check(game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U, Action::HintUpdate),
              "first completed phone root beats active board Hint");
        game.Update();
        Check(pump([&] { return !worker.IsActive() && !state.IsHintThinkingActive(); }),
              "accepted Hint cancels and reaps its production fallback while root remains unchanged");
        modules::ThinkDiagnostics retired;
        Check(worker.TryGetDiagnostics(retired), "retired worker exposes original request identity");
        const auto requestId = retired.requestId;
        game.RequestHintToggle();
        fxe::ManualMillis::AdvanceMs(6000U);
        for (int index = 0; index < 5; ++index) { state.Tick(); game.Update(); }
        uint8_t from = 255U, to = 255U;
        Check(worker.TryGetDiagnostics(retired) && retired.requestId == requestId && !worker.IsActive() &&
              state.TryGetHintMoveSquares(from, to) && from == 52U && to == 36U,
              "same human turn retains accepted visible move without restarting a ninety-second search");
    }
    game.RequestCancelAllThinking();
    (void)pump([&] { return !worker.IsActive(); });
}

// Replay the played Hall sequence before exercising a real asynchronous board lane.
void CheckDuckCpuHandoff(uint32_t answerDelay, bool lateProvider) {
    constexpr uint8_t h6 = 23U, f5 = 29U, e2 = 52U, e4 = 36U;
    constexpr char root[] = "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq e3 0 1";
    constexpr uint64_t initial = 0xffff00000000ffffULL;
    fxe::ManualMillis::SetNowMs(2000U);
    runtime::GameStateMachine state(Fixture::StateConfig());
    modules::SettingsStore settings(Fixture::SettingsConfig());
    modules::LitchMaxEngine engine;
    modules::AsyncThinkWorker worker;
    modules::GamePersistenceCoordinator game(settings, engine, state, nullptr, &worker);
    state.Reset(); Check(settings.Load(), "Duck replay settings");
    settings.Doc()["VS_CPU_LEVEL"] = 11U;
    settings.Doc()["VS_CPU_PLAYER"] = 2U;
    settings.Doc()["GAME_FIRST_PLAYER"] = 1U;
    modules::DuckGameDurableState durable;
    durable.variant = modules::GameVariant::Duck; durable.duckSquare = h6;
    char encoded[32]{};
    Check(modules::EncodeDuckGameDurableState(durable, encoded, sizeof(encoded)), "Duck h6 durable state");
    settings.Doc()[modules::KEY_GAME_VARIANT_V1] = encoded;
    engine.Reset();
    game.SetGameHistoryIdentityGenerator([](void*, modules::game_history::GameId& id) {
        id = {}; id.bytes[0] = 1U; return true;
    });
    Check(game.LoadOrInitialize(), "Duck replay initialized");
    uint64_t occupancy = initial | (1ULL << h6);
    state.ApplyPhysicalOccupancySnapshot(occupancy);
    if (!lateProvider) game.SetConnectedHintProvider(true);
    auto observe = [&](uint8_t square) {
        occupancy ^= 1ULL << square;
        state.HandleBoardObservation(1ULL << square, occupancy, fxe::Millis(),
                                     state.GetLastBoardObservationSequence() + 1U);
        fxe::ManualMillis::AdvanceMs(10U);
        state.Tick(); game.Update();
    };
    observe(e2); observe(e4); observe(h6); observe(f5);
    auto until = [&](auto condition) {
        auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!condition() && std::chrono::steady_clock::now() < limit) {
            state.Tick(); game.Update(); std::this_thread::yield();
        }
        return condition();
    };
    bool onRoot = until([&] { return std::strcmp(game.GetAuthoritativeFen(), root) == 0 && game.GetDuckSquare() == f5; });
    Check(onRoot, "played Hall moves produce exact post-e2e4/f5 FEN including e3 en passant");
    if (lateProvider) {
        Check(until([&] { return worker.IsActive() && game.GetCpuThinkingPresentation().side == 'b'; }),
              "local Black search starts normally before a provider connects");
        game.SetConnectedHintProvider(true);
    }
    uint8_t body[190]{}; size_t n = 0U;
    const bool offered = until([&] { return game.PeekConnectedHintObject(body, sizeof(body), n); });
    Check(offered && n >= 31U && body[6] == 2U && body[7] == 1U && body[8] == 11U &&
          body[9] == 3U && body[11] == f5 && body[20] == 4U && Read32(body+16U)==180000U &&
          body[30] == sizeof(root)-1U && std::memcmp(body+31U,root,sizeof(root)-1U)==0,
          "Black CPU offer preserves the actual effective profile, root, and duck origin");
    if (!lateProvider) Check(!worker.IsActive() && game.GetCpuThinkingPresentation().side == 'b',
              "cold phone-first Duck CPU turn reports thinking without a board search");
    if (offered && n >= 31U) {
        uint32_t id = Read32(body+2U);
        game.AcceptConnectedHintObject(id, 1U);
        fxe::ManualMillis::AdvanceMs(answerDelay);
        state.Tick(); game.Update();
        const bool admitted = game.SubmitConnectedHint(id,1U,18U,0U,e2); // Nc6, duck e2.
        Check(admitted, "current legal Black phone move enters the still-searching fallback");
        game.Update();
        Check(game.ConnectedHintAcceptedCount() == 1U && state.HasQueuedCpuMove(),
              "Black CPU uses legal phone decision before original worker completes");
        std::array<uint8_t, 10> receipt{};
        const uint32_t packed = 1U | (18U << 6U) | (uint32_t(e2) << 15U);
        Check(game.LastPhoneAcceptance(receipt) == (id << 4U) && receipt[0] == 0x1eU &&
              fxe::ReadU16LE(receipt.data() + 1U) == answerDelay &&
              Read32(receipt.data() + 3U) == 0x2b3a67a2U && RootCrc(body) == 0x2b3a67a2U &&
              (uint32_t(receipt[7]) | uint32_t(receipt[8]) << 8U | uint32_t(receipt[9]) << 16U) == packed,
              "State 49 identifies the queued black CPU game root, full duck tuple and actual latency");
        if (answerDelay == 40U && !lateProvider && admitted) {
            Check(until([&] { return !worker.IsActive(); }), "Black board fallback reaps before resumed play");
            state.Tick(); game.Update();
            game.SetConnectedHintProvider(true, 2U);
            observe(1U); observe(18U); observe(f5); observe(e2);
            const bool p1 = until([&] {
                return game.GetDuckSquare() == e2 && std::strstr(game.GetAuthoritativeFen(), " w ") &&
                       game.PeekConnectedHintObject(body, sizeof(body), n);
            });
            Check(p1 && body[0] == 2U && body[6] == 1U && !state.IsHintDisplayRequested() &&
                  game.LastPhoneAcceptance(receipt) == (id << 4U),
                  "return to P1 retains Black CPU source while White's proactive request starts");
            if (p1 && n >= 31U) {
                const uint32_t whiteId = Read32(body + 2U);
                game.AcceptConnectedHintObject(whiteId, 1U);
                fxe::ManualMillis::AdvanceMs(250U);
                Check(game.SubmitConnectedHint(whiteId, 51U, 35U, 0U, 34U,
                          modules::connected_hint_wire::Action::HintUpdate),
                      "new White d2d4 and duck c4 provisional is independently legal");
                game.Update();
                Check(game.LastPhoneAcceptance(receipt) == (id << 4U),
                      "hidden White phone result cannot replace last used Black CPU source");
                Check(until([&] { return !worker.IsActive(); }), "hidden White fallback retired before next move");
                state.Tick(); game.Update();
                observe(51U); observe(35U); observe(e2); observe(34U);
                Check(until([&] { return game.GetDuckSquare() == 34U &&
                    std::strstr(game.GetAuthoritativeFen(), " b "); }) &&
                    game.LastPhoneAcceptance(receipt) == ((id << 4U) | 15U) && receipt[0] == 0x10U,
                    "next opposing commit retires only the previous CPU receipt before a future local reply");
            }
        }
    }
    game.RequestCancelAllThinking();
    (void)until([&] { return !worker.IsActive(); });
}

}
int main() {
    fxe::ScopedMillisProviderOverride clock(&fxe::ManualMillisProvider);
    uint8_t bytes[190]{}; size_t length = 0U;
    {
        Fixture f(false, false, nullptr, 1U, 6U, true);
        Check(modules::ConnectedSearchTestAccess::ApplyGuidedFen(
                  f.game, "r7/6p1/7k/5K2/8/8/8/8 b - - 99 60"),
              "guided halfmove position applies through its real branch path");
        Check(modules::ConnectedSearchTestAccess::CpuConfig(f.game).reversibleHalfmoves == 99U,
              "explicit guided FEN clock stays known without move history");
        modules::ConnectedSearchTestAccess::RestoreGuidedBranch(f.game, true);
        Check(modules::ConnectedSearchTestAccess::CpuConfig(f.game).reversibleHalfmoves == 99U,
              "restored guided branch retains its explicit reversible clock");
        modules::ConnectedSearchTestAccess::RestoreGuidedBranch(f.game, false);
        Check(modules::ConnectedSearchTestAccess::CpuConfig(f.game).reversibleHalfmoves == UINT16_MAX,
              "incomplete non-guided imported history remains unknown");
    }
    {
        Fixture f(false, false, nullptr, 1U, 6U, true);
        Check(f.game.LoadExternalFen("r7/6p1/7k/5K2/8/8/8/8 b - - 99 60"),
              "connected guided-root fixture loads");
        const auto mask = f.state.GetExpectedOccupancyMask();
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, mask, mask});
        f.state.Tick(); f.game.Update();
        modules::ConnectedSearchTestAccess::RestoreGuidedBranch(f.game, true);
        Check(modules::ConnectedSearchTestAccess::OfferWithCurrentHintContext(f.game),
              "guided root without prior moves remains eligible for the connected search");
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length) && length >= 25U &&
              (uint16_t(bytes[23]) | (uint16_t(bytes[24]) << 8U)) == 99U,
              "connected request carries the explicit guided 99-halfmove clock");
    }
    {
        Fixture f;
        Check(f.game.LoadExternalFen("4k3/8/8/8/8/8/8/R4K2 b - - 1 1"),
              "Classic history root loads");
        const auto mask = f.state.GetExpectedOccupancyMask();
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, mask, mask});
        f.state.Tick(); f.game.Update();
        modules::ConnectedSearchTestAccess::EnableProvider(f.game);
        Check(modules::ConnectedSearchTestAccess::HasNoRepetitionKeys(f.game),
              "playable Classic root initially has no prior repetition key");
        Check(modules::ConnectedSearchTestAccess::StableHintRoot(f.game),
              "playable no-history fixture is otherwise eligible");
        Check(modules::ConnectedSearchTestAccess::OfferWithCurrentHintContext(f.game),
              "phone remains available for the playable root with no earlier keys");
    }
    {
        Fixture f;
        Check(f.game.LoadExternalFen("4k3/8/8/8/8/8/8/R4K2 b - - 1 1"),
              "playable Classic history root loads");
        const auto mask = f.state.GetExpectedOccupancyMask();
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, mask, mask});
        f.state.Tick(); f.game.Update();
        modules::ConnectedSearchTestAccess::EnableProvider(f.game);
        modules::ConnectedSearchTestAccess::SetOneReversibleClassicHistory(f.game);
        Check(modules::ConnectedSearchTestAccess::HasOneRepetitionKey(f.game),
              "playable Classic fixture contains a real prior repetition key");
        Check(modules::ConnectedSearchTestAccess::StableHintRoot(f.game),
              "playable history fixture is otherwise eligible");
        Check(!modules::ConnectedSearchTestAccess::OfferWithCurrentHintContext(f.game),
              "phone does not receive Classic search when reversible history is present");
    }
    {
        Fixture f;
        Check(modules::ConnectedSearchTestAccess::OfferWithCurrentHintContext(f.game),
              "phone remains available when Classic root has no earlier keys");
    }
    {
        Fixture f(false, true, nullptr, 1U, 6U, true);
        Check(!modules::ConnectedSearchTestAccess::OfferWithDuckRepeat(f.game),
              "phone does not receive Duck search with repeated-move context");
    }
    {
        Fixture f(false, true, nullptr, 1U, 6U, true);
        Check(modules::ConnectedSearchTestAccess::OfferWithDuckWithoutRepeat(f.game),
              "phone remains available when Duck has no repeated-move context");
    }
    {
        Fixture f;
        Check(modules::ConnectedSearchTestAccess::OfferWithCurrentHintContext(f.game),
              "pending-context fixture starts a compatible phone request");
        Check(modules::ConnectedSearchTestAccess::DefersLocalSearch(f.game),
              "compatible phone request uses normal first-result window");
        modules::ConnectedSearchTestAccess::SetReversibleSuffix(f.game);
        Check(!modules::ConnectedSearchTestAccess::ContextValid(f.game),
              "new Classic repetition context invalidates pending phone decision");
        Check(!modules::ConnectedSearchTestAccess::DefersLocalSearch(f.game),
              "unrepresentable pending context falls back without the 850ms wait");
    }
    {
        Fixture f;
        modules::ConnectedSearchTestAccess::MarkClassicHintCached(f.game);
        Check(modules::ConnectedSearchTestAccess::HasAcceptedHint(f.game),
              "compatible cached phone result is initially usable");
        modules::ConnectedSearchTestAccess::SetReversibleSuffix(f.game);
        Check(!modules::ConnectedSearchTestAccess::HasAcceptedHint(f.game),
              "cached phone result is not reused with a Classic repetition suffix");
    }
    CheckPonderArbitration(0U, false, 5U, true, false);
    CheckPonderArbitration(4U, true, 5U, true, false);
    CheckPonderArbitration(4U, true, 4U, true, false);
    CheckPonderArbitration(4U, true, 3U, true, false);
    CheckPonderArbitration(3U, true, 7U, false, false);
    CheckPonderArbitration(7U, false, 3U, true, false);
    CheckPonderArbitration(4U, true, 0U, false, false);
    CheckPonderArbitration(4U, true, 0U, false, true);
    CheckCoachingAndStepPresentation(false);
    CheckCoachingAndStepPresentation(true);
    CheckRunningHumanWorker();
    CheckCpuProfilesAndFallback();
    CheckStandingRefresh();
    CheckHumanRelocation(false);
    CheckHumanRelocation(true);
    CheckProgressiveHuman(false);
    CheckProgressiveHuman(true);
    CheckProgressiveHuman(false, true);
    CheckProgressiveHuman(true, true);
    CheckDuckCpuHandoff(40U, false);
    CheckDuckCpuHandoff(800U, false);
    CheckDuckCpuHandoff(40U, true);
    {
        Fixture f;
        Check(!f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length), "no provider means local only");
        const uint32_t id = f.Request(bytes, length);
        Check(id != 0U, "nonzero request ID");
        Check(!f.game.SubmitConnectedHint(id + 1U, 52U, 36U, 0U, 255U), "reject unrelated ID");
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "accept e2e4 mailbox");
        f.game.Update();
        uint8_t from = 255U, to = 255U;
        Check(f.state.TryGetHintMoveSquares(from, to) && from == 52U && to == 36U,
              "external result reaches ordinary board hint tuple");
        Check(f.game.ConnectedHintAcceptedCount() == 1U, "one accepted external result");
        Check(!f.game.SubmitConnectedHint(id, 51U, 35U, 0U, 255U), "reject duplicate after acceptance");
        f.engine.SetPollGate(false);
        for (int i = 0; i < 4; ++i) f.game.Update();
        Check(f.state.TryGetHintMoveSquares(from, to) && from == 52U && to == 36U,
              "local completion cannot overwrite accepted phone recommendation");
    }
    for (bool subscribe : {false, true}) {
        using modules::connected_hint_wire::Action;
        Fixture f;
        const uint32_t id = f.Request(bytes, length);
        f.game.SetConnectedHintProvider(true, 2U, subscribe);
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U, Action::HintUpdate) &&
              f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U),
              "v2 Ready and subscription both preserve an in-flight v1 reply");
        f.game.Update();
        Check(f.game.ConnectedHintAcceptedCount() == 1U, "v1 answer still wins after in-place upgrade");
    }
    {
        using modules::connected_hint_wire::Action;
        Fixture f(false, true);
        f.game.SetConnectedHintProvider(true, 2U); f.game.Update();
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length), "proactive Duck root opened");
        const uint32_t id = Read32(bytes + 2U);
        f.game.AcceptConnectedHintObject(id, 1U); f.game.RequestHintToggle();
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 28U, Action::HintUpdate),
              "initial compound guidance available before physical handling");
        f.game.Update();
        const uint64_t held = f.state.GetExpectedOccupancyMask() & ~(1ULL << 52U);
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, held, held});
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 21U, Action::HintFinal),
              "physical pickup fences even a final-only change of duck destination");
        f.game.Update();
        std::array<uint8_t, 10> receipt{};
        Check(f.game.LastPhoneAcceptance(receipt) == (id << 4U),
              "a held compound tuple keeps its last displayed board provenance");
    }
    {
        Fixture f; const uint32_t id = f.Request(bytes, length);
        f.game.SetConnectedHintProvider(false); f.game.SetConnectedHintProvider(true);
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "disconnect fences same-position late result");
        f.game.RequestHintToggle(); f.game.RequestHintToggle(); f.game.Update();
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length) && Read32(bytes + 2U) > id,
              "reconnect uses a fresh request ID");
    }
    {
        Fixture f; const uint32_t id = f.Request(bytes, length);
        fxe::ManualMillis::AdvanceMs(850U);
        Check(!f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "timeout rejects late result");
        f.game.Update();
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length) &&
              length == 6U && bytes[1] == 2U, "timeout produces bounded cancel");
    }
    {
        Fixture f; const uint32_t id = f.Request(bytes, length);
        const uint64_t held = f.state.GetExpectedOccupancyMask() & ~(1ULL << 52U);
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, held, held});
        Check(!f.game.SubmitConnectedHint(id, 51U, 35U, 0U, 255U), "physical pickup fences retargeting");
        f.game.Update();
        Check(f.game.ConnectedHintAcceptedCount() == 0U, "held move not replaced");
    }
    {
        Fixture f;
        f.engine.SetPollGate(false);
        for (int i = 0; i < 4; ++i) f.game.Update();
        f.game.SetConnectedHintProvider(true);
        f.game.RequestHintToggle(); f.game.Update();
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length),
              "newly ready phone can replace a completed local Hint on the same position");
        uint8_t shownFrom = 255U, shownTo = 255U;
        Check(!f.state.TryGetHintMoveSquares(shownFrom, shownTo),
              "O cannot expose a previously hidden local move while the eligible phone has first choice");
        const auto id = Read32(bytes + 2U);
        f.game.AcceptConnectedHintObject(id, 1U);
        Check(f.game.DeclineConnectedHint(id), "phone declines same-root local cache replacement");
        f.game.Update();
        Check(f.state.TryGetHintMoveSquares(shownFrom, shownTo),
              "decline reveals the retained local fallback without a new search");
    }
    {
        Fixture f; const uint32_t id = f.Request(bytes, length);
        f.engine.SetPollGate(false);
        for (int i = 0; i < 4; ++i) f.game.Update();
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U),
              "an available same-root local result preserves the phone's first choice");
    }
    {
        Fixture f;
        bool authority = true;
        f.game.SetConnectedHintAuthority([](void* context) {
            return *static_cast<bool*>(context);
        }, &authority);
        const uint32_t id = f.Request(bytes, length);
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "authorized result enters mailbox");
        authority = false; // Native callback retires authority before next frame drain.
        f.game.Update();
        Check(f.game.ConnectedHintAcceptedCount() == 0U, "live authority revocation fences pending result");
        f.engine.SetPollGate(false);
        for (int i = 0; i < 4; ++i) f.game.Update();
        uint8_t from = 255U, to = 255U;
        Check(f.state.TryGetHintMoveSquares(from, to), "local search survives provider authority loss");
        f.game.SetConnectedHintAuthority(nullptr, nullptr);
    }
    {
        Fixture f(false, true);
        f.game.SetConnectedHintProvider(true);
        f.game.RequestHintToggle(); f.game.Update();
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length) && bytes[7] == 1U,
              "manual Duck Hint requests a compound turn");
        const uint32_t id = Read32(bytes + 2U);
        f.game.AcceptConnectedHintObject(id, 1U);
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 28U), "legal Duck Hint enters mailbox");
        f.game.Update();
        const uint32_t starts = f.engine.LocalSearchStarts();
        f.engine.SetPollGate(false);
        for (int i = 0; i < 5; ++i) f.game.Update();
        Check(f.game.ConnectedHintAcceptedCount() == 1U && f.engine.LocalSearchStarts() == starts,
              "completed local Duck search retires without replacing or restarting accepted Hint");
    }
    {
        bool authority = true;
        Fixture f(true, false, &authority);
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length), "CPU cancellation-race request exists");
        const uint32_t id = Read32(bytes + 2U);
        f.game.AcceptConnectedHintObject(id, 1U);
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U), "CPU cancellation-race result admitted");
        const auto starts = f.engine.LocalSearchStarts();
        f.engine.SetCancelHook([](void* context) {
            *static_cast<bool*>(context) = false;
            fxe::ManualMillis::AdvanceMs(1000U);
        }, &authority);
        f.game.Update();
        f.engine.SetCancelHook(nullptr, nullptr);
        Check(f.game.ConnectedHintAcceptedCount() == 1U && f.state.HasQueuedCpuMove() && starts == 0U,
              "cold CPU phone decision enters physical guidance without duplicating local search");
        for (int i = 0; i < 3; ++i) f.game.Update();
        Check(f.engine.LocalSearchStarts() == starts, "cancellation race never restarts original local budget");
        f.game.SetConnectedHintAuthority(nullptr, nullptr);
    }
    for (bool duck : {false, true}) {
        std::printf("[CONNECTED_ENGINE_OFFLOAD] CPU variant=%s\n", duck ? "Duck" : "Classic");
        Fixture f(true, duck);
        Check(f.game.PeekConnectedHintObject(bytes, sizeof(bytes), length) && length >= 31U,
              "automatic CPU requests optional provider without Hint tap");
        const uint32_t id = Read32(bytes + 2U);
        Check(bytes[6] == 2U && bytes[7] == (duck ? 1U : 0U) && bytes[8] == 6U,
              "CPU origin, variant and selected difficulty preserved");
        if (duck) Check((bytes[10] & 1U) == 0U, "Duck never advertises Classic quick policy");
        f.game.AcceptConnectedHintObject(id, 1U);
        Check(f.game.SubmitConnectedHint(id, 52U, 36U, 0U, duck ? 28U : 255U),
              "legal CPU compound/Classic result enters mailbox");
        f.game.Update();
        uint8_t from = 255U, to = 255U, captureSquare = 255U; bool capture = false;
        Check(f.state.TryGetQueuedCpuMove(from, to, capture, captureSquare) && from == 52U && to == 36U,
              "phone CPU result queues ordinary physical CPU guidance");
        Check(f.game.ConnectedHintAcceptedCount() == 1U, "CPU result accepted exactly once");
    }
    {
        Fixture f;
        Check(f.game.LoadExternalFen("4k3/P7/8/8/8/8/8/4K3 w - - 0 1"), "promotion position loads");
        const auto mask = f.state.GetExpectedOccupancyMask();
        (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, mask, mask});
        f.state.Tick(); f.game.Update();
        const uint32_t id = f.Request(bytes, length);
        Check(f.game.SubmitConnectedHint(id, 8U, 0U, 'n', 255U), "legal explicit underpromotion accepted");
        f.game.Update();
        Check(f.game.ConnectedHintAcceptedCount() == 1U, "underpromotion follows ordinary Hint acceptance");
    }
    for (int invalid = 0; invalid < 4; ++invalid) {
        Fixture f;
        if (invalid == 3) {
            Check(f.game.LoadExternalFen("4k3/P7/8/8/8/8/8/4K3 w - - 0 1"), "invalid promotion fixture");
            const auto mask = f.state.GetExpectedOccupancyMask();
            (void)f.ingress.DispatchBoardObservation({fxe::Millis(), 2U, mask, mask});
            f.state.Tick(); f.game.Update();
        }
        const uint32_t id = f.Request(bytes, length);
        Check(!f.game.SubmitConnectedHint(id, invalid == 3 ? 8U : 52U,
                invalid == 3 ? 0U : invalid == 1 ? 28U : 36U,
                invalid == 0 ? 'q' : 0U, invalid == 2 ? 20U : 255U) &&
              !f.game.SubmitConnectedHint(id, 52U, 36U, 0U, 255U) &&
              f.game.ConnectedHintAcceptedCount() == 0U,
              "invalid promotion, destination or variant retires only this request");
    }
    std::printf("[CONNECTED_ENGINE_OFFLOAD] %s\n", failures == 0 ? "ok" : "failed");
    return failures == 0 ? 0 : 1;
}
