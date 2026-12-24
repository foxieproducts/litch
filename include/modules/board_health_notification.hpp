#pragma once
#include <array>
#include "fxc/fixed_string.hpp"
#include "modules/home_state_notification.hpp"
#include "runtime/runtime_health.hpp"
#include "runtime/progress_watchdog.hpp"
namespace fxc { class Console; }
namespace modules {
using BoardHealthLine = fxc::FixedString<192>;
struct BoardHealthConnectionState final {
    std::array<uint8_t, 6U> runtime{};
    std::array<uint8_t, 10U> context{};
};
using SupportIncidentLine = fxc::FixedString<1024>;
BoardHealthLine FormatBoardHealth(const runtime::RuntimeHealthSnapshot& health,
    PersistenceDegradation persistence, const runtime::ProgressSnapshot& progress, bool sessionOnly = false);
BoardHealthConnectionState EncodeBoardHealthConnectionState(
    const runtime::RuntimeHealthSnapshot& health,
    PersistenceDegradation persistence,
    const runtime::ProgressSnapshot& progress,
    bool sessionOnly = false);
SupportIncidentLine FormatSupportIncident(const runtime::ProgressSnapshot& progress,
    uint32_t saveCount, uint32_t failureCount, uint8_t bootStorageError);
void WriteSupportIncident(fxc::Console& console, const SupportIncidentLine& line);
}
