# Source provenance

Foxie Products, LLC provides the original Cortex framework, tests and examples under the [Mozilla Public License 2.0](LICENSE). Cortex also adapts Foxie Products code originally distributed as part of Litch under the same license. The derived files retain copyright and SPDX notices.

## Upstream source

The original library and wire helpers trace back to [the initial release](https://github.com/foxieproducts/litch/tree/ff032704f91c556eec155443072f345906764d44). The public [firmware source](https://github.com/foxieproducts/litch/tree/4ca5c4374f2a31fc0c806de1e303c532e3722b39) and [companion source](https://github.com/foxieproducts/litch/tree/1d91f628b51c051d704599d974e1feb419da717a) provide the original implementations. See the [upstream license](https://github.com/foxieproducts/litch/blob/1d91f628b51c051d704599d974e1feb419da717a/LICENSE) and [third-party notices](https://github.com/foxieproducts/litch/blob/1d91f628b51c051d704599d974e1feb419da717a/THIRD_PARTY_NOTICES.md) for their scope.

The table identifies the source families and exact revisions reviewed for the adaptations. Some revisions are intermediate development snapshots. The source for a distributed Cortex build is the Cortex revision used by that build, including any local modifications.

| Cortex components | Upstream implementation or fixture | Reviewed revision |
| --- | --- | --- |
| Spans, ordered receive window and test support | `lib/foxie_embedded/` headers and window tests | `4ca5c4374f2a31fc0c806de1e303c532e3722b39` |
| Embedded services, tests and split firmware example | `lib/foxie_embedded/` sources, tests and example | `be83d16bbe61141f70254d0100ecf7e0f23cda39` |
| C++ and Dart v4 codecs, shared vectors and settings descriptors | `connection_session_codec` implementations, `test/fixtures/connection_session_v4.csv` and `src/settings_registry.cpp` | `be83d16bbe61141f70254d0100ecf7e0f23cda39` |
| Virtual hardware and Dart process helpers | `src/virtual_litch_session.cpp`, frame capture, production adapter and `app/test/virtual_litch/` | `b1c6e406c9e9c09f39c879f9452700644685159b` |
| Session sender, retained state and revision assembly | `src/connection_session.cpp`, `src/firmware_home_state.cpp`, `connection_session.dart` and `settings_state_wire_codec.dart` | `b95bf204738c551713fc7bb778d3b2d93443905f` |
| Firmware update transaction, framing, retry and verification | `ble_ota_transaction`, app OTA services, connection OTA codecs and `firmware_screen.dart` | `352f64b5c6e488b1a505aa9492a2efec00eb62c4` |
| Object transport, framing and recovery | `connection_session`, `src/ble_service_connection_session.cpp` and the app’s history and artwork codecs, frame store and recovery protocol | `05e75df90c5cc692302c095fe903dac299f33c90` |
| Pairing, ownership and connection lifetime | `board_owner_pairing`, `ble_settings`, `owner_pairing_session_wire.hpp`, BLE service, pairing session and recovery adapters | `53b3a64f02dbc0dd9bab089e65aebbdf5153754b` |
| Crash records, console input, support history, snapshots and collection | `crash_record`, `support_action_history`, `support_snapshot`, `ble_console_input_buffer`, `ble_service_connection_session.cpp` and app support models and services | `d1c1952925f34cd822db590b6c0edc201551b25a` |
| Storage transactions, checked file access and app storage | Settings store, game log, history and artwork storage, app stores, trace recorder and pending update store | `b7ec21228afc222905b54d3718de6caf1462c146` |
| Companion owner verification, update diagnostics and recovery | `owner_pairing_session.dart`, `litch_firmware_uploader.dart`, `ota_update_diagnostics.dart` and `pending_ota_target_store.dart` | `1d91f628b51c051d704599d974e1feb419da717a` |

Cortex moved firmware interfaces into `fxc` and replaced product types, device access and policy with parameters or callbacks. The storage work also derives from Cortex settings code at `dc4700145b4e43e7247cc66c3b9b1fb2ca0af7f2`. The host dimmer, build integration and Flutter starter are original Cortex work.

## External dependencies

ArduinoJson, Arduino-ESP32, ESP-IDF, FreeRTOS, LittleFS, Dart and Flutter are supplied separately. Check the licenses and notices for the versions and components included in your own distribution. The upstream grant for Foxie software does not extend to unrelated product assets or third-party implementations.
