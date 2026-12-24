// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include "fxc/object_framing.hpp"
#include <array>

namespace fxc {

// One captured reply per ordered source. The caller rechecks authorization
// and connection ownership before every publication, including credit stalls.
template <size_t Capacity> class SupportTransfer final {
    static_assert(Capacity > 0U && Capacity <= UINT16_MAX);

  public:
    enum class Admission : uint8_t { Accepted, Busy, Invalid };

    constexpr SupportTransfer(uint8_t publicOpcode, uint8_t privateOpcode)
        : m_public(publicOpcode), m_private(privateOpcode) {}

    bool Pending() const { return m_size != 0U; }

    void Reset() {
        m_size = m_offset = 0U;
        m_epoch = 0U;
        // Keep the last published revision. Reuse would hide a later reply.
    }

    template <typename Authorize, typename CaptureSnapshot>
    Admission Capture(uint8_t opcode, uint32_t epoch, ConstByteSpan body,
                      Authorize allowed, CaptureSnapshot capture) {
        const bool publicOnly = opcode == m_public;
        if (m_public == m_private || (!publicOnly && opcode != m_private) ||
            epoch == 0U || !allowed(epoch, publicOnly) || body.Size() != 6U ||
            !body.Data() || body[0] != 1U || body[1] > (publicOnly ? 0U : 1U))
            return Admission::Invalid;
        if (Pending()) return Admission::Busy;
        const uint32_t request = ReadU32LE(body.Data() + 2U);
        if (!request) return Admission::Invalid;
        const size_t size = capture(publicOnly, body[1], request, ByteSpan{m_bytes.data(), Capacity});
        if (!size || size > Capacity) return Admission::Invalid;
        m_size = static_cast<uint16_t>(size);
        m_offset = 0U;
        m_epoch = epoch;
        m_opcode = opcode;
        return Admission::Accepted;
    }

    // Scratch is bounded by the negotiated body size. The publish callback
    // must copy its borrowed bytes before returning true.
    template <typename Authorize, typename Publish>
    bool Pump(ByteSpan scratch, bool credit, Authorize allowed, Publish publish) {
        if (!Pending()) return false;
        if (!allowed(m_epoch, m_opcode == m_public)) {
            Reset();
            return false;
        }
        if (!credit) return false;
        const auto part = object_framing::Encode({m_bytes.data(), m_size}, m_offset, scratch);
        if (!part.size) return false;
        uint32_t next = m_revision + 1U;
        if (!next) next = 1U;
        if (!publish(m_opcode, next, ConstByteSpan{scratch.Data(), part.size})) return false;
        m_revision = next;
        m_offset = static_cast<uint16_t>(m_offset + part.payload);
        if (part.ends) Reset();
        return true;
    }

  private:
    std::array<uint8_t, Capacity> m_bytes{};
    uint16_t m_size = 0U, m_offset = 0U;
    uint32_t m_epoch = 0U, m_revision = 0U;
    uint8_t m_opcode = 0U;
    const uint8_t m_public, m_private;
};

} // namespace fxc
