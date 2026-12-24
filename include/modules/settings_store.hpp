#pragma once

#include "fxc/settings_store.hpp"

namespace modules {

using SettingsStore = fxc::SettingsStore;
using SettingsStoreConfig = fxc::SettingsStoreConfig;
using SettingsStoreError = fxc::SettingsStoreError;

inline const char* SettingsStoreErrorToString(const SettingsStoreError error) {
    return fxc::SettingsStoreErrorToString(error);
}

} // namespace modules
