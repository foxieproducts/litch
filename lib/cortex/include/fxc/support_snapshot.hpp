// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include "fxc/crash_record.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace fxc::support_snapshot {

constexpr std::size_t CAPACITY = 500U;
constexpr std::size_t ACTION_BYTES = 20U;
constexpr std::size_t HISTORY_HEADER_BYTES = 80U;
constexpr std::size_t PUBLIC_BYTES = 106U;

class Writer {
public:
  Writer(std::uint8_t *out, std::size_t capacity)
      : m_out(out), m_capacity(capacity) {}

  void Put(std::uint64_t value, std::size_t bytes) {
    for (std::size_t index = 0U; index < bytes; ++index) {
      if (m_out != nullptr && m_size < m_capacity) {
        m_out[m_size] = static_cast<std::uint8_t>(value & 0xffU);
      }
      ++m_size;
      value >>= 8U;
    }
  }

  void Header(std::uint8_t kind, std::uint32_t request) {
    Put(1U, 1U);
    Put(kind, 1U);
    Put(request, 4U);
  }

  std::size_t Size() const {
    return m_out != nullptr && m_size <= m_capacity ? m_size : 0U;
  }

private:
  std::uint8_t *m_out;
  std::size_t m_capacity;
  std::size_t m_size = 0U;
};

struct PublicHealth {
  std::uint8_t validity = 0U;
  std::uint16_t healthRevision = 0U;
  std::uint8_t healthState = 0U;
  std::uint16_t healthCauses = 0U;
  std::uint8_t resetReason = 0U;
  std::uint8_t storageError = 0U;
  std::uint8_t bootLoadError = 0U;
  std::uint64_t uptimeMs = 0U;
  std::uint8_t hardwareMajor = 0U;
  std::uint8_t hardwareMinor = 0U;
  std::uint8_t digestAvailability = 0U;
  std::array<std::uint8_t, 32U> digest{};
  const char *releaseLabel = nullptr;
  std::uint8_t recoveryMode = 0U;
  std::uint8_t recoveryCause = 0U;
  std::uint8_t recoveryState = 0U;
  std::uint8_t recoveryFailure = 0U;
  std::uint32_t boots = 0U;
  std::uint32_t earlyCrashes = 0U;
  std::uint8_t updater = 0U;
  std::uint8_t storageAccess = 0U;
  std::uint8_t priorStage = 0U;
  std::uint32_t priorStageAtMs = 0U;
  bool priorStageValid = false;
};

inline std::size_t EncodePublic(std::uint8_t *out, std::size_t capacity,
                                std::uint32_t request,
                                const PublicHealth &health) {
  if (capacity < PUBLIC_BYTES) {
    return 0U;
  }
  Writer writer(out, capacity);
  writer.Put(2U, 1U);
  writer.Put(health.validity, 1U);
  writer.Put(health.healthRevision, 2U);
  writer.Put(health.healthState, 1U);
  writer.Put(health.healthCauses, 2U);
  writer.Put(health.resetReason, 1U);
  writer.Put(health.storageError, 1U);
  writer.Put(health.bootLoadError, 1U);
  writer.Put(health.uptimeMs, 8U);
  writer.Put(health.hardwareMajor, 1U);
  writer.Put(health.hardwareMinor, 1U);
  writer.Put(health.digestAvailability, 1U);
  for (std::uint8_t byte : health.digest) {
    writer.Put(byte, 1U);
  }
  std::size_t labelBytes = 0U;
  if (health.releaseLabel != nullptr) {
    while (labelBytes < 28U && health.releaseLabel[labelBytes] != '\0') {
      ++labelBytes;
    }
  }
  writer.Put(labelBytes, 1U);
  for (std::size_t index = 0U; index < 28U; ++index) {
    writer.Put(index < labelBytes
                   ? static_cast<std::uint8_t>(health.releaseLabel[index])
                   : 0U,
               1U);
  }
  writer.Put(request, 4U);
  writer.Put(health.recoveryMode, 1U);
  writer.Put(health.recoveryCause, 1U);
  writer.Put(health.recoveryState, 1U);
  writer.Put(health.recoveryFailure, 1U);
  writer.Put(health.boots, 4U);
  writer.Put(health.earlyCrashes, 4U);
  writer.Put(health.updater, 1U);
  writer.Put(health.storageAccess, 1U);
  writer.Put(health.priorStage, 1U);
  writer.Put(health.priorStageAtMs, 4U);
  writer.Put(health.priorStageValid, 1U);
  return writer.Size();
}

template <typename Stats, typename Actions>
std::size_t EncodeHistory(std::uint8_t *out, std::size_t capacity,
                          std::uint32_t request, const Stats &stats,
                          std::uint32_t saveTotal,
                          std::uint32_t savesThisBoot,
                          std::uint32_t errorsThisBoot,
                          const Actions &actions) {
  if (actions.Size() > 20U) {
    return 0U;
  }
  Writer writer(out, capacity);
  writer.Header(0U, request);
  writer.Put(stats.available, 1U);
  writer.Put(actions.Size(), 1U);
  writer.Put(actions.Omitted(), 4U);
  writer.Put(stats.boots, 8U);
  writer.Put(stats.priorRuntimeMs, 8U);
  writer.Put(stats.uptimeMs, 8U);
  writer.Put(stats.savedCheckpointMs, 8U);
  writer.Put(stats.automaticSleeps, 8U);
  writer.Put(stats.manualSleeps, 8U);
  writer.Put(stats.otherSleeps, 8U);
  writer.Put(saveTotal, 4U);
  writer.Put(savesThisBoot, 4U);
  writer.Put(errorsThisBoot, 4U);
  for (std::size_t index = 0U; index < actions.Size(); ++index) {
    const auto &action = actions.At(index);
    writer.Put(action.uptimeMs, 8U);
    writer.Put(action.sequence, 4U);
    writer.Put(action.durationMs, 4U);
    writer.Put(static_cast<std::uint8_t>(action.kind), 1U);
    writer.Put((static_cast<std::uint8_t>(action.origin) << 4U) |
                   static_cast<std::uint8_t>(action.outcome),
               1U);
    writer.Put(action.count, 1U);
    writer.Put(action.secondCount, 1U);
  }
  return writer.Size();
}

template <typename Progress, typename WriteProgress, typename PreviousCrash>
std::size_t EncodeIncident(std::uint8_t *out, std::size_t capacity,
                           std::uint32_t request, const Progress &progress,
                           std::uint32_t savesThisBoot,
                           std::uint32_t errorsThisBoot, std::uint8_t bootError,
                           WriteProgress writeProgress,
                           PreviousCrash previousCrash) {
  if (out == nullptr || capacity < 136U) {
    return 0U;
  }
  Writer writer(out, capacity);
  writer.Header(1U, request);
  writer.Put(progress.resetReason, 4U);
  writer.Put(progress.bootCount, 4U);
  writer.Put(progress.watchdogRestarts, 4U);
  writer.Put(progress.previousValid, 1U);
  std::size_t before = writer.Size();
  writeProgress(writer, progress.current);
  if (writer.Size() != before + 54U) {
    return 0U;
  }
  before = writer.Size();
  writeProgress(writer, progress.previous);
  if (writer.Size() != before + 54U) {
    return 0U;
  }
  writer.Put(savesThisBoot, 4U);
  writer.Put(errorsThisBoot, 4U);
  writer.Put(bootError, 1U);

  if (writer.Size() != 136U) {
    return 0U;
  }
  crash_record::Evidence evidence{};
  const bool include =
      crash_record::OptedIn(request) && previousCrash(evidence);
  return crash_record::AppendIncident(out, capacity, writer.Size(), request,
                                      include ? &evidence : nullptr);
}

} // namespace fxc::support_snapshot
