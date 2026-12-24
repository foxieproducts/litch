// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include "byte_order.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstring>

namespace fxc::object_framing {

constexpr uint8_t Version = 1U;
constexpr uint8_t Begin = 1U;
constexpr uint8_t End = 2U;
constexpr size_t BeginBytes = 4U;
constexpr size_t ContinuationBytes = 2U;

struct Fragment {
    size_t size = 0U;    // Total envelope bytes, zero on failure.
    size_t payload = 0U; // Advance the cursor only after admission.
    bool ends = false;
};

// A producer may stage its complete source inside the output buffer. Move the
// payload before writing the header so even an overlapping continuation works.
inline Fragment Encode(ConstByteSpan source, size_t offset, ByteSpan output) {
    const bool first = offset == 0U;
    const size_t header = first ? BeginBytes : ContinuationBytes;
    if (!source.Data() || !output.Data() || source.Size() > UINT16_MAX || offset >= source.Size() ||
        output.Size() <= header)
        return {};
    const size_t count = std::min(output.Size() - header, source.Size() - offset);
    const bool last = count == source.Size() - offset;
    std::memmove(output.Data() + header, source.Data() + offset, count);
    output[0] = Version;
    output[1] = (first ? Begin : 0U) | (last ? End : 0U);
    if (first)
        WriteU16LE(static_cast<uint16_t>(source.Size()), output.Data() + 2U);
    return {header + count, count, last};
}

struct Part {
    ConstByteSpan payload{};
    size_t expected = 0U;
    size_t completed = 0U;
    bool begins = false;
    bool ends = false;
};

// Inspect a strictly ordered input without committing it. A full destination
// queue may defer the final part. Retry against the same admitted prefix.
// The returned view borrows the packet only for the current admission attempt.
inline bool Inspect(ConstByteSpan body, size_t expected, size_t written, size_t minimum,
                    size_t maximum, Part& part) {
    if (!body.Data() || body.Size() <= ContinuationBytes || body[0] != Version ||
        (body[1] & ~(Begin | End)) != 0U)
        return false;
    const bool first = (body[1] & Begin) != 0U;
    const bool last = (body[1] & End) != 0U;
    const size_t header = first ? BeginBytes : ContinuationBytes;
    if (body.Size() <= header || first != (expected == 0U) || (first && written != 0U))
        return false;
    if (first)
        expected = ReadU16LE(body.Data() + 2U);
    const size_t count = body.Size() - header;
    if (expected < minimum || expected > maximum || expected > UINT16_MAX || written >= expected ||
        count > expected - written || last != (count == expected - written))
        return false;
    part = {{body.Data() + header, count}, expected, written + count, first, last};
    return true;
}

} // namespace fxc::object_framing
