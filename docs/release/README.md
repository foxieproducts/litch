# Release information

- Read the [firmware 1.0.8 update notes](firmware_notes.md#108) for changes players will see. The [companion app release catalog](../../app/assets/releases/app_store_notes.json) supplies the text for the app and its store listings.
- The [1.0.6 engineering brief](litch_firmware_1.0.6.md) records the board measurements, engine comparisons and qualification results.
- [Firmware downloads and corresponding source](ci_foundation.md) lists the update channels and explains how to obtain the source, toolchain instructions and relinking materials for a firmware image.
- The [dependency inventory](generated/dependency_inventory.md), [software bill of materials](generated/release_sbom.json) and [third-party notices](../../THIRD_PARTY_NOTICES.md) cover mobile dependencies and the ESP-IDF 6.1.1 S3 firmware. IDF 6 candidate images use the matching `firmware_compliance_<sha256>.tar.gz` native source/relink bundle and its `notices/NOTICE.md`. Mobile notices are available in **About → Licenses**.
- To check the inventory and notices locally, follow the [reproducibility guide](reproducibility_and_sbom.md).
- For editable V3.31 hardware and manufacturing exports, see the [PCB](../../pcb/README.md) and [mechanical assembly](../../manufacturing_models/README.md).

## Cortex source

For 1.0.8 development, see the [Cortex migration](../spec/cortex_migration.md).
The [source pin](../../lib/cortex/SOURCE.json) identifies the exact upstream
commit and files in the firmware. The native source bundle supplies those
files, the license and provenance alongside the product sources.

## Companion app source

Published iOS and Android builds use separate Git tags, `app-ios-<version>-build-<number>` and `app-android-<version>-build-<number>`. Each tag identifies the commit used to build that store package. See the [app publication instructions](../../app/README.md#publishing-the-companion-app).

The firmware 1.0.5 tag includes the [app 1.0.4 (build 55) source](https://github.com/foxieproducts/litch/tree/fw-stable-1.0.5/app).

For app version 1.0.2 (build 51), download the
[companion app source and licenses](https://github.com/foxieproducts/litch/archive/refs/tags/fw-stable-1.0.2.zip).
The [app directory](../../app/) contains the Flutter, iOS and Android projects,
dependency locks and vendored packages. Follow the [app build instructions](../../app/README.md)
to prepare a local build. This root source ZIP supplies the corresponding source
for that app build. GitHub's automatic archives omit Git submodule contents,
including Litch-Max. To rebuild a shipped firmware image, obtain its
[corresponding source and relinking bundle](ci_foundation.md#rebuild-relink-and-install),
which includes its exact engine source.

Original software uses [MPL 2.0](../../LICENSE). Original functional hardware uses [CERN-OHL-S-2.0](../../LICENSE-HARDWARE). Named documentation and selected images use [CC BY-SA 4.0](../../LICENSE-DOCUMENTATION). Keep the corresponding source and notices with distributions as required by the applicable license. Foxie reserves its trademarks.
