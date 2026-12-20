#include "bounded_hint_engine.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <fstream>
#include <ArduinoJson.h>

#include "foxie_embedded/millis.hpp"
#include "modules/animation_timing.hpp"
#include "modules/orientation.hpp"
#include "modules/led_power_envelope.hpp"
#include "modules/brightness_scale_policy.hpp"
#include "hardware/board_led_output_mapping.hpp"
#include <litch_max/chess_notation.hpp>
#include "runtime/chess_interaction_model.hpp"
#include "runtime/square_mapping.hpp"

namespace {
int failures = 0;
DynamicJsonDocument homeFixture(24576);
uint64_t homeFixtureSeen = 0ULL;
#if defined(LITCH_CLASSIC_NNUE) && LITCH_CLASSIC_NNUE
constexpr bool NNUE_JOURNEY = true;
#else
constexpr bool NNUE_JOURNEY = false;
#endif
void Check(bool ok, const char* run, const char* message) {
    if (!ok) { ++failures; std::printf("[FAIL] %s: %s\n", run, message); }
}
bool Eq(virtual_litch_color a, virtual_litch_color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.w == b.w;
}
bool Rotate(const runtime::VirtualLitchSession& session) {
    return modules::ComputeSquareRotate(session.BoardRotate(), session.FirstPlayerIsP2());
}
bool Observe(runtime::VirtualLitchSession& session, uint64_t logical) {
    uint64_t physical = 0ULL;
    for (uint8_t sq = 0U; sq < 64U; ++sq) {
        if ((logical >> sq) & 1ULL) physical |= 1ULL << runtime::MapSquareIndex(sq, Rotate(session));
    }
    return session.ObserveHallMask(physical) == VIRTUAL_LITCH_OK;
}
bool Setting(runtime::VirtualLitchSession& s, const char* key, const char* value) {
    modules::ControlMutationOutcome out;
    return s.MutateSettingJson(1U, key, value, out) == VIRTUAL_LITCH_OK &&
        (out.status == modules::ControlMutationStatus::Applied || out.status == modules::ControlMutationStatus::Noop);
}
bool TapHint(runtime::VirtualLitchSession& s, bool black) {
    const bool swap = modules::ComputeControlBankSwap(s.BoardRotate(), s.FirstPlayerIsP2(), false);
    const auto owner = modules::MapOwnerToPhysicalHomeEdge(
        black ? modules::UiOwner::P2 : modules::UiOwner::P1, swap);
    const auto physical = owner == modules::UiOwner::P2 ? VIRTUAL_LITCH_OWNER_P2 : VIRTUAL_LITCH_OWNER_P1;
    return s.SetButtonDown(physical, runtime::VirtualLitchPhysicalButton::O, true) == VIRTUAL_LITCH_OK &&
        s.Advance(20U) == VIRTUAL_LITCH_OK &&
        s.SetButtonDown(physical, runtime::VirtualLitchPhysicalButton::O, false) == VIRTUAL_LITCH_OK &&
        s.Advance(20U) == VIRTUAL_LITCH_OK;
}
bool At(runtime::VirtualLitchSession& s, uint32_t now) {
    return now >= s.State().now_ms && s.Advance(now - s.State().now_ms) == VIRTUAL_LITCH_OK;
}
virtual_litch_color Square(const runtime::VirtualLitchSession& s, uint8_t square) {
    return s.SemanticFrame().board[square][0];
}
virtual_litch_color PhysicalSquare(const runtime::VirtualLitchSession& s, uint8_t square) {
    return s.PhysicalFrame().pixels[4U * runtime::MapSquareIndex(square, Rotate(s))];
}
std::array<virtual_litch_color, 4U> MappedSquare(const runtime::VirtualLitchSession& s,
                                                 const uint8_t square) {
    std::array<virtual_litch_color, 4U> result{};
    const auto revision = s.PhysicalFrame().led_count == 300U
        ? hardware::BoardRevision::V3_3S3 : hardware::BoardRevision::V3S3;
    const auto square0 = hardware::MapSemanticSquareLedTargets(
        revision, square, hardware::SquareLedSlot::Square0, Rotate(s));
    const auto piece = hardware::MapSemanticSquareLedTargets(
        revision, square, hardware::SquareLedSlot::Piece, Rotate(s));
    const auto square2 = hardware::MapSemanticSquareLedTargets(
        revision, square, hardware::SquareLedSlot::Square2, Rotate(s));
    result[0U] = s.PhysicalFrame().pixels[square0.indices[0U]];
    result[1U] = s.PhysicalFrame().pixels[piece.indices[0U]];
    result[2U] = s.PhysicalFrame().pixels[piece.indices[1U]];
    result[3U] = s.PhysicalFrame().pixels[square2.indices[0U]];
    return result;
}
bool SameMappedSquare(const std::array<virtual_litch_color, 4U>& a,
                      const std::array<virtual_litch_color, 4U>& b) {
    for (uint8_t i = 0U; i < 4U; ++i) if (!Eq(a[i], b[i])) return false;
    return true;
}
uint32_t P1OutgoingBlue(const runtime::VirtualLitchSession& s) {
    const bool swap = modules::ComputeControlBankSwap(
        s.BoardRotate(), s.FirstPlayerIsP2(), false);
    uint32_t blue = 0U;
    for (uint8_t i = 1U; i < 7U; ++i) {
        const uint8_t semantic = static_cast<uint8_t>(16U + i);
        blue += s.PhysicalFrame().pixels[256U +
            hardware::V3_3PhysicalIndexForSemanticStatus(semantic, swap)].b;
    }
    return blue;
}
virtual_litch_color RemovalSide(const runtime::VirtualLitchSession& s,uint8_t victim,hardware::SquareLedSlot slot){
    const auto revision=s.PhysicalFrame().led_count==300U?hardware::BoardRevision::V3_3S3:hardware::BoardRevision::V3S3;
    const auto targets=hardware::MapSemanticSquareLedTargets(revision,victim,slot,Rotate(s));
    return s.PhysicalFrame().pixels[targets.indices[0U]];
}
bool RemovalFrameValid(const runtime::VirtualLitchSession& s,uint8_t victim){
    const auto left=s.SemanticFrame().board[victim][0U],right=s.SemanticFrame().board[victim][2U];
    const bool black=Eq(left,{}) && Eq(right,{});
    const bool warm=(Eq(left,{255U,101U,0U,0U}) || Eq(left,{64U,25U,0U,0U}) ||
                     Eq(left,{255U,85U,0U,0U})) && Eq(left,right);
    if(!black && !warm) return false;
    for(const auto slot:{hardware::SquareLedSlot::Square0,hardware::SquareLedSlot::Square2}){
        const auto mapped=RemovalSide(s,victim,slot);
        if(black ? !Eq(mapped,{}) : (mapped.r==0U || mapped.b!=0U || mapped.w!=0U || mapped.g>mapped.r))
            return false;
    }
    return true;
}
bool RemovalCue(const runtime::VirtualLitchSession& s,uint8_t victim){
    const auto left=s.SemanticFrame().board[victim][0U],right=s.SemanticFrame().board[victim][2U];
    const bool palette = Eq(left, {255U, 101U, 0U, 0U}) ||
        Eq(left, {64U, 25U, 0U, 0U}) || Eq(left, {255U, 85U, 0U, 0U});
    if (!palette || left.b != 0U || left.w != 0U || !Eq(left,right)) return false;
    const auto revision=s.PhysicalFrame().led_count==300U?hardware::BoardRevision::V3_3S3:hardware::BoardRevision::V3S3;
    for(const auto slot:{hardware::SquareLedSlot::Square0,hardware::SquareLedSlot::Square2}){
        const auto semantic=s.SemanticFrame().board[victim][static_cast<uint8_t>(slot)];
        const auto mapped=RemovalSide(s,victim,slot);
        if (mapped.r == 0U || mapped.b != 0U || mapped.w != 0U || mapped.g > mapped.r) return false;

    }
    return true;
}
void Checkpoint(const runtime::VirtualLitchSession& s, const char* run,
                const char* stage, uint8_t victim, const char* next) {
    const auto square = Square(s, victim), piece = s.SemanticFrame().board[victim][1];
    const auto physical = PhysicalSquare(s, victim);
    const auto display = s.DisplayText();
    const auto home = s.HomeStateLine();
    bool fixtureMatched = false;
    unsigned fixtureIndex = 0U;
    for (const auto checkpoint : homeFixture["checkpoints"].as<JsonArrayConst>()) {
        if (std::strcmp(checkpoint["run"] | "", run) == 0 &&
            std::strcmp(checkpoint["stage"] | "", stage) == 0) {
            const char* field = NNUE_JOURNEY && checkpoint.containsKey("nnueHome") ? "nnueHome" : "home";
            fixtureMatched = std::strcmp(checkpoint[field] | "", home.CStr()) == 0;
            homeFixtureSeen |= UINT64_C(1) << fixtureIndex;
            break;
        }
        ++fixtureIndex;
    }
    Check(fixtureMatched, run, "actual producer Home bytes match the shared app replay checkpoint");
    std::printf("[HINT_CAPTURE_HOME] run=%s stage=%s %s\n", run, stage, home.CStr());
    std::printf("[HINT_CAPTURE] run=%s stage=%s t=%u phase=%u action=%u occupied=%016llx "
                "hint=%u correction=%016llx illegal=%016llx victim=%u square=%u,%u,%u piece=%u,%u,%u physical=%u,%u,%u,%u "
                "display=\"%.*s\" next=%s\n", run, stage, s.State().now_ms,
                s.State().interaction_phase, s.State().required_action,
                static_cast<unsigned long long>(s.State().physical_occupied_mask),
                s.HintDisplayRequested(), static_cast<unsigned long long>(s.State().correction_mask),
                static_cast<unsigned long long>(s.State().human_illegal_mask), victim, square.r, square.g, square.b,
                piece.r, piece.g, piece.b, physical.r, physical.g, physical.b, physical.w,
                static_cast<int>(display.size()), display.data(), next);
}
void CheckHeldProjection(const runtime::VirtualLitchSession& s, const char* run,
                         uint8_t from, uint8_t to, bool matchingHint) {
    StaticJsonDocument<2048> home;
    const auto wire = s.HomeStateLine();
    Check(!deserializeJson(home, wire.CStr()), run, "actual held Home snapshot parses");
    char expected[24]{};
    std::snprintf(expected, sizeof(expected), "1l%c%c%016llX",
                  'a' + from % 8U, '8' - from / 8U,
                  static_cast<unsigned long long>(s.State().valid_destination_mask));
    if (matchingHint) {
        expected[20] = static_cast<char>('a' + to % 8U);
        expected[21] = static_cast<char>('8' - to / 8U);
    }
    Check(std::strcmp(home["a"] | "", "lift") == 0 &&
              std::strcmp(home["as"] | "", expected) == 0,
          run, matchingHint ? "actual held Home preserves every legal target plus matching Hint target" :
                              "other held piece has its legal mask without the unrelated Hint target");
}
struct Position {
    const char* name;
    const char* fen;
    uint64_t occupied;
    uint8_t from, to, victim;
    bool black, swapped;
};
bool Prepare(runtime::VirtualLitchSession& s, const Position& p) {
    return s.Reset() == VIRTUAL_LITCH_OK && Observe(s, UINT64_C(0xFFFF00000000FFFF)) &&
        s.Advance(200U) == VIRTUAL_LITCH_OK && s.LoadExternalFen(p.fen) &&
        Observe(s, p.occupied) && s.Advance(200U) == VIRTUAL_LITCH_OK;
}
bool MoveByHall(runtime::VirtualLitchSession& s, uint64_t& occupied,
                const uint8_t from, const uint8_t to) {
    occupied &= ~(UINT64_C(1) << from);
    if (!Observe(s, occupied)) return false;
    occupied |= UINT64_C(1) << to;
    return Observe(s, occupied) && s.Advance(1U) == VIRTUAL_LITCH_OK;
}
bool SetP2Coaching(runtime::VirtualLitchSession& s) {
    bool ok = s.SetButtonDown(VIRTUAL_LITCH_OWNER_P2,
        runtime::VirtualLitchPhysicalButton::O, true) == VIRTUAL_LITCH_OK &&
        s.Advance(20U) == VIRTUAL_LITCH_OK;
    for (unsigned i = 0U; i < 11U && ok; ++i) ok = s.Advance(100U) == VIRTUAL_LITCH_OK;
    ok = ok && s.SetButtonDown(VIRTUAL_LITCH_OWNER_P2,
        runtime::VirtualLitchPhysicalButton::O, false) == VIRTUAL_LITCH_OK &&
        s.Advance(20U) == VIRTUAL_LITCH_OK;
    modules::ControlMutationOutcome result;
    return ok && s.TryGetLastBoardControlOutcome(result) &&
        result.action == modules::ControlAction::Coaching &&
        result.status == modules::ControlMutationStatus::Applied;
}
bool WaitCpuPlan(runtime::VirtualLitchSession& s, const Position& p) {
    bool ready = false;
    for (unsigned i = 0U; i < 80U; ++i) {
        StaticJsonDocument<2048> home;
        if (!deserializeJson(home, s.HomeStateLine().CStr()) && std::strcmp(home["a"] | "", "cpu") == 0) {
            uint8_t cpuFrom = 255U, cpuTo = 255U, cpuVictim = 255U;
            ready = litch_max::TryParseUciSquare(home["c"][0U] | "", cpuFrom) &&
                litch_max::TryParseUciSquare(home["c"][1U] | "", cpuTo) &&
                litch_max::TryParseUciSquare(home["c"][2U] | "", cpuVictim) &&
                cpuFrom == p.from && cpuTo == p.to && cpuVictim == p.victim;
            break;
        }
        s.Advance(100U);
    }
    return ready;
}
void Journey(const Position& p) {
    virtual_litch_config config{}; virtual_litch_default_config(&config);
    config.hardware = p.black ? VIRTUAL_LITCH_HARDWARE_V3 : VIRTUAL_LITCH_HARDWARE_V3_3;
    config.first_player_is_p2 = p.swapped;
    const uint16_t currentBudget = modules::SelectS3LedPowerEnvelope(false).maxLedCurrentMa;
    test_support::BoundedHintSession humanFixture(config), cpuFixture(config);
    auto& human = humanFixture.session; auto& cpu = cpuFixture.session;
    Check(Prepare(human, p) && Prepare(cpu, p), p.name, "external FEN plus mapped Hall occupancy enters real play");
    Check(Setting(human, "P1_PIECE_WHEEL", "37") && Setting(human, "P2_PIECE_WHEEL", "193") &&
              Setting(cpu, "P1_PIECE_WHEEL", "37") && Setting(cpu, "P2_PIECE_WHEEL", "193"),
          p.name, "non-default player piece palettes are active for both Hint and CPU journeys");
    const auto ordinaryBoard=human.SemanticFrame();
    const auto ordinaryPhysical=human.PhysicalFrame();
    Check(Setting(cpu, "VS_CPU_PLAYER", p.black ? "2" : "1") && Setting(cpu, "VS_CPU_LEVEL", "3"),
          p.name, "production CPU policy enabled for the same side and position");
    const bool cpuReady = WaitCpuPlan(cpu, p);
    Check(cpuReady, p.name, "production CPU search supplies the comparison capture prompt");
    Check(TapHint(human, p.black), p.name, "physical O tap reveals the completed production Hint");
    uint8_t from = 255U, to = 255U;
    Check(human.TryGetHintMoveSquares(from, to) && from == p.from && to == p.to,
          p.name, "real bounded search selects the legal capture used by the physical journey");
    if (from != p.from || to != p.to || !cpuReady) return;

    const auto firstHuman = Square(human, p.victim);
    const auto firstCpu = Square(cpu, p.victim);
    const auto firstHumanPiece = human.SemanticFrame().board[p.victim][1U];
    const auto firstCpuPiece = cpu.SemanticFrame().board[p.victim][1U];
    const auto configuredVictimPiece = ordinaryBoard.board[p.victim][1U];
    Check(Eq(firstHuman, {}) && Eq(firstCpu, {}),
          p.name, "the first 120 ms separates the victim-color fade from the amber rail taps");
    Check(configuredVictimPiece.r != 0U || configuredVictimPiece.g != 0U ||
              configuredVictimPiece.b != 0U,
          p.name, "the captured piece has a configured player color");
    Check(Eq(firstHumanPiece, firstCpuPiece) &&
              (firstHumanPiece.r != 0U || firstHumanPiece.g != 0U || firstHumanPiece.b != 0U),
          p.name, "Hint and directed capture show the same configured victim-side color");
    const uint32_t humanStart = human.State().now_ms;
    const uint32_t cpuStart = cpu.State().now_ms;
    std::array<virtual_litch_color, 2> cpuColors{};
    bool varied = false, matches = true, pieceFadeMatches = true, physicalMatches = true;
    bool pieceReachedZero = false, pieceResetAfterZero = false;
    bool floor = false, wasStrike = false;
    unsigned strikeStarts = 0U;
    uint8_t normalPeak = 0U;
    for (unsigned i = 0U; i < 25U; ++i) {
        At(human, humanStart + i * 50U); At(cpu, cpuStart + i * 50U);
        const auto expected = Square(cpu, p.victim);
        const auto left=human.SemanticFrame().board[p.victim][0U],right=human.SemanticFrame().board[p.victim][2U];
        const bool strike = Eq(left, {255U, 101U, 0U, 0U});
        if (strike && !wasStrike) ++strikeStarts;
        wasStrike = strike;
        floor = floor || Eq(left, {64U, 25U, 0U, 0U});
        if (strike) normalPeak = std::max(normalPeak, RemovalSide(
            human, p.victim, hardware::SquareLedSlot::Square0).r);
        if (i == 0U) cpuColors[0] = expected;
        if (!Eq(expected, cpuColors[0])) { cpuColors[1] = expected; varied = true; }
        matches = matches && Eq(Square(human, p.victim), expected);
        physicalMatches = physicalMatches && Eq(RemovalSide(human,p.victim,hardware::SquareLedSlot::Square0),RemovalSide(cpu,p.victim,hardware::SquareLedSlot::Square0)) &&
            Eq(RemovalSide(human,p.victim,hardware::SquareLedSlot::Square2),RemovalSide(cpu,p.victim,hardware::SquareLedSlot::Square2));
        const auto humanPiece = human.SemanticFrame().board[p.victim][1U];
        const auto cpuPiece = cpu.SemanticFrame().board[p.victim][1U];
        pieceFadeMatches = pieceFadeMatches && Eq(humanPiece, cpuPiece);
        const bool pieceIsDark = Eq(humanPiece, {}) && Eq(cpuPiece, {});
        if (pieceIsDark) pieceReachedZero = true;
        else if (pieceReachedZero && i >= 10U) pieceResetAfterZero = true;
        for (const auto* board : {&human, &cpu}) {
            const auto revision = board->PhysicalFrame().led_count == 300U
                ? hardware::BoardRevision::V3_3S3 : hardware::BoardRevision::V3S3;
            const auto targets = hardware::MapSemanticSquareLedTargets(revision, p.victim,
                hardware::SquareLedSlot::Piece, Rotate(*board));
            Check(targets.count == 2U, p.name, "both physical victim Piece targets are mapped");
            const auto top = targets.count == 2U
                ? board->PhysicalFrame().pixels[targets.indices[0U]] : virtual_litch_color{};
            const auto bottom = targets.count == 2U
                ? board->PhysicalFrame().pixels[targets.indices[1U]] : virtual_litch_color{};
            physicalMatches = physicalMatches && targets.count == 2U && Eq(top, bottom);
            const bool logicalPieceDark = Eq(board->SemanticFrame().board[p.victim][1U], {});
            if (logicalPieceDark) {
                Check(Eq(top, {}) && Eq(bottom, {}), p.name,
                      "both mapped victim Piece emitters are black during the fade hold");
            }
            if (i == 0U || i == 24U) {
                Check(top.r != 0U || top.g != 0U || top.b != 0U || top.w != 0U,
                      p.name, "both mapped victim Piece emitters show the configured color at each fade reset");
            }
            Check(RemovalFrameValid(*board,p.victim),p.name,
                  "both mapped rails retain a valid black-gap, dim-rest, or amber-flash state");
            Check(board->PhysicalFrame().applied_led_current_ma <= currentBudget,
                  p.name, "capture palette remains inside the configured physical current budget");

        }
        if (!p.black) for(const uint8_t neighbor:{35U,37U}){
            bool ordinary=true;
            for(uint8_t slot=0U;slot<3U;++slot){
                ordinary=ordinary && Eq(human.SemanticFrame().board[neighbor][slot],ordinaryBoard.board[neighbor][slot]);
                const auto targets=hardware::MapSemanticSquareLedTargets(hardware::BoardRevision::V3_3S3,neighbor,
                    static_cast<hardware::SquareLedSlot>(slot),Rotate(human));
                for(uint8_t target=0U;target<targets.count;++target)
                    ordinary=ordinary && Eq(human.PhysicalFrame().pixels[targets.indices[target]],ordinaryPhysical.pixels[targets.indices[target]]);
            }
            Check(ordinary,p.name,"every nonowned neighbor rail and BOTH Piece LEDs remain byte-identical to ordinary output");
            if(i==0U || i==12U)std::printf("[CAPTURE_LOCAL_NEIGHBOR] t=%u square=%u ordinary=%u semantic_left=%u,%u,%u semantic_right=%u,%u,%u\n",
                human.State().now_ms,neighbor,ordinary,human.SemanticFrame().board[neighbor][0U].r,
                human.SemanticFrame().board[neighbor][0U].g,human.SemanticFrame().board[neighbor][0U].b,
                human.SemanticFrame().board[neighbor][2U].r,human.SemanticFrame().board[neighbor][2U].g,human.SemanticFrame().board[neighbor][2U].b);
        }
        if (!p.black) {
            const auto l = RemovalSide(human,p.victim,hardware::SquareLedSlot::Square0);
            const auto r = RemovalSide(human,p.victim,hardware::SquareLedSlot::Square2);
            std::printf("[CAPTURE_PALETTE] age=%u clock_mod1200=%u semantic=%u,%u,%u physicalL=%u,%u,%u,%u physicalR=%u,%u,%u,%u current=%u budget=%u\n",
                i*50U, human.State().now_ms%1200U, left.r,left.g,left.b,
                l.r,l.g,l.b,l.w,r.r,r.g,r.b,r.w,human.PhysicalFrame().applied_led_current_ma,currentBudget);
        }
        if (i == 0U || i == 6U) {
            Checkpoint(cpu, p.name, "CPU-reference", p.victim, "remove-victim");
            Checkpoint(human, p.name, "Hint-visible", p.victim, "remove-victim-or-lift-mover");
        }
    }
    if (!p.black) {
        auto dimConfig = config;
        dimConfig.brightness_scale_256 = modules::brightness_scale_policy::NEAR_DARK_SCALE256;
        test_support::BoundedHintSession dimFixture(dimConfig);
        auto& dim = dimFixture.session;
        const bool dimPrepared = Prepare(dim,p) && Setting(dim,"P1_PIECE_WHEEL","37") &&
            Setting(dim,"P2_PIECE_WHEEL","193") && dim.Advance(0U)==VIRTUAL_LITCH_OK;
        const auto dimConfiguredVictim = dim.SemanticFrame().board[p.victim][1U];
        Check(dimPrepared && TapHint(dim,p.black) && dim.Advance(600U)==VIRTUAL_LITCH_OK,
              p.name,"actual Hint scene uses production near-dark output scale");
        uint8_t lowPeak = 0U, lowFloor = 255U;
        bool lowFrameValid = true;
        for (unsigned sample=0U; sample<24U; ++sample) {
            dim.Advance(50U);
            lowFrameValid = lowFrameValid && RemovalFrameValid(dim,p.victim);
            const auto pixel=RemovalSide(dim,p.victim,hardware::SquareLedSlot::Square0);
            lowPeak = std::max(lowPeak, pixel.r);
            lowFloor = std::min(lowFloor, pixel.r);
            Check(dim.PhysicalFrame().applied_brightness_scale_65535<=2048U &&
                  dim.PhysicalFrame().applied_led_current_ma<=currentBudget,p.name,
                  "near-dark capture is actually dimmed and obeys current budget");
            std::printf("[CAPTURE_LOW] clock_mod1200=%u square=%u,%u,%u,%u scale=%u current=%u budget=%u\n",
                dim.State().now_ms%1200U,pixel.r,pixel.g,pixel.b,pixel.w,
                dim.PhysicalFrame().applied_brightness_scale_65535,
                dim.PhysicalFrame().applied_led_current_ma,currentBudget);
        }
        Check(Setting(dim,"MINIMAL_ANIMATIONS","true"),p.name,"Minimal capture mode applies");
        dim.Advance(0U);
        const auto minimal=Square(dim,p.victim);
        const auto lowOrdinary = RemovalSide(dim,p.victim,hardware::SquareLedSlot::Square0);
        Check(lowFrameValid && lowPeak > lowOrdinary.r && lowOrdinary.r > 0U && lowFloor == 0U,
              p.name, "near-dark cue preserves the black lead-in, current-limited amber taps, and dim rest");
        Check(Eq(minimal, {255U,85U,0U,0U}), p.name,
              "Minimal uses the steady orange semantic capture color");
        const auto minimalPiece = dim.SemanticFrame().board[p.victim][1U];
        const auto keepsPalette = [&](const virtual_litch_color color) {
            return (dimConfiguredVictim.r == 0U ? color.r == 0U : color.r != 0U) &&
                (dimConfiguredVictim.g == 0U ? color.g == 0U : color.g != 0U) &&
                (dimConfiguredVictim.b == 0U ? color.b == 0U : color.b != 0U) &&
                (dimConfiguredVictim.w == 0U ? color.w == 0U : color.w != 0U);
        };
        Check(keepsPalette(minimalPiece), p.name,
              "Minimal keeps the captured piece's own configured color steady");
        for(unsigned sample=0U;sample<6U;++sample){
            dim.Advance(200U);
            Check(Eq(Square(dim,p.victim),minimal)&&RemovalCue(dim,p.victim) &&
                      Eq(RemovalSide(dim,p.victim,hardware::SquareLedSlot::Square0),lowOrdinary) &&
                      keepsPalette(dim.SemanticFrame().board[p.victim][1U]),p.name,
                  "Minimal keeps actual occupied victim rails and configured Piece color steady");
        }

        auto headroomConfig = config;
        headroomConfig.brightness_scale_256 = 128U;
        test_support::BoundedHintSession headroomFixture(headroomConfig), referenceFixture(headroomConfig);
        auto& headroom = headroomFixture.session;
        auto& reference = referenceFixture.session;
        Check(Prepare(headroom,p) && TapHint(headroom,p.black) &&
                  Prepare(reference,p) && Setting(reference,"MINIMAL_ANIMATIONS","true") &&
                  TapHint(reference,p.black), p.name,
              "normal-output strike and steady amber reference follow real Hint with headroom");
        uint8_t headroomPeak = 0U;
        for (unsigned sample = 0U; sample < 25U; ++sample) {
            if (Eq(Square(headroom,p.victim), {255U,101U,0U,0U}))
                headroomPeak = std::max(headroomPeak,
                    RemovalSide(headroom,p.victim,hardware::SquareLedSlot::Square0).r);
            headroom.Advance(50U);
        }
        const auto normalOrdinary = RemovalSide(reference,p.victim,hardware::SquareLedSlot::Square0);
        Check(headroomPeak > normalOrdinary.r && normalOrdinary.r > 0U, p.name,
              "actual normal-output strike is brighter than ordinary steady amber when budget permits");
        std::printf("[CAPTURE_ACCENT] full_peak=%u normal_peak=%u normal_reference=%u low_peak=%u low_reference=%u low_floor=%u\n",
                    normalPeak, headroomPeak, normalOrdinary.r, lowPeak, lowOrdinary.r, lowFloor);

        auto cappedConfig = config;
        cappedConfig.max_led_current_ma = 120U;
        test_support::BoundedHintSession cappedFixture(cappedConfig);
        auto& capped = cappedFixture.session;
        Check(Prepare(capped,p) && TapHint(capped,p.black), p.name, "hard-capped Hint reaches capture guidance");
        bool observedStrike = false, powerLimited = false;
        uint16_t maxCappedCurrent = 0U;
        for (unsigned sample = 0U; sample < 25U; ++sample) {
            const auto semantic = Square(capped,p.victim);
            observedStrike = observedStrike || Eq(semantic, {255U,101U,0U,0U});
            powerLimited = powerLimited || capped.PhysicalFrame().power_limited != 0U;
            maxCappedCurrent = std::max(maxCappedCurrent, capped.PhysicalFrame().applied_led_current_ma);
            Check(capped.PhysicalFrame().applied_led_current_ma <= cappedConfig.max_led_current_ma,
                  p.name, "capture accent never exceeds the hard LED current cap");
            capped.Advance(50U);
        }
        Check(observedStrike && powerLimited, p.name,
              "hard-capped observation includes an actual strike while limiting is active");
        std::printf("[CAPTURE_HARD_CAP] maximum=%u limit=%u limited=%u\n",
                    maxCappedCurrent, cappedConfig.max_led_current_ma, powerLimited);
    }

    const auto removal = cpuColors[0].r > cpuColors[1].r ? cpuColors[0] : cpuColors[1];
    Check(varied && matches && strikeStarts >= 2U && floor, p.name,
          "Hint and CPU share two amber strikes followed by the sustained dim rest");
    Check(physicalMatches, p.name, "V3 physical mapping matches CPU removal feedback after end/orientation mapping");
    Check(pieceFadeMatches && pieceReachedZero && pieceResetAfterZero, p.name,
          "both Hint and directed victim Piece LEDs fade dark and reset on the shared 500 ms cadence");
    uint8_t replayFrom = 64U, replayTo = 64U;
    Check(TapHint(human, p.black) && !human.HintDisplayRequested(),
          p.name, "second O tap hides manual capture guidance with Coaching disabled");
    Check(TapHint(human, p.black) && human.HintDisplayRequested() &&
          human.TryGetHintMoveSquares(replayFrom, replayTo) && replayFrom == p.from && replayTo == p.to,
          p.name, "third tap reveals the same current-position capture suggestion");
    human.Advance(300U);
    Check(RemovalCue(human, p.victim), p.name,
          "replayed Hint retains the independent victim-removal rail guidance");
    if (!p.black) for (const uint8_t neighbor : {35U,37U})
        Check(Eq(human.SemanticFrame().board[neighbor][0U],ordinaryBoard.board[neighbor][0U]) &&
            Eq(human.SemanticFrame().board[neighbor][2U],ordinaryBoard.board[neighbor][2U]),p.name,
              "replaying Hint keeps every nonowned neighbor rail at its ordinary color");
    Checkpoint(human, p.name, "Hint-replayed", p.victim, "remove-victim-or-lift-mover");

    const uint8_t other = p.black ? 4U : 62U;
    Check(Observe(human, p.occupied & ~(1ULL << other)), p.name, "different piece pickup keeps ordinary legal guidance");
    bool wrongPieceRemoval = false;
    for (unsigned i = 0U; i < 7U; ++i) {
        wrongPieceRemoval = wrongPieceRemoval || RemovalCue(human,p.victim);
        human.Advance(100U);
    }
    Check(!wrongPieceRemoval, p.name, "capture Hint cannot demand victim removal for a different held piece");
    const auto beforeHomeRead = human.State();
    {
        // A standalone executable's ambient clock can precede this simulated
        // king lift. The existing Home read must use its session's clock,
        // rather than wrapping the resignation timer and hiding legal moves.
        fxe::ScopedMillisProviderOverride ambient(+[]() -> uint32_t { return 1U; });
        CheckHeldProjection(human, p.name, other, p.to, false);
        const auto snapshot = human.HomeStateSnapshot();
        const auto line = human.HomeStateLine();
        Check(snapshot.assistance.presentation == modules::HomeAssistancePresentation::LegalGuide &&
                  snapshot.assistance.legalSourceSquare == other &&
                  snapshot.assistance.legalDestinationMask == beforeHomeRead.valid_destination_mask &&
                  beforeHomeRead.valid_destination_mask != 0ULL,
              p.name, "earlier ambient clock cannot arm resignation or hide the actual held king's legal guide");
        Check(fxe::Millis() == 1U &&
                  human.State().now_ms == beforeHomeRead.now_ms &&
                  human.State().frame_sequence == beforeHomeRead.frame_sequence &&
                  human.State().selected_square == beforeHomeRead.selected_square &&
                  human.State().valid_destination_mask == beforeHomeRead.valid_destination_mask,
              p.name, "Home reads restore the ambient provider without advancing session time or interaction");
        std::printf("[HOME_CLOCK_JOURNEY] run=%s ambient_ms=%u virtual_ms=%u selected=%u "
                    "legal=%016llx home=%s next=choose-legal-target-or-return-king\n",
                    p.name, fxe::Millis(), human.State().now_ms, human.State().selected_square,
                    static_cast<unsigned long long>(human.State().valid_destination_mask), line.CStr());
    }
    Checkpoint(human, p.name, "other-piece-held", p.victim, "choose-legal-target-or-return-piece");
    Check(Observe(human, p.occupied), p.name, "returning other piece restores unchanged-position guidance");
    Checkpoint(human, p.name, "other-pickup-returned", p.victim, "follow-hint-or-choose-another-move");

    if (!p.black) {
        constexpr uint8_t illegalTarget = 37U; // f4: the e2 rook cannot move diagonally.
        const uint64_t lifted = p.occupied & ~(1ULL << p.from);
        char unchangedFen[128]{};
        Check(Observe(human, lifted) &&
                  (human.State().valid_destination_mask & (1ULL << illegalTarget)) == 0ULL &&
                  Observe(human, lifted | (1ULL << illegalTarget)),
              p.name, "hinted rook placed on illegal f4 through real Hall input");
        // Illegal placement is the existing local correction owner while the
        // source remains selected; it need not change the reducer phase.
        Check(human.State().human_illegal_mask == (1ULL << illegalTarget) &&
                  human.State().selected_square == p.from &&
                  (human.State().physical_occupied_mask ^ human.State().expected_occupied_mask) ==
                      ((1ULL << p.from) | (1ULL << illegalTarget)),
              p.name, "local correction identifies extra f4 and retains the empty e2 source");
        bool removalDuringCorrection = false;
        for (unsigned i = 0U; i < 13U; ++i) {
            removalDuringCorrection = removalDuringCorrection || RemovalCue(human,p.victim);
            human.Advance(50U);
        }
        Check(!removalDuringCorrection && human.UndoHistoryMoveCount() == 0U &&
                  humanFixture.engine.GetFen(unchangedFen, sizeof(unchangedFen)) &&
                  std::strcmp(unchangedFen, p.fen) == 0,
              p.name, "full correction cadence suppresses victim cue without changing FEN or committing");
        const auto illegalCue = Square(human, illegalTarget);
        Check(illegalCue.r > illegalCue.g && illegalCue.g > 0U && illegalCue.b == 0U,
              p.name, "illegal f4 has the existing gentle amber correction cue");
        Checkpoint(human, p.name, "illegal-f4-correction", p.victim, "remove-f4-and-restore-e2");
        Checkpoint(human, p.name, "illegal-square-cue", illegalTarget, "remove-f4");
        Check(Observe(human, lifted) && human.State().human_illegal_mask == 0ULL &&
                  human.State().selected_square == p.from,
              p.name, "removing f4 clears its correction and returns to the original held source");
        Checkpoint(human, p.name, "illegal-piece-relifted", p.from, "return-rook-to-e2");
        Check(Observe(human, p.occupied) && human.State().human_illegal_mask == 0ULL &&
                  human.State().correction_mask == 0ULL &&
                  human.State().interaction_phase == static_cast<uint8_t>(runtime::ChessInteractionPhase::Idle) &&
                  human.UndoHistoryMoveCount() == 0U && human.TryGetHintMoveSquares(from, to) &&
                  from == p.from && to == p.to && human.HintDisplayRequested() &&
                  humanFixture.engine.GetFen(unchangedFen, sizeof(unchangedFen)) &&
                  std::strcmp(unchangedFen, p.fen) == 0,
              p.name, "restoring e2 recovers the original visible capture Hint without a commit");
        bool restoredValid = true, restoredFlashed = false, restoredVaried = false;
        const auto restoredStart = Square(human,p.victim);
        for (unsigned i = 0U; i < 25U; ++i) {
            const auto color = Square(human, p.victim);
            restoredValid = restoredValid && RemovalFrameValid(human,p.victim);
            restoredFlashed = restoredFlashed || RemovalCue(human,p.victim);
            restoredVaried = restoredVaried || !Eq(color,restoredStart);
            human.Advance(50U);
        }
        Check(restoredValid && restoredFlashed && restoredVaried,p.name,
              "recovery resumes the CPU-equivalent capture timing after its black lead-in");
        Checkpoint(human, p.name, "illegal-placement-restored", p.victim, "follow-original-capture-Hint");
    }

    uint64_t occupied = p.occupied & ~(1ULL << p.from);
    Check(Observe(human, occupied), p.name, "source-first pickup follows the real human interaction reducer");
    Check((human.State().valid_destination_mask & (1ULL << p.to)) != 0ULL,
          p.name, "Hint capture remains a legal destination while source is held");
    bool heldVaried = false, heldValid = true, heldFlashed = false;
    const auto heldInitial = Square(human, p.victim);
    for (unsigned i = 0U; i < 13U; ++i) {
        human.Advance(100U);
        const auto color = Square(human, p.victim);
        heldVaried = heldVaried || !Eq(heldInitial, color);
        heldValid = heldValid && RemovalFrameValid(human,p.victim);
        heldFlashed = heldFlashed || RemovalCue(human,p.victim);
    }
    Check(heldVaried && heldValid && heldFlashed, p.name,
          "matching held Hint retains the black lead-in, warm capture flashes, and dim rest");
    CheckHeldProjection(human, p.name, p.from, p.to, true);
    Checkpoint(human, p.name, "mover-held", p.victim, "remove-captured-piece");
    if (p.to != p.victim) {
        occupied |= 1ULL << p.to;
        Check(Observe(human, occupied) && human.Advance(2500U) == VIRTUAL_LITCH_OK &&
                  human.State().required_action == static_cast<uint8_t>(runtime::RequiredPhysicalAction::RemoveCapture),
              p.name, "placed en-passant mover still requires actual pawn removal past settle deadline");
        bool pendingRed = false;
        for (unsigned i = 0U; i < 7U; ++i) {
            pendingRed = pendingRed || RemovalCue(human,p.victim);
            human.Advance(100U);
        }
        Check(pendingRed, p.name, "existing en-passant owner keeps removal cue beyond confirmation deadline");
        StaticJsonDocument<2048> pendingHome;
        const auto pendingWire = human.HomeStateLine();
        uint8_t captureSquare = 255U;
        Check(!deserializeJson(pendingHome, pendingWire.CStr()) &&
                  std::strcmp(pendingHome["a"] | "", "settle") == 0 &&
                  litch_max::TryParseUciSquare(pendingHome["c"][2U] | "", captureSquare) &&
                  captureSquare == p.victim && std::strcmp(pendingHome["as"] | "", "1x") == 0,
              p.name, "actual pending Home exposes mandatory pawn removal without stale Hint authority");
        Checkpoint(human, p.name, "en-passant-pawn-pending", p.victim, "remove-off-destination-pawn");
    }
    occupied &= ~(1ULL << p.victim);
    Check(Observe(human, occupied), p.name, "captured piece removal is acknowledged from Hall input");
    const auto emptyPiece = human.SemanticFrame().board[p.victim][1];
    Check(p.to == p.victim
              ? emptyPiece.r != 0U || emptyPiece.g != 0U || emptyPiece.b != 0U || emptyPiece.w != 0U
              : emptyPiece.r == 0U && emptyPiece.g == 0U && emptyPiece.b == 0U && emptyPiece.w == 0U,
          p.name, "removed target becomes the explicit landing cue; off-target en-passant victim stays dark");
    Check(!Eq(Square(human, p.victim), removal), p.name, "victim removal immediately retires the colored capture cue");
    if (p.to == p.victim) {
        Check(!Eq(Square(human, p.to), removal) &&
                  (PhysicalSquare(human, p.to).r != 0U ||
                   PhysicalSquare(human, p.to).g != 0U ||
                   PhysicalSquare(human, p.to).b != 0U),
              p.name, "V3.3 removal hands the now-empty destination to the strong landing socket");
        const auto target = hardware::MapSemanticSquareLedTargets(hardware::BoardRevision::V3_3S3,
            p.to, hardware::SquareLedSlot::Piece, Rotate(human));
        bool brighterTop = false, brighterBottom = false;
        for (uint8_t sample = 0U; sample <= 24U; ++sample) {
            const auto top = human.PhysicalFrame().pixels[target.indices[0U]];
            const auto bottom = human.PhysicalFrame().pixels[target.indices[1U]];
            const auto energy = [](virtual_litch_color c) { return c.r + c.g + c.b + c.w; };
            Check(energy(top) > 0U && energy(bottom) > 0U, p.name,
                  "cleared capture landing keeps BOTH physical piece emitters above a visible floor");
            brighterTop = brighterTop || energy(top) > energy(bottom);
            brighterBottom = brighterBottom || energy(bottom) > energy(top);
            if (sample != 24U) human.Advance(50U);
        }
        Check(brighterTop && brighterBottom, p.name, "cleared victim landing alternates its actual piece pair");
    }
    Checkpoint(human, p.name, "victim-removed", p.victim, p.to == p.victim ? "place-mover-on-target" : "finish-move");
    if (p.to == p.victim) {
        occupied |= 1ULL << p.to;
        Check(Observe(human, occupied), p.name, "ordinary capture mover placed on cleared destination");
    }
    for (unsigned sample = 0U; sample < 21U; ++sample) {
        Check(!RemovalCue(human, p.victim), p.name,
              "seated Hint capturer never reacquires victim removal during settling");
        if (sample == 0U || sample == 10U || sample == 20U) {
            const auto& slots = human.SemanticFrame().board[p.to];
            std::printf("[CAPTURE_SETTLE] run=%s age=%u phase=%u action=%u square=%u,%u,%u piece=%u,%u,%u\n",
                p.name, sample * 100U, human.State().interaction_phase, human.State().required_action,
                slots[0].r, slots[0].g, slots[0].b, slots[1].r, slots[1].g, slots[1].b);
        }
        if (sample != 20U) human.Advance(100U);
    }
    Check(human.Advance(1000U) == VIRTUAL_LITCH_OK && human.UndoHistoryMoveCount() == 1U &&
              human.State().expected_occupied_mask == occupied && human.State().correction_mask == 0ULL,
          p.name, "capture commits once and acknowledgement expires without correction");
    // Last-move/acknowledgement animations may continue; only the removal cue
    // must retire. Do not require the whole square to become static.
    bool staleRemoval = false;
    for (unsigned i = 0U; i < 13U; ++i) {
        staleRemoval = staleRemoval || RemovalCue(human,p.victim);
        human.Advance(50U);
    }
    Check(!staleRemoval, p.name, "completed move has no stale removal blink through a full cadence");
    const auto humanSeatedPiece = human.SemanticFrame().board[p.victim][1U];
    Check(p.to == p.victim
              ? !Eq(humanSeatedPiece, configuredVictimPiece)
              : Eq(humanSeatedPiece, {}),
          p.name, "completed Hint capture never leaves the victim pulse on a seated mover");
    Checkpoint(human, p.name, "complete-after-expiry", p.victim, "next-player-move");

    // These two fixtures share mcu-max's legacy rules position. The comparison
    // above observes one common FEN; physical execution must restore the CPU
    // fixture after the human fixture has advanced that shared position.
    Check(Prepare(cpu, p) && Setting(cpu, "VS_CPU_PLAYER", p.black ? "2" : "1") &&
              Setting(cpu, "VS_CPU_LEVEL", "3") && WaitCpuPlan(cpu, p),
          p.name, "original CPU capture is requeued before its independent physical execution");
    // Finish the CPU plan through the same Hall seam.
    // A newly seated capturer must never inherit its removed victim's capture cue.
    uint64_t cpuOccupied = p.occupied & ~(1ULL << p.victim);
    Check(Observe(cpu, cpuOccupied), p.name, "CPU victim-first removal uses the real directed plan");
    if (p.to == p.victim) {
        const auto socket = PhysicalSquare(cpu, p.to);
        Check(socket.r != 0U || socket.g != 0U || socket.b != 0U,
              p.name, "CPU removal exposes the same strong V3.3 empty destination");
    }
    cpuOccupied &= ~(1ULL << p.from);
    Check(Observe(cpu, cpuOccupied), p.name, "CPU mover pickup follows victim removal");
    cpuOccupied |= 1ULL << p.to;
    Check(Observe(cpu, cpuOccupied), p.name, "CPU capturer seats on its legal destination");
    bool cpuStaleRemoval = false;
    for (unsigned i = 0U; i < 13U; ++i) {
        cpuStaleRemoval = cpuStaleRemoval || RemovalCue(cpu,p.victim);
        cpu.Advance(50U);
    }
    Check(!cpuStaleRemoval, p.name, "CPU removal cue retires when victim is gone across seating and acknowledgement");
    Check(cpu.Advance(3000U) == VIRTUAL_LITCH_OK && cpu.UndoHistoryMoveCount() == 1U &&
              cpu.State().expected_occupied_mask == cpuOccupied && cpu.State().correction_mask == 0ULL,
          p.name, "CPU capture commits once with no correction after acknowledgement expiry");
    const auto cpuSeated = Square(cpu, p.to);
    const auto cpuPiece = cpu.SemanticFrame().board[p.to][1];
    Check(p.to == p.victim
              ? !Eq(cpuPiece, configuredVictimPiece)
              : Eq(cpu.SemanticFrame().board[p.victim][1U], {}),
          p.name, "completed capture has no stale victim pulse on the seated mover");
    std::printf("[CPU_CAPTURE_COMPLETED] run=%s t=%u phase=%u action=%u occupied=%016llx "
                "destination=%u square=%u,%u,%u piece=%u,%u,%u red_retired=%u next=next-player-move\n",
                p.name, cpu.State().now_ms, cpu.State().interaction_phase, cpu.State().required_action,
                static_cast<unsigned long long>(cpu.State().physical_occupied_mask), p.to,
                cpuSeated.r, cpuSeated.g, cpuSeated.b, cpuPiece.r, cpuPiece.g, cpuPiece.b,
                cpuStaleRemoval ? 0U : 1U);
}
}

// The two sessions in a Ripple/None comparison share the host rules engine.
// Finish each complete sequence before sampling the two identical positions.
bool AcceptCapture(runtime::VirtualLitchSession& s, bool victimFirst,
                   const char* style, bool coaching = false) {
    uint64_t occupied = UINT64_C(0xFFFF00000000FFFF);
    if (s.Reset() != VIRTUAL_LITCH_OK || !Observe(s, occupied) ||
        s.Advance(200U) != VIRTUAL_LITCH_OK ||
        !Setting(s, "MOVE_CONFIRM", "\"no_settling\"") ||
        !Setting(s, "SETTLE_ANIM_STYLE", style) ||
        !Setting(s, "WHITE_SQUARES_ON", "false") ||
        (coaching && !SetP2Coaching(s)) ||
        !MoveByHall(s, occupied, 52U, 36U) || s.Advance(800U) != VIRTUAL_LITCH_OK ||
        !MoveByHall(s, occupied, 11U, 27U) || s.Advance(800U) != VIRTUAL_LITCH_OK) {
        return false;
    }
    for (const auto square : {victimFirst ? 27U : 36U, victimFirst ? 36U : 27U}) {
        occupied &= ~(UINT64_C(1) << square);
        if (!Observe(s, occupied)) return false;
    }
    occupied |= UINT64_C(1) << 27U;
    return Observe(s, occupied) && s.Advance(1U) == VIRTUAL_LITCH_OK &&
        s.UndoHistoryMoveCount() == 3U && s.State().side_to_move_black &&
        s.State().expected_occupied_mask == occupied &&
        s.State().physical_occupied_mask == occupied;
}

// A normal queen already lights the two inner LEDs on d8. Only the outer
// rails identify the pickup prompt. On the empty transit squares use the
// inner emitters, which the blue landing Ripple never touches.
bool QueenTravel(const runtime::VirtualLitchSession& s, uint8_t square) {
    const auto leds = MappedSquare(s, square);
    return leds[1].r > leds[1].b || leds[2].r > leds[2].b;
}

void CaptureFirstWaitsForPlacementAndTurnHandoff(bool coaching, bool victimFirst,
                                                 uint32_t reliftMs, bool ripple,
                                                 bool reseat = false) {
    char run[96]{};
    std::snprintf(run, sizeof(run), "CaptureFirst/%s/%s/%s/%ums/%s",
        coaching ? "coach" : "no-coach", victimFirst ? "victim" : "source",
        ripple ? "ripple" : "none", reliftMs, reseat ? "reseat" : "hold");
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession controlFixture(config), fixture(config);
    auto& control = controlFixture.session;
    auto& s = fixture.session;
    const char* style = ripple ? "\"ripple\"" : "\"none\"";
    const bool ready = AcceptCapture(control, victimFirst, style) &&
        AcceptCapture(s, victimFirst, style, coaching);
    Check(ready, run, "1.e4 d5 2.exd5 is already accepted exactly once, with Black to move");
    if (!ready) return;
    const auto occupied = s.State().expected_occupied_mask;
    const auto lifted = occupied & ~(UINT64_C(1) << 27U);
    const auto staged = static_cast<uint8_t>(runtime::ChessInteractionPhase::CaptureStaged);
    Check(s.Advance(reliftMs) == VIRTUAL_LITCH_OK &&
          control.Advance(reliftMs) == VIRTUAL_LITCH_OK, run, "reach the intended re-lift");
    if (reliftMs == 50U) Check(P1OutgoingBlue(s) > 0U, run, "P1 edge is still fading");
    Check(Observe(s, lifted) && s.State().interaction_phase == staged, run,
          "d5 pickup is recognized even during the preceding animation");
    const auto legal = s.State().valid_destination_mask;
    if (reseat) Check(Observe(s, occupied), run, "return the lifted d5 pawn before reveal");
    // The fixed-point fade can reach zero before its nominal 280 ms end.
    // AcceptCapture already advanced one millisecond after seating the pawn.
    uint32_t fadeEnd = 0U;
    while (modules::animation::EaseInOut256(fadeEnd + 1U, 280U) < 256U) ++fadeEnd;
    const uint32_t reveal = std::max(reliftMs, ripple ? 560U : fadeEnd);
    uint32_t source = UINT32_MAX, d7 = UINT32_MAX, d6 = UINT32_MAX;
    bool stable = true;
    for (uint32_t age = reliftMs; age <= reveal + 1440U; age += 25U) {
        if (age != reliftMs && (s.Advance(25U) != VIRTUAL_LITCH_OK ||
                               control.Advance(25U) != VIRTUAL_LITCH_OK)) {
            Check(false, run, "sample the mapped route every 25 ms");
            return;
        }
        const auto idle = MappedSquare(control, 3U);
        const auto frame = MappedSquare(s, 3U);
        if (source == UINT32_MAX &&
            (!Eq(frame[0], idle[0]) || !Eq(frame[3], idle[3]))) {
            source = age;
            Check(P1OutgoingBlue(s) == 0U, run, "d8 guidance never overlaps P1's visible edge");
        }
        if (d7 == UINT32_MAX && QueenTravel(s, 11U) && !QueenTravel(control, 11U)) d7 = age;
        if (d6 == UINT32_MAX && QueenTravel(s, 19U) && !QueenTravel(control, 19U)) d6 = age;
        stable = stable && s.State().side_to_move_black && s.UndoHistoryMoveCount() == 3U &&
            s.State().expected_occupied_mask == occupied &&
            s.State().physical_occupied_mask == (reseat ? occupied : lifted) &&
            (reseat ? s.State().interaction_phase != staged :
                s.State().interaction_phase == staged && s.State().valid_destination_mask == legal);
    }
    Check(stable, run, "visual handoff preserves the side, capture state, occupancy and history");
    if (reseat) {
        Check(source == UINT32_MAX && d7 == UINT32_MAX && d6 == UINT32_MAX, run,
              "a returned victim leaves no queued capture path");
        return;
    }
    if (source < reveal || source > reveal + 25U || !(source < d7 && d7 < d6 && d6 != UINT32_MAX))
        std::printf("[FAIL] %s reveal=%u first d8=%u d7=%u d6=%u\n", run, reveal, source, d7, d6);
    Check(source >= reveal && source <= reveal + 25U, run,
          "d8 rails appear at the first eligible sample after the visible handoff");
    Check(d7 != UINT32_MAX && d6 != UINT32_MAX && d7 > source && d6 > d7, run,
          "the newly revealed sweep starts at d8 then crosses d7 and d6 in order");
}

void InstantCaptureLandingRipple(bool victimFirst) {
    const char* run = victimFirst ? "InstantCaptureRipple/victim-first" :
                                    "InstantCaptureRipple/source-first";
    virtual_litch_config config{};
    virtual_litch_default_config(&config);
    config.hardware = VIRTUAL_LITCH_HARDWARE_V3_3;
    test_support::BoundedHintSession rippleFixture(config), noneFixture(config);
    auto& ripple = rippleFixture.session;
    auto& none = noneFixture.session;
    const bool ready = AcceptCapture(ripple, victimFirst, "\"ripple\"") &&
        AcceptCapture(none, victimFirst, "\"none\"");
    Check(ready, run, victimFirst
        ? "victim-first capture controls reach the same accepted d5 with Ripple and None"
        : "source-first capture controls reach the same accepted d5 with Ripple and None");
    if (!ready) return;
    const uint8_t halo[]{18U, 19U, 20U, 26U, 27U, 28U, 34U, 35U, 36U};
    bool semanticAt20 = false, mappedAt20 = false;
    bool semanticAcrossLifetime = false, mappedAcrossLifetime = false;
    for (unsigned age = 0U; age <= 560U; age += 20U) {
        if (age != 0U) Check(ripple.Advance(20U) == VIRTUAL_LITCH_OK &&
            none.Advance(20U) == VIRTUAL_LITCH_OK, run,
            "capture placement feedback follows the ordinary render cadence");
        for (const uint8_t square : halo) {
            for (uint8_t slot = 0U; slot < 3U; ++slot) {
                const bool changed = !Eq(ripple.SemanticFrame().board[square][slot],
                                         none.SemanticFrame().board[square][slot]);
                semanticAcrossLifetime = semanticAcrossLifetime || changed;
                if (age == 20U) semanticAt20 = semanticAt20 || changed;
            }
            const auto rippleMapped = MappedSquare(ripple, square);
            const auto noneMapped = MappedSquare(none, square);
            const bool mappedChanged = !SameMappedSquare(rippleMapped, noneMapped);
            mappedAcrossLifetime = mappedAcrossLifetime || mappedChanged;
            if (age == 20U) mappedAt20 = mappedAt20 || mappedChanged;
        }
        Check(ripple.UndoHistoryMoveCount() == 3U && none.UndoHistoryMoveCount() == 3U &&
            ripple.State().side_to_move_black && none.State().side_to_move_black &&
            ripple.State().expected_occupied_mask == none.State().expected_occupied_mask &&
            ripple.State().expected_occupied_mask ==
                ((UINT64_C(0xFFFF00000000FFFF) & ~(UINT64_C(1) << 52U) &
                  ~(UINT64_C(1) << 11U)) | (UINT64_C(1) << 27U)), run,
            "optional capture ripple does not delay or alter accepted move, side, or occupancy");
    }
    Check(semanticAt20 && semanticAcrossLifetime, run, victimFirst
        ? "victim-first exd5 has semantic placement feedback distinct from None"
        : "source-first exd5 has semantic placement feedback distinct from None");
    Check(mappedAt20 && mappedAcrossLifetime, run, victimFirst
        ? "victim-first exd5 reaches real mapped V3.3 emitters independently of semantic output"
        : "source-first exd5 reaches real mapped V3.3 emitters independently of semantic output");
    for (const uint8_t square : halo) {
        Check(SameMappedSquare(MappedSquare(ripple, square), MappedSquare(none, square)),
              run, "all mapped capture halo emitters match None after 560 ms");
    }
}

int main() {
    std::ifstream fixtureFile("test/fixtures/hint_capture_home_journey.json");
    Check(fixtureFile.good() && !deserializeJson(homeFixture, fixtureFile),
          "HomeProducer", "shared app replay fixture loads");
    Journey({"HintCaptureMatchesCpu/ordinary-white", "4k3/8/8/8/4q3/8/4R3/6K1 w - - 0 1",
        (1ULL << 4U) | (1ULL << 36U) | (1ULL << 52U) | (1ULL << 62U), 52U, 36U, 36U, false, false});
    // Both evaluators select the same physical en passant at their normal CPU
    // and five-ply Hint horizons. The original handcrafted fixture has a black
    // bishop on g6. The NNUE position has a white knight on that same square.
    const char* enPassant = NNUE_JOURNEY ? "4k3/8/6N1/8/3Pp3/8/8/4K3 b - d3 0 1"
                                        : "4k3/8/6b1/8/3Pp3/8/8/4K3 b - d3 0 1";
    Journey({"HintCaptureMatchesCpu/en-passant-black-swapped", enPassant,
        (1ULL << 4U) | (1ULL << 22U) | (1ULL << 35U) | (1ULL << 36U) | (1ULL << 60U),
        36U, 43U, 35U, true, true});
    for (const bool victimFirst : {false, true}) {
        InstantCaptureLandingRipple(victimFirst);
        for (const bool ripple : {false, true}) {
            for (const bool coaching : {false, true}) {
                for (const uint32_t relift : {50U, 500U}) {
                    CaptureFirstWaitsForPlacementAndTurnHandoff(coaching, victimFirst, relift, ripple);
                }
            }
            CaptureFirstWaitsForPlacementAndTurnHandoff(false, victimFirst, 50U, ripple, true);
        }
    }
    const unsigned checkpointCount = homeFixture["checkpoints"].size();
    Check(checkpointCount > 0U && checkpointCount < 64U &&
              homeFixtureSeen == ((UINT64_C(1) << checkpointCount) - 1ULL),
          "HomeProducer", "every app replay checkpoint came from this production journey");
    std::printf("[HINT_CAPTURE_VIRTUAL_LITCH] failures=%d\n", failures);
    return failures ? 1 : 0;
}
