# Native Litch ESP32-S3 firmware

The native CMake project builds the Litch 1.0.6 app with Espressif Xtensa GCC
15.2.0 `esp-15.2.0_20251204`, ESP-IDF 6.1.1 and Arduino-ESP32 4.0.0.
The existing S3 production flags supply the application features, with the
scalar release engine. `sdkconfig.defaults` selects 240 MHz, Core 1
Arduino loop, existing 8 MB OTA partition CSV, rollback, QIO, 80 MHz and native
CDC with runtime DFU support. SDK assertions remain fatal with compact failure
output. IDF boots QIO-configured products with a DIO image transport header
and enables Quad mode in its bootloader.

The S3 build uses the same two universal MAC addresses as the shipped Arduino
firmware. Both upstream ESP-IDF versions default to four. Arduino-ESP32
2.0.17 explicitly selected two for this chip. Wi-Fi station uses the factory
base address and Bluetooth uses that address plus one. Wi-Fi access point and
Ethernet derive local addresses. Four universal addresses give each interface
its own global address and move Bluetooth to the base address plus two. A
paired phone can then see a different peripheral. CMake checks the resolved
SDK setting because a saved `sdkconfig` can override the project defaults.
[ESP-IDF 4.4.7](https://github.com/espressif/esp-idf/blob/v4.4.7/components/esp_hw_support/port/esp32s3/Kconfig.mac#L1-L19) · [ESP-IDF 6.1.1](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_hw_support/port/esp32s3/Kconfig.mac#L1-L19) · [Arduino-ESP32 S3 configuration](https://github.com/espressif/arduino-esp32/blob/2.0.17/tools/sdk/esp32s3/sdkconfig#L1026-L1028)

The entry point verifies the SHA-256 of each downloaded or cached source
archive before extraction. It assembles the Litch board variant, reapplies the
existing NimBLE source transforms, and applies the TinyUSB reset/SETUP fix.
The pinned NimBLE ATT command transform also returns hard L2CAP transmit
errors to their caller and clears request-busy state only when that failed
send set it. NimBLE's queued controller-credit (`EAGAIN`) path remains owned
by the SDK and is not retried by this transform. The S3 witness keeps four
boot-cumulative saturating counters for L2CAP header allocation failure, ACL
header allocation failure, VHCI send timeout, and other hard transport errors;
queued `EAGAIN` does not increment them.
If Arduino startup cannot initialize NVS, the app aborts before setup and keeps
the partition intact. NimBLE releases its existing flash access guard and
returns failure if its own initialization fails. Both paths omit auto-formatting.
The bundled NimBLE host registers Arduino 4's BLE controller memory ownership
before the Arduino startup sequence.
The ESP-IDF NVS page overlay binds duplicate recovery to the entry's chunk
index, preserving the prior committed blob when its replacement is interrupted.

| Component | Pinned release source |
| --- | --- |
| ESP-IDF | v6.1.1, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63` |
| Arduino `arduino` | Official Component Registry 4.0.0, package commit `e65315d3d9628ae942fd632d81e74c7c6174f38f` |
| `arduino_tinyusb` | Espressif Arduino 4.0.0 library builder `1088015c61d6a2e24c1e32e1d88640ec95e4507e`, TinyUSB `db48be663bc5ee8b7958fce005f42b7689090642` |
| `joltwallet__littlefs` | Official Component Registry 1.23.1, commit `4a4dedaf4c02a1a28c28c5cc1c38e1504f18c741` |
| `litch_nimble` | NimBLE-Arduino 2.3.7 and existing Litch hardened/observed TUs from `tools/idf6/harden_nimble_repeat_pairing.py` |
| `bt` and `esp_hid` | ESP-IDF 6.1.1 source components adapted to retain the matching controller, the bundled host and the common HID parser |
| ArduinoJson | Official source tag v6.21.5 |

## Build from a fresh checkout

On macOS or Linux, install and activate Espressif’s official **ESP-IDF 6.1.1** environment for ESP32-S3. It supplies Python, CMake, Ninja and the Xtensa compiler. Use a recursive Litch Git checkout so the build can verify the engine against the firmware’s gitlink. [Espressif installation guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/index.html) · [Environment activation](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/linux-macos-start-project.html) · [Litch checkout instructions](../../README.md#building-or-repairing-litch)

Run these commands from the repository root in that environment.

```sh
scratch=$(mktemp -d)
BUILD_DIR="$scratch/firmware"
SDK_CACHE="$scratch/downloads"
python tools/idf6/build.py --work "$BUILD_DIR" --cache "$SDK_CACHE" --online
```

The command downloads the pinned archives, verifies their hashes and applies the tracked patches inside `$BUILD_DIR`. Your installed ESP-IDF supplies the host tools. Each build uses its own extracted SDK source. After populating `$SDK_CACHE`, you can build offline in another new work directory by omitting `--online`. Use `--prepare-only` to inspect the prepared source. If your tools are outside the activated environment, pass `--idf-python` and `--xtensa-bin` explicitly.

For the complete release image and its corresponding source bundle, run
`./litch release check --firmware` from a clean recursive checkout. This uses
the same pinned Docker build and portable relink as the official candidate
workflow. The [release guide](../../docs/release/ci_foundation.md#publishing-firmware-from-github)
also covers local builds in an activated ESP-IDF environment.

The native firmware pull request check runs this entry point in Espressif’s versioned Linux container with a read-only checkout and a fresh build directory. The workflow pins the container by digest. [Build workflow](../../.github/workflows/firmware_sdk6.yml) · [Espressif’s container](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/api-guides/tools/idf-docker-image.html)

`$BUILD_DIR/build` contains the app ELF and image, map, native bootloader and
partition table. Use `capture_relink.py` after a completed build to record the native
build inputs and commands. Its optional `--verify` argument recompiles the
Arduino archive from source and recompiles the patched SDK NVS page object.
It relinks with both rebuilt archives and checks the ELF and app image
against the original build. The manifest uses private machine paths.

Run the same image audit as the pull request check from the activated environment.
It verifies the boot policy, startup NVS calls and the linked constructor order that
retains BLE controller memory. It also checks the SHA-256 of the 3,072-byte
partition table against the shipping S3. A flash read at offset `0x8000` and
the table generated from the shipping CSV matched byte for byte. To compare
an additional copy, pass `--legacy-partitions path/to/partitions.bin`.

```sh
python tools/idf6/audit_firmware.py "$BUILD_DIR/build"
```

Physical qualification covers the existing bootloader and separately binds a
fresh-serial configuration. The native IDF whole-device flash command writes
the partition table and can replace the installed layout. The full-product
build uses scalar inference. PIE SDK ownership and target compilation have
separate diagnostic coverage with physical verification pending.
