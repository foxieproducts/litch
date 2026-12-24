# Litch 1.0.8 and Foxie Cortex

The starting point is the official firmware 1.0.7 build at
[4ca5c43](https://github.com/foxieproducts/litch/commit/4ca5c4374f2a31fc0c806de1e303c532e3722b39),
Litch-Max `bdf184936c1db3cbae816e51872cf60cb6c40d36` and Flutter app
`1.0.6+56`. The branch also includes the
[release tooling follow-up](https://github.com/foxieproducts/litch/commit/22a3ea79f7d5798b326670285181b02495a92420).
The final Stable `fw-stable-1.0.7` and replacement Beta
`fw-beta-1.0.7-r50849963093-1` both identify `4ca5c43`. The first
`fw-beta-1.0.7` at `49df860` is historical.

The app baseline is now [1.0.7 build 57](https://github.com/foxieproducts/litch/commit/1d91f628b51c051d704599d974e1feb419da717a).
The local 1.0.8 build number is 58, pending a fresh store check at release.
The draft release text is for owner review. No channel or signing state
is implied by the source version.
[ESP-IDF inputs](../../tools/idf6/dependencies.json) pin IDF 6.1.1 and
Arduino-ESP32 4.0.0. The [native harness](../../tools/native/CMakeLists.txt)
uses C++17, ArduinoJson 6.21.5 and Unity 2.6.1. The app pins Flutter 3.41.2
and resolves packages in [pubspec.lock](../../app/pubspec.lock).

## Decision 1 — start with ordered delivery

The client can issue several commands before receiving an answer. A repeated
packet must not apply a setting twice. A missing packet must not let later
commands jump ahead. The reusable part is the bounded window that enforces
these rules. It needs no OS, BLE radio, allocator, clock or product schema.

1. The [Dart session](../../app/lib/src/services/connection_session.dart)
   negotiates stream capacity, tracks issued packets and repairs persistent
   holes. The app distinguishes a local write from a terminal outcome.
2. [ConnectionSession](../../src/connection_session.cpp) validates the wire
   envelope and passes the complete packet into the window. Comparing only
   the body would miss an opcode change. Litch selects eight slots of up to
   20 bytes each and may negotiate fewer slots.
3. The [BLE command drain](../../src/ble_service_connection_session.cpp)
   applies product policy, including pending work and OTA exclusions. A
   command may stay in progress. Only one consumer may own the window.
4. Cortex retains terminal outcomes until confirmation. Progress reports
   drive the Dart sender's grant and retransmission decisions. Receipt of
   a command, its application and confirmation are distinct transitions.

Litch-Max is the [Git submodule](../../.gitmodules). Cortex is vendored.
The [firmware](../../lib/cortex/SOURCE.json) and
[app](../../app/lib/src/cortex/SOURCE.json) manifests record the same upstream
commit and the hashes of the files selected for each build. Litch code uses `fxc` and `#include "fxc/…"` directly. The pin
keeps a Litch checkout and source bundle usable
while Cortex development is private. Never patch the snapshot in place.
Review upstream licensing, notices and tests before importing a new commit.

```sh
python3 tools/release/cortex_source.py
python3 tools/release/cortex_source.py --repo ../cortex
# After reviewing a new commit and its license obligations
python3 tools/release/cortex_source.py --repo ../cortex --update FULL_COMMIT_ID
python3 tools/native/run.py -f test_all_native_cortex -f test_connection_session -f test_settings_registry
```

The first command checks local file hashes offline. The second also compares
every byte to the Git objects at the recorded upstream commit. The native
source bundle includes the pin, source, provenance and MPL text under
`source/project/lib/cortex/`. Its file manifest binds those bytes to the
product commit and the bundle records the firmware SHA-256. Verify source
availability from the recipient's account before shipping.

The [firmware source manifest](../../lib/cortex/SOURCE.json) and
[companion source manifest](../../app/lib/src/cortex/SOURCE.json) identify the
current Cortex revision. The developer documentation refresh also isolates
ESP heap sampling from generic Arduino builds. The hardware observations and
image comparison below describe the earlier qualification build.

The local 1.0.8 source check used Litch `10da363`, Cortex `5271fdd`
and Litch-Max `bdf1849`. Both the checkout and the unpacked compliance
bundle used the pinned SDK, toolchain and Ninja build path. The resulting
1,853,472-byte firmware images had the same SHA-256
`bda3cf3ca4d3a3c0b4a788aece634bc20460e848b1c00ffdccc2999627faa60f`.
Repeat the check against the actual publication commit before delivery.
A Make build and a Ninja rebuild failed the image comparison. Use the
same generator on both sides and keep the comparison strict.

## Decision 2 — move the embedded library as one unit

Cortex owns the former embedded utilities, console, storage, diagnostics,
time and input implementations. The S3 and host targets compile the same
pinned [sources](../../lib/cortex/src/) and the native harness includes the
[upstream tests](../../lib/cortex/tests/). The S3 component opts in to
`FXC_LOG_RTC_SLOW` to preserve the logger's placement. Litch-Max uses its
own copyable UCI and Duck FEN buffers and builds independently of Cortex.
Its verifier checks every submodule file and mode against Git. The frozen
opening-book baseline retains the old headers for historical reproduction.

The framework accepts a byte-sized category ID. Litch owns the
[category values](../../include/modules/setting_category.hpp), short wire
tokens, catalog, validation exceptions, reformat warning and game-specific
recovery tests. Existing JSON keys, file selection and save behavior remain
in place. Keep the ArduinoJson version pinned when testing another adapter.

## Decision 3 — share the v4 codec and keep session ownership in Litch

The [Dart implementation](../../app/lib/src/cortex/) and firmware snapshot
carry separate source manifests for one upstream revision. The app uses a Litch adapter for product feature bits and policy.
Existing callers keep their session and codec imports.
The importer checks both snapshots and the [53 frozen packets](../../test/fixtures/connection_session_v4.csv)
against the same commit and refuses to replace a local edit or silently
change the corpus. Release inventory generation checks both manifests and
includes the Cortex revision in the app notice. Make the matching tagged
Litch sources available to recipients before distributing an app build.

The independent Cortex dimmer is a host device and a Dart command-line
peer. It exercises out-of-order delivery, retries, confirmations, storage
failure and reconnects. The standalone Flutter starter is separate and
displays only a greeting. Neither example changes Litch's startup UI.

## Decision 4 — share virtual hardware without moving board behavior

The [virtual session](../../lib/cortex/include/fxc/virtual_hardware.hpp)
drives checked absolute and relative time, isolated scoped clocks, bounded
frame history and sampled input and output banks. The Litch adapter still
polls physical edges before its held-placement deadlines. Only the product
decides when to capture frames, how to interpret the two control banks and
how to map RGBW channels. The [C ABI](../../include/runtime/virtual_litch_session.h)
and the real engine-backed firmware loop stay in Litch.

The [Dart test transport](../../app/lib/src/cortex/virtual_hardware.dart)
owns child processes, per-device working directories, request identities,
timeouts, shutdown and deliberately late notifications. Only test code
imports it. Litch retains launch flags, simulated GATT identifiers and
all game and settings expectations. Cortex's virtual lamp uses the same
host API to drive real debouncing without a board or chess engine.

The maintained browser demo is a separate website worktree. Its
`scripts/build_litch_web.py` builds the host runtime under Emscripten and
`tests/litch_browser_runtime.py` compares native and browser frames.
Using a disposable copy of the demo scripts at `e60dcfe`, the 1.0.8
firmware at `10da363` matched the native trace in Chrome and WebKit.
Each browser compared 211 frames of state and all 300 physical RGBW
outputs per frame. This covers the WebAssembly worker. The Flutter web
entry point and storefront integration have their own release checks.
Browser execution does not use the native Dart process adapter.

## Decision 5 — share sender recovery and retained State

The [Dart session](../../app/lib/src/cortex/connection_session.dart) owns
the v4 handshake, Ordered grants, checkpoints and repair, State queries,
Object admission and reverse receipts. A native write can return before a
peer has admitted a packet. A checkpoint can arrive before a requested value
is visible. Keep those events separate. The [Litch adapter](../../app/lib/src/services/connection_session.dart)
supplies topics, optional feature bits, object eligibility and the longer
deadline for firmware data alone. Device discovery, notification registration,
physical connection control and product access policy stay in Litch.
Decision 9 covers logical link ownership and pairing.

The [firmware sender](../../lib/cortex/include/fxc/retained_state.hpp) keeps
one encoded packet per key. A duplicate publication costs no new slot. A
query re-arms eligible keys without changing either rotation. The final
turn of a three-State burst gives ordinary updates a chance to pass a busy
priority stream. Litch decides when bulk traffic gets the next turn, which
codes have priority and which keys the peer may see, including after a failed
notification. Keep 37 slots at 22 bytes each. Rebinding checks the entire
retained set before assigning a token. An insufficient offer now leaves the
stream unbound so retries cannot mistake a partial bind for success.

## Decision 6 — assemble settings independently of the product schema

The [board and virtual adapter](../../include/modules/connection_state_publication.hpp)
share the [fragment publisher](../../lib/cortex/include/fxc/state_sync.hpp).
The [Cortex assembler](../../app/lib/src/cortex/settings_sync.dart) owns
copied fragment bytes, incomplete work, duplicate suppression, revision
comparison and clearing on reconnect. The [Litch codec](../../app/lib/src/models/settings_state_wire_codec.dart)
supplies the layout, field validation and join policy.

| Boundary | Preserved behavior |
| --- | --- |
| Packet identity | One opaque CRC-derived identity groups eight ten-byte fragments on keys 14–21 and four bytes on key 39. Never sort packets by CRC. |
| Payload revision | Compare the embedded 32-bit counter modulo 2³². Reject an older value or a jump of exactly half the range. A new connection can replay identical content. |
| Extensions | Join assistance 43 and, if observed, startup preference 44 only at a matching revision. An older board can still supply a usable base. Palette 46 cannot acknowledge a full snapshot. |
| Mutations | Preserve opcode 24, version 2, the opt-in readback request and existing indices. Litch still validates values, applies edits, confirms the readback and persists them. |

Exercise the actual adapters with `test_connection_session`,
`test_settings_state_wire_codec` and the virtual BLE bridge. The app tests
cover lost commands, a received head awaiting completion, extension arrival
order, malformed snapshots, borrowed buffers and counter wrap. Use the
[settings contract](ble_settings_interface.md) when adding a product field.

## Decision 7 — separate OTA transfer from permission to install

The [receiver](../../lib/cortex/include/fxc/ota_transaction.hpp) checks the
declared size, negotiated chunk limit, session epoch, timeout and final CRC
before handing a complete image to the backend. [Litch](../../include/modules/ble_ota_transaction.hpp)
supplies its slot ceiling, 512-byte maximum, 30-second timeout and
[resume proof](../../src/ota_resume.cpp). The BLE adapter owns ingress order
and flash access. The backend still checks the actual target partition,
reconstructs the prefix from flash and validates the image before activation.
The transfer CRC alone cannot authorize an image.

The [Dart sender](../../app/lib/src/cortex/ota_upload.dart) reads a bounded
window through an injected reader. It owns the Begin handshake, chunk
pacing, confirmed progress, whole-image CRC and End uncertainty. The
[app adapter](../../app/lib/src/services/ota/litch_firmware_uploader.dart)
opens the selected file, constructs the ESP prefix offer and translates
only transfer receipts. [Object framing](../../app/lib/src/cortex/ota_framing.dart)
is shared. Litch keeps its opcodes, manifest feeds, artifact checks, board
ownership, source selectors, failure vocabulary and localized presentation.

| Observation | Permitted action |
| --- | --- |
| Begin refuses the attempt while the board computes a digest | Recheck readiness. Do not abort the unrelated operation. |
| Connection drops before End | Reauthorize the same board, source and artifact. Offer a verified prefix or restart. Only an advancing accepted prefix resets the three-failure budget. |
| All bytes received | Drain admissions, confirm the exact attempt and durably save the verification target before submitting End. |
| End could have reached the board | Never replay End or abort. Retain pending verification across disconnect and app restart. |
| Replacement connection supplies evidence | Cortex bounds reads on one live channel. [Litch](../../app/lib/src/services/ota/ota_post_reboot_verifier.dart) checks the attempt, image, boot identity and runtime acceptance before declaring success. |

Compatibility checks include `test_ble_ota_transaction`, `test_ota_resume`,
`test_ota_platform_transaction`, `test_ota_image_identity`, the Flutter
uploader, prefix, artifact and retry journeys, and the post-boot verifiers.
Exercise both the strict and legacy profiles in the [OTA contract](ble_ota_protocol.md).
The independent Cortex example uses a mock storage backend. A host pass
does not qualify power-loss handling or the radio on a physical board.

## Decision 8 — transfer Objects in both directions

The firmware [Object receiver and sender](../../lib/cortex/include/fxc/object_transfer.hpp)
and [Dart session](../../app/lib/src/cortex/connection_session.dart) share
the existing v4 contract. Litch negotiates topics, stream tokens and body
limits. It retains ownership of connection epochs, per-opcode access,
queue reservations and scheduling against Ordered and State traffic.

| Boundary | Evidence and recovery |
| --- | --- |
| App to firmware | The receiver copies the envelope and ingress ordinal. Only the next granted sequence can become pending. An identical retry cannot enqueue the action twice. Admission publishes Progress. A derived queue entry holds its credit until the owner releases it. |
| Firmware to app | Up to eight exact envelopes remain available for replay. A refused notification keeps its selection. A delayed cumulative acknowledgement can release that selection. An explicit gap triggers selective repair. Only the oldest outstanding bulk packet probes a silent peer, while interactive responses retain independent deadlines. |
| Domain completion | The [app receipt helper](../../app/lib/src/cortex/object_recovery.dart) waits for peer evidence even after a successful local write. A timeout triggers one query on the original inbox. Litch decides whether a Store Commit is pending, rejected or durable. It never repeats a Commit to recover a lost receipt. |

The production [BLE loop](../../src/ble_service_connection_session.cpp)
accepts output only after notification submission. The [host transport](../../test/include/NimBLEDevice.h)
can refuse that submission. The [session tests](../../test/test_connection_session/test_main.cpp)
can also withhold acceptance and advance a manual clock. These paths share
the same retry contract without requiring a BLE stack in Cortex. The initial
probe is 121 ms with a 968 ms cap. State service and access revocation may
interrupt a selected retry without discarding its bytes.

[C++](../../lib/cortex/include/fxc/object_framing.hpp) and
[Dart](../../app/lib/src/cortex/object_framing.dart) frame opaque bytes.
Keep a separate assembly per ordered source. History and support reject a
second Begin while assembling. Artwork and OTA status may supersede an
unfinished response. The firmware checks a final fragment before advancing
the prefix so a busy queue can retry the same bytes. Raw OTA image chunks
and single-packet engine requests keep their existing layouts.

See the [wire contract](connection_session_wire.md) and
[transport fault cases](../../test/test_ble_settings_control_contract/test_main.cpp).
The host comparison does not qualify physical controller timing.

## Decision 9 — share Bluetooth link management and durable pairing

The [firmware epoch](../../lib/cortex/include/fxc/connection_epoch.hpp) separates
incoming callbacks from the connection admitted by the service task. Activation
rechecks the subscription revision so a concurrent notification subscription
survives. Litch releases old requests at activation and rejects stale work.
The [pairing controller](../../lib/cortex/include/fxc/owner_pairing.hpp) issues
tokenized effects for security, persistence, rollback, clearing and disconnect.
An unavailable bond inventory cannot prove that a board is unpaired. The
[Litch runtime](../../src/board_owner_pairing_runtime.cpp) supplies the native
security evidence, peer journal, physical consent and protected-command gate.

The [app link](../../app/lib/src/cortex/bluetooth_link.dart) shares a pending
open only within one peripheral, orders writes and retires outstanding work
on disconnect. The [pairing session](../../app/lib/src/cortex/owner_pairing.dart)
matches the two identity fragments by revision, verifies the saved identity
and requires fresh consent for the current attempt before native bonding.
The [bond watch](../../app/lib/src/cortex/bluetooth_recovery.dart) filters late
platform events by device and link generation. Discovery, GATT operations,
OS repair, saved-board records, prompts and access decisions stay in Litch.

Keep the v1 [pairing vectors](../../test/fixtures/owner_pairing_session.csv)
and [v4 packets](../../test/fixtures/connection_session_v4.csv) unchanged.
Exercise first claim, additional peers, interrupted saves, stale completions,
missing keys and recovery with the host and app harnesses. Physical pairing,
OS prompts and reconnect timing still require approved devices.

## Decision 10 — collect diagnostics without widening access

A support report is a bounded observation of one connection. The
[collector](../../app/lib/src/cortex/support_collection.dart) shares a single
deadline across queries. It matches the original request ID, rejects stale
sessions and waits for issued native work to settle before admitting a new
collection. It uses the existing Object stream and never initiates a reconnect.
Litch supplies the opcodes and checks ownership, recovery mode and OTA access.
The app discards private results if authority changes before delivery.

The [firmware encoder](../../lib/cortex/include/fxc/support_snapshot.hpp) and
[Dart decoder](../../app/lib/src/cortex/support_snapshot.dart) share public
health, action history and incident framing. The [reply sender](../../lib/cortex/include/fxc/support_transfer.hpp)
holds one capture, rechecks permission and epoch before every fragment,
and advances only after the session accepts it. The product defines its
typed actions and writes the two progress records. The [crash record](../../lib/cortex/include/fxc/crash_record.hpp)
is consumed once, even on a clean reset or image mismatch. The S3 panic hook,
memory ranges, SDK classifications and RTC placement remain in Litch. Only an
opted-in private incident can carry a validated same-image panic extension.

The [diagnostic helpers](../../app/lib/src/cortex/diagnostics.dart) assemble
console lines, track setting reads, retain typed actions and filter trace
fields. Litch chooses the sensitive keys, storage limits, action vocabulary,
report contents and mail workflow. Raw console text stays separate from the
bounded action history. See the [support contract](support_reporting.md)
for packet sizes and access rules.

## Decision 11 — publish a verified record without losing its predecessor

The [Cortex transaction](../../lib/cortex/include/fxc/storage.hpp) sequences
the host and LittleFS save adapters. A pending `.tmp` can be the only valid
boot record. Preserve it while staging a retry in `.retry`, verify according
to the configured policy, rotate the prior primary into `.bak` and promote the
candidate. Attempt rollback if promotion fails. A reset that replaces a pending
identity must first publish the verified replacement at the pending path.
Do not count a save until promotion and pending cleanup have succeeded.
Document validation, migration and scoped repair still run in the settings
store with product callbacks. Litch selects the keys, hardware calibration
and identity retained across an explicitly authorized reset.

[File access](../../lib/cortex/include/fxc/file_access.hpp) checks size and
range, exact transfers, and chunk readback with caller-owned scratch.
The current-game log and history journal retain their slot selection and
record formats. Artwork retains its catalog, quota and publication rules.
The Litch worker owns flash leases, task affinity and watchdog progress.
The LittleFS adapter mounts without formatting first. Only a successful scan
of every byte as erased permits first-use initialization, and only when the
caller allows it. Boot can report an erased volume without writing to it.
An unreadable or damaged volume never authorizes automatic formatting.

The [Dart store helpers](../../app/lib/src/cortex/storage.dart) serialize
mutations and select validated preference values. The separate
[native file adapter](../../app/lib/src/cortex/storage_io.dart) bounds reads,
flushes staging files and publishes with a sibling rename. Litch supplies
names, encodings, size limits and validators. A fallback read leaves the
original bytes untouched. When rotating a valid primary, the app now copies
and checks `.previous.tmp` before replacing `.previous`. A failed backup
write blocks publication. This scratch file has no recovery authority and
may be discarded on the next rotation or explicit deletion. Existing
`.previous` and primary files require no conversion.

Ordinary scratch is disposable. A pending OTA intent instead reserves its
staging file exclusively and retains it on failure. Litch validates every
candidate against the update identity before clearing matched evidence.
Never adopt ordinary fallback or automatic cleanup for that store.
A successful flush and rename does not establish power-loss durability on
every filesystem. Test interrupted writes on the supported devices.

## Decision 12 — preserve background verification across upgrades

A pending update survives an app restart. The original device, image and
attempt remain the product's authority. When a user selects an alternate
transport identifier, Litch can enable physical pairing for that recovery
attempt only. Cortex must prove the saved identity on the live link before
beginning, then match the physical claim attempt. A native reconnect or an
upload receipt by itself never establishes installation success.

[Pending intent replacement](../../app/lib/src/services/ota/pending_ota_target_store.dart)
checks the expected primary again after flushing the successor. If that
check fails, both files remain available for recovery. A stale verification
cannot clear a newer intent. [Diagnostic snapshots](../../app/lib/src/cortex/ota_update_diagnostics.dart)
carry transfer observations separately from identity and boot evidence.
Litch chooses what to present and when the user can retry.

After a failed native write, reconnecting retires the link and any open
in progress on it. The original request joins the new generation's
session opener. The [virtual reconnect journey](../../app/test/virtual_litch_interactive_sync_journey_test.dart)
requires a different active session, exactly one reconnect, no direct
OTA fallback on the retired link and a successful firmware version read.

## Next boundaries and compatibility checks

| Area | Reusable mechanism and current owner | Product boundary and evidence needed |
| --- | --- | --- |
| Session and transport | [Codec](../../lib/cortex/src/connection_session_codec.cpp), [Dart session](../../app/lib/src/cortex/connection_session.dart), grants, fragmentation, repair and retained State | Keep service identifiers, native connections, opcodes and product payloads in Litch. Preserve capability contract 3 and wire version 4 with paired byte fixtures, reconnect and dropped-notification tests. |
| Settings | [Descriptors](../../lib/cortex/include/fxc/setting_descriptor.hpp), [store](../../lib/cortex/src/settings_store_file_ops.cpp), [app model](../../app/lib/src/models/litch_setting.dart) | Exercise the shared save transaction through host and LittleFS adapters, including interrupted rotation and low-space recovery. Retain keys, indices, layout and custom screens. Preserve opcode 24, atomic nine-fragment state, revision and legacy fallbacks in the [settings contract](ble_settings_interface.md). |
| Updating | [Transaction](../../lib/cortex/include/fxc/ota_transaction.hpp), [uploader](../../app/lib/src/cortex/ota_upload.dart) and [verification](../../app/lib/src/services/ota/ota_post_reboot_verifier.dart) | Compare interrupted writes, prefix fallback and boot evidence on physical transports. Partition selection, product feeds, credentials, hardware checks and boot acceptance stay local. |
| Runtime | [Embedded utilities](../../lib/cortex/include/fxc/core.hpp), manual time, deadlines, console, debouncing and fixed-capacity storage | Isolate time, streams, GPIO and scheduling only as actual ports require. Keep command privileges, gestures, power budgets, chess effects and hardware timing in product files. |
| Diagnostics | [Typed action history](../../lib/cortex/include/fxc/support_history.hpp), [console input](../../lib/cortex/include/fxc/console_input_buffer.hpp), crash retention and support collection | Keep platform panic code, hardware health interpretation, permissions, redaction policy and report delivery in Litch. Verify reset and reconnect on approved hardware. |
| Simulation | [Virtual ABI](../../include/runtime/virtual_litch_session.h), [native process](../../app/test/virtual_litch/native_process.dart) and [simulated BLE](../../app/test/virtual_litch/sdk_ble.dart) | Reuse deterministic time and transport faults. Board geometry, occupancy and physical frames belong to Litch. Compare the maintained web demo with native session traces before claiming browser coverage. |

Keep Litch-Max, chess rules, Duck, Vex, Litchcraft, branding and board-specific
outputs in Litch. Keep vehicle interfaces, control loops and safety policy in
their own consuming product. Do not import code from upstream libraries,
app packages, hardware documents or assets under the original software grant.

## Offline resource comparison

The paired ESP32-S3 builds use the pinned ESP-IDF 6.1.1 inputs, the
same Litch-Max revision and the shipping Bluetooth policy. Both audits
require two universal addresses and the factory base MAC plus one for
Bluetooth. The app integration changed the Cortex manifest and provenance,
with identical C++ inputs to the preceding storage integration.

| Build output | 1.0.7 at `4ca5c43` | 1.0.8 | Change |
| --- | ---: | ---: | ---: |
| Firmware image (bytes) | 1,849,696 | 1,853,472 | +3,776 |
| ELF `.data` plus `.bss` (bytes) | 263,932 | 263,948 | +16 |

The non-factory USB update from 1.0.7 to this 1.0.8 image preserved the
V3.3 board's normal boot record. The application returned on the same USB
connection, reported the expected embedded image digest and advertised
under the same name. This checks USB delivery and boot. OTA acceptance
and Bluetooth ownership require their own checks.

At 1,590,962 ms uptime, a single read of `heap` and `perf` reported
15,868 bytes free and a minimum of 10,960 bytes. The main, CPU and
animation tasks reported minimum free stack of 1,828, 2,624 and 3,520
bytes respectively. The dropped-frame and I²C error counts were zero.
No stress workload was applied. Repeat the same workload on both versions
to compare these minima, startup, throughput and tail latency.

## Offline qualification

The 1.0.8 app at `e00951d` includes the reconnect fix. The test-only
changes through `12c77b7` retire the replacement board before teardown
and wait for the OTA result and diagnostic writes. The complete
[five-backend app run](../../tools/qa/README.md#interactive-sync-backend-preparation)
passed 4,557 tests with no skips. The native aggregate passed 413 cases,
the standalone Cortex suite passed 50 and the release suite passed 318.
The two updated Cortex source tests also passed independently. The
split Arduino example compiled with GNU++17, Arduino-ESP32 2.0.17 and
ArduinoJson 6.21.5. It still needs a board-specific pin map for use.

For comparison, the original 1.0.7 checkout at `1d91f62` passed 412 of
413 native tests. A manufacturing persistence test missed its requested
render generation. Its original app suite passed 4,530 of 4,548 tests.
Two failures concerned pending OTA, ten were disconnect checkpoints and
six involved connected-engine guidance. The test expectations and
fixtures changed between versions. These counts do not establish how
many product defects were fixed.

Both firmware revisions matched their own 211-frame native traces in
Chrome and WebKit using the same demo harness. The first worker frame
arrived at 18 and 27 ms on 1.0.7 and 22 and 24 ms on 1.0.8, respectively.

The host paging sample took 26 and 45 ms on the baseline for 1,000
and 10,000 items, compared with 16 and 40 ms on the candidate. These
single observations cannot establish a speedup or predict radio latency.

## Mobile checks on the V3.3

The Android QA build used a separate application ID to preserve the
Play installation. It connected over BLE, calibrated its session and
read firmware 1.0.8. That run does not exercise a Play app upgrade.
The iOS development build upgraded 1.0.7 build 57 in place and launched
as 1.0.8 build 58. Only one phone can own the live connection. Repeat
with an idle board to check settings readback and reconnect on each
platform without interrupting a game.

## Migration checklist

- [x] Identify the source tree, engine, application and build inputs.
- [x] Define the portable window boundary, source pin and release checks.
- [x] Run the full native and mobile suites, including stale streams,
      lost confirmations, interrupted OTA and settings recovery. Compare
      the browser worker with the native trace.
- [x] Compare with the unmodified 1.0.7 native and app suites and
      run the same browser comparison on that revision.
- [x] Compare matched ESP32-S3 image size and static RAM.
- [x] Update a V3.3 over USB without factory provisioning, confirm the
      running image digest and sample heap, stack and runtime counters.
- [ ] Compare stack, heap, startup and latency under the same workload on hardware.
- [x] Reconcile final 1.0.7 channel history and app build 57, then refresh
      the tracked release inventory, SBOM and runtime notices for the shared pin.
- [x] Verify the local candidate and rebuild from its corresponding source bundle.
- [x] Move embedded services, runtime utilities and native tests to Cortex.
- [x] Share wire v4 across C++ and Dart and retain product-owned schemas.
- [x] Exercise a second consumer with a persistent host setting and injected failures.
- [x] Extract virtual time, input, output, history, process and notification helpers.
- [x] Move v4 sender recovery, retained State scheduling and replay into Cortex.
- [x] Share snapshot publication, revision comparison and fragment assembly.
- [x] Share OTA transaction, upload pacing, progress, recovery and bounded evidence reads.
- [ ] Qualify OTA reconnect, power loss, rejected images and rollback on approved devices.
- [x] Compare BLE and host admission, then share Object credit, replay, framing and receipt recovery.
- [x] Share connection epochs, link retirement, pairing, owner verification and bond event filtering.
- [ ] Qualify physical consent, saved-owner reconnect, added-peer rollback and OS key loss on devices.
- [x] Share console assembly, trace filtering, diagnostic counters and typed action history.
- [x] Integrate retained crash evidence and bounded support snapshots in firmware and the app.
- [x] Share settings staging, verification, backup rotation and mount decisions across firmware adapters.
- [x] Use staged publication, validated fallback and bounded reads in the app while preserving interrupted OTA evidence.
- [ ] Qualify interrupted saves, low space, first initialization and explicit reformat on approved devices.
- [ ] Qualify panic retention across physical resets and support cancellation during radio loss.
- [ ] Measure reverse Object repair under loss and backpressure on physical transports.
- [ ] Measure sender repair and settings revision behavior across real transports.
- [ ] Qualify the split Arduino example on a board with an approved pin map.
