// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace fxc {

template <typename Action, typename Kind, typename Origin, typename Outcome,
          std::size_t Limit, Origin DefaultOrigin = Origin{}>
class SupportActionHistory {
  static_assert(Limit > 0U, "support history must retain at least one action");

public:
  using Clock = std::uint64_t (*)();
  static constexpr std::size_t CAPACITY = Limit;
  static constexpr std::size_t kCapacity = Limit;

  explicit SupportActionHistory(Clock clock) : m_clock(clock) {}

  std::uint32_t Begin(Kind kind, std::uint8_t count = 0U,
                      std::uint8_t secondCount = 0U) {
    return Begin(kind, DefaultOrigin, count, secondCount);
  }

  std::uint32_t Begin(Kind kind, Origin origin, std::uint8_t count = 0U,
                      std::uint8_t secondCount = 0U) {
    ++m_sequence;
    if (m_sequence == 0U) {
      ++m_sequence;
    }
    auto &action = m_actions[m_next];
    action = {m_clock(),
              m_sequence,
              std::numeric_limits<std::uint32_t>::max(),
              kind,
              origin,
              Outcome::Requested,
              count,
              secondCount};
    m_next = (m_next + 1U) % Limit;
    if (m_count < Limit) {
      ++m_count;
    } else if (m_omitted != std::numeric_limits<std::uint32_t>::max()) {
      ++m_omitted;
    }
    return m_sequence;
  }

  void Finish(std::uint32_t sequence, Outcome outcome, std::uint8_t count = 0U,
              std::uint8_t secondCount = 0U) {
    if (sequence == 0U) {
      return;
    }
    for (auto &action : m_actions) {
      if (action.sequence != sequence) {
        continue;
      }
      if (action.outcome != Outcome::Requested &&
          action.outcome != Outcome::Accepted) {
        return;
      }
      action.outcome = outcome;
      const std::uint64_t now = m_clock();
      const std::uint64_t elapsed =
          now >= action.uptimeMs ? now - action.uptimeMs
                                 : std::numeric_limits<std::uint64_t>::max();
      action.durationMs =
          elapsed < std::numeric_limits<std::uint32_t>::max()
              ? static_cast<std::uint32_t>(elapsed)
              : std::numeric_limits<std::uint32_t>::max();
      if (count != 0U || secondCount != 0U) {
        action.count = count;
        action.secondCount = secondCount;
      }
      return;
    }
  }

  void SetKind(std::uint32_t sequence, Kind kind) {
    for (auto &action : m_actions) {
      if (action.sequence == sequence &&
          (action.outcome == Outcome::Requested ||
           action.outcome == Outcome::Accepted)) {
        action.kind = kind;
        return;
      }
    }
  }

  std::size_t Size() const { return m_count; }
  std::uint32_t Omitted() const { return m_omitted; }

  const Action &At(std::size_t index) const {
    return m_actions[(m_next + Limit - m_count + index) % Limit];
  }

private:
  Clock m_clock;
  std::array<Action, Limit> m_actions{};
  std::size_t m_next = 0U;
  std::size_t m_count = 0U;
  std::uint32_t m_sequence = 0U;
  std::uint32_t m_omitted = 0U;
};

} // namespace fxc
