// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include "fxc/checksum.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fxc {

enum class OtaTransactionResult : uint8_t {
  Accepted = 0,
  NotActive,
  AlreadyActive,
  AlreadyComplete,
  InvalidSize,
  ImageTooLarge,
  InvalidNegotiatedChunk,
  EmptyChunk,
  ChunkTooLarge,
  ChunkOverNegotiated,
  ChunkOvershoot,
  StaleSession,
  MissingEndSize,
  EndSizeMismatch,
  Incomplete,
  MissingCrc,
  MalformedCrc,
  ChecksumMismatch,
  BeginFailed,
  WriteFailed,
  FlushFailed,
  EndFailed,
  TimedOut,
};

template <typename Offer> struct OtaTransactionOps {
  void *context = nullptr;
  bool (*begin)(void *context, uint32_t size) = nullptr;
  bool (*write)(void *context, const uint8_t *data, size_t len) = nullptr;
  bool (*flush)(void *context) = nullptr;
  bool (*end)(void *context, bool evenIfRemaining) = nullptr;
  void (*abort)(void *context) = nullptr;
  // A false result must leave no owned backend operation.
  bool (*resume)(void *, uint32_t, const Offer &, uint32_t &) = nullptr;
};

template <typename Offer> struct OtaBeginRequest {
  uint32_t declaredSize = 0U;
  uint16_t negotiatedChunkBytes = 0U;
  uint32_t sessionEpoch = 0U;
  uint32_t nowMs = 0U;
  bool strictProfile = false;
  Offer resume{};
};

struct OtaEndRequest {
  bool hasSize = false;
  uint32_t declaredSize = 0U;
  const char *crc32Hex = nullptr;
};

/** Allocation-free policy and backend seam for one firmware transaction. */
template <typename Offer, uint32_t SlotBytes, uint16_t MaxChunkBytes,
          uint32_t TimeoutMs>
class OtaTransaction {
public:
  OtaTransactionResult Begin(const OtaBeginRequest<Offer> &request,
                             const OtaTransactionOps<Offer> &ops) {
    if (m_state == State::Active)
      return OtaTransactionResult::AlreadyActive;
    if (request.declaredSize == 0U)
      return OtaTransactionResult::InvalidSize;
    if (request.declaredSize > SlotBytes)
      return OtaTransactionResult::ImageTooLarge;
    if (request.negotiatedChunkBytes == 0U ||
        request.negotiatedChunkBytes > MaxChunkBytes) {
      return OtaTransactionResult::InvalidNegotiatedChunk;
    }

    Clear(State::Idle);
    m_backendActive = true;
    uint32_t prefixCrc = 0U;
    const bool validResumeRange = request.resume.offset != 0U &&
                                  request.resume.offset < request.declaredSize;
    if (validResumeRange && request.resume.ValidFor(request.declaredSize) &&
        ops.resume != nullptr) {
      m_resumeAccepted = ops.resume(ops.context, request.declaredSize,
                                    request.resume, prefixCrc);
    }
    if (!m_resumeAccepted && (ops.begin == nullptr ||
                              !ops.begin(ops.context, request.declaredSize))) {
      Abort(ops);
      return OtaTransactionResult::BeginFailed;
    }

    m_state = State::Active;
    m_strictProfile = request.strictProfile;
    m_negotiatedChunkBytes = request.negotiatedChunkBytes;
    m_expectedSize = request.declaredSize;
    m_sessionEpoch = request.sessionEpoch;
    m_lastActivityMs = request.nowMs;
    m_receivedSize = m_resumeAccepted ? request.resume.offset : 0U;
    m_crc32 = m_resumeAccepted ? prefixCrc : kCrc32Initial;
    return OtaTransactionResult::Accepted;
  }

  OtaTransactionResult WriteChunk(uint32_t sessionEpoch, const uint8_t *data,
                                  size_t len, uint32_t nowMs,
                                  const OtaTransactionOps<Offer> &ops) {
    if (m_state != State::Active)
      return OtaTransactionResult::NotActive;
    if (sessionEpoch != m_sessionEpoch)
      return OtaTransactionResult::StaleSession;
    if (data == nullptr || len == 0U)
      return OtaTransactionResult::EmptyChunk;
    if (len > MaxChunkBytes)
      return OtaTransactionResult::ChunkTooLarge;
    if (len > m_negotiatedChunkBytes)
      return OtaTransactionResult::ChunkOverNegotiated;
    if (len > static_cast<size_t>(m_expectedSize - m_receivedSize))
      return OtaTransactionResult::ChunkOvershoot;
    if (ops.write == nullptr || !ops.write(ops.context, data, len)) {
      Abort(ops);
      return OtaTransactionResult::WriteFailed;
    }
    m_crc32 = UpdateCrc32(m_crc32, data, len);
    m_receivedSize += static_cast<uint32_t>(len);
    m_lastActivityMs = nowMs;
    return OtaTransactionResult::Accepted;
  }

  OtaTransactionResult ValidateEnd(const OtaEndRequest &request) const {
    if (m_state == State::Complete)
      return OtaTransactionResult::AlreadyComplete;
    if (m_state != State::Active)
      return OtaTransactionResult::NotActive;
    if (m_strictProfile && !request.hasSize)
      return OtaTransactionResult::MissingEndSize;
    if (request.hasSize && request.declaredSize != m_expectedSize)
      return OtaTransactionResult::EndSizeMismatch;
    if (m_receivedSize != m_expectedSize)
      return OtaTransactionResult::Incomplete;
    if (m_strictProfile &&
        (request.crc32Hex == nullptr || request.crc32Hex[0] == '\0'))
      return OtaTransactionResult::MissingCrc;
    if (request.crc32Hex != nullptr && request.crc32Hex[0] != '\0') {
      uint32_t expectedCrc32 = 0U;
      if (!TryParseExactCrc32(request.crc32Hex, expectedCrc32))
        return OtaTransactionResult::MalformedCrc;
      if (ComputedCrc32() != expectedCrc32)
        return OtaTransactionResult::ChecksumMismatch;
    }
    return OtaTransactionResult::Accepted;
  }

  OtaTransactionResult End(const OtaEndRequest &request,
                           const OtaTransactionOps<Offer> &ops) {
    const auto validation = ValidateEnd(request);
    if (validation != OtaTransactionResult::Accepted)
      return validation;
    if (ops.flush == nullptr || !ops.flush(ops.context)) {
      Abort(ops);
      return OtaTransactionResult::FlushFailed;
    }
    if (ops.end == nullptr || !ops.end(ops.context, false)) {
      Abort(ops);
      return OtaTransactionResult::EndFailed;
    }
    m_backendActive = false;
    m_state = State::Complete;
    return OtaTransactionResult::Accepted;
  }

  OtaTransactionResult CheckTimeout(uint32_t nowMs,
                                    const OtaTransactionOps<Offer> &ops) {
    if (m_state != State::Active)
      return OtaTransactionResult::NotActive;
    if (static_cast<uint32_t>(nowMs - m_lastActivityMs) < TimeoutMs)
      return OtaTransactionResult::Accepted;
    Abort(ops);
    return OtaTransactionResult::TimedOut;
  }

  void Abort(const OtaTransactionOps<Offer> &ops) {
    if (m_backendActive && ops.abort != nullptr)
      ops.abort(ops.context);
    Clear(State::Idle);
  }

  [[nodiscard]] bool IsActive() const { return m_state == State::Active; }
  [[nodiscard]] bool IsComplete() const { return m_state == State::Complete; }
  [[nodiscard]] bool IsStrictProfile() const { return m_strictProfile; }
  [[nodiscard]] bool ResumeAccepted() const { return m_resumeAccepted; }
  [[nodiscard]] uint32_t ExpectedSize() const { return m_expectedSize; }
  [[nodiscard]] uint32_t ReceivedSize() const { return m_receivedSize; }
  [[nodiscard]] uint32_t SessionEpoch() const { return m_sessionEpoch; }
  [[nodiscard]] uint32_t ComputedCrc32() const {
    return m_crc32 ^ kCrc32FinalXor;
  }
  [[nodiscard]] uint32_t LastActivityMs() const { return m_lastActivityMs; }

private:
  enum class State : uint8_t { Idle = 0, Active, Complete };

  static bool TryParseExactCrc32(const char *rawHex, uint32_t &outValue) {
    if (rawHex == nullptr || std::strlen(rawHex) != 8U)
      return false;
    uint32_t parsed = 0U;
    for (size_t index = 0U; index < 8U; ++index) {
      const char digit = rawHex[index];
      uint8_t nibble = 0U;
      if (digit >= '0' && digit <= '9')
        nibble = static_cast<uint8_t>(digit - '0');
      else if (digit >= 'a' && digit <= 'f')
        nibble = static_cast<uint8_t>(digit - 'a' + 10);
      else if (digit >= 'A' && digit <= 'F')
        nibble = static_cast<uint8_t>(digit - 'A' + 10);
      else
        return false;
      parsed = static_cast<uint32_t>((parsed << 4U) | nibble);
    }
    outValue = parsed;
    return true;
  }

  void Clear(State nextState) {
    m_state = nextState;
    m_backendActive = false;
    m_strictProfile = false;
    m_resumeAccepted = false;
    m_negotiatedChunkBytes = 0U;
    m_expectedSize = 0U;
    m_receivedSize = 0U;
    m_sessionEpoch = 0U;
    m_lastActivityMs = 0U;
    m_crc32 = 0U;
  }

  static constexpr uint32_t kCrc32Initial = 0xFFFFFFFFU;
  static constexpr uint32_t kCrc32FinalXor = 0xFFFFFFFFU;
  State m_state = State::Idle;
  bool m_backendActive = false;
  bool m_strictProfile = false;
  bool m_resumeAccepted = false;
  uint16_t m_negotiatedChunkBytes = 0U;
  uint32_t m_expectedSize = 0U;
  uint32_t m_receivedSize = 0U;
  uint32_t m_sessionEpoch = 0U;
  uint32_t m_lastActivityMs = 0U;
  uint32_t m_crc32 = 0U;
};

} // namespace fxc
