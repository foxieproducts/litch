// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstddef>
#include <cstdint>

namespace fxc {

template <std::size_t Capacity = 256U> class ConsoleInputBuffer final {
  static_assert(Capacity >= 2U, "console ring needs an empty/full sentinel slot");
  static_assert(Capacity <= UINT16_MAX,
                "staged record indices are represented by uint16_t");

public:
  static constexpr std::size_t kCapacity = Capacity;

  void Clear() {
    m_head = 0U;
    m_tail = 0U;
    m_stagedHead = 0U;
    m_stagedExpected = 0U;
    m_stagedWritten = 0U;
    m_staging = false;
  }

  std::size_t Enqueue(const char *data, std::size_t len) {
    if (data == nullptr || len == 0U || m_staging) {
      return 0U;
    }
    std::size_t written = 0U;
    for (std::size_t index = 0U; index < len; ++index) {
      const std::size_t nextHead = (m_head + 1U) % kCapacity;
      if (nextHead == m_tail) {
        break;
      }
      m_buffer[m_head] = data[index];
      m_head = nextHead;
      ++written;
    }
    return written;
  }

  bool BeginStagedRecord(std::uint8_t expectedLength) {
    if (m_staging || expectedLength == 0U || expectedLength > Available()) {
      return false;
    }
    m_stagedHead = static_cast<std::uint16_t>(m_head);
    m_stagedExpected = expectedLength;
    m_stagedWritten = 0U;
    m_staging = true;
    return true;
  }

  bool AppendStaged(const std::uint8_t *data, std::size_t len) {
    if (!m_staging || data == nullptr || len == 0U ||
        len > static_cast<std::size_t>(m_stagedExpected - m_stagedWritten)) {
      return false;
    }
    for (std::size_t index = 0U; index < len; ++index) {
      m_buffer[m_stagedHead] = static_cast<char>(data[index]);
      m_stagedHead = static_cast<std::uint16_t>((m_stagedHead + 1U) % kCapacity);
    }
    m_stagedWritten = static_cast<std::uint16_t>(m_stagedWritten + len);
    return true;
  }

  bool CommitStagedRecord() {
    if (!m_staging || m_stagedWritten != m_stagedExpected) {
      return false;
    }
    m_head = m_stagedHead;
    ResetStaging();
    return true;
  }

  void DiscardStagedRecord() { ResetStaging(); }
  bool HasStagedRecord() const { return m_staging; }

  bool TryDequeue(char &outChar) {
    if (m_head == m_tail) {
      return false;
    }
    outChar = m_buffer[m_tail];
    m_tail = (m_tail + 1U) % kCapacity;
    return true;
  }

private:
  std::size_t Available() const {
    if (m_head >= m_tail) {
      return kCapacity - (m_head - m_tail) - 1U;
    }
    return m_tail - m_head - 1U;
  }

  void ResetStaging() {
    m_stagedHead = static_cast<std::uint16_t>(m_head);
    m_stagedExpected = 0U;
    m_stagedWritten = 0U;
    m_staging = false;
  }

  char m_buffer[kCapacity]{};
  std::size_t m_head = 0U;
  std::size_t m_tail = 0U;
  std::uint16_t m_stagedHead = 0U;
  std::uint16_t m_stagedExpected = 0U;
  std::uint16_t m_stagedWritten = 0U;
  bool m_staging = false;
};

} // namespace fxc
