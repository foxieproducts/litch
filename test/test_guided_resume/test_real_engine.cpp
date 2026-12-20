#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include "bounded_hint_engine.hpp"
#include "foxie_embedded/byte_order.hpp"
#include "modules/game_history_snapshot_reader.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "virtual_litch_session.hpp"
namespace {
using Session = runtime::VirtualLitchSession;
using Game = modules::GamePersistenceCoordinator;
using namespace modules::guided_resume;
constexpr const char* root = "rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq e6 0 2";
constexpr const char* white = "rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R b KQkq - 1 2";
constexpr const char* black = "r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3";
constexpr uint64_t initial = UINT64_C(0xffff00000000ffff);
constexpr uint64_t rootOcc = (initial & ~(UINT64_C(1) << 52) & ~(UINT64_C(1) << 12)) |
                             (UINT64_C(1) << 36) | (UINT64_C(1) << 28);
unsigned failed = 0;
void Require(bool ok, const char* msg) {
    if (!ok) {
        std::printf("FAIL real imported branch: %s\n", msg);
        ++failed;
    }
}
Reason Command(Session& b, Operation op, bool identities = false) {
    struct Call {
        Operation op;
        bool identities;
        Reason result;
    };
    Call c{op, identities, Reason::Invalid};
    b.RunControlIngress(
        [](void* ctx, modules::SettingsStore&, modules::ControlMutationService&, Game& g) {
            auto& c = *static_cast<Call*>(ctx);
            c.result = g.CommandGuidedResume(900, c.op, c.identities);
        },
        &c);
    return c.result;
}
void Expect(Session& b, const char* fen, uint16_t ply) {
    Require(b.HomeStateSnapshot().fen && !strcmp(b.HomeStateSnapshot().fen, fen),
            "exact live six-field FEN");
    b.RunControlIngress(
        [](void* ctx, modules::SettingsStore& settings, modules::ControlMutationService&, Game& g) {
            const auto wanted = *static_cast<uint16_t*>(ctx);
            auto identity = g.GetGameHistoryPersistenceState();
            Require(
                identity.present && !identity.captureIncomplete && identity.currentPly == wanted,
                "complete imported line identity survives engine polling");
            modules::GamePersistenceState state;
            Require(modules::ReadGamePersistenceState(settings.Doc(), state),
                    "read branch snapshot");
            modules::game_history::GameHistorySnapshotReader reader(state);
            modules::game_history::GameHistoryCaptureSnapshot snapshot;
            Require(reader.Build(snapshot) && snapshot.basePly == 0,
                    "actual current-game snapshot reader accepts branch");
        },
        &ply);
}
}  // namespace
int RunGuidedRealEngineTests() {
    const char* path = "/private/tmp/litch-guided-real.json";
    for (const auto suffix : {"", ".bak", ".tmp", ".retry", ".pending"})
        std::remove((std::string(path) + suffix).c_str());
    virtual_litch_config cfg{};
    virtual_litch_default_config(&cfg);
    {
        test_support::BoundedHintEngine engine;
        Session b(cfg, engine, path);
        unsigned identities = 0;
        b.RunControlIngress(
            [](void* ctx, modules::SettingsStore& settings, modules::ControlMutationService&,
               Game& g) {
                settings.Doc()["VS_CPU_LEVEL"] = 0U;
                settings.NotifyDocChanged();
                g.SetGameHistoryIdentityGenerator(
                    [](void* count, modules::game_history::GameId& id) {
                        id = {};
                        id.bytes[0] = ++*static_cast<unsigned*>(count);
                        return true;
                    },
                    ctx);
                Require(g.ResetEngine(), "identified initial game");
                const auto current = g.GetGameHistoryPersistenceState();
                std::array<uint8_t, 85> wire{};
                wire[0] = 1;
                wire[1] = 1;
                fxe::WriteU32LE(900, wire.data() + 3);
                std::copy(current.gameId.bytes.begin(), current.gameId.bytes.end(),
                          wire.begin() + 7);
                for (unsigned i = 0; i < 8; ++i)
                    wire[23 + i] = current.lineRevision >> (8 * i);
                modules::game_history::Position p;
                Require(modules::game_history::EncodePosition(
                            root, modules::game_history::Variant::Classic, 255, p),
                        "encode root");
                std::copy(p.bytes.begin(), p.bytes.end(), wire.begin() + 33);
                Require(g.PrepareGuidedResume(wire.data(), wire.size()), "prepare root");
            },
            &identities);
        b.ObserveBootHallMask(initial);
        b.Advance(1000);
        Require(Command(b, Operation::Begin) == Reason::None, "begin");
        b.Advance(100);
        b.ObserveHallMask(rootOcc);
        b.Advance(500);
        Require(Command(b, Operation::Commit, true) == Reason::None, "commit");
        b.Advance(1000);
        Expect(b, root, 0);
        uint64_t occ = rootOcc & ~(UINT64_C(1) << 62);
        b.ObserveHallMask(occ);
        occ |= UINT64_C(1) << 45;
        b.ObserveHallMask(occ);
        b.Advance(2100);
        Expect(b, white, 1);
        occ &= ~(UINT64_C(1) << 1);
        b.ObserveHallMask(occ);
        occ |= UINT64_C(1) << 18;
        b.ObserveHallMask(occ);
        b.Advance(2100);
        Expect(b, black, 2);
        Require(b.SettingsForPersistenceTest().SaveNow(), "save continued branch");
    }
    {
        test_support::BoundedHintEngine engine;
        Session b(cfg, engine, path);
        const uint64_t occ = (rootOcc & ~(UINT64_C(1) << 62) & ~(UINT64_C(1) << 1)) |
                             (UINT64_C(1) << 45) | (UINT64_C(1) << 18);
        b.ObserveBootHallMask(occ);
        b.Advance(1000);
        Expect(b, black, 2);
    }
    return failed ? 1 : 0;
}
