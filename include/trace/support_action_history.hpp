#pragma once

#include <cstdint>
#include "fxc/support_history.hpp"
#include "modules/support_runtime_stats.hpp"

namespace trace {

enum class SupportActionKind : uint8_t {
    PiecesChanged = 1U, Paint, Erase, ArtworkLoad, ArtworkSave,
    SettingChange, Hint, Undo, NewGame, Coaching, Sleep, StorageRecovery,
    EnterLitchcraft, ExitLitchcraft, SelectTool, SelectFrame, Playback,
    Fill, Clear, Redo, Effect, EditFrames,
};
enum class SupportActionOrigin : uint8_t { Board = 0U, App = 1U, Console = 2U };
enum class SupportActionOutcome : uint8_t {
    Requested = 0U, Accepted, Applied, Rejected, Failed, Canceled,
    Unconfirmed, Observed, NoChange,
};
struct SupportAction {
    uint64_t uptimeMs = 0U;
    uint32_t sequence = 0U;
    uint32_t durationMs = UINT32_MAX;
    SupportActionKind kind = SupportActionKind::PiecesChanged;
    SupportActionOrigin origin = SupportActionOrigin::Board;
    SupportActionOutcome outcome = SupportActionOutcome::Requested;
    uint8_t count = 0U;
    uint8_t secondCount = 0U;
};

// Always-on, typed RAM projection owned by TraceRecorder; independent of raw
// replay logging. No payloads, text, squares, colors or filesystem activity.
using BoardActionLog = fxc::SupportActionHistory<SupportAction, SupportActionKind,
    SupportActionOrigin, SupportActionOutcome, 20U, SupportActionOrigin::Board>;

class SupportActionHistory final : public BoardActionLog {
  public:
    explicit SupportActionHistory(Clock clock = &modules::SupportUptimeMs)
        : BoardActionLog(clock) {}
};
} // namespace trace
