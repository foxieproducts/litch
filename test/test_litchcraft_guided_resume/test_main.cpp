#include <algorithm>
#include <cstdio>
#include "foxie_embedded/millis.hpp"
#include "modules/litchcraft_session.hpp"

namespace {
using Art = modules::LitchcraftSession;
unsigned failures = 0;

void Check(bool passed, const char* message) {
    if (!passed) {
        std::printf("[FAIL] %s\n", message);
        ++failures;
    }
}

bool SameColor(modules::Rgb a, modules::Rgb b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

bool SameCanvas(const Art::Canvas& a, const Art::Canvas& b) {
    return std::equal(a.begin(), a.end(), b.begin(), SameColor);
}

Art::Status ModeCommand(Art& art, Art::Op op, uint32_t session, uint16_t request,
                        bool eligible, uint64_t occupancy) {
    const uint8_t packet[] = {
        Art::MAGIC, uint8_t(op), uint8_t(session), uint8_t(session >> 8),
        uint8_t(session >> 16), uint8_t(session >> 24), uint8_t(request), uint8_t(request >> 8)
    };
    return art.HandleCompactMode(packet, sizeof(packet), eligible, occupancy);
}

void OccupiedGameEntersWithoutPainting() {
    Art art;
    art.Configure(3U, 111U);
    constexpr uint8_t first = 12, second = 52, brush = 35;
    constexpr uint64_t firstBit = UINT64_C(1) << first;
    constexpr uint64_t secondBit = UINT64_C(1) << second;
    constexpr uint64_t brushBit = UINT64_C(1) << brush;
    constexpr uint64_t starting = firstBit | secondBit;
    Art::Canvas saved{};
    saved[first * 4] = {31, 87, 12};
    saved[second * 4] = {49, 96, 14};
    art.RestoreArtwork(saved, false, 0);
    art.BeginConnection();
    Check(ModeCommand(art, Art::Op::Enter, 0, 1, true, starting) == Art::Status::BoardNotEmpty,
          "ordinary Enter retains its empty-board boundary");
    Check(!art.IsActive() && art.SetGuidedMode(true, starting) && art.IsActive(),
          "explicit game-owner suspension admits occupied Craft");
    const uint32_t session = art.SessionId(), revision = art.Revision();
    Check(session != 0 && art.Occupancy() == starting && art.IsWaitingForLift(),
          "all resting pieces start blocked");
    art.ObserveOccupancy(starting);
    art.Update();
    Check(SameCanvas(art.Artwork(), saved) && art.UndoCount() == 0,
          "resting game pieces produce no stroke or undo history");
    Check(art.SetGuidedMode(true, 0) && art.SessionId() == session &&
              art.Revision() == revision && art.Occupancy() == starting,
          "entry replay cannot replace the original physical baseline");

    art.ObserveOccupancy(starting | brushBit);
    art.ObserveOccupancy(secondBit | brushBit);
    art.ObserveOccupancy(starting | brushBit);
    art.ObserveOccupancy(brushBit);
    Check(SameCanvas(art.Artwork(), saved) && art.UndoCount() == 0 && art.IsWaitingForGuidedClear(),
          "only an entirely empty board ends guided clearing, even after all the original men move");
    art.ResynchronizeOccupancy(0);
    art.ObserveOccupancy(brushBit);
    Check(!art.IsWaitingForGuidedClear() && SameColor(art.Artwork()[brush * 4], art.Color()) &&
              SameColor(art.Artwork()[second * 4], saved[second * 4]),
          "a brush paints after an authoritative empty resynchronization");
    const Art::Canvas painted = art.Artwork();
    art.EndConnection();
    art.BeginConnection();
    Check(art.SessionId() == session && art.IsActive() && SameCanvas(art.Artwork(), painted),
          "disconnect and reconnect preserve the canvas and Craft session");
    art.ObserveOccupancy(brushBit);
    Check(ModeCommand(art, Art::Op::Exit, session, 1, false, 0) == Art::Status::Ok &&
              art.ConsumeExited() && !art.ConsumeExited() && !art.IsActive(),
          "a legacy exit from guided Craft emits the single normal handoff");
    Check(art.Occupancy() == brushBit && SameCanvas(art.Artwork(), painted),
          "the handoff carries actual final Hall occupancy and preserves artwork");
    Check(art.SetGuidedMode(false, starting) && !art.ConsumeExited(),
          "repeated guided return does not emit another exit");
    Check(art.SetGuidedMode(true, brushBit) && art.SessionId() != session &&
              art.Occupancy() == brushBit && SameCanvas(art.Artwork(), painted),
          "a new explicit Craft session gets fresh authority and restarts from the canvas");
    Check(ModeCommand(art, Art::Op::Exit, session, 2, true, 0) == Art::Status::StaleSession &&
              art.IsActive(), "an earlier Craft session cannot exit the new one");
}

void MutationAndPhysicalInputAdmission() {
    Art art;
    art.Configure(3U, 222U);
    const modules::ButtonEvent press{modules::UserButton::P1X,
        fxe::Button::Event::Press, modules::UiOwner::P1};
    Check(art.ObserveEntryButton(press, 50U, true) == Art::ModeChordResult::Pending,
          "standalone board gesture captured");
    Check(!art.SetGuidedMode(true, 3U) && !art.IsActive() && art.IsEntryHoldActive(),
          "a captured local entry gesture retains the button");
    art.CancelEntryHold();
    art.SetMutationsPaused(true);
    Check(!art.SetGuidedMode(true, 3U) && !art.IsActive(),
          "a storage mutation hold defers guided entry");
    art.SetMutationsPaused(false);
    Check(art.SetGuidedMode(true, 3U), "entry succeeds when both owners release");
    const auto session = art.SessionId(), revision = art.Revision();
    art.SetMutationsPaused(true);
    Check(!art.SetGuidedMode(false, 0U) && art.IsActive() &&
              art.SessionId() == session && art.Revision() == revision,
          "a deferred return preserves mode and session until admitted");
    art.SetMutationsPaused(false);
    Check(art.SetGuidedMode(false, 0U) && !art.IsActive() && art.ConsumeExited() &&
              art.ConsumeExitFlushRequested(), "admitted return uses the ordinary durable-art flush");
    Check(art.SetGuidedMode(true, 0U) && !art.IsWaitingForGuidedClear() && art.NeedsGuidedEntryScan(),
          "an empty baseline requests a fresh entry scan without asking to clear pieces");
    const auto before = art.CanvasGeneration();
    art.ObserveOccupancy(1U);
    Check(art.IsWaitingForGuidedClear() && art.CanvasGeneration() == before,
          "a piece already present on that first fresh scan cannot paint");
    art.ObserveOccupancy(0U);
    art.ObserveOccupancy(1U);
    Check(art.CanvasGeneration() != before, "only a placement after a witnessed empty sample paints");
}

void RecoveredArtworkPreservesDocument() {
    Art art;
    art.Configure(3U, 333U);
    Art::Canvas saved{};
    saved[88] = {29, 37, 117};
    art.RestoreArtwork(saved, true, 0, nullptr, false);
    art.ObserveOccupancy(UINT64_C(1) << 22);
    Check(art.IsActive() && art.IsWaitingForLift() && SameCanvas(art.Artwork(), saved),
          "a standalone offline artwork restart retains its mode and first Hall baseline");
    Check(art.SetGuidedMode(false, 0) && !art.IsActive() && art.ConsumeExited() &&
              SameCanvas(art.Artwork(), saved),
          "a rebooted held game can retire a recovered active canvas without erasing it");
}

void LateStoreRootAdoptsActualGameOccupancy() {
    modules::litchcraft_frame_stream::FrameStream stream;
    Art art;
    art.Configure(3U, 444U);
    art.AttachFrameStream(&stream);
    modules::litchcraft_frame_store::Manifest manifest{};
    manifest.active = true;
    modules::litchcraft_frame_store::Frame frame{};
    Check(stream.StageFirstFrame(manifest, 17U, frame), "store publishes its previous active root");
    constexpr uint64_t men = (UINT64_C(1) << 9) | (UINT64_C(1) << 52);
    const auto revision = stream.LiveRevision();
    Check(art.SetGuidedMode(true, men) && art.IsActive() && art.IsWaitingForLift() &&
              art.Occupancy() == men, "a newly published store root adopts the current game pieces");
    art.ObserveOccupancy(men);
    Check(stream.LiveRevision() == revision,
          "stationary pieces do not edit the stored frame when the next Hall scan arrives");
}
} // namespace

int main() {
    fxe::ScopedMillisProviderOverride clock(&fxe::ManualMillisProvider);
    fxe::ManualMillis::SetNowMs(100U);
    OccupiedGameEntersWithoutPainting();
    MutationAndPhysicalInputAdmission();
    RecoveredArtworkPreservesDocument();
    LateStoreRootAdoptsActualGameOccupancy();
    std::printf("[GUIDED_CRAFT] failures=%u\n", failures);
    return failures ? 1 : 0;
}
