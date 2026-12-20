// Optional native protocol for tools/qa/classic_hall_terminals.py.
#include "modules/game_persistence_coordinator.hpp"
#include "bounded_hint_engine.hpp"
#include "foxie_embedded/logger.hpp"
#include "modules/classic_search_config.hpp"
#include "modules/game_persistence.hpp"
#include "modules/promotion_ux.hpp"
#include "virtual_litch_session.hpp"
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
using Session = runtime::VirtualLitchSession;
struct Board {
    // Virtual clock stands still during one synchronous poll. Only incidental
    // background Hint work is bounded; the real rules and coordinator run.
    test_support::BoundedHintEngine engine;
    std::unique_ptr<Session> session;
    modules::GamePersistenceCoordinator* coordinator{};
    void Check(bool ok, const char* what) const {
        if (!ok) throw std::runtime_error(what);
    }
    void Begin(const std::string& fen) {
        session.reset();
        virtual_litch_config config{};
        virtual_litch_default_config(&config);
        config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
        session = std::make_unique<Session>(config, engine);
        modules::ControlMutationOutcome outcome;
        Check(session->Reset() == VIRTUAL_LITCH_OK, "initialize board");
        session->RunControlIngress([](void* p, modules::SettingsStore&, modules::ControlMutationService&,
                                       modules::GamePersistenceCoordinator& owner) {
            static_cast<Board*>(p)->coordinator = &owner;
            // The native board has no hardware game-ID generator.
            owner.SetGameHistoryIdentityGenerator([](void*, modules::game_history::GameId& id) {
                id.bytes[0] = 1U; return true;
            });
        }, this);
        Check(session->MutateSettingJson(1U, "TIMER", "6", outcome) == VIRTUAL_LITCH_OK &&
              outcome.status == modules::ControlMutationStatus::Applied && session->LoadExternalFen(fen.c_str()), "load timed root");
        Check(session->ObserveHallMask(session->State().expected_occupied_mask) == VIRTUAL_LITCH_OK &&
              session->Advance(2400U) == VIRTUAL_LITCH_OK, "match initial Hall occupancy");
        Check(coordinator != nullptr && session->GameClock() != nullptr, "missing production coordinator or clock");
    }
    void Play(unsigned from, unsigned to, unsigned capture, unsigned rookFrom, unsigned rookTo, char promotion) {
        Check(session && from < 64 && to < 64, "invalid Hall move");
        uint64_t occupancy = session->State().physical_occupied_mask;
        const unsigned owner = coordinator->GetEngineDerivedState().sideToMove == modules::SideToMove::White ?
            VIRTUAL_LITCH_OWNER_P1 : VIRTUAL_LITCH_OWNER_P2;
        if (promotion != '-' && promotion != 'q') {
            modules::ControlMutationOutcome out;
            Check(session->MutateSettingJson(2U, "PROMOTION_MODE", "\"choose\"", out) == VIRTUAL_LITCH_OK &&
                  session->Advance(0) == VIRTUAL_LITCH_OK, "select promotion UI");
        }
        const auto hall = [&](unsigned square, bool place) {
            Check(square < 64, "invalid Hall square");
            const uint64_t bit = UINT64_C(1) << square;
            Check(((occupancy & bit) == 0) == place, "Hall observation contradicts live pieces");
            occupancy = place ? occupancy | bit : occupancy & ~bit;
            Check(session->ObserveHallMask(occupancy) == VIRTUAL_LITCH_OK, "Hall input rejected");
        };
        hall(from, false);
        Check((session->State().valid_destination_mask & (UINT64_C(1) << to)) != 0, "destination is not indicated as legal");
        if (capture < 64) hall(capture, false);
        hall(to, true);
        if (rookFrom < 64) { hall(rookFrom, false); hall(rookTo, true); }
        Check(session->Advance(2200U) == VIRTUAL_LITCH_OK, "settle move");
        if (session->PromotionActive()) {
            using Piece = modules::PromotionPiece;
            const auto piece = promotion == 'r' ? Piece::Rook : promotion == 'b' ? Piece::Bishop :
                               promotion == 'n' ? Piece::Knight : Piece::Queen;
            const auto press = [&](runtime::VirtualLitchPhysicalButton button) {
                Check(session->SetButtonDown(owner, button, true) == VIRTUAL_LITCH_OK && session->Advance(20U) == VIRTUAL_LITCH_OK &&
                      session->SetButtonDown(owner, button, false) == VIRTUAL_LITCH_OK && session->Advance(20U) == VIRTUAL_LITCH_OK,
                      "promotion button input");
            };
            for (unsigned i = 0; i < 4 && session->PromotionSelection() != piece; ++i)
                press(runtime::VirtualLitchPhysicalButton::Right);
            Check(promotion != '-' && session->PromotionSelection() == piece, "wrong promotion selection");
            press(runtime::VirtualLitchPhysicalButton::O);
        }
        Check(session->Advance(1) == VIRTUAL_LITCH_OK && occupancy == session->State().expected_occupied_mask &&
              occupancy == session->State().physical_occupied_mask, "uncommitted Hall board");
    }
    void Report() const {
        const auto& facts = coordinator->GetEngineDerivedState();
        const auto home = session->HomeStateSnapshot();
        const auto* clock = session->GameClock();
        unsigned archiveOutcome = 0, winner = 0;
        if (facts.inCheckmate || facts.inDraw) {
            modules::GamePersistenceState stored;
            Check(coordinator->PrepareSettingsSnapshotForLifecycle() &&
                  modules::ReadGamePersistenceState(coordinator->GetSettings().Doc(), stored) &&
                  stored.gameHistory.present && stored.gameHistory.shouldSeal, "terminal persistence outcome");
            archiveOutcome = unsigned(stored.gameHistory.outcome);
            winner = unsigned(stored.gameHistory.winner);
        }
        std::cout << coordinator->GetAuthoritativeFen() << '\t' << unsigned(facts.halfmoveClockPlies) << ' '
                  << unsigned(facts.threefoldRepetitionCount) << ' ' << facts.inCheck << ' ' << facts.inCheckmate
                  << ' ' << facts.inStalemate << ' ' << unsigned(facts.drawReason) << ' ' << unsigned(home.classicResult)
                  << ' ' << clock->IsRunning() << ' ' << clock->HasTimedOut() << ' ' << unsigned(clock->GetActiveSide())
                  << ' ' << session->State().physical_occupied_mask << ' ' << archiveOutcome << ' ' << winner
                  << ' ' << clock->IsPaused() << ' ' << clock->GetRemainingMs(runtime::ClockSide::White)
                  << ' ' << clock->GetRemainingMs(runtime::ClockSide::Black) << std::endl;
    }
};
}

int main() {
    fxe::SetMinLevel(fxe::Level::ERROR);
    fxe::SetOutputLineCallback([](const char* line) { std::cerr << line << '\n'; });
    Board board;
    std::string line;
    try {
        while (std::getline(std::cin, line)) {
            if (line == "P") {
                std::cout << modules::CLASSIC_CPU_POLICY_ID << ' ' << modules::CLASSIC_EVALUATOR_NAME << ' '
                          << modules::CLASSIC_SEARCH_POLICY_ID << std::endl;
                continue;
            }
            if (line == "T") {
                board.Check(board.session && board.session->Advance(37) == VIRTUAL_LITCH_OK, "37 ms idle frame");
            } else if (line.compare(0, 2, "R ") == 0) board.Begin(line.substr(2));
            else {
                std::istringstream cmd(line);
                char op, promotion;
                unsigned from, to, capture, rookFrom, rookTo;
                board.Check(bool(cmd >> op >> from >> to >> capture >> rookFrom >> rookTo >> promotion) &&
                            op == 'M', "invalid Hall protocol command");
                board.Play(from, to, capture, rookFrom, rookTo, promotion);
            }
            board.Report();
        }
    } catch (const std::exception& e) {
        std::cerr << "Hall command " << line << " failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
