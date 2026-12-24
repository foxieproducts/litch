# Bluetooth pairing

Select the board in **Setup** and follow the physical confirmation shown on the board. Litch can remember up to three paired Bluetooth devices. If it already has three devices, use the pairing instructions in the in-app manual before adding another. Clearing saved pairings requires physical confirmation.

Clear Pairings removes all remote Bluetooth keys and cached peer metadata,
including address records with no remaining saved key. The board keeps its own
Bluetooth identity. Physical Factory Reset also schedules this cleanup before a
new first phone can pair; interrupted cleanup resumes on the next boot.

## Implementation boundary

The [Litch profile](../../include/modules/board_owner_pairing_controller.hpp)
supplies the peer limit, physical selectors and persistence types to the
[Cortex controller](../../lib/cortex/include/fxc/owner_pairing.hpp). The
board runtime checks the physical gesture, inspects native security, performs
the requested effects and gates product commands. Recovery preserves the
saved peer set when an additional pairing fails. A missing inventory or an
unreleased storage receipt cannot grant access.

The [app adapter](../../app/lib/src/services/owner_pairing_session.dart)
supplies the deadlines and stream codes. Cortex checks status, identity and
attempt freshness. The [BLE service](../../app/lib/src/services/litch_ble_service.dart)
runs native operations and decides when to expose board features. A replacement
connection cannot inherit a pending open, a queued write or a bond event from
the retired link.

## Protocol

The S3 remembers three devices and admits one connected owner at a time. Litch sets `MAX_SAVED_PHONES` and NimBLE's `CONFIG_BT_NIMBLE_MAX_BONDS` to three. The firmware reserves six notification subscriptions per saved device. A larger capacity would also require an updated pairing journal so an interrupted addition can preserve all earlier devices. [Product limit](../../include/modules/board_owner_peer.hpp) · [S3 build configuration](../../tools/idf6/sdkconfig.defaults) · [Espressif bond storage](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/kconfig-reference.html#config-bt-nimble-max-bonds)

Shipped S3 boards advertise Bluetooth at their factory base MAC address plus one. The native build selects the two-address configuration and checks the resolved value after CMake loads the SDK configuration. The ESP-IDF four-address configuration assigns Bluetooth the base address plus two, and a phone can see the same physical board as a different peripheral. [Litch SDK defaults](../../tools/idf6/sdkconfig.defaults) · [Native build check](../../tools/idf6/CMakeLists.txt) · [Espressif S3 address allocation](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-reference/system/misc_system_api.html#mac-address)

On supported ESP32-S3 boards, the app and firmware exchange pairing commands over the [shared connection protocol](connection_session_wire.md). Ordered opcode 27 carries a pairing action. State codes 40–42 report ownership, confirmation and the applicable outcome. Transport activation and discovery alone do not grant access to a paired board. The board validates the native bond and durable ownership state before admitting protected commands.

The app waits up to 20 seconds for a fresh claim to reach native pairing. Within that exchange, the board gives the player 10 seconds from its physical prompt to press X and Circle together. Once the board accepts the press, the app starts a fresh 40-second window for Bluetooth and the board to finish saving the pairing. Replayed status updates keep the same deadline. A saved owner's reconnect has its own 20-second verification window.

For recovery after an operating-system Bluetooth reset, open **About → Litch Manual** and follow the pairing recovery steps for your device.
