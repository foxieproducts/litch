// Included by the existing production BLE contract harness. No fake service
// path: commands enter OnConnectionSessionWrite and the ordinary event owner.
#include <utility>
void TestConnectedHintTransportAdmission() {
    using Peer = modules::BleServiceConnectionEpochTestPeer;
    namespace wire = modules::connection_session_codec;
    namespace hint = modules::connected_hint_wire;
    std::array<uint8_t, hint::MAX_OBJECT_BYTES> largest{};
    largest[0U] = hint::VERSION; largest[1U] = hint::REQUEST_KIND;
    fxe::WriteU32LE(1U, largest.data() + 2U);
    largest[29U] = hint::MAX_PREFIX_MOVES; largest[30U] = hint::MAX_FEN_BYTES;
    std::fill_n(largest.data() + hint::REQUEST_HEADER_BYTES, hint::MAX_FEN_BYTES, uint8_t(' '));
    uint32_t decodedId = 0U;
    uint8_t decodedKind = 0U;
    Check(hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind) &&
              decodedId == 1U && decodedKind == hint::REQUEST_KIND,
          "maximum190-byte engine request has exact bounded identity and shape");
    Check(!hint::ObjectIdentity(largest.data(), largest.size() - 1U, decodedId, decodedKind),
          "truncated prefix cannot publish as a complete engine request");
    largest[29U] = 17U;
    Check(!hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind),
          "engine prefix limit rejects oversized request shape");
    largest[29U] = hint::MAX_PREFIX_MOVES;
    largest[hint::REQUEST_HEADER_BYTES] = 0U;
    Check(!hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind),
          "embedded NUL cannot escape the FEN ASCII body");
    largest[hint::REQUEST_HEADER_BYTES] = ' ';
    largest[1] = hint::POSITION_KIND;
    largest[6] = 1U;
    Check(!hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind),
          "v1 cannot publish a standing position");
    largest[0] = hint::PROGRESSIVE_VERSION;
    Check(hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind) && decodedKind == 3U,
          "standing v2 position fits the existing maximum Object allocation");
    largest[6] = 2U;
    Check(!hint::ObjectIdentity(largest.data(), largest.size(), decodedId, decodedKind),
          "CPU cannot use the human subscription kind");
    const uint8_t cancel[]{hint::VERSION, hint::CANCEL_KIND, 1U, 0U, 0U, 0U};
    Check(hint::ObjectIdentity(cancel, sizeof cancel, decodedId, decodedKind),
          "cancellation has its own exact six-byte identity");
    Harness harness;
    modules::LitchMaxEngine engine;
    runtime::GameStateMachine state;
    modules::GamePersistenceCoordinator game(harness.settings, engine, state);
    modules::BleService service;
    Check(Peer::Configure(service, harness.settings, harness.controlMutation),
          "connected engine transport initializes the production queues");
    service.SetLitchcraftCoordinator(&game);
    Peer::PrepareProducerGeneration(service);
    Peer::RequireOwnerProof(service, false);
    Peer::SubscribeDiagnosticState(service);

    auto open = [&] {
        Check(Peer::ActivateMinimumConnectionObjectSession(service, 7U, 244U,
                  modules::ConnectionSession::OBJECT_CAPACITY, 234U),
              "connected engine activates the real common session");
        std::array<uint8_t, 8U> body{};
        fxe::WriteU16LE(modules::ConnectionSession::LITCHCRAFT_ORDERED_TOPIC, body.data());
        body[3U] = modules::ConnectionSession::ORDERED_CAPACITY;
        fxe::WriteU16LE(10U, body.data() + 4U);
        std::array<uint8_t, 20U> packet{};
        size_t size = 0U;
        Check(wire::Codec::Encode({{wire::Kind::Control, uint8_t(wire::Control::Open),
                      Peer::ConnectionToken(service), 2U}, {body.data(), body.size()}},
                  {packet.data(), packet.size()}, size) == wire::Error::None,
              "connected engine opens existing interactive stream");
        service.OnConnectionSessionWrite(packet.data(), size);
        service.DrainEventQueue();
        Check(Peer::OrderedToken(service) != 0U, "connected engine Ordered stream is active");
    };
    open();
    Check(Peer::TakeConnectedHintCapability(service) && !Peer::ConnectedHintProvider(service),
          "nonmutating protected State48 advertises support before any provider Ready");
    uint32_t sequence = 0U;
    auto send = [&](const uint8_t* body, const size_t length) {
        std::array<uint8_t, 20U> packet{};
        size_t size = 0U;
        Check(wire::Codec::Encode({{wire::Kind::Ordered, hint::ORDERED_OPCODE,
                      Peer::OrderedToken(service), ++sequence}, {body, length}},
                  {packet.data(), packet.size()}, size) == wire::Error::None,
              "connected engine command fits minimum ATT interactive packet");
        service.OnConnectionSessionWrite(packet.data(), size);
        service.DrainEventQueue();
        return std::make_pair(packet, size);
    };
    const uint8_t ready[]{hint::VERSION, uint8_t(hint::Action::Ready)};
    const uint8_t subscribe[]{hint::VERSION, uint8_t(hint::Action::SubscribePositions)};
    const auto oldReady = send(ready, sizeof ready);
    Check(Peer::ConnectedHintProvider(service), "fresh product-authorized session Ready admits provider");

    const uint8_t longReady[]{hint::VERSION, uint8_t(hint::Action::Ready), 0U};
    send(longReady, sizeof longReady);
    Check(Peer::TakeOrderedRejection(service, sequence) && Peer::ConnectedHintProvider(service),
          "noncanonical Ready is rejected without changing admitted provider");
    const uint8_t zeroId[]{hint::VERSION, uint8_t(hint::Action::Decline), 0U, 0U, 0U, 0U};
    send(zeroId, sizeof zeroId);
    Check(Peer::TakeOrderedRejection(service, sequence), "zero request identity cannot decline engine work");
    const uint8_t oldResult[]{hint::VERSION, uint8_t(hint::Action::Result), 7U, 0U, 0U, 0U, 52U, 36U, 0U};
    send(oldResult, sizeof oldResult);
    Check(Peer::TakeOrderedRejection(service, sequence), "result must include explicit Duck destination byte");
    const uint8_t staleResult[]{hint::VERSION, uint8_t(hint::Action::Result), 7U, 0U, 0U, 0U, 52U, 36U, 0U, 0xffU};
    send(staleResult, sizeof staleResult);
    Check(Peer::TakeOrderedRejection(service, sequence) && game.ConnectedHintAcceptedCount() == 0U,
          "well-formed result without a captured request is rejected by game owner");
    const uint8_t disable[]{hint::VERSION, uint8_t(hint::Action::Disable)};
    send(disable, sizeof disable);
    Check(!Peer::ConnectedHintProvider(service), "explicit Disable retires provider");
    service.OnConnectionSessionWrite(oldReady.first.data(), oldReady.second);
    service.DrainEventQueue();
    Check(!Peer::ConnectedHintProvider(service), "duplicate old Ready receipt cannot re-enable a disabled provider");
    send(ready, sizeof ready);
    Check(Peer::ConnectedHintProvider(service), "fresh Ready can re-admit provider");
    Peer::RequireOwnerProof(service, true);
    Peer::UpdateSharedStates(service);
    Check(!Peer::ConnectedHintProvider(service), "loss of product authorization retires provider before output");
    send(subscribe, sizeof subscribe);
    Check(!game.ConnectedPositionsSubscribed() && !Peer::ConnectedHintProvider(service),
          "unproved stream cannot subscribe to human positions");
    Peer::RequireOwnerProof(service, false);
    Peer::UpdateSharedStates(service);
    Check(!Peer::ConnectedHintProvider(service), "restoring access alone does not imply engine readiness");

    Peer::RetireBenchmarkSession(service);
    open();
    sequence = 0U;
    service.OnConnectionSessionWrite(oldReady.first.data(), oldReady.second);
    service.DrainEventQueue();
    Check(!Peer::ConnectedHintProvider(service), "old connection token cannot admit provider in replacement session");
    send(subscribe, sizeof subscribe);
    Check(Peer::ConnectedHintProvider(service) && game.ConnectedPositionsSubscribed(),
          "new authenticated v2 subscription itself admits the provider");
    send(subscribe, sizeof subscribe);
    Check(game.ConnectedPositionsSubscribed(), "duplicate current subscription stays admitted");
    service.OnDisconnected(19U);
    service.DrainEventQueue();
    Check(!Peer::ConnectedHintProvider(service) && !game.ConnectedPositionsSubscribed(),
          "physical disconnect retires subscribed engine authority");
    std::puts("[CONNECTED_ENGINE_TRANSPORT] canonical/replay/owner/session/disconnect fences passed");
}

void TestConnectedHintTransportCapacity() {
    using Peer = modules::BleServiceConnectionEpochTestPeer;
    namespace wire = modules::connection_session_codec;
    namespace hint = modules::connected_hint_wire;
    const auto priorTime = fxe::ManualMillis::NowMs();
    fxe::ScopedMillisProviderOverride clock(&fxe::ManualMillisProvider);
    for (const uint16_t packetMaximum : {uint16_t(20U), uint16_t(244U)}) {
        fxe::ManualMillis::SetNowMs(1000U);
        modules::SettingsStoreConfig settingsConfig;
        settingsConfig.path = "/tmp/litch-connected-transport-fixture.json";
        settingsConfig.deferredSaveDelayMs = 100000U;
        std::remove(settingsConfig.path);
        std::remove("/tmp/litch-connected-transport-fixture.json.bak");
        std::remove("/tmp/litch-connected-transport-fixture.json.tmp");
        modules::SettingsStore settings(settingsConfig);
        runtime::GameStateMachineConfig stateConfig;
        stateConfig.settleDurationMs = 0U; stateConfig.placementStableRequiredMs = 0U;
        stateConfig.cpuIdleDelayMs = 999999U;
        runtime::GameStateMachine state(stateConfig);
        test_support::BoundedHintEngine engine{1U};
        engine.SetPollGate(true);
        modules::GamePersistenceCoordinator game(settings, engine, state);
        runtime::InteractionDispatcher ingress(state, game);
        modules::ControlMutationService control;
        modules::BleService service;
        state.Reset(); Check(settings.Load(), "transport capacity settings load"); engine.Reset();
        Check(game.LoadOrInitialize(), "transport capacity real coordinator initializes");
        const auto occupancy = state.GetExpectedOccupancyMask();
        (void)ingress.DispatchBoardObservation({fxe::Millis(), 1U, occupancy, occupancy});
        game.Update();
        Check(Peer::Configure(service, settings, control), "transport capacity queues initialize");
        service.SetLitchcraftCoordinator(&game);
        Peer::PrepareProducerGeneration(service);
        Peer::RequireOwnerProof(service, false);
        Peer::SubscribeDiagnosticState(service);
        Check(Peer::ActivateMinimumConnectionObjectSession(service, 7U, packetMaximum,
                  modules::ConnectionSession::OBJECT_CAPACITY, packetMaximum - 10U),
              "transport capacity negotiates actual minimum or extended Object body");
        std::array<uint8_t, 8U> open{};
        fxe::WriteU16LE(modules::ConnectionSession::LITCHCRAFT_ORDERED_TOPIC, open.data());
        open[3U] = modules::ConnectionSession::ORDERED_CAPACITY;
        fxe::WriteU16LE(10U, open.data() + 4U);
        std::array<uint8_t, 20U> packet{};
        size_t size = 0U;
        Check(wire::Codec::Encode({{wire::Kind::Control, uint8_t(wire::Control::Open),
                      Peer::ConnectionToken(service), 2U}, {open.data(), open.size()}},
                  {packet.data(), packet.size()}, size) == wire::Error::None,
              "capacity fixture Ordered Open encodes");
        service.OnConnectionSessionWrite(packet.data(), size); service.DrainEventQueue();
        const uint8_t ready[]{hint::VERSION, uint8_t(hint::Action::Ready)};
        Check(wire::Codec::Encode({{wire::Kind::Ordered, hint::ORDERED_OPCODE,
                      Peer::OrderedToken(service), 1U}, {ready, sizeof ready}},
                  {packet.data(), packet.size()}, size) == wire::Error::None,
              "capacity fixture Ready encodes");
        service.OnConnectionSessionWrite(packet.data(), size); service.DrainEventQueue();
        Check(Peer::ConnectedHintProvider(service), "capacity fixture has current provider");
        (void)Peer::DrainConnectedHintOutput(service);
        game.RequestHintToggle(); game.Update();
        std::array<uint8_t, hint::MAX_OBJECT_BYTES> expected{}, retained{};
        size_t expectedSize = 0U, retainedSize = 0U;
        Check(game.PeekConnectedHintObject(expected.data(), expected.size(), expectedSize) && expectedSize > 10U,
              "capacity fixture creates a real bounded request larger than minimum ATT body");
        if (packetMaximum == 20U) {
            Peer::PumpConnectedHintOutput(service);
            Check(!game.PeekConnectedHintObject(retained.data(), retained.size(), retainedSize) &&
                      Peer::ConnectedHintProvider(service) && engine.LocalSearchStarts() != 0U,
                  "insufficient capacity declines only this request while original local search remains available");
            Check(!Peer::DrainConnectedHintOutput(service), "small-MTU fallback never emits a partial request");
        } else {
            Check(Peer::FillSharedReverseWindow(service), "capacity fixture fills real retained reverse credits");
            Peer::PumpConnectedHintOutput(service);
            Check(game.PeekConnectedHintObject(retained.data(), retained.size(), retainedSize) &&
                      retainedSize == expectedSize &&
                      std::equal(expected.begin(), expected.begin() + expectedSize, retained.begin()),
                  "reverse-window pressure retains exact owner mailbox without acknowledging it");
            Check(Peer::ReleaseSharedReverseWindow(service), "actual reverse Progress replenishes retained credits");
            Peer::PumpConnectedHintOutput(service);
            Check(!game.PeekConnectedHintObject(retained.data(), retained.size(), retainedSize),
                  "owner acknowledgement occurs after whole Object retention");
            std::vector<uint8_t> observed;
            Check(Peer::DrainConnectedHintOutput(service, &observed) && observed.size() == expectedSize &&
                      std::equal(observed.begin(), observed.end(), expected.begin()),
                  "capacity recovery emits one byte-exact complete engine request");
            std::array<uint8_t, 10U> result{
                hint::VERSION, uint8_t(hint::Action::Result), 0U, 0U, 0U, 0U,
                52U, 36U, 0U, 0xffU};
            fxe::WriteU32LE(game.ConnectedHintRequestId(), result.data() + 2U);
            Check(wire::Codec::Encode({{wire::Kind::Ordered, hint::ORDERED_OPCODE,
                          Peer::OrderedToken(service), 2U}, {result.data(), result.size()}},
                      {packet.data(), packet.size()}, size) == wire::Error::None,
                  "real connected result encodes through the existing Ordered stream");
            service.OnConnectionSessionWrite(packet.data(), size); service.DrainEventQueue();
            uint32_t through = 0U;
            uint16_t exceptions = 0U;
            Check(Peer::TakeOrderedCheckpoint(service, through, exceptions) &&
                      through == 2U && exceptions == 0U && game.ConnectedHintAcceptedCount() == 0U,
                  "real result is admitted but remains pending with the game owner");
            service.OnDisconnected(19);
            // Deliberately do not drain the projected BLE retirement. The
            // native callback's changed epoch must already fence acceptance.
            game.Update();
            Check(game.ConnectedHintAcceptedCount() == 0U && !Peer::ConnectedHintProvider(service),
                  "disconnect after result admission fences game acceptance before event drain");
            service.DrainEventQueue();
        }
        Peer::RetireBenchmarkSession(service);
        std::remove(settingsConfig.path);
        std::remove("/tmp/litch-connected-transport-fixture.json.bak");
        std::remove("/tmp/litch-connected-transport-fixture.json.tmp");
    }
    fxe::ManualMillis::SetNowMs(priorTime);
}
