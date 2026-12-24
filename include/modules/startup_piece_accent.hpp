#pragma once

#include <cstdint>
#include "fxc/millis.hpp"
#include "modules/startup_choreography.hpp"

namespace modules {

// One boot-owned episode. Start the common piece fade only after the boot
// presentation releases the live board and real Hall input is available.
class StartupPieceAccent final {
  public:
    static constexpr uint32_t INTRO_MS = 250U;

    void Begin() { m_armed = true; m_started = false; m_seenBoard = false; }
    void Cancel() { m_armed = false; }
    bool IsArmed() const { return m_armed; }

    uint16_t PieceScale256(const uint8_t /*square*/) const {
        if (!m_armed) { return 256U; }
        if (!m_started) { return 0U; }
        const uint32_t elapsed = fxc::Millis() - m_startMs;
        if (elapsed >= INTRO_MS) { return 256U; }
        return startup_choreography::EaseScale256(
            static_cast<uint16_t>(elapsed * 256U / INTRO_MS));
    }

    uint16_t Update(bool boardObserved, uint64_t occupied,
                    bool ordinaryPiecesEligible, bool bootPresentationPending = false) {
        if (!m_armed) { return 256U; }
        if (!boardObserved) { return 256U; }
        if (m_seenBoard && occupied != m_occupied) {
            Cancel();
            return 256U;
        }
        m_seenBoard = true;
        m_occupied = occupied;
        if (bootPresentationPending) { return 256U; }
        if (!ordinaryPiecesEligible) {
            Cancel();
            return 256U;
        }
        const uint32_t now = fxc::Millis();
        if (!m_started) {
            // The normal dark-room scale is available from the first frame.
            // The brightness smoother blends in the first usable lux sample.
            m_started = true;
            m_startMs = now;
        }
        const uint32_t elapsed = now - m_startMs;
        if (elapsed < INTRO_MS) { return 256U; }
        // The introduction ends at the normal requested level.
        // Do not add a post-boot over-bright pulse: on physical boards that
        // looked like an intermittent corrupted/RMT frame under occupied
        // squares as services and Bluetooth came online.
        Cancel();
        return 256U;
    }

  private:
    bool m_armed = false;
    bool m_started = false;
    bool m_seenBoard = false;
    uint64_t m_occupied = 0ULL;
    uint32_t m_startMs = 0U;
};

} // namespace modules
