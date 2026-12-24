#pragma once

#include <cstddef>
#include <cstdint>

#include "fxc/setting_descriptor.hpp"
#include "modules/setting_category.hpp"
#include "fxc/settings_store.hpp"

namespace modules::settings_registry {

inline constexpr bool DEFAULT_PIECE_WAKE_ENABLED = true;

inline bool PieceWakeEnabled(const fxc::SettingsStore& settings) {
    return settings.ReadValue("PIECE_WAKE_ENABLED", DEFAULT_PIECE_WAKE_ENABLED);
}

enum class ValidateAndSetResult : uint8_t {
    Ok = 0,
    UnknownKey,
    TypeMismatch,
    OutOfRange,
    InvalidEnumValue,
};

struct PreparedSettingMutation {
    const fxc::SettingDescriptor* descriptor = nullptr;
    const char* storageKey = nullptr;
    uint32_t uintValue = 0U;
    bool boolValue = false;
    const char* stringValue = nullptr;
    bool changed = false;
};

[[nodiscard]] const char* ValidateAndSetResultToString(ValidateAndSetResult result);

[[nodiscard]] const fxc::SettingDescriptor* EnumerateAll(size_t& outCount);

[[nodiscard]] const fxc::SettingDescriptor* LookupByKey(const char* key);

[[nodiscard]] bool UsesMustSaveTier(const char* key);

// Hidden physical-end palette keys are available only to direct app reads and
// writes. They stay out of enumeration so older apps retain one color control
// per logical player instead of displaying duplicate controls.
[[nodiscard]] bool IsDirectAppAccessible(const fxc::SettingDescriptor& descriptor);

[[nodiscard]] uint32_t ReadCurrentUInt32(
    const fxc::SettingsStore& settings,
    const fxc::SettingDescriptor& descriptor);

[[nodiscard]] bool CanonicalizeLoadedSettings(JsonDocument& doc);

[[nodiscard]] ValidateAndSetResult PrepareMutation(
    const fxc::SettingsStore& settings,
    const char* key,
    JsonVariantConst value,
    PreparedSettingMutation& outMutation);

void ApplyPreparedMutation(fxc::SettingsStore& settings,
                           const PreparedSettingMutation& mutation);

[[nodiscard]] ValidateAndSetResult ValidateAndSet(fxc::SettingsStore& settings,
                                                  const char* key,
                                                  JsonVariantConst value);

} // namespace modules::settings_registry
