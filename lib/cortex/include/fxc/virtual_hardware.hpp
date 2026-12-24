// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "millis.hpp"

namespace fxc::simulation {

// The provider override serializes native sessions. Restore the enclosing
// manual timestamp too, so a nested device cannot change its caller's time.
class ScopedTime final {
  public:
    explicit ScopedTime(uint32_t now)
        : provider_(&ManualMillisProvider), previous_(ManualMillis::NowMs()) {
        ++depth_;
        ManualMillis::SetNowMs(now);
    }
    ~ScopedTime() {
        // A firmware worker may read the manual source between top-level
        // steps. Leave it at the device instant, as on a running board.
        if (--depth_ != 0) ManualMillis::SetNowMs(previous_);
    }

  private:
    // Native provider overrides hold the recursive lock for the whole scope.
    inline static size_t depth_ = 0;
    ScopedMillisProviderOverride provider_;
    uint32_t previous_;
};

// Host-only. Allocate the requested history once. Advancing time runs the
// real firmware callback exactly once, including at the current timestamp.
// The product chooses when to sample inputs and when to publish a frame.
template <typename Frame>
class VirtualHardware final {
  public:
    explicit VirtualHardware(size_t historyCapacity = 0, uint32_t initialTimeMs = 0)
        : now_(initialTimeMs), history_(historyCapacity) {}

    uint32_t NowMs() const { return now_; }
    uint32_t Sequence() const { return sequence_; }
    size_t HistoryCount() const { return count_; }

    void Reset(uint32_t initialTimeMs = 0) {
        now_ = initialTimeMs;
        sequence_ = 0;
        count_ = write_ = 0;
    }

    // Boot-only samples may use a separate startup timeline.
    void SetBootTime(uint32_t now) { now_ = now; }

    template <typename Result, typename Tick>
    Result StepUntil(uint32_t target, Result reversed, Tick tick) {
        if (target < now_) return reversed;
        now_ = target;
        ScopedTime time(now_);
        return tick();
    }

    template <typename Result, typename Tick>
    Result Advance(uint32_t delta, Result overflow, Tick tick) {
        if (delta > UINT32_MAX - now_) return overflow;
        return StepUntil(now_ + delta, overflow, tick);
    }

    // Some devices build a frame in several stages, or only show a startup
    // preview. Increment the sequence at capture, then retain complete frames.
    uint32_t BeginFrame() { return ++sequence_; }
    void Record(const Frame& frame) {
        if (history_.empty()) return;
        history_[write_] = frame;
        write_ = (write_ + 1) % history_.size();
        if (count_ < history_.size()) ++count_;
    }

    bool ReadHistory(size_t index, Frame& out) const {
        if (index >= count_) return false;
        const size_t oldest = count_ < history_.size() ? 0 : write_;
        out = history_[(oldest + index) % history_.size()];
        return true;
    }

  private:
    uint32_t now_ = 0;
    uint32_t sequence_ = 0;
    std::vector<Frame> history_;
    size_t count_ = 0;
    size_t write_ = 0;
};

// Use one bank per input or output type. An adapter can model a smaller
// hardware revision with the same storage. Channel meanings stay local.
template <typename Value, size_t Capacity>
class SignalBank final {
  public:
    explicit SignalBank(size_t fitted = Capacity)
        : fitted_(fitted <= Capacity ? fitted : Capacity) {}
    size_t Size() const { return fitted_; }
    bool Write(size_t channel, Value value) {
        if (channel >= fitted_) return false;
        values_[channel] = value;
        return true;
    }
    bool Read(size_t channel, Value& value) const {
        if (channel >= fitted_) return false;
        value = values_[channel];
        return true;
    }
    void Clear() { values_.fill(Value{}); }
    const std::array<Value, Capacity>& Values() const { return values_; }

  private:
    size_t fitted_;
    std::array<Value, Capacity> values_{};
};

} // namespace fxc::simulation
