// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include "fxc/connection_session_codec.hpp"
#include "fxc/span.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fxc {
namespace wire = connection_session_codec;

// Small outcome vocabulary for the fixed-capacity Object lane components.
enum class ObjectTransferResult : uint8_t {
  Ok,
  StaleToken,
  Inactive,
  Malformed,
  Unexpected,
  Conflict,
  NoCapacity,
  NotReady,
};

struct ObjectPacketView {
  uint32_t token = 0U;
  uint32_t sequence = 0U;
  uint32_t ingressOrdinal = 0U;
  uint8_t opcode = 0U;
  ConstByteSpan body{};
};

struct ObjectProgress {
  uint32_t acceptedThrough = 0U;
  uint32_t grantThrough = 0U;
  uint8_t heldCredits = 0U;
};

// The product owner supplies the accepted stream grant. This class owns one
// pending packet and one exact duplicate witness, so callback work never borrows
// bytes from a BLE event or transport buffer.
template <size_t PacketBytes = wire::MAX_PACKET_BYTES> class ObjectReceiver final {
  static_assert(PacketBytes >= wire::MIN_PACKET_BYTES &&
                PacketBytes <= wire::MAX_PACKET_BYTES);
  static constexpr size_t HeaderBytes = wire::HEADER_BYTES;

public:
  bool Start(uint32_t token, uint8_t capacity, uint16_t maximumBody,
             uint16_t packetMaximum = static_cast<uint16_t>(
                 PacketBytes < wire::MAX_PACKET_BYTES ? PacketBytes : wire::MAX_PACKET_BYTES)) {
    if (token == 0U || capacity == 0U ||
        capacity > wire::MAX_REVERSE_CAPACITY || packetMaximum < wire::MIN_PACKET_BYTES ||
        packetMaximum > PacketBytes || maximumBody == 0U ||
        maximumBody > packetMaximum - HeaderBytes ||
        maximumBody > PacketBytes - HeaderBytes) {
      return false;
    }
    Reset();
    token_ = token;
    capacity_ = capacity;
    maximumBody_ = maximumBody;
    packetMaximum_ = packetMaximum;
    grantThrough_ = capacity;
    return true;
  }

  void Reset() {
    token_ = 0U;
    capacity_ = 0U;
    maximumBody_ = 0U;
    packetMaximum_ = 0U;
    acceptedThrough_ = 0U;
    grantThrough_ = 0U;
    acceptedSize_ = 0U;
    pendingSequence_ = 0U;
    pendingSize_ = 0U;
    pendingOrdinal_ = 0U;
    heldCredits_ = 0U;
    requestedReceipt_ = 0U;
    acceptedPacket_.fill(0U);
    pendingPacket_.fill(0U);
  }

  ObjectTransferResult Receive(ConstByteSpan encoded, uint32_t ingressOrdinal,
                               ObjectPacketView &out) {
    out = {};
    if (token_ == 0U) return ObjectTransferResult::Inactive;
    wire::PacketView packet;
    if (wire::Codec::Decode(encoded, packet, packetMaximum_) != wire::Error::None) {
      return ObjectTransferResult::Malformed;
    }
    if (packet.header.kind != wire::Kind::Object ||
        packet.header.token != token_ || encoded.Size() > PacketBytes ||
        packet.body.Size() > maximumBody_) {
      return ObjectTransferResult::Unexpected;
    }
    if (packet.header.sequence == acceptedThrough_) {
      return encoded.Size() == acceptedSize_ &&
                     std::equal(encoded.Data(), encoded.Data() + encoded.Size(),
                                acceptedPacket_.begin())
                 ? ObjectTransferResult::Ok
                 : ObjectTransferResult::Conflict;
    }
    if (packet.header.sequence != acceptedThrough_ + 1U ||
        packet.header.sequence > grantThrough_) {
      return ObjectTransferResult::NoCapacity;
    }
    if (pendingSequence_ != 0U) {
      return packet.header.sequence == pendingSequence_ &&
                     encoded.Size() == pendingSize_ &&
                     std::equal(encoded.Data(), encoded.Data() + encoded.Size(),
                                pendingPacket_.begin())
                 ? ObjectTransferResult::NoCapacity
                 : ObjectTransferResult::Conflict;
    }
    std::copy_n(encoded.Data(), encoded.Size(), pendingPacket_.begin());
    pendingSequence_ = packet.header.sequence;
    pendingSize_ = static_cast<uint16_t>(encoded.Size());
    pendingOrdinal_ = ingressOrdinal;
    out = {packet.header.token, packet.header.sequence, ingressOrdinal,
           packet.header.code,
           {pendingPacket_.data() + HeaderBytes, packet.body.Size()}};
    return ObjectTransferResult::Ok;
  }

  bool PeekPending(ObjectPacketView &out) const {
    out = {};
    if (token_ == 0U || pendingSequence_ == 0U || pendingSize_ == 0U) {
      return false;
    }
    wire::PacketView packet;
    if (wire::Codec::Decode({pendingPacket_.data(), pendingSize_}, packet,
                            packetMaximum_) != wire::Error::None) {
      return false;
    }
    out = {packet.header.token, packet.header.sequence, pendingOrdinal_,
           packet.header.code, packet.body};
    return true;
  }

  ObjectTransferResult Accept(uint32_t token, uint32_t sequence,
                              bool retainCredit = false) {
    if (token_ == 0U || token != token_) return ObjectTransferResult::StaleToken;
    if (sequence != pendingSequence_ || pendingSize_ == 0U) {
      return ObjectTransferResult::Unexpected;
    }
    std::copy_n(pendingPacket_.begin(), pendingSize_, acceptedPacket_.begin());
    acceptedSize_ = pendingSize_;
    acceptedThrough_ = sequence;
    if (retainCredit) {
      ++heldCredits_;
    } else if (grantThrough_ < wire::LAST_SEQUENCE) {
      ++grantThrough_;
    }
    ClearPending();
    return ObjectTransferResult::Ok;
  }

  void Reject(uint32_t token, uint32_t sequence) {
    if (token == token_ && sequence == pendingSequence_) ClearPending();
  }

  bool ReturnCredit(uint32_t token) {
    if (token_ == 0U || token != token_ || heldCredits_ == 0U) return false;
    --heldCredits_;
    if (grantThrough_ < wire::LAST_SEQUENCE) ++grantThrough_;
    return true;
  }

  // A zero sequence requests current cumulative progress at the adapter.
  ObjectTransferResult RequestReceipt(uint32_t token, uint32_t sequence) {
    if (token_ == 0U || token != token_) return ObjectTransferResult::Unexpected;
    if (sequence == 0U) return ObjectTransferResult::Ok;
    if (sequence > UINT16_MAX) return ObjectTransferResult::Unexpected;
    if (requestedReceipt_ != 0U) return ObjectTransferResult::NoCapacity;
    requestedReceipt_ = static_cast<uint16_t>(sequence);
    return ObjectTransferResult::Ok;
  }

  uint16_t TakeRequestedReceipt() {
    const uint16_t request = requestedReceipt_;
    requestedReceipt_ = 0U;
    return request;
  }

  ObjectProgress Progress() const {
    return {acceptedThrough_, grantThrough_, heldCredits_};
  }
  uint32_t Token() const { return token_; }
  uint8_t Capacity() const { return capacity_; }
  uint16_t MaximumBody() const { return maximumBody_; }
  uint16_t PacketMaximum() const { return packetMaximum_; }
  uint32_t AcceptedThrough() const { return acceptedThrough_; }
  uint32_t GrantThrough() const { return grantThrough_; }
  uint32_t PendingSequence() const { return pendingSequence_; }
  uint32_t PendingOrdinal() const { return pendingOrdinal_; }
  uint8_t HeldCredits() const { return heldCredits_; }
  bool HasPending() const { return pendingSequence_ != 0U; }

private:
  friend struct ObjectTransferTestPeer;
  void ClearPending() {
    pendingSequence_ = 0U;
    pendingOrdinal_ = 0U;
    pendingSize_ = 0U;
  }

  uint32_t token_ = 0U;
  uint8_t capacity_ = 0U;
  uint16_t maximumBody_ = 0U;
  uint16_t packetMaximum_ = 0U;
  uint32_t acceptedThrough_ = 0U;
  uint32_t grantThrough_ = 0U;
  uint32_t pendingSequence_ = 0U;
  uint32_t pendingOrdinal_ = 0U;
  uint16_t acceptedSize_ = 0U;
  uint16_t pendingSize_ = 0U;
  uint8_t heldCredits_ = 0U;
  uint16_t requestedReceipt_ = 0U;
  std::array<uint8_t, PacketBytes> acceptedPacket_{};
  std::array<uint8_t, PacketBytes> pendingPacket_{};
};

// Reverse sender storage and recovery. Stream negotiation and timers stay with
// the adapter. Its caller invokes Update with its monotonic millisecond clock.
template <uint8_t CapacitySlots, size_t PacketBytes = wire::MAX_PACKET_BYTES> class ObjectSender final {
  static_assert(CapacitySlots > 0U && CapacitySlots <= wire::MAX_REVERSE_CAPACITY);
  static_assert(PacketBytes >= wire::MIN_PACKET_BYTES &&
                PacketBytes <= wire::MAX_PACKET_BYTES);
  static constexpr size_t HeaderBytes = wire::HEADER_BYTES;
  struct Slot {
    std::array<uint8_t, PacketBytes> bytes{};
    uint16_t size = 0U;
    uint32_t sequence = 0U;
    uint32_t recoveryStartedAtMs = 0U;
    uint8_t sendAttempts = 0U;
    bool bulk = false;
    bool pending = false;
  };

public:
  bool Start(uint32_t token, uint8_t capacity, uint16_t maximumBody,
             uint16_t recoveryMs, uint16_t maximumRecoveryMs) {
    if (token == 0U || capacity == 0U || capacity > CapacitySlots ||
        maximumBody == 0U || maximumBody > PacketBytes - HeaderBytes ||
        recoveryMs == 0U || maximumRecoveryMs < recoveryMs) {
      return false;
    }
    Reset();
    token_ = token;
    capacity_ = capacity;
    maximumBody_ = maximumBody;
    recoveryMs_ = recoveryMs;
    maximumRecoveryMs_ = maximumRecoveryMs;
    grantThrough_ = capacity;
    return true;
  }

  void Reset() {
    token_ = 0U;
    capacity_ = 0U;
    maximumBody_ = 0U;
    recoveryMs_ = 0U;
    maximumRecoveryMs_ = 0U;
    confirmedThrough_ = 0U;
    terminalThrough_ = 0U;
    grantThrough_ = 0U;
    nextSequence_ = 1U;
    selected_ = CapacitySlots;
    successfulReplays_ = 0U;
    for (auto &slot : slots_) slot = {};
  }

  template <typename Allowed>
  bool Publish(uint8_t code, uint32_t request, const uint8_t *body, size_t size,
               bool bulk, Allowed allowed) {
    if (token_ == 0U || !allowed(code) || code == 0U || request == 0U ||
        body == nullptr || size == 0U || size > maximumBody_ ||
        size + HeaderBytes > PacketBytes || nextSequence_ > grantThrough_ ||
        nextSequence_ > wire::LAST_SEQUENCE) {
      return false;
    }
    const uint8_t index = static_cast<uint8_t>((nextSequence_ - 1U) % capacity_);
    Slot &slot = slots_[index];
    if (slot.size != 0U) return false;
    size_t encodedSize = 0U;
    const wire::PacketView packet{{wire::Kind::Object, code, token_, nextSequence_},
                                  {body, size}};
    if (wire::Codec::Encode(packet, {slot.bytes.data(), slot.bytes.size()},
                            encodedSize) != wire::Error::None) {
      return false;
    }
    slot.size = static_cast<uint16_t>(encodedSize);
    slot.sequence = nextSequence_++;
    slot.bulk = bulk;
    slot.pending = true;
    return true;
  }

  template <typename Allowed> bool HasBulk(Allowed allowed) const {
    for (const Slot &slot : slots_) {
      if (slot.size != 0U && slot.bulk && allowed(slot.bytes[1U])) return true;
    }
    return false;
  }

  template <typename Allowed>
  ObjectTransferResult Query(uint32_t sequence, Allowed allowed) {
    if (token_ == 0U) return ObjectTransferResult::Inactive;
    bool matched = false;
    for (Slot &slot : slots_) {
      if (slot.size == 0U || !allowed(slot.bytes[1U])) continue;
      if (sequence == 0U || slot.sequence == sequence) {
        slot.pending = true;
        matched = true;
      }
    }
    if (matched) return ObjectTransferResult::Ok;
    return ObjectTransferResult::Unexpected;
  }

  void CancelSelection() { selected_ = CapacitySlots; }

  template <typename Allowed> bool Select(Allowed allowed) {
    if (selected_ < capacity_) return allowed(slots_[selected_].bytes[1U]);
    selected_ = CapacitySlots;
    for (uint8_t index = 0U; index < capacity_; ++index) {
      const Slot &slot = slots_[index];
      if (!slot.pending || !allowed(slot.bytes[1U])) continue;
      if (selected_ == CapacitySlots || slot.sequence < slots_[selected_].sequence) {
        selected_ = index;
      }
    }
    return selected_ != CapacitySlots;
  }

  template <typename Allowed>
  bool Copy(uint8_t *out, size_t capacity, size_t &outSize, Allowed allowed) const {
    outSize = 0U;
    if (out == nullptr || selected_ >= capacity_) return false;
    const Slot &slot = slots_[selected_];
    if (!slot.pending || capacity < slot.size || !allowed(slot.bytes[1U])) {
      return false;
    }
    std::copy_n(slot.bytes.begin(), slot.size, out);
    outSize = slot.size;
    return true;
  }

  // Call only after the transport accepts the notification. Refusal leaves the
  // exact selected packet pending for a byte-identical retry.
  bool AcceptOutput(uint32_t nowMs) {
    if (selected_ >= capacity_) return false;
    Slot &slot = slots_[selected_];
    if (!slot.pending) return false;
    if (slot.sendAttempts != 0U && successfulReplays_ != UINT32_MAX) {
      ++successfulReplays_;
    }
    slot.pending = false;
    slot.recoveryStartedAtMs = nowMs;
    if (slot.sendAttempts != UINT8_MAX) ++slot.sendAttempts;
    selected_ = CapacitySlots;
    return true;
  }

  // Control::Progress fields are supplied by the adapter after wire decoding.
  ObjectTransferResult ApplyProgress(uint32_t terminalThrough,
                                     uint32_t confirmedThrough,
                                     uint32_t grantThrough,
                                     uint16_t receivedAhead,
                                     uint32_t nowMs) {
    if (token_ == 0U) return ObjectTransferResult::Inactive;
    const uint32_t aheadCapacity = grantThrough >= terminalThrough
                                       ? grantThrough - terminalThrough
                                       : UINT32_MAX;
    const uint16_t allowedAhead = aheadCapacity >= 16U
                                      ? UINT16_MAX
                                      : static_cast<uint16_t>((1U << aheadCapacity) - 1U);
    if (confirmedThrough > terminalThrough || terminalThrough > grantThrough ||
        grantThrough > wire::LAST_SEQUENCE ||
        (receivedAhead & static_cast<uint16_t>(~allowedAhead)) != 0U ||
        confirmedThrough < confirmedThrough_ ||
        terminalThrough < terminalThrough_ || grantThrough < grantThrough_ ||
        grantThrough - confirmedThrough > capacity_ ||
        confirmedThrough >= nextSequence_ || terminalThrough >= nextSequence_) {
      return ObjectTransferResult::Conflict;
    }
    const bool advanced = confirmedThrough > confirmedThrough_;
    confirmedThrough_ = confirmedThrough;
    terminalThrough_ = terminalThrough;
    grantThrough_ = grantThrough;
    if (selected_ < capacity_ && slots_[selected_].sequence <= confirmedThrough_) {
      selected_ = CapacitySlots;
    }
    for (Slot &slot : slots_) {
      if (slot.size == 0U) continue;
      if (slot.sequence <= confirmedThrough_) {
        slot = {};
        continue;
      }
      if (advanced && slot.bulk && slot.sequence == confirmedThrough_ + 1U &&
          slot.sendAttempts != 0U) {
        slot.recoveryStartedAtMs = nowMs;
      }
      if (slot.sequence <= terminalThrough_) continue;
      const uint32_t offset = slot.sequence - terminalThrough_ - 1U;
      const bool received = offset < 16U &&
          (receivedAhead & static_cast<uint16_t>(1U << offset)) != 0U;
      if (!received && offset < 15U &&
          (receivedAhead >> (offset + 1U)) != 0U) {
        slot.pending = true;
      }
    }
    return ObjectTransferResult::Ok;
  }

  void Update(uint32_t nowMs) {
    if (token_ == 0U) return;
    for (Slot &slot : slots_) {
      if (slot.size == 0U || slot.pending || slot.sendAttempts == 0U) continue;
      if (slot.bulk && slot.sequence != confirmedThrough_ + 1U) continue;
      const uint8_t shift = static_cast<uint8_t>(
          std::min<uint8_t>(static_cast<uint8_t>(slot.sendAttempts - 1U), 3U));
      const uint32_t retryMs = std::min<uint32_t>(
          static_cast<uint32_t>(recoveryMs_) << shift, maximumRecoveryMs_);
      if (static_cast<uint32_t>(nowMs - slot.recoveryStartedAtMs) >= retryMs) {
        slot.pending = true;
      }
    }
  }

  uint32_t Token() const { return token_; }
  uint8_t Capacity() const { return capacity_; }
  uint16_t MaximumBody() const { return maximumBody_; }
  uint32_t ConfirmedThrough() const { return confirmedThrough_; }
  uint32_t TerminalThrough() const { return terminalThrough_; }
  uint32_t GrantThrough() const { return grantThrough_; }
  uint32_t NextSequence() const { return nextSequence_; }
  uint32_t LastPublishedSequence() const { return nextSequence_ - 1U; }
  uint32_t SuccessfulReplays() const { return successfulReplays_; }
  bool HasCredit() const {
    return token_ != 0U && nextSequence_ <= grantThrough_ &&
           nextSequence_ <= wire::LAST_SEQUENCE;
  }
  bool HasSelected() const { return selected_ < capacity_; }
  uint32_t SelectedSequence() const {
    return selected_ < capacity_ ? slots_[selected_].sequence : 0U;
  }

private:
  friend struct ObjectTransferTestPeer;
  uint32_t token_ = 0U;
  uint8_t capacity_ = 0U;
  uint16_t maximumBody_ = 0U;
  uint16_t recoveryMs_ = 0U;
  uint16_t maximumRecoveryMs_ = 0U;
  uint32_t confirmedThrough_ = 0U;
  uint32_t terminalThrough_ = 0U;
  uint32_t grantThrough_ = 0U;
  uint32_t nextSequence_ = 1U;
  uint32_t successfulReplays_ = 0U;
  uint8_t selected_ = CapacitySlots;
  std::array<Slot, CapacitySlots> slots_{};
};

} // namespace fxc
