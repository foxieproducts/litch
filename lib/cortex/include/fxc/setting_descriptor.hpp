// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fxc {

enum class SettingType : uint8_t {
    UInt32 = 0,
    Bool,
    String,
    Enum,
};

enum SettingDescriptorFlags : uint32_t {
    VISIBLE_TO_APP = 1u << 0,
    PERSISTED = 1u << 1,
    FORCE_SAVE = 1u << 2,
    INTERNAL = 1u << 3,
    RETIRED = 1u << 4,
};

// Metadata pointers are borrowed. Keep the schema and the strings it
// references alive for as long as a descriptor is used.
struct SettingDescriptor {
    constexpr SettingDescriptor() = default;

    constexpr SettingDescriptor(const char* descriptorKey,
                                const SettingType descriptorType,
                                const uint8_t descriptorCategory,
                                const uint32_t descriptorDefaultUint,
                                const char* descriptorDefaultStr,
                                const uint32_t descriptorMin,
                                const uint32_t descriptorMax,
                                const char* const* descriptorAllowedValues,
                                const uint8_t descriptorAllowedCount,
                                const char* descriptorDescription,
                                const uint32_t descriptorFlags)
        : key(descriptorKey),
          type(descriptorType),
          category(descriptorCategory),
          defaultUint(descriptorDefaultUint),
          defaultStr(descriptorDefaultStr),
          min(descriptorMin),
          max(descriptorMax),
          allowedValues(descriptorAllowedValues),
          allowedCount(descriptorAllowedCount),
          description(descriptorDescription),
          flags(descriptorFlags) {}

    const char* key = nullptr;
    SettingType type = SettingType::UInt32;
    // Category IDs belong to the consumer. Reserve 255 for unclassified settings.
    uint8_t category = UINT8_MAX;

    uint32_t defaultUint = 0;
    const char* defaultStr = nullptr;

    uint32_t min = 0;
    uint32_t max = 0;

    const char* const* allowedValues = nullptr;
    uint8_t allowedCount = 0;

    const char* description = nullptr;
    uint32_t flags = 0;

    [[nodiscard]] constexpr bool AcceptsNumber(const uint32_t value) const {
        return (type == SettingType::UInt32 && value >= min && value <= max) ||
               (type == SettingType::Bool && value <= 1U);
    }

    // The input is a byte range, never assumed to be NUL-terminated.
    [[nodiscard]] bool AcceptsText(const char* value, const size_t length) const {
        if (value == nullptr) return false;
        if (type == SettingType::Enum) {
            if (allowedValues == nullptr) return false;
            for (size_t i = 0; i < allowedCount; ++i) {
                const char* choice = allowedValues[i];
                if (choice && std::strlen(choice) == length &&
                    std::memcmp(choice, value, length) == 0) return true;
            }
            return false;
        }
        if (type != SettingType::String) return false;
        for (size_t i = 0; i < length; ++i) {
            const auto byte = static_cast<unsigned char>(value[i]);
            if (byte < 32U || byte == 127U) return false;
        }
        return true;
    }

    [[nodiscard]] constexpr bool HasFlag(const uint32_t flag) const {
        return (flags & flag) != 0u;
    }

    [[nodiscard]] constexpr bool IsRetired() const {
        return HasFlag(RETIRED);
    }

    [[nodiscard]] constexpr bool IsPersisted() const {
        return HasFlag(PERSISTED);
    }

    [[nodiscard]] constexpr bool IsVisibleToApp() const {
        return HasFlag(VISIBLE_TO_APP);
    }

    [[nodiscard]] constexpr bool IsInternal() const {
        return HasFlag(INTERNAL);
    }

    [[nodiscard]] constexpr bool IsForceSave() const {
        return HasFlag(FORCE_SAVE);
    }
};

} // namespace fxc
