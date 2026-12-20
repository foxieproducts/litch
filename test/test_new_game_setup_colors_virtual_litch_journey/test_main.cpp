#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <string>

#include "bounded_hint_engine.hpp"
#include "hardware/board_led_output_mapping.hpp"
#include "modules/orientation.hpp"
#include "runtime/chess_interaction_model.hpp"

namespace {

constexpr uint64_t OPENING = UINT64_C(0xFFFF00000000FFFF);
constexpr uint8_t SOURCES[] = {53U, 12U, 54U, 3U}; // f2, e7, g2, d8
constexpr uint8_t DESTINATIONS[] = {45U, 28U, 38U, 39U}; // f3, e5, g4, h4#
using Button = runtime::VirtualLitchPhysicalButton;
int g_failures = 0;

void Check(const bool condition, const char* message) {
    if (condition) return;
    ++g_failures;
    std::printf("[FAIL] NEW_GAME_SETUP_COLORS: %s\n", message);
}

bool Equal(const virtual_litch_color a, const virtual_litch_color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.w == b.w;
}

bool Black(const virtual_litch_color color) {
    return color.r == 0U && color.g == 0U && color.b == 0U && color.w == 0U;
}

bool OwnerColor(const virtual_litch_color color, const bool blue) {
    return blue ? color.b > color.r && color.b > color.g
                : color.r > color.b && color.r > color.g;
}

bool Observe(runtime::VirtualLitchSession& session, const uint64_t logical) {
    const bool rotate = modules::ComputeSquareRotate(
        session.BoardRotate(), session.FirstPlayerIsP2());
    uint64_t physical = 0ULL;
    for (uint8_t square = 0U; square < 64U; ++square) {
        if ((logical & (UINT64_C(1) << square)) != 0ULL) {
            physical |= UINT64_C(1) << modules::MapSquareToPhysical(square, rotate);
        }
    }
    return session.ObserveHallMask(physical) == VIRTUAL_LITCH_OK &&
        session.State().physical_occupied_mask == logical;
}

bool Set(runtime::VirtualLitchSession& session, const char* key, const char* value) {
    modules::ControlMutationOutcome outcome;
    return session.MutateSettingJson(450U, key, value, outcome) == VIRTUAL_LITCH_OK &&
        (outcome.status == modules::ControlMutationStatus::Applied ||
         outcome.status == modules::ControlMutationStatus::Noop);
}

bool ButtonDown(runtime::VirtualLitchSession& session, const Button button,
                const bool down) {
    const bool rotate = modules::ComputeSquareRotate(
        session.BoardRotate(), session.FirstPlayerIsP2());
    return session.SetButtonDown(rotate ? VIRTUAL_LITCH_OWNER_P2 : VIRTUAL_LITCH_OWNER_P1,
                                 button, down) == VIRTUAL_LITCH_OK &&
        session.Advance(30U) == VIRTUAL_LITCH_OK;
}

bool Move(runtime::VirtualLitchSession& session, uint64_t& occupancy,
          const uint8_t from, const uint8_t to) {
    const uint8_t history = session.UndoHistoryMoveCount();
    occupancy &= ~(UINT64_C(1) << from);
    if (!Observe(session, occupancy)) return false;
    occupancy |= UINT64_C(1) << to;
    return Observe(session, occupancy) && session.Advance(2200U) == VIRTUAL_LITCH_OK &&
        session.UndoHistoryMoveCount() == history + 1U &&
        session.State().expected_occupied_mask == occupancy &&
        session.State().pending_action_token == 0U;
}

bool PlayEightPlyRerackLine(runtime::VirtualLitchSession& session,
                            uint64_t& occupancy) {
    return Move(session, occupancy, 52U, 36U) && // e2-e4
        Move(session, occupancy, 12U, 28U) && // e7-e5
        Move(session, occupancy, 62U, 45U) && // Ng1-f3
        Move(session, occupancy, 1U, 18U) && // Nb8-c6
        Move(session, occupancy, 61U, 25U) && // Bf1-b5
        Move(session, occupancy, 8U, 16U) && // a7-a6
        Move(session, occupancy, 25U, 32U) && // Bb5-a4
        Move(session, occupancy, 18U, 35U); // Nc6-d4
}

bool RedFault(const runtime::VirtualLitchSession& session) {
    for (const auto color : session.SemanticFrame().status) {
        if (color.r == 0U || color.r <= color.g || color.r <= color.b) return false;
    }
    return true;
}

uint8_t StatusPalettes(const runtime::VirtualLitchSession& session) {
    uint8_t palettes = 0U;
    for (const auto color : session.SemanticFrame().status) {
        if (OwnerColor(color, false)) palettes |= 1U;
        if (OwnerColor(color, true)) palettes |= 2U;
    }
    return palettes;
}

uint32_t ControlEnergy(const runtime::VirtualLitchSession& session,
                      const hardware::ControlLedRole role,
                      const bool p2) {
    const uint16_t index = static_cast<uint16_t>(256U +
        hardware::V3_3PhysicalIndexForLogicalControl(p2, role, false));
    const auto color = session.PhysicalFrame().pixels[index];
    return uint32_t(color.r) + color.g + color.b;
}

virtual_litch_color ControlColor(const runtime::VirtualLitchSession& session,
                                 const hardware::ControlLedRole role,
                                 const bool p2) {
    const uint16_t index = static_cast<uint16_t>(256U +
        hardware::V3_3PhysicalIndexForLogicalControl(p2, role, false));
    return session.PhysicalFrame().pixels[index];
}

bool BrightGreenControlPair(const runtime::VirtualLitchSession& session,
                            const bool p2) {
    const auto isGreen = [](const virtual_litch_color color) {
        return color.g > color.r && color.g > color.b;
    };
    return isGreen(ControlColor(session, hardware::ControlLedRole::X, p2)) &&
        isGreen(ControlColor(session, hardware::ControlLedRole::O, p2));
}

uint32_t StatusEnergy(const runtime::VirtualLitchSession& session) {
    uint32_t energy = 0U;
    for (const auto color : session.SemanticFrame().status) {
        energy += uint32_t(color.r) + color.g + color.b;
    }
    return energy;
}

uint32_t SquareLuma(const runtime::VirtualLitchSession& session,
                    const uint8_t square) {
    const auto color = session.SemanticFrame().board[square][0U];
    return uint32_t(color.r) * 3U + uint32_t(color.g) * 6U + color.b;
}

void RunReturnedHomeGuidedReset() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    {
        test_support::BoundedHintSession recentMove(config);
        auto& recent = recentMove.session;
        uint64_t recentOccupancy = OPENING;
        Check(recent.Reset() == VIRTUAL_LITCH_OK &&
                  Observe(recent, recentOccupancy) &&
                  recent.Advance(2200U) == VIRTUAL_LITCH_OK &&
                  Move(recent, recentOccupancy, 52U, 36U),
              "complete a recent move for the automatic takeback negative control");
        recentOccupancy &= ~(UINT64_C(1) << 36U);
        Check(Observe(recent, recentOccupancy),
              "lift the recent move before automatic takeback");
        recentOccupancy |= UINT64_C(1) << 52U;
        Check(Observe(recent, recentOccupancy) &&
                  recent.State().expected_occupied_mask == OPENING &&
                  recent.State().physical_occupied_mask == OPENING &&
                  recent.UndoHistoryMoveCount() == 0U,
              "recent return remains the existing automatic takeback without setup reset");
    }
    test_support::BoundedHintSession fixture(config);
    auto& session = fixture.session;
    uint64_t occupancy = OPENING;
    Check(session.Reset() == VIRTUAL_LITCH_OK && Observe(session, occupancy) &&
              session.Advance(2200U) == VIRTUAL_LITCH_OK,
          "board reaches ready before a completed game");
    for (uint8_t move = 0U; move < 4U; ++move) {
        Check(Move(session, occupancy, SOURCES[move], DESTINATIONS[move]),
              "complete the accepted Fool's Mate game before setup guidance");
    }
    Check(fixture.engine.IsInCheckmate(modules::SideToMove::White),
          "terminal game is the supported returned-home setup case");
    const auto history = session.UndoHistoryMoveCount();
    occupancy &= ~(UINT64_C(1) << DESTINATIONS[2]);
    const bool lifted = Observe(session, occupancy);
    occupancy |= UINT64_C(1) << SOURCES[2];
    const bool dropped = Observe(session, occupancy);
    Check(lifted && dropped &&
              session.State().expected_occupied_mask != occupancy &&
              session.State().interaction_phase ==
                  static_cast<uint8_t>(runtime::ChessInteractionPhase::Idle),
          "returning a non-last moved piece to its vacant home square creates correction without takeback");

    Check(SquareLuma(session, SOURCES[2]) < SquareLuma(session, DESTINATIONS[2]),
          "returned starting square renders dimmer than its same-color middle-rank vacancy");

    const auto beforeX = ControlEnergy(session, hardware::ControlLedRole::X, false);
    const auto beforeO = ControlEnergy(session, hardware::ControlLedRole::O, false);
    Check(beforeX > 0U && beforeO > 0U &&
              ControlEnergy(session, hardware::ControlLedRole::X, true) > 0U &&
              ControlEnergy(session, hardware::ControlLedRole::O, true) > 0U,
          "both X/O control pairs are gently lit at both ends during guidance");

    Check(ButtonDown(session, Button::X, true) &&
              ButtonDown(session, Button::O, true) &&
              session.Advance(969U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == history,
          "terminal guided reset has not committed before its one-second hold");
    Check(session.Advance(1U) == VIRTUAL_LITCH_OK,
          "terminal guided reset reaches the one-second hold threshold");
    for (uint16_t i = 0U; i < 500U && session.UndoHistoryMoveCount() != 0U; ++i) {
        if (session.Advance(1U) != VIRTUAL_LITCH_OK) break;
    }
    Check(session.UndoHistoryMoveCount() == 0U &&
              session.State().expected_occupied_mask == OPENING,
          "one-second guided hold resets the completed game exactly once");
    Check(ButtonDown(session, Button::X, false) &&
              ButtonDown(session, Button::O, false) &&
              session.Advance(1200U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == 0U,
          "terminal guided release does not retrigger New Game");

}

void RunInProgressReturnedHomeGuidance() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession fixture(config);
    auto& session = fixture.session;
    uint64_t occupancy = OPENING;
    Check(session.Reset() == VIRTUAL_LITCH_OK && Observe(session, occupancy) &&
              session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              Move(session, occupancy, 52U, 36U),
          "make a normal in-progress Classic move before returned-home guidance");
    Check(session.Advance(1100U) == VIRTUAL_LITCH_OK,
          "let the ordinary automatic takeback grace expire");
    occupancy &= ~(UINT64_C(1) << 36U);
    const bool lifted = Observe(session, occupancy);
    occupancy |= UINT64_C(1) << 52U;
    const bool dropped = Observe(session, occupancy);
    Check(lifted && dropped &&
              session.State().expected_occupied_mask != occupancy &&
              session.State().physical_occupied_mask == occupancy,
          "a post-grace return in an unfinished game enters setup guidance");
    Check(SquareLuma(session, 52U) < SquareLuma(session, 36U),
          "in-progress guidance keeps the returned home square visibly dimmer than the missing piece square");
    const uint8_t history = session.UndoHistoryMoveCount();
    const auto beforeX = ControlEnergy(session, hardware::ControlLedRole::X, false);
    const auto beforeO = ControlEnergy(session, hardware::ControlLedRole::O, false);
    Check(ButtonDown(session, Button::O, true) &&
              session.UndoHistoryMoveCount() == history &&
              session.State().expected_occupied_mask != occupancy,
          "single O keeps its ordinary action and does not alter the held game");
    Check(ControlEnergy(session, hardware::ControlLedRole::X, false) > beforeX &&
              ControlEnergy(session, hardware::ControlLedRole::O, false) > beforeO &&
              ControlEnergy(session, hardware::ControlLedRole::X, true) > 0U &&
              ControlEnergy(session, hardware::ControlLedRole::O, true) > 0U,
          "single face press brightens both controls at both ends during guidance");
    Check(ButtonDown(session, Button::O, false),
          "single face press releases without arming a reset");
    Check(ButtonDown(session, Button::O, true) &&
              ButtonDown(session, Button::X, true),
          "same-end X+O chord begins one-second reset on the in-progress game");
    const uint32_t fillStartEnergy = StatusEnergy(session);
    Check(session.Advance(450U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == history &&
              session.State().expected_occupied_mask != occupancy,
          "guided reset mid-fill preserves the in-progress game");
    Check(StatusEnergy(session) > fillStartEnergy,
          "guided reset perimeter shows real mid-fill progress");
    Check(session.Advance(519U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == history,
          "guided reset remains uncommitted at 999ms from chord start");
    Check(session.Advance(1U) == VIRTUAL_LITCH_OK,
          "guided reset reaches the captured one-second threshold");
    for (uint16_t i = 0U; i < 500U && session.UndoHistoryMoveCount() != 0U; ++i) {
        if (session.Advance(1U) != VIRTUAL_LITCH_OK) break;
    }
    Check(session.UndoHistoryMoveCount() == 0U &&
              session.State().expected_occupied_mask == OPENING,
          "one-second guided hold performs New Game exactly once");
    Check(ButtonDown(session, Button::O, false) &&
              ButtonDown(session, Button::X, false) &&
              session.Advance(1200U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == 0U,
          "release after guided New Game does not retrigger it");
}

void RunColdReloadedE4E5ReRackGuidance() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    const std::string path = "build/test_new_game_setup_cold_reload.json";
    for (const char* suffix : {"", ".bak", ".tmp"}) {
        (void)std::remove((path + suffix).c_str());
    }

    uint64_t savedOccupancy = OPENING;
    {
        test_support::BoundedHintSession beforeBoot(config, path.c_str());
        auto& board = beforeBoot.session;
        Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, savedOccupancy) &&
                  board.Advance(2200U) == VIRTUAL_LITCH_OK &&
                  Move(board, savedOccupancy, 52U, 36U) &&
                  Move(board, savedOccupancy, 12U, 28U),
              "persist a real two-ply e2-e4/e7-e5 game before virtual power loss");
        Check(board.UndoHistoryMoveCount() == 2U &&
                  board.State().expected_occupied_mask == savedOccupancy &&
                  board.SettingsForPersistenceTest().SaveNowBlocking(),
              "durably flush the accepted game position and move history");
    }

    test_support::BoundedHintSession afterBoot(config, path.c_str());
    auto& board = afterBoot.session;
    Check(board.Reset() == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 2U,
          "a fresh Virtual Litch instance reloads the saved two-ply game");
    board.ObserveBootHallMask(savedOccupancy);
    Check(board.Advance(3000U) == VIRTUAL_LITCH_OK &&
              board.State().physical_occupied_mask == savedOccupancy &&
              board.State().expected_occupied_mask == savedOccupancy,
          "the rebooted board begins with a fresh matching Hall snapshot at e4/e5");
    Check(ControlEnergy(board, hardware::ControlLedRole::X, false) == 0U &&
              ControlEnergy(board, hardware::ControlLedRole::O, false) == 0U,
          "a matching restored game does not show the setup reset cue");

    Check(board.Advance(1100U) == VIRTUAL_LITCH_OK,
          "allow ordinary post-boot takeback grace to expire");
    uint64_t occupancy = savedOccupancy;
    occupancy &= ~(UINT64_C(1) << 36U);
    const bool lifted = Observe(board, occupancy);
    occupancy |= UINT64_C(1) << 52U;
    const bool returned = Observe(board, occupancy);
    Check(lifted && returned && board.State().physical_occupied_mask == occupancy &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 2U,
          "after reboot and re-rack, e4-to-e2 remains a correction in the saved game");

    const uint32_t initialP1x = ControlEnergy(board, hardware::ControlLedRole::X, false);
    const uint32_t initialP1o = ControlEnergy(board, hardware::ControlLedRole::O, false);
    const uint32_t initialP2x = ControlEnergy(board, hardware::ControlLedRole::X, true);
    const uint32_t initialP2o = ControlEnergy(board, hardware::ControlLedRole::O, true);
    const auto isGreen = [](const virtual_litch_color color) {
        return color.g > 0U && color.g > color.r && color.g > color.b;
    };
    Check(isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
          "cold-reloaded e4-to-e2 guidance lights X/O green at both ends");
    Check(SquareLuma(board, 52U) < SquareLuma(board, 36U),
          "cold-reloaded home square stays dimmer than the missing pawn square");

    uint32_t minP1x = initialP1x, maxP1x = initialP1x;
    uint32_t minP1o = initialP1o, maxP1o = initialP1o;
    uint32_t minP2x = initialP2x, maxP2x = initialP2x;
    uint32_t minP2o = initialP2o, maxP2o = initialP2o;
    bool pulseStayedGreen = true;
    bool squareContrastRemains = true;
    for (uint8_t frame = 0U; frame < 5U; ++frame) {
        Check(board.Advance(200U) == VIRTUAL_LITCH_OK,
              "advance a real rendered control frame during the cue");
        const uint32_t p1x = ControlEnergy(board, hardware::ControlLedRole::X, false);
        const uint32_t p1o = ControlEnergy(board, hardware::ControlLedRole::O, false);
        const uint32_t p2x = ControlEnergy(board, hardware::ControlLedRole::X, true);
        const uint32_t p2o = ControlEnergy(board, hardware::ControlLedRole::O, true);
        minP1x = std::min(minP1x, p1x); maxP1x = std::max(maxP1x, p1x);
        minP1o = std::min(minP1o, p1o); maxP1o = std::max(maxP1o, p1o);
        minP2x = std::min(minP2x, p2x); maxP2x = std::max(maxP2x, p2x);
        minP2o = std::min(minP2o, p2o); maxP2o = std::max(maxP2o, p2o);
        pulseStayedGreen = pulseStayedGreen &&
            isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
            isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
            isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
            isGreen(ControlColor(board, hardware::ControlLedRole::O, true));
        squareContrastRemains = squareContrastRemains &&
            SquareLuma(board, 52U) < SquareLuma(board, 36U);
    }
    Check(maxP1x > minP1x && maxP1o > minP1o &&
              maxP2x > minP2x && maxP2o > minP2o,
          "both X/O controls pulse across rendered frames at both ends");
    Check(pulseStayedGreen,
          "the two-end X/O breathing pulse stays green in every sampled frame");
    Check(squareContrastRemains,
          "home-square dimming remains visible over the saved-piece guidance frames");

    occupancy &= ~(UINT64_C(1) << 52U);
    const bool correctionLifted = Observe(board, occupancy);
    occupancy |= UINT64_C(1) << 36U;
    const bool correctionRestored = Observe(board, occupancy);
    Check(correctionLifted && correctionRestored &&
              board.Advance(2200U) == VIRTUAL_LITCH_OK &&
              board.State().physical_occupied_mask == savedOccupancy &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 2U,
          "returning the pawn to its accepted square cancels setup intent without undoing play");
    Check(!isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
          "the green reset cue clears once the saved position is restored");

    occupancy &= ~(UINT64_C(1) << 36U);
    const bool liftedAgain = Observe(board, occupancy);
    occupancy |= UINT64_C(1) << 52U;
    const bool returnedAgain = Observe(board, occupancy);
    Check(liftedAgain && returnedAgain &&
              isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
          "a new physical return re-arms guidance after the correction is completed");

    occupancy &= ~(UINT64_C(1) << 28U);
    const bool opponentPawnLifted = Observe(board, occupancy);
    occupancy |= UINT64_C(1) << 12U;
    const bool opponentPawnReturned = Observe(board, occupancy);
    Check(opponentPawnLifted && opponentPawnReturned &&
              board.State().physical_occupied_mask == OPENING &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 2U,
          "returning the opponent pawn also leaves the saved game unchanged until reset");
    Check(ControlEnergy(board, hardware::ControlLedRole::X, false) > 0U &&
              ControlEnergy(board, hardware::ControlLedRole::O, false) > 0U &&
              ControlEnergy(board, hardware::ControlLedRole::X, true) > 0U &&
              ControlEnergy(board, hardware::ControlLedRole::O, true) > 0U,
          "sequentially returning both moved pawns keeps both-end X/O guidance visible");

    const uint8_t heldHistory = board.UndoHistoryMoveCount();
    Check(ButtonDown(board, Button::X, true) && ButtonDown(board, Button::O, true),
          "same-end X+O enters the guided reset only after explicit hold");
    const uint32_t fillStart = StatusEnergy(board);
    Check(board.Advance(450U) == VIRTUAL_LITCH_OK &&
              board.UndoHistoryMoveCount() == heldHistory &&
              board.State().expected_occupied_mask == savedOccupancy,
          "guided hold leaves the saved game intact while the perimeter fills");
    Check(StatusEnergy(board) > fillStart &&
              board.Advance(519U) == VIRTUAL_LITCH_OK &&
              board.UndoHistoryMoveCount() == heldHistory,
          "guided reset shows progress and remains uncommitted before one second");
    Check(board.Advance(1U) == VIRTUAL_LITCH_OK,
          "guided reset reaches its one-second threshold after cold reload");
    for (uint16_t i = 0U; i < 500U && board.UndoHistoryMoveCount() != 0U; ++i) {
        if (board.Advance(1U) != VIRTUAL_LITCH_OK) break;
    }
    Check(board.UndoHistoryMoveCount() == 0U &&
              board.State().expected_occupied_mask == OPENING,
          "one-second guided hold resets the cold-reloaded game exactly once");
    Check(ButtonDown(board, Button::X, false) && ButtonDown(board, Button::O, false) &&
              board.Advance(1200U) == VIRTUAL_LITCH_OK &&
              board.UndoHistoryMoveCount() == 0U,
          "releasing the cold-reloaded guided hold does not retrigger reset");
    for (const char* suffix : {"", ".bak", ".tmp"}) {
        (void)std::remove((path + suffix).c_str());
    }
}

void RunColdBootPartialAndFullRerackGuidance() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    const auto runBootMask = [&](const char* path, const uint64_t bootMask,
                                 const uint8_t homeSquare,
                                 const uint8_t missingSquare, const char* label) {
        for (const char* suffix : {"", ".bak", ".tmp"}) {
            (void)std::remove((std::string(path) + suffix).c_str());
        }
        uint64_t savedOccupancy = OPENING;
        {
            test_support::BoundedHintSession beforeBoot(config, path);
            auto& board = beforeBoot.session;
            Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, savedOccupancy) &&
                      board.Advance(2200U) == VIRTUAL_LITCH_OK &&
                      PlayEightPlyRerackLine(board, savedOccupancy) &&
                      board.UndoHistoryMoveCount() == 8U &&
                      board.SettingsForPersistenceTest().SaveNowBlocking(),
                  label);
        }
        {
            test_support::BoundedHintSession afterBoot(config, path);
            auto& board = afterBoot.session;
            Check(board.Reset() == VIRTUAL_LITCH_OK &&
                      board.State().expected_occupied_mask == savedOccupancy &&
                      board.UndoHistoryMoveCount() == 8U,
                  "reload the accepted game independently of its boot Hall occupancy");
            board.ObserveBootHallMask(bootMask);
            Check(board.Advance(3000U) == VIRTUAL_LITCH_OK &&
                      board.State().physical_occupied_mask == bootMask &&
                      board.State().expected_occupied_mask == savedOccupancy &&
                      board.UndoHistoryMoveCount() == 8U &&
                      board.State().interaction_phase ==
                          static_cast<uint8_t>(runtime::ChessInteractionPhase::Idle) &&
                      board.PlacementModeActive(),
                  "boot recovery keeps the accepted eight-ply game and ordinary placement state");
            const auto restoredHome = board.HomeStateSnapshot();
            Check(restoredHome.whiteLastMoveValid && restoredHome.blackLastMoveValid,
                  "the boot placement witness comes from persisted accepted play");
            const auto isGreen = [](const virtual_litch_color color) {
                return color.g > 0U && color.g > color.r && color.g > color.b;
            };
            Check(isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
                      isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
                      isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
                      isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
                  "accepted play and home/middle occupancy expose green X/O during boot placement");
            Check(SquareLuma(board, homeSquare) < SquareLuma(board, missingSquare),
                  "boot re-rack dims a home square more than its missing moved-piece square");

            uint32_t minX = ControlEnergy(board, hardware::ControlLedRole::X, false);
            uint32_t maxX = minX;
            uint32_t minO = ControlEnergy(board, hardware::ControlLedRole::O, true);
            uint32_t maxO = minO;
            bool bootPulseStayedGreen = true;
            bool bootSquareContrastRemains = true;
            for (uint8_t frame = 0U; frame < 5U; ++frame) {
                Check(board.Advance(200U) == VIRTUAL_LITCH_OK,
                      "render guidance while a previously played game is in boot recovery");
                const uint32_t x = ControlEnergy(board, hardware::ControlLedRole::X, false);
                const uint32_t o = ControlEnergy(board, hardware::ControlLedRole::O, true);
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minO = std::min(minO, o); maxO = std::max(maxO, o);
                bootPulseStayedGreen = bootPulseStayedGreen &&
                    isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
                    isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
                    isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
                    isGreen(ControlColor(board, hardware::ControlLedRole::O, true));
                bootSquareContrastRemains = bootSquareContrastRemains &&
                    SquareLuma(board, homeSquare) < SquareLuma(board, missingSquare);
            }
            Check(maxX > minX && maxO > minO && bootPulseStayedGreen &&
                      bootSquareContrastRemains &&
                      board.State().expected_occupied_mask == savedOccupancy &&
                      board.State().physical_occupied_mask == bootMask &&
                      board.UndoHistoryMoveCount() == 8U,
                  "boot recovery cue pulses without changing the saved or physical position");
        }
        for (const char* suffix : {"", ".bak", ".tmp"}) {
            (void)std::remove((std::string(path) + suffix).c_str());
        }
    };

    uint64_t expected = OPENING;
    expected &= ~(UINT64_C(1) << 52U); expected |= UINT64_C(1) << 36U;
    expected &= ~(UINT64_C(1) << 12U); expected |= UINT64_C(1) << 28U;
    expected &= ~(UINT64_C(1) << 62U); expected |= UINT64_C(1) << 45U;
    expected &= ~(UINT64_C(1) << 1U); expected |= UINT64_C(1) << 18U;
    expected &= ~(UINT64_C(1) << 61U); expected |= UINT64_C(1) << 25U;
    expected &= ~(UINT64_C(1) << 8U); expected |= UINT64_C(1) << 16U;
    expected &= ~(UINT64_C(1) << 25U); expected |= UINT64_C(1) << 32U;
    expected &= ~(UINT64_C(1) << 18U); expected |= UINT64_C(1) << 35U;
    const uint64_t partialReRack =
        (expected & ~(UINT64_C(1) << 28U)) | (UINT64_C(1) << 12U);
    runBootMask("build/test_new_game_setup_boot_partial.json", partialReRack,
                12U, 28U,
                "save the accepted eight-ply game before partial boot re-rack");
    runBootMask("build/test_new_game_setup_boot_full.json", OPENING, 52U, 36U,
                "save the accepted eight-ply game before full boot re-rack");
}

void RunColdReloadOlderPawnReturnGuidance() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    const std::string path = "build/test_new_game_setup_older_return.json";
    for (const char* suffix : {"", ".bak", ".tmp"}) {
        (void)std::remove((path + suffix).c_str());
    }

    uint64_t savedOccupancy = OPENING;
    {
        test_support::BoundedHintSession beforeBoot(config, path.c_str());
        auto& board = beforeBoot.session;
        Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, savedOccupancy) &&
                  board.Advance(2200U) == VIRTUAL_LITCH_OK &&
                  PlayEightPlyRerackLine(board, savedOccupancy) &&
                  board.UndoHistoryMoveCount() == 8U &&
                  board.SettingsForPersistenceTest().SaveNowBlocking(),
              "save a real eight-ply game with the old e4 pawn away from its last-move role");
    }

    test_support::BoundedHintSession afterBoot(config, path.c_str());
    auto& board = afterBoot.session;
    Check(board.Reset() == VIRTUAL_LITCH_OK &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 8U,
          "cold reload the accepted eight-ply game and move history");
    board.ObserveBootHallMask(savedOccupancy);
    Check(board.Advance(3000U) == VIRTUAL_LITCH_OK &&
              board.State().physical_occupied_mask == savedOccupancy,
          "boot with the real eight-ply physical position initially matching");
    const auto home = board.HomeStateSnapshot();
    Check(home.whiteLastMoveValid && home.blackLastMoveValid &&
              home.whiteLastMoveFromSquare == 25U &&
              home.blackLastMoveFromSquare == 18U,
          "the most recent accepted moves are bishop and knight moves, not the old e-pawn");
    Check(board.Advance(1100U) == VIRTUAL_LITCH_OK,
          "allow takeback grace to expire before returning the older pawn");

    uint64_t occupancy = savedOccupancy & ~(UINT64_C(1) << 36U);
    const bool lifted = Observe(board, occupancy);
    occupancy |= UINT64_C(1) << 52U;
    const bool returned = Observe(board, occupancy);
    const auto isGreen = [](const virtual_litch_color color) {
        return color.g > 0U && color.g > color.r && color.g > color.b;
    };
    Check(lifted && returned && board.State().interaction_phase ==
              static_cast<uint8_t>(runtime::ChessInteractionPhase::PieceLifted) &&
              (board.State().human_illegal_mask & (UINT64_C(1) << 52U)) != 0ULL &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 8U,
          "returning the non-last e4 pawn is feedback only and preserves all eight plies");
    Check(isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
              isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
          "an older accepted pawn return still guides both X/O controls at both ends");

    uint32_t minP1 = ControlEnergy(board, hardware::ControlLedRole::X, false);
    uint32_t maxP1 = minP1;
    uint32_t minP2 = ControlEnergy(board, hardware::ControlLedRole::O, true);
    uint32_t maxP2 = minP2;
    for (uint8_t frame = 0U; frame < 5U; ++frame) {
        Check(board.Advance(200U) == VIRTUAL_LITCH_OK,
              "render the older-pawn guidance through real Virtual Litch frames");
        const uint32_t p1 = ControlEnergy(board, hardware::ControlLedRole::X, false);
        const uint32_t p2 = ControlEnergy(board, hardware::ControlLedRole::O, true);
        minP1 = std::min(minP1, p1); maxP1 = std::max(maxP1, p1);
        minP2 = std::min(minP2, p2); maxP2 = std::max(maxP2, p2);
    }
    Check(maxP1 > minP1 && maxP2 > minP2 &&
              board.State().expected_occupied_mask == savedOccupancy &&
              board.UndoHistoryMoveCount() == 8U,
          "older-pawn green pulse continues without changing the saved game");
    for (const char* suffix : {"", ".bak", ".tmp"}) {
        (void)std::remove((path + suffix).c_str());
    }
}

void RunLegalReturnToHomeDoesNotGuideReset() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession fixture(config);
    auto& board = fixture.session;
    uint64_t occupancy = OPENING;
    Check(board.Reset() == VIRTUAL_LITCH_OK && Observe(board, occupancy) &&
              board.Advance(2200U) == VIRTUAL_LITCH_OK &&
              Move(board, occupancy, 62U, 45U) && // Ng1-f3
              Move(board, occupancy, 6U, 21U) && // Ng8-f6
              Move(board, occupancy, 45U, 62U), // Nf3-g1
          "accept a legal knight return to its home square");
    const auto isGreen = [](const virtual_litch_color color) {
        return color.g > 0U && color.g > color.r && color.g > color.b;
    };
    Check(board.State().physical_occupied_mask == board.State().expected_occupied_mask &&
              board.UndoHistoryMoveCount() == 3U,
          "a legal return is committed as ordinary game play");
    Check(!isGreen(ControlColor(board, hardware::ControlLedRole::X, false)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::O, false)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::X, true)) &&
              !isGreen(ControlColor(board, hardware::ControlLedRole::O, true)),
          "a legal home-square move does not enter new-game guidance");
}

void RunXPressKeepsGuidanceGentle() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession fixture(config);
    auto& session = fixture.session;
    uint64_t occupancy = OPENING;
    Check(session.Reset() == VIRTUAL_LITCH_OK && Observe(session, occupancy) &&
              session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              Move(session, occupancy, 52U, 36U) &&
              session.Advance(1100U) == VIRTUAL_LITCH_OK,
          "prepare an unfinished game beyond the automatic takeback grace for X feedback");
    occupancy &= ~(UINT64_C(1) << 36U);
    const bool lifted = Observe(session, occupancy);
    occupancy |= UINT64_C(1) << 52U;
    const bool dropped = Observe(session, occupancy);
    const uint32_t beforeX = ControlEnergy(session, hardware::ControlLedRole::X, false);
    const uint32_t beforeO = ControlEnergy(session, hardware::ControlLedRole::O, false);
    const uint32_t beforeFarX = ControlEnergy(session, hardware::ControlLedRole::X, true);
    const uint32_t beforeFarO = ControlEnergy(session, hardware::ControlLedRole::O, true);
    const uint8_t history = session.UndoHistoryMoveCount();
    Check(lifted && dropped && ButtonDown(session, Button::X, true) &&
              session.UndoHistoryMoveCount() == history &&
              session.State().expected_occupied_mask != occupancy,
          "single X remains an ordinary pending input without changing the held game");
    Check(ControlEnergy(session, hardware::ControlLedRole::X, false) <= beforeX + 16U &&
              ControlEnergy(session, hardware::ControlLedRole::O, false) <= beforeO + 16U &&
              ControlEnergy(session, hardware::ControlLedRole::X, true) <= beforeFarX + 16U &&
              ControlEnergy(session, hardware::ControlLedRole::O, true) <= beforeFarO + 16U,
          "single X keeps gentle setup guidance without restarting a bright green pair pulse");
    Check(ButtonDown(session, Button::X, false) &&
              session.UndoHistoryMoveCount() == history,
          "single X release does not reset or discard the in-progress game");
}

void RunOrdinaryXUndoDoesNotStartSetupGuidance() {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession fixture(config);
    auto& session = fixture.session;
    uint64_t occupancy = OPENING;
    Check(session.Reset() == VIRTUAL_LITCH_OK && Observe(session, occupancy) &&
              session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              Move(session, occupancy, 52U, 36U) && // e2-e4
              Move(session, occupancy, 12U, 28U),   // e7-e5
          "prepare the ordinary e4 e5 position before the short physical X undo press");
    const uint8_t initialHistory = session.UndoHistoryMoveCount();
    const auto noSetupCue = [&] {
        return !session.HomeStateSnapshot().freshSetup &&
            !BrightGreenControlPair(session, false) &&
            !BrightGreenControlPair(session, true);
    };
    Check(initialHistory == 2U && noSetupCue() &&
              ButtonDown(session, Button::X, true) && !session.IsUndoActionPending() &&
              session.UndoHistoryMoveCount() == initialHistory && noSetupCue(),
          "mapped short X press stays ordinary without setup guidance");
    Check(ButtonDown(session, Button::X, false) && session.IsUndoActionPending() &&
              session.UndoHistoryMoveCount() == initialHistory && noSetupCue(),
          "releasing X admits the normal Undo request without a green pair");

    occupancy &= ~(UINT64_C(1) << 28U); // lift e5
    const bool opponentPawnLifted = Observe(session, occupancy);
    Check(opponentPawnLifted && session.IsUndoActionPending() && noSetupCue(),
          "inverse-move lift stays under the ordinary Undo owner");
    occupancy |= UINT64_C(1) << 12U; // return e7
    const bool opponentPawnReturned = Observe(session, occupancy);
    Check(opponentPawnReturned && session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == 1U &&
              session.State().expected_occupied_mask == occupancy && noSetupCue(),
          "returning e5 to e7 commits one ordinary Undo with no setup takeover");

    Check(ButtonDown(session, Button::X, true) && !session.IsUndoActionPending() &&
              noSetupCue() && ButtonDown(session, Button::X, false) &&
              session.IsUndoActionPending() && noSetupCue(),
          "a chained short X starts the next ordinary Undo without setup guidance");
    occupancy &= ~(UINT64_C(1) << 36U); // lift e4
    const bool whitePawnLifted = Observe(session, occupancy);
    Check(whitePawnLifted && session.IsUndoActionPending() && noSetupCue(),
          "the chained inverse-move lift remains ordinary correction");
    occupancy |= UINT64_C(1) << 52U; // return e2
    const bool whitePawnReturned = Observe(session, occupancy);
    Check(whitePawnReturned && session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              session.UndoHistoryMoveCount() == 0U && occupancy == OPENING &&
              session.State().expected_occupied_mask == occupancy &&
              session.HomeStateSnapshot().freshSetup &&
              !BrightGreenControlPair(session, false) &&
              !BrightGreenControlPair(session, true),
          "returning e4 to e2 completes chained Undo and opens setup without a reset pulse");
}

void Checkpoint(const runtime::VirtualLitchSession& session, const char* stage,
                const char* input, const char* result, const char* next,
                const char* expiry) {
    const auto& state = session.State();
    const auto home = session.HomeStateSnapshot();
    const auto display = session.DisplayText();
    std::printf("[NEW_GAME_SETUP_COLORS] swapped=%u stage=%s t=%u input=%s "
                "occupancy=%016llx expected=%016llx mode=%s phase=%s placement=%u "
                "action=%u token=%u history=%u result=%s display=\"%.*s\" "
                "candidate=%u fault=%u status_palettes=%u next=%s expiry=%s\n",
                session.FirstPlayerIsP2(), stage, state.now_ms, input,
                static_cast<unsigned long long>(state.physical_occupied_mask),
                static_cast<unsigned long long>(state.expected_occupied_mask),
                home.freshSetup ? "FreshSetup" : "Gameplay",
                runtime::ChessInteractionPhaseToString(
                    static_cast<runtime::ChessInteractionPhase>(state.interaction_phase)),
                home.placementMode, unsigned(home.action), state.pending_action_token,
                session.UndoHistoryMoveCount(), result,
                static_cast<int>(display.size()), display.empty() ? "" : display.data(),
                session.SetupDuckCandidateSquare(), RedFault(session), StatusPalettes(session),
                next, expiry);
    for (const uint8_t square : {12U, 53U, 39U, 28U, 38U, 45U}) {
        std::printf("[NEW_GAME_SETUP_LEDS] square=%u slots=", square);
        for (const auto color : session.SemanticFrame().board[square]) {
            std::printf("%u/%u/%u/%u;", color.r, color.g, color.b, color.w);
        }
        const bool rotate = modules::ComputeSquareRotate(
            session.BoardRotate(), session.FirstPlayerIsP2());
        const auto target = hardware::MapSemanticSquareLedTargets(
            hardware::BoardRevision::V3S3, square, hardware::SquareLedSlot::Square0, rotate);
        const auto physical = session.PhysicalFrame().pixels[target.indices[0U]];
        std::printf(" physical-left=%u:%u/%u/%u/%u\n", target.indices[0U],
                    physical.r, physical.g, physical.b, physical.w);
    }
}

void CheckSetupColors(const runtime::VirtualLitchSession& session) {
    bool guidance = true;
    bool detection = true;
    bool mappedGuidance = true;
    const bool rotate = modules::ComputeSquareRotate(
        session.BoardRotate(), session.FirstPlayerIsP2());
    for (uint8_t square = 0U; square < 64U; ++square) {
        if ((OPENING & (UINT64_C(1) << square)) == 0ULL) continue;
        const bool blue = (square < 16U) != session.FirstPlayerIsP2();
        const bool occupied = (session.State().physical_occupied_mask &
                               (UINT64_C(1) << square)) != 0ULL;
        const auto& leds = session.SemanticFrame().board[square];
        if (occupied) {
            detection = detection && OwnerColor(leds[1U], blue);
            continue;
        }
        detection = detection && Black(leds[1U]);
        guidance = guidance && OwnerColor(leds[0U], blue) && Equal(leds[0U], leds[2U]);
        for (const auto slot : {hardware::SquareLedSlot::Square0,
                                hardware::SquareLedSlot::Square2}) {
            const auto targets = hardware::MapSemanticSquareLedTargets(
                hardware::BoardRevision::V3S3, square, slot, rotate);
            mappedGuidance = mappedGuidance && targets.count != 0U;
            for (uint8_t index = 0U; index < targets.count; ++index) {
                mappedGuidance = mappedGuidance && OwnerColor(
                    session.PhysicalFrame().pixels[targets.indices[index]], blue);
            }
        }
    }
    Check(guidance, "both starting sides keep owner-color placement pairs while leftovers remain");
    Check(detection, "occupied opening centers keep their owner and missing centers stay black");
    Check(mappedGuidance, "V3 physical side LEDs preserve both placement colors after orientation mapping");
}

void CheckExtras(const runtime::VirtualLitchSession& session) {
    bool removal = true;
    const uint64_t extras = session.State().physical_occupied_mask & ~OPENING;
    for (uint8_t square = 16U; square < 48U; ++square) {
        if ((extras & (UINT64_C(1) << square)) == 0ULL) continue;
        const auto& leds = session.SemanticFrame().board[square];
        if (square == session.SetupDuckCandidateSquare()) {
            removal = removal && leds[1U].r == 255U && leds[1U].g == 255U &&
                leds[1U].b == 0U;
        } else {
            const auto rail = leds[0U];
            removal = removal && Equal(rail, leds[2U]) && rail.r > rail.g &&
                rail.g > 0U && rail.b == 0U;
        }
    }
    Check(removal, "each extra has steady amber rails and the eligible Duck stays yellow");
}

void RunNewGameSetupColors(const bool swapped) {
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3;
    config.first_player_is_p2 = swapped;
    test_support::BoundedHintSession fixture(config);
    auto& session = fixture.session;
    uint64_t occupancy = OPENING;
    Check(session.Reset() == VIRTUAL_LITCH_OK && Observe(session, occupancy) &&
              session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              Set(session, "P2_END_PIECE_WHEEL", "85") &&
              Set(session, "P1_END_PIECE_WHEEL", "0") &&
              Set(session, "P2_END_PIECE_WHEEL", "170"),
          "ordinary opening reaches ready with distinct configured end palettes");
    for (uint8_t move = 0U; move < 4U; ++move) {
        Check(Move(session, occupancy, SOURCES[move], DESTINATIONS[move]),
              "real pickup/placement/settle/action acknowledgement commits each opening move once");
    }
    Check(fixture.engine.IsInCheckmate(modules::SideToMove::White),
          "the prior game ends in Fool's Mate with four pieces off their starting squares");
    Checkpoint(session, "prior-game", "f2-f3,e7-e5,g2-g4,Qd8-h4#", "checkmate",
               "hold-same-owner-X+O", "none");
    Check(ButtonDown(session, Button::X, true) && ButtonDown(session, Button::O, true) &&
              session.Advance(500U) == VIRTUAL_LITCH_OK &&
              ButtonDown(session, Button::X, false) && ButtonDown(session, Button::O, false) &&
              session.UndoHistoryMoveCount() == 4U &&
              session.State().expected_occupied_mask == occupancy,
          "releasing New Game early cancels the hold without changing the live game");
    Checkpoint(session, "reset-canceled", "X+O-release-before-two-seconds", "canceled",
               "retry-New-Game-hold", "hold-canceled-on-release");
    Check(ButtonDown(session, Button::X, true) && ButtonDown(session, Button::O, true),
          "raw same-owner X+O starts production New Game hold");
    modules::ControlMutationOutcome outcome;
    bool admitted = false;
    bool applied = false;
    uint16_t requestId = 0U;
    for (uint32_t heldMs = 0U; heldMs < 2100U && !applied; ++heldMs) {
        if (session.Advance(1U) != VIRTUAL_LITCH_OK) break;
        if (!session.TryGetLastBoardControlOutcome(outcome) ||
            outcome.action != modules::ControlAction::NewGame) continue;
        if (outcome.status == modules::ControlMutationStatus::Accepted ||
            outcome.status == modules::ControlMutationStatus::Applied) {
            if (!admitted) {
                Checkpoint(session, "reset-acknowledgement", "X+O-held-two-seconds",
                           outcome.status == modules::ControlMutationStatus::Applied
                               ? "applied-synchronously" : "accepted-pending",
                           "arrange-opening", "one-control-request");
            }
            admitted = true;
            requestId = outcome.requestId;
        }
        applied = outcome.status == modules::ControlMutationStatus::Applied &&
            outcome.requestId == requestId && requestId != 0U;
    }
    Check(admitted,
          "board New Game is admitted through the real control owner");
    Check(applied &&
              session.UndoHistoryMoveCount() == 0U &&
              session.State().expected_occupied_mask == OPENING &&
              session.State().physical_occupied_mask == occupancy,
          "New Game acknowledgement resets logical opening and history while preserving physical pieces");
    Check(ButtonDown(session, Button::X, false) && ButtonDown(session, Button::O, false),
          "release reset chord after its acknowledged action");
    // Sample both sides of the gameplay correction deadlines. During setup an
    // existing extra should stay local and steady while other pieces move.
    const auto checkLeftovers = [&] {
        Check(session.HomeStateSnapshot().freshSetup && session.PlacementModeActive() &&
                  session.DisplayText().empty() && !RedFault(session) &&
                  session.EdgeCueIntent().kind != modules::EdgeLedCueKind::SetupComplete,
              "incomplete setup keeps turn guidance while corrections stay local");
        CheckSetupColors(session);
        CheckExtras(session);
    };
    checkLeftovers();
    for (const auto elapsed : {300U, 1200U, 100U}) {
        Check(session.Advance(elapsed) == VIRTUAL_LITCH_OK, "advance the setup clock");
        checkLeftovers();
    }

    occupancy &= ~(UINT64_C(1) << DESTINATIONS[0]);
    Check(Observe(session, occupancy), "lift the f3 pawn while three extras remain");
    checkLeftovers();
    occupancy |= UINT64_C(1) << 34U;
    Check(Observe(session, occupancy) && session.UndoHistoryMoveCount() == 0U &&
              session.State().pending_action_token == 0U,
          "moving the pawn to another extra square remains corrective setup");
    checkLeftovers();
    occupancy = (occupancy & ~(UINT64_C(1) << 34U)) | (UINT64_C(1) << SOURCES[0]);
    Check(Observe(session, occupancy), "seat the pawn on f2 while three extras remain");
    checkLeftovers();
    for (uint8_t piece = 2U; piece < 4U; ++piece) {
        occupancy = (occupancy & ~(UINT64_C(1) << DESTINATIONS[piece])) |
                    (UINT64_C(1) << SOURCES[piece]);
        Check(Observe(session, occupancy), "seat another piece while e5 remains occupied");
        checkLeftovers();
        Check(session.Advance(1500U) == VIRTUAL_LITCH_OK, "leave the remaining extras in place");
        checkLeftovers();
    }
    occupancy = OPENING;
    Check(Observe(session, occupancy) && session.Advance(199U) == VIRTUAL_LITCH_OK &&
              session.PlacementModeActive() && session.Advance(1U) == VIRTUAL_LITCH_OK &&
              !session.PlacementModeActive() && session.UndoHistoryMoveCount() == 0U,
          "clearing the final middle-row piece into its home square reaches ready at 200 ms");
    Checkpoint(session, "ready-acknowledgement", "e5-to-e7;stable-200ms", "ready",
               "play-or-adjust-setup", "two-player-sweep-1800ms");
    Check(StatusPalettes(session) == 3U,
          "first complete opening acknowledges both players on the perimeter");
    CheckSetupColors(session);
    Check(Observe(session, OPENING & ~(UINT64_C(1) << 52U)) &&
              session.Advance(1U) == VIRTUAL_LITCH_OK,
          "changing occupancy cancels the ready acknowledgement immediately");
    Checkpoint(session, "ready-canceled-by-pickup", "lift-e2", "pickup-accepted",
               "return-e2-or-play", "ready-sweep-canceled-on-board-change");
    Check(StatusPalettes(session) != 3U,
          "new pickup cancels the two-player acknowledgement without hiding its next action");
    Check(Observe(session, OPENING) && session.Advance(2200U) == VIRTUAL_LITCH_OK &&
              !session.PlacementModeActive() && !RedFault(session) &&
              StatusPalettes(session) == (swapped ? 2U : 1U),
          "returned pickup recovers calm ready after the bounded acknowledgement expires");
    Checkpoint(session, "acknowledgement-expired", "return-e2;wait-2200ms", "ready",
               "play-e2-e4", "sweep-expired-Turn-restored");
    Check(Move(session, occupancy, 52U, 36U),
          "recovered setup accepts the next normal move exactly once");
    Checkpoint(session, "next-game-playable", "e2-e4", "move-applied",
               "P2-to-move", "settle-expired");
}

} // namespace

int main() {
    RunReturnedHomeGuidedReset();
    RunInProgressReturnedHomeGuidance();
    RunColdReloadedE4E5ReRackGuidance();
    RunColdBootPartialAndFullRerackGuidance();
    RunColdReloadOlderPawnReturnGuidance();
    RunLegalReturnToHomeDoesNotGuideReset();
    RunXPressKeepsGuidanceGentle();
    RunOrdinaryXUndoDoesNotStartSetupGuidance();
    RunNewGameSetupColors(false);
    RunNewGameSetupColors(true);
    std::printf("[NEW_GAME_SETUP_COLORS] failures=%d\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
