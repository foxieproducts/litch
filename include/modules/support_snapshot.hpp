#pragma once

#include <cstddef>
#include <cstdint>
#include "fxc/support_snapshot.hpp"
#include "modules/support_runtime_stats.hpp"
#include "runtime/progress_watchdog.hpp"
#include "trace/support_action_history.hpp"

namespace modules::support_snapshot {
constexpr uint8_t PRIVATE_OPCODE = 0x44U;
constexpr uint8_t PUBLIC_OPCODE = 0x45U;
using fxc::support_snapshot::CAPACITY;
using fxc::support_snapshot::ACTION_BYTES;
using fxc::support_snapshot::HISTORY_HEADER_BYTES;
using fxc::support_snapshot::PUBLIC_BYTES;
static_assert(HISTORY_HEADER_BYTES + trace::SupportActionHistory::CAPACITY * ACTION_BYTES <= CAPACITY);

using fxc::support_snapshot::PublicHealth;
using fxc::support_snapshot::EncodePublic;
using fxc::support_snapshot::EncodeHistory;

size_t EncodeIncident(uint8_t* out, size_t capacity, uint32_t request,
    const runtime::ProgressSnapshot& progress, uint32_t savesThisBoot,
    uint32_t errorsThisBoot, uint8_t bootError);
} // namespace modules::support_snapshot
