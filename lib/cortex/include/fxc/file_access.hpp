// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fxc::file_access {

struct MountResult {
    bool mounted;
    bool erased;
};

// The probe must prove the entire volume was erased. An unreadable or
// partly populated volume is never an initialization candidate. A destructive
// reset of existing data is a separate, explicitly authorized operation.
template <typename Mount, typename FullyErased, typename Initialize>
MountResult MountIfSafe(bool allowInitialization, Mount mount,
                        FullyErased fullyErased, Initialize initialize) {
    if (mount()) return {true, false};
    if (!fullyErased()) return {false, false};
    return {allowInitialization && initialize(), true};
}

// Adapters translate their own stat/errno conventions. Only a proven absent
// path may initialize a new record. A directory or impossible size is an error.
enum class Status : uint8_t { Missing, Present, IoFailure };

template <typename Result = Status>
Result Classify(bool regular, int64_t size, uint32_t& result) {
    result = 0;
    if (!regular || size < 0 || static_cast<uint64_t>(size) > UINT32_MAX)
        return Result::IoFailure;
    result = static_cast<uint32_t>(size);
    return Result::Present;
}

// Unknown access must never look like an erased file.
template <typename Probe, typename Remove>
bool RemoveVerified(Probe probe, Remove remove) {
    const auto before = probe();
    if (before == Status::Missing) return true;
    return before == Status::Present && remove() && probe() == Status::Missing;
}

constexpr bool InRange(size_t size, size_t offset, size_t length) {
    return offset <= size && length <= size - offset;
}

// Borrow the handle. The adapter owns open/close and any flash access lease.
// A failed read may modify a prefix of the buffer, which must be discarded.
template <typename Handle, typename SeekMode>
bool ReadAt(Handle& file, SeekMode absolute, size_t offset, uint8_t* out, size_t length) {
    return (out || !length) && offset <= UINT32_MAX &&
           InRange(file.size(), offset, length) && file.seek(offset, absolute) &&
           (!length || file.read(out, length) == length);
}

template <typename Handle>
bool WriteComplete(Handle& file, const uint8_t* bytes, size_t length) {
    if (length && (!bytes || file.write(bytes, length) != length)) return false;
    // Arduino File::flush has no error return. Consumers requiring independent
    // confirmation must verify the reopened file before promotion.
    file.flush();
    return true;
}

// One bounded chunk per call, with the exact on-disk prefix length enforced
// before appending. No truncating open until all arguments have been checked.
template <typename Filesystem, typename SeekMode>
bool WriteVerifiedChunk(Filesystem& fs, SeekMode absolute, const char* path,
                        size_t offset, const uint8_t* bytes, size_t length,
                        size_t total, uint8_t* scratch, size_t capacity) {
    if (!path || !*path || !bytes || !scratch || !length || length > capacity ||
        total > UINT32_MAX || !InRange(total, offset, length)) return false;
    // Keep the readback independent from the bytes it must match.
    const auto a = reinterpret_cast<uintptr_t>(scratch);
    const auto b = reinterpret_cast<uintptr_t>(bytes);
    if ((a < b ? b - a : a - b) < length) return false;
    auto output = fs.open(path, offset == 0 ? "w" : "a");
    if (!output) return false;
    const bool written = output.size() == offset && WriteComplete(output, bytes, length) &&
                         output.size() == offset + length;
    output.close();
    if (!written) return false;
    auto input = fs.open(path, "r");
    if (!input) return false;
    const bool matches = input.size() == offset + length &&
                         ReadAt(input, absolute, offset, scratch, length) &&
                         std::memcmp(scratch, bytes, length) == 0;
    input.close();
    return matches;
}

} // namespace fxc::file_access
