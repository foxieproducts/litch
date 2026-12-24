#pragma once

#include <cstddef>
#include <cstdint>

#include "fxc/setting_descriptor.hpp"

namespace modules::settings_registry::schema {

inline constexpr uint32_t FLAGS_VISIBLE_PERSISTED =
    static_cast<uint32_t>(fxc::VISIBLE_TO_APP | fxc::PERSISTED);
inline constexpr uint32_t FLAGS_VISIBLE_MUST_SAVE =
    static_cast<uint32_t>(fxc::VISIBLE_TO_APP | fxc::PERSISTED |
                          fxc::FORCE_SAVE);
inline constexpr uint32_t FLAGS_PERSISTED = static_cast<uint32_t>(fxc::PERSISTED);
inline constexpr uint32_t FLAGS_INTERNAL_PERSISTED =
    static_cast<uint32_t>(fxc::INTERNAL | fxc::PERSISTED);

inline constexpr size_t LEGACY_SNAPSHOT_CAPACITY = 64U;
inline constexpr size_t LEGACY_SNAPSHOT_TEXT_BYTES = 32U;

constexpr bool UsesTextCell(fxc::SettingType type) {
    return type == fxc::SettingType::String || type == fxc::SettingType::Enum;
}

struct SnapshotLayout {
    size_t numbers = 0U;
    size_t strings = 0U;
    size_t ordinals = 0U;
    constexpr bool operator==(const SnapshotLayout& other) const {
        return numbers == other.numbers && strings == other.strings && ordinals == other.ordinals;
    }
};

// Use one index walk for sizing and for observing values. Retired descriptors
// keep their original wire ordinals; hidden descriptors have no legacy slot.
template <typename Descriptor, typename Visitor>
constexpr size_t VisitSnapshot(const Descriptor* descriptors, size_t count, Visitor visit) {
    size_t visible = 0U;
    for (size_t i = 0U; i < count; ++i) {
        const auto& descriptor = descriptors[i];
        if (!(descriptor.flags & fxc::VISIBLE_TO_APP) || (descriptor.flags & fxc::INTERNAL)) continue;
        const size_t index = visible++;
        if ((descriptor.flags & fxc::RETIRED) || index >= LEGACY_SNAPSHOT_CAPACITY) continue;
        visit(descriptor, index);
    }
    return visible;
}

template <typename Descriptor, size_t Count>
constexpr SnapshotLayout MeasureSnapshot(const Descriptor (&descriptors)[Count]) {
    SnapshotLayout layout{};
    layout.ordinals = VisitSnapshot(descriptors, Count, [&](const auto& descriptor, size_t) {
        if (UsesTextCell(descriptor.type)) ++layout.strings;
        else ++layout.numbers;
    });
    return layout;
}

constexpr SnapshotLayout RegisteredSnapshot() {
    // Only these two fields are expanded here. The keys, descriptions, option
    // arrays and full runtime descriptors are defined just in the registry TU.
    struct Field { fxc::SettingType type; uint32_t flags; };
    constexpr Field fields[] = {
#define LITCH_REGISTER_SETTING(key, type, category, defUint, defStr, min, max, options, count, description, flags) {type, flags}
#include "modules/detail/settings_catalog.inc"
#undef LITCH_REGISTER_SETTING
    };
    return MeasureSnapshot(fields);
}

inline constexpr auto SNAPSHOT = RegisteredSnapshot();
static_assert(SNAPSHOT.ordinals <= LEGACY_SNAPSHOT_CAPACITY,
              "legacy change notifications must cover every registered wire ordinal");

} // namespace modules::settings_registry::schema
