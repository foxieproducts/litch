// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "byte_order.hpp"
#include "connection_session_codec.hpp"

namespace fxc {

// One serialized owner. Each key retains its latest complete v4 packet.
// Publishing replaces a pending value. Accept only after the transport
// accepts the copied packet, before publishing another value for that key.
template <uint8_t Capacity, size_t PacketBytes, uint8_t Burst>
class RetainedState final {
    static_assert(Capacity > 0 && Capacity <= connection_session_codec::MAX_WINDOW);
    static_assert(PacketBytes > connection_session_codec::HEADER_BYTES && PacketBytes <= UINT8_MAX);
    static_assert(Burst > 0);
    static constexpr size_t Header = connection_session_codec::HEADER_BYTES;

    struct Slot {
        std::array<uint8_t, PacketBytes> bytes{};
        uint8_t size = 0;
        bool pending = false;
        uint8_t Code() const { return bytes[1]; }
    };

  public:
    static constexpr size_t SlotBytes = sizeof(Slot);
    uint32_t Token() const { return token_; }

    // Unbind on renegotiation. Clear on a change of device or connection.
    void Unbind() {
        token_ = 0;
        capacity_ = Capacity;
        maximumBody_ = PacketBytes - Header;
        for (auto& slot : slots_) slot.pending = false;
        next_ = nextPriority_ = burst_ = 0;
        CancelSelection();
    }

    void Clear() {
        Unbind();
        for (auto& slot : slots_) slot = {};
    }

    bool Bind(uint32_t token, uint8_t capacity, size_t maximumBody) {
        if (token == 0 || capacity == 0 || capacity > Capacity ||
            maximumBody == 0 || maximumBody > PacketBytes - Header) return false;
        if (token_ != 0) {
            return token == token_ && capacity == capacity_ && maximumBody == maximumBody_;
        }
        // Check the whole set before exposing any part of it on a new stream.
        for (size_t i = 0; i < Capacity; ++i) {
            const auto size = slots_[i].size;
            if (size && (i >= capacity || size > Header + maximumBody)) return false;
        }
        token_ = token;
        capacity_ = capacity;
        maximumBody_ = static_cast<uint8_t>(maximumBody);
        for (auto& slot : slots_) {
            if (!slot.size) continue;
            WriteU32LE(token, slot.bytes.data() + 2);
            slot.pending = true;
        }
        return true;
    }

    bool Publish(uint8_t code, uint32_t identity, const uint8_t* body, size_t size) {
        namespace wire = connection_session_codec;
        if (!code || !identity || size > maximumBody_ || (size && !body)) return false;
        for (uint8_t i = 0; i < capacity_; ++i) {
            auto& slot = slots_[i];
            // Entries are packed and never individually removed.
            if (slot.size && slot.Code() != code) continue;
            if (slot.size == Header + size && ReadU32LE(slot.bytes.data() + 6) == identity &&
                (!size || std::equal(body, body + size, slot.bytes.begin() + Header))) return true;
            size_t encoded = 0;
            // A placeholder token lets the codec validate pre-open publications.
            if (wire::Codec::Encode({{wire::Kind::State, code, token_ ? token_ : 1U, identity},
                                     {body, size}}, {slot.bytes.data(), PacketBytes}, encoded)
                != wire::Error::None) return false;
            slot.size = static_cast<uint8_t>(encoded);
            slot.pending = token_ != 0;
            return true;
        }
        return false;
    }

    // The product supplies query groups and authorization. Replaying a key
    // never moves it to the front of the rotation.
    template <typename Matches>
    bool Replay(Matches matches) {
        if (!token_) return false;
        bool any = false;
        for (auto& slot : slots_) {
            if (slot.size && matches(slot.Code())) {
                slot.pending = true;
                any = true;
            }
        }
        return any;
    }

    template <typename Allowed, typename Priority>
    bool Select(Allowed allowed, Priority priority) {
        if (selected_ != Capacity) return allowed(SelectedCode());
        if (!token_ || burst_ >= Burst) return false;
        auto find = [&](bool high) {
            const uint8_t next = high ? nextPriority_ : next_;
            for (uint8_t offset = 0; offset < capacity_; ++offset) {
                const auto i = static_cast<uint8_t>((next + offset) % capacity_);
                const auto& slot = slots_[i];
                if (slot.pending && allowed(slot.Code()) && priority(slot.Code()) == high) {
                    selected_ = i;
                    selectedPriority_ = high;
                    return true;
                }
            }
            return false;
        };
        // The last turn goes to an ordinary key if one is waiting.
        return burst_ + 1U == Burst ? (find(false) || find(true)) : (find(true) || find(false));
    }

    uint8_t SelectedCode() const { return selected_ < Capacity ? slots_[selected_].Code() : 0; }
    void CancelSelection() { selected_ = Capacity; selectedPriority_ = false; }
    void ResetBurst() { burst_ = 0; }

    template <typename Allowed>
    bool Copy(uint8_t* out, size_t capacity, size_t& size, Allowed allowed) const {
        size = 0;
        if (!out || selected_ >= Capacity) return false;
        const auto& slot = slots_[selected_];
        if (!slot.pending || capacity < slot.size || !allowed(slot.Code())) return false;
        std::copy_n(slot.bytes.begin(), slot.size, out);
        size = slot.size;
        return true;
    }

    void Accept() {
        if (selected_ >= Capacity) return;
        slots_[selected_].pending = false;
        auto& next = selectedPriority_ ? nextPriority_ : next_;
        next = static_cast<uint8_t>((selected_ + 1U) % capacity_);
        if (burst_ < Burst) ++burst_;
        CancelSelection();
    }

  private:
    uint32_t token_ = 0;
    std::array<Slot, Capacity> slots_{};
    uint8_t capacity_ = Capacity, maximumBody_ = PacketBytes - Header;
    uint8_t next_ = 0, nextPriority_ = 0, selected_ = Capacity, burst_ = 0;
    bool selectedPriority_ = false;
};

} // namespace fxc
