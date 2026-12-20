# Technical reference

For a worked example spanning hardware, firmware and the app, [follow a pawn from e2 to Play](../e2e4.md).

| Topic | Reference |
| --- | --- |
| Board controls and light cues | [Operating guide](../controls_and_menu.md) · [Edge LEDs and player controls](interaction_model_edge_leds.md) |
| Hardware revisions, wiring and parts | [Hardware overview](../hardware/hardware_overview.md) · [Revision IDs](hardware_platform.md) · [V3.31 PCB](../../pcb/README.md) |
| Building other games for the same board | [Reusable firmware and app components](reusable_board_services.md) |
| How board squares map to sensors and LEDs | [Square numbering and rotation](board_coordinates.md) |
| Bluetooth pairing and ownership | [Pairing protocol](ble_owner_pairing.md) |
| App-to-board frames | [Shared connection protocol](connection_session_wire.md) |
| Firmware update messages | [BLE firmware update protocol](ble_ota_protocol.md) |
| Settings and controls | [BLE settings interface](ble_settings_interface.md) |
| Board clocks and saved state | [Clock settings](timer_semantics.md) · [Game persistence](saved_game_data.md) |
| Support and diagnostics | [Support reports](support_reporting.md) |

See the [app guide](../../app/README.md) for mobile builds and the [release guide](../release/README.md) for the source and notices that accompany releases.
