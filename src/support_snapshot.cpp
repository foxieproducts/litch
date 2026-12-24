#include "modules/support_snapshot.hpp"
#include "runtime/crash_record.hpp"

namespace modules::support_snapshot {
namespace {
// The board owns occupancy, variant and watchdog stage interpretation.
using fxc::support_snapshot::Writer;
void Progress(Writer& w, const runtime::ProgressRecord& record) {
    const auto& c = record.context;
    w.Put(c.uptimeMs, 4U); w.Put(c.expectedOccupancy, 8U); w.Put(c.observedOccupancy, 8U);
    w.Put(c.healthCauses, 2U); w.Put(c.interactionPhase, 1U); w.Put(c.variant, 1U);
    w.Put(c.storageError, 1U); w.Put(c.flags, 1U);
    for (auto stage : record.stages) w.Put(stage, 1U);
    for (auto at : record.stageAtMs) w.Put(at, 4U);
    const unsigned start = (unsigned(record.nextStage) + 8U - record.recentStageCount) % 8U;
    for (unsigned i = 0U; i < 8U; ++i) {
        w.Put(i < record.recentStageCount ? record.recentStages[(start + i) % 8U]
            : unsigned(runtime::ProgressStage::Idle), 1U);
    }
}
}
size_t EncodeIncident(uint8_t* out, size_t capacity, uint32_t request,
    const runtime::ProgressSnapshot& p, uint32_t saved, uint32_t failed,
    uint8_t bootError) {
    return fxc::support_snapshot::EncodeIncident(out, capacity, request, p, saved, failed,
        bootError, Progress, runtime::crash_record::Previous);
}
} // namespace modules::support_snapshot
