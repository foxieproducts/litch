#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "bounded_hint_engine.hpp"
#include "foxie_embedded/byte_order.hpp"
#include "hardware/status_led_chain_profile.hpp"
#include "modules/game_persistence_coordinator.hpp"
#include "modules/orientation.hpp"
#include "modules/ui_color_keys.hpp"
#include "virtual_litch_session.hpp"

namespace {
using Session = runtime::VirtualLitchSession;
using Game = modules::GamePersistenceCoordinator;
using namespace modules::guided_resume;
constexpr uint8_t E8 = 4, E7 = 12, D5 = 27, B4 = 33, E2 = 52, E1 = 60;
constexpr uint64_t Bit(uint8_t square) { return UINT64_C(1) << square; }
unsigned failures = 0;

void Check(bool value, const char* message) {
    if (!value) {
        ++failures;
        std::printf("[FAIL] %s\n", message);
    }
}

bool Dark(virtual_litch_color pixel) { return !(pixel.r || pixel.g || pixel.b || pixel.w); }

bool PlayerColor(virtual_litch_color pixel, bool green) {
    return green ? pixel.g > pixel.r && pixel.g > pixel.b
                 : pixel.b > pixel.r && pixel.b > pixel.g;
}

constexpr uint64_t Opening = UINT64_C(0xffff00000000ffff);
constexpr char OpeningFen[] = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
constexpr char StagedFen[] = "4k3/4P3/8/8/8/8/4p3/4K3 b - - 11 6";

struct Target { const char* fen; bool duck; bool automatic; };

void Stage(Session& board, Target target) {
    board.RunControlIngress([](void* context, modules::SettingsStore&,
                              modules::ControlMutationService&, Game& game) {
        const auto& target = *static_cast<Target*>(context);
        const bool duck = target.duck;
        modules::game_history::Position position;
        const auto variant = duck ? modules::game_history::Variant::Duck
                                  : modules::game_history::Variant::Classic;
        Check(modules::game_history::EncodePosition(target.fen, variant, duck ? D5 : 255U, position),
              "encode a distinct staged position");
        const auto history = game.GetGameHistoryPersistenceState();
        std::array<uint8_t, REQUEST_BYTES> request{};
        request[0] = 1U;
        request[1] = static_cast<uint8_t>(variant);
        fxe::WriteU32LE(41U, request.data() + 3U);
        std::copy(history.gameId.bytes.begin(), history.gameId.bytes.end(), request.begin() + 7);
        fxe::WriteU64LE(history.lineRevision, request.data() + 23U);
        fxe::WriteU16LE(duck ? 0U : 12U, request.data() + 31U);
        std::copy(position.bytes.begin(), position.bytes.end(), request.begin() + 33);
        Check(game.PrepareGuidedResume(request.data(), request.size()) &&
              game.CommandGuidedResume(41U, Operation::Begin, target.automatic) == Reason::None,
              "begin a held FEN or past-ply target through the normal coordinator");
    }, &target);
}

void Configure(Session& board, bool rotate, bool swapped) {
    auto& settings = board.SettingsForPersistenceTest();
    settings.Doc()["BOARD_ROTATE"] = rotate;
    settings.Doc()["GAME_FIRST_PLAYER"] = swapped ? 2U : 1U;
    settings.Doc()["WHITE_SQUARES_ON"] = false;
    settings.Doc()["MINIMAL_ANIMATIONS"] = swapped;
    settings.Doc()["AUTO_BRIGHTNESS"] = false;
    settings.Doc()["BRIGHTNESS"] = swapped && rotate ? 0U : 5U;
    settings.Doc()[modules::ui_color_keys::P1_END_PIECE_WHEEL] = 85U;  // Green
    settings.Doc()[modules::ui_color_keys::P2_END_PIECE_WHEEL] = 170U; // Blue
    settings.NotifyDocChanged();
    board.RunControlIngress([](void*, modules::SettingsStore&, modules::ControlMutationService&,
                               Game& game) {
        game.SetGameHistoryIdentityGenerator([](void*, modules::game_history::GameId& id) {
            id = {};
            id.bytes[0] = 19U;
            return true;
        }, nullptr);
        Check(game.ResetEngine(), "create the held opening");
    }, nullptr);
}

void CheckPlacement(const std::filesystem::path& path, bool rotate, bool swapped) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintEngine engine;
    Session board(config, engine, path.c_str());
    Configure(board, rotate, swapped);
    board.ObserveBootHallMask(UINT64_C(0xffff00000000ffff));
    board.Advance(3100U);
    const bool turned = modules::ComputeSquareRotate(rotate, swapped);
    const auto pixel = [&](uint8_t square, uint8_t slot) {
        return board.PhysicalFrame().pixels[4U * modules::MapSquareToPhysical(square, turned) +
                                            (turned ? (slot + 2U) % 4U : slot)];
    };
    const auto observe = [&](uint64_t logical) {
        uint64_t physical = 0;
        for (uint8_t sq = 0; sq < 64U; ++sq) {
            if (logical & Bit(sq)) physical |= Bit(modules::MapSquareToPhysical(sq, turned));
        }
        board.ObserveHallMask(physical);
    };
    const bool duck = rotate;
    Stage(board, {StagedFen, duck, false});
    board.Advance(100U);
    const uint64_t target = Bit(E8) | Bit(E7) | Bit(E2) | Bit(E1) | (duck ? Bit(D5) : 0U);
    const auto matchingPawns = [&] {
        for (uint8_t slot : {1U, 3U}) {
            Check(PlayerColor(pixel(E7, slot), !swapped) && PlayerColor(pixel(E2, slot), swapped),
                  "placed pawns use the staged piece colors, even on the opposite side of the board");
        }
        for (uint8_t slot : {0U, 2U}) {
            Check(Dark(pixel(E7, slot)) && Dark(pixel(E2, slot)), "placed pawns restore their square background");
        }
    };
    observe(Bit(E7) | Bit(E2) | Bit(B4));
    board.Advance(400U);
    matchingPawns();
    for (uint8_t rail : {0U, 2U}) {
        Check(PlayerColor(pixel(E8, rail), swapped) && PlayerColor(pixel(E1, rail), !swapped),
              "missing kings light both square LEDs in their configured player colors");
        if (duck) {
            const auto neutral = pixel(D5, rail);
            Check(neutral.r && neutral.g && neutral.b < neutral.g, "the missing Duck has yellow square LEDs");
        }
        const auto extra = pixel(B4, rail);
        Check(extra.r > extra.b && extra.g >= extra.b, "the gentle correction brackets the extra piece");
    }
    Check(Dark(pixel(E8, 1)) && Dark(pixel(E1, 3)) && Dark(pixel(D5, 1)),
          "empty centers remain dark while their square guides placement");

    // Keep the unrelated extra in place while seating a king, undoing that
    // progress, and waiting beyond the ordinary gameplay correction deadline.
    const auto extraRail = pixel(B4, 0U);
    const auto checkSteadyExtra = [&] {
        for (uint8_t rail : {0U, 2U}) {
            const auto current = pixel(B4, rail);
            Check(current.r == extraRail.r && current.g == extraRail.g &&
                      current.b == extraRail.b && current.w == extraRail.w,
                  "a parked extra keeps its amber rails through unrelated restore progress");
        }
        Check(board.EdgeCueIntent().kind != modules::EdgeLedCueKind::SetupComplete,
              "partial restore never plays the Ready sweep");
    };
    observe(Bit(E7) | Bit(E2) | Bit(B4) | Bit(E1));
    checkSteadyExtra();
    observe(Bit(E7) | Bit(E2) | Bit(B4));
    checkSteadyExtra();
    board.Advance(1700U);
    checkSteadyExtra();

    observe(target);
    // An old client can still hold a matched target pending app confirmation.
    for (uint32_t elapsed : {50U, 600U, 2300U, 3500U}) {
        board.Advance(elapsed);
        Check(board.PlacementModeActive(), "legacy setup still owns the matched board");
        matchingPawns();
        for (uint8_t slot : {1U, 3U}) {
            Check(PlayerColor(pixel(E8, slot), swapped) && PlayerColor(pixel(E1, slot), !swapped),
                  "the configured king color transfers to each detected piece");
            if (duck) {
                const auto neutral = pixel(D5, slot);
                Check(neutral.r && neutral.g && neutral.b < neutral.g, "the placed Duck has yellow piece LEDs");
            }
        }
        for (uint8_t rail : {0U, 2U}) {
            Check(Dark(pixel(E1, rail)) && Dark(pixel(E8, rail)) && Dark(pixel(D5, rail)),
                  "landing restores the ordinary square background");
        }
        bool unusedDark = true;
        for (uint8_t sq = 0; sq < 64U; ++sq) {
            if (!(target & Bit(sq))) {
                for (uint8_t slot : {0U, 1U, 2U, 3U}) unusedDark &= Dark(pixel(sq, slot));
            }
        }
        Check(unusedDark, "unused squares remain dark throughout the old glyph and marquee times");
        for (bool farEnd : {false, true}) {
            const auto button = hardware::V3_3PhysicalIndexForControl(farEnd, hardware::ControlLedRole::O);
            Check(Dark(board.PhysicalFrame().pixels[256U + button]),
                  "neither physical Circle advertises a placement action");
        }
    }
}
using Frame = std::array<virtual_litch_color, 256U + hardware::V3_3_STATUS_CHAIN_LED_COUNT>;

struct PlacementFrames {
    std::array<Frame, 5> board;
    std::array<Frame, 5> ready;
};

Frame Leds(const Session& board) {
    Frame frame{};
    const auto& mapped = board.PhysicalFrame();
    Check(mapped.led_count == frame.size(), "capture the complete physical S3 board and perimeter");
    std::copy_n(mapped.pixels, frame.size(), frame.begin());
    return frame;
}

PlacementFrames OpeningJourney(const std::filesystem::path& path, bool staged) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintEngine engine;
    Session board(config, engine, path.c_str());
    Configure(board, false, false);
    // Observe the complete sweep and its fade independently of the idle turn
    // animation, whose clock runs while a restored position is being persisted.
    board.SettingsForPersistenceTest().Doc()["TURN_ANIM_STYLE"] = "none";
    board.SettingsForPersistenceTest().NotifyDocChanged();
    // One square stays missing until the final Hall change. Both owners are represented.
    constexpr uint64_t partial = Opening & ~Bit(E2) & ~Bit(E7);
    board.ObserveBootHallMask(partial);
    board.Advance(3100U);
    if (staged) Stage(board, {OpeningFen, false, true});
    board.Advance(100U);

    PlacementFrames out{};
    out.board[0] = Leds(board);
    // One loose piece in a new, undecided game is a possible starting Duck.
    // Two extras are unambiguously misplaced in both entry points.
    board.ObserveHallMask(partial | Bit(B4) | Bit(D5));
    board.Advance(100U);
    out.board[1] = Leds(board);
    board.Advance(300U);
    out.board[2] = Leds(board);
    board.Advance(1200U);
    out.board[3] = Leds(board);
    board.ObserveHallMask(Opening & ~Bit(E2));
    board.Advance(300U);
    out.board[4] = Leds(board);

    board.ObserveHallMask(Opening);
    board.Advance(199U);
    Check(board.PlacementModeActive() && board.EdgeCueIntent().kind != modules::EdgeLedCueKind::SetupComplete,
          "both entry points wait for the final Hall reading to settle");
    // Staging also waits for the target's durable save before presenting Ready.
    for (unsigned i = 0; i < 500 && board.EdgeCueIntent().kind != modules::EdgeLedCueKind::SetupComplete; ++i) {
        board.Advance(1U);
    }
    const auto cue = board.EdgeCueIntent();
    Check(!board.PlacementModeActive() && cue.kind == modules::EdgeLedCueKind::SetupComplete,
          "the committed placement emits the ordinary setup-complete acknowledgement");
    if (cue.kind != modules::EdgeLedCueKind::SetupComplete) return out;
    uint32_t elapsed = 0U;
    const std::array<uint32_t, 5> cueAges = {0U, 220U, 1050U, 1700U, 1800U};
    for (size_t i = 0; i < cueAges.size(); ++i) {
        board.Advance(cueAges[i] - elapsed);
        elapsed = cueAges[i];
        out.ready[i] = Leds(board);
        const auto active = board.EdgeCueIntent();
        Check(elapsed < 1800U ? active.kind == cue.kind && active.startMs == cue.startMs : !active.IsActive(),
              "one unchanged Ready cue runs through its handoff and expires");
        if (elapsed == 220U) {
            Check(std::any_of(out.ready[i].begin() + 256U, out.ready[i].end(),
                              [](const auto& pixel) { return !Dark(pixel); }),
                  "the setup-complete cue visibly lights the physical perimeter");
        }
    }
    board.Advance(2200U);
    Check(!board.EdgeCueIntent().IsActive(), "an unchanged settled board does not replay Ready");
    return out;
}

void Compare(const Frame& first, const Frame& second, size_t begin, size_t end, size_t epoch,
             const char* message) {
    for (size_t i = begin; i < end; ++i) {
        const auto a = first[i], b = second[i];
        if (a.r != b.r || a.g != b.g || a.b != b.b || a.w != b.w) {
            std::printf("[PLACEMENT_PIXEL] sample=%zu pixel=%zu opening=%u/%u/%u/%u staged=%u/%u/%u/%u\n",
                        epoch, i, a.r, a.g, a.b, a.w, b.r, b.g, b.b, b.w);
            Check(false, message);
            return;
        }
    }
}

void CompareEntryPoints(const std::filesystem::path& dir) {
    const auto opening = OpeningJourney(dir / "opening.json", false);
    const auto staged = OpeningJourney(dir / "staged.json", true);
    for (size_t i = 0; i < opening.board.size(); ++i) {
        Compare(opening.board[i], staged.board[i], 0, 256, i,
                "ordinary and restored targets produce identical physical square and piece LEDs");
    }
    for (size_t i = 0; i < opening.ready.size(); ++i) {
        Compare(opening.ready[i], staged.ready[i], 256, opening.ready[i].size(), i,
                "ordinary and restored placements show the same physical Ready sweep at equal cue ages");
    }
}
} // namespace

int main() {
    // The firmware settings service requires room for its .tmp and .bak suffixes.
    const auto directory = std::filesystem::path("/tmp") / ("litch-led-" + std::to_string(getpid()));
    if (!std::filesystem::create_directory(directory)) return 1;
    for (bool rotate : {false, true}) {
        for (bool swapped : {false, true}) {
            const auto filename = std::to_string(unsigned(rotate) * 2U + unsigned(swapped));
            CheckPlacement(std::filesystem::path(directory) / (filename + ".json"), rotate, swapped);
        }
    }
    CompareEntryPoints(directory);
    std::filesystem::remove_all(directory);
    std::printf("[GUIDED_PLACEMENT_LEDS] failures=%u\n", failures);
    return failures ? 1 : 0;
}
