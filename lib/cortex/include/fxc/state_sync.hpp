// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "checksum.hpp"
#include "connection_session_codec.hpp"

namespace fxc {

// A nonzero, valid v4 State identity for an encoded application payload.
// UINT32_MAX is remapped because v4 reserves it as the exhausted sentinel.
inline uint32_t StateIdentity(const uint8_t* const bytes, const size_t size) {
    // Crc32 preserves its seed for an empty span; State still needs a usable
    // nonzero identity even though an empty payload produces no fragments.
    if (size == 0U) return 1U;
    const uint32_t crc = Crc32(bytes, size);
    if (crc == 0U) return 1U;
    if (crc == UINT32_MAX) return connection_session_codec::LAST_SEQUENCE;
    return crc;
}

// Publishes one replaceable State identity in ordered fragments. The callbacks
// define the product's schema; this helper only calculates the shared identity,
// fragment boundaries, and short final tail.
template <size_t FragmentBytes, size_t N, typename CodeForIndex, typename Publish>
uint32_t PublishStateFragments(const std::array<uint8_t, N>& payload,
                               CodeForIndex codeForIndex,
                               Publish publish) {
    static_assert(FragmentBytes > 0U, "State fragments must make progress");
    const uint32_t identity = StateIdentity(payload.data(), payload.size());
    const size_t fragments = (N + FragmentBytes - 1U) / FragmentBytes;
    for (size_t index = 0U; index < fragments; ++index) {
        const size_t offset = index * FragmentBytes;
        const size_t remaining = N - offset;
        const size_t length = remaining < FragmentBytes ? remaining : FragmentBytes;
        publish(static_cast<uint8_t>(codeForIndex(index)), identity,
                payload.data() + offset, length);
    }
    return identity;
}

} // namespace fxc
