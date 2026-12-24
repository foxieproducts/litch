// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include "fxc/state_sync.hpp"
#include "modules/ble_service.hpp"
#include "modules/home_state_wire_codec.hpp"
#include "modules/settings_state_wire_codec.hpp"

namespace modules::connection_state_publication {

// The board and virtual adapter use the same publication path. Litch owns
// the wire keys, the negotiated settings epoch and the selected extensions.
template <size_t N>
inline void Single(BleService& ble, uint8_t code, const std::array<uint8_t, N>& payload) {
    (void)ble.PublishConnectionState(code, fxc::StateIdentity(payload.data(), N),
                                     payload.data(), N);
}

inline auto Sink(BleService& ble) {
    return [&ble](uint8_t code, uint32_t identity, const uint8_t* bytes, size_t size) {
        (void)ble.PublishConnectionState(code, identity, bytes, size);
    };
}

inline void Home(BleService& ble, const HomeStateNotification& home) {
    home_state_wire::Payload payload;
    if (!home_state_wire::Encode(home, payload)) return;
    static_assert(home_state_wire::PAYLOAD_BYTES ==
                  home_state_wire::FRAGMENT_COUNT * home_state_wire::FRAGMENT_BYTES);
    fxc::PublishStateFragments<home_state_wire::FRAGMENT_BYTES>(
        payload, [](size_t index) {
            return static_cast<uint8_t>(home_state_wire::FIRST_STATE_CODE + index);
        }, Sink(ble));
}

inline bool Settings(BleService& ble, const SettingsStore& settings) {
    settings_state_wire::Payload payload;
    if (!settings_state_wire::Encode(settings, payload, ble.SupportsNoSettlingReadback())) {
        return false;
    }
    static_assert(settings_state_wire::PAYLOAD_BYTES ==
                  (settings_state_wire::FRAGMENT_COUNT - 1U) * settings_state_wire::FRAGMENT_BYTES +
                  settings_state_wire::FragmentLength(settings_state_wire::FRAGMENT_COUNT - 1U));
    fxc::PublishStateFragments<settings_state_wire::FRAGMENT_BYTES>(
        payload, [](size_t index) {
            return settings_state_wire::FragmentCode(static_cast<uint8_t>(index));
        }, Sink(ble));
    return true;
}

} // namespace modules::connection_state_publication
