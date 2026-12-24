# Settings and controls over BLE

Android and iOS use the same connection session. The board reports capability contract 3 and the session uses wire version 4.

## Live values and actions

On a current schema-3 connection, live settings values are one atomically
assembled nine-fragment binary State snapshot and a setting edit is Ordered
opcode `24`. The app sends the stable key's typed normalized value through the
shared connection owner; firmware validates and applies it through the existing
`ControlMutationService`, returns its correlated Ordered outcome, then publishes
the resulting settings revision through State. The correlated outcome reports whether firmware accepted the edit. A torn snapshot remains
invisible and receives at most two bounded all-State repair requests.

The packet sequence for the base is an opaque content identity. It groups
eight ten-byte fragments on keys 14–21 and a four-byte tail on key 39.
The publisher uses CRC32 of the whole payload, mapping zero to one and the
reserved all-ones value to `0xfffffffe`. The latter previously could not
be encoded by v4. Order completed snapshots by the little-endian settings
revision in bytes 0–3, never by this content identity. Discard incomplete
work, retained extensions and duplicate history when the session ends.

The settings-enumerate characteristic supplies labels, types, ranges, enum options, categories
and descriptions. A complete binary State snapshot supplies live values to Setup. The exact binary
layout, stable key order and mutation indices are defined by
[settings_state_wire_codec.hpp](../../include/modules/settings_state_wire_codec.hpp) and the shared settings fixture.

`MOVE_CONFIRM` stays at index 6. Its existing values 0, 1 and 2 select two seconds, five seconds and Circle. A supporting board includes `"extra":"no_settling"` beside its three baseline enumeration options. A supporting app opts in on that connection’s authenticated Ordered stream with opcode 24 and body `03 06`. This read-only request does not change the settings revision. Once accepted, value 3 in the full snapshot reports No settling and `02 06 03 00` selects it. Each new stream starts with the baseline representation. If No settling is active, an older app sees the two-second default and can write any of the three earlier choices. The persisted board policy changes only on an actual setting edit.

Per-player Legal Moves, Check Cue and Automatic Hints are additive typed settings
at mutation indices 41..46. State 43 supplies their six preference bits and the
same settings revision as the unchanged 84-byte base. They are deliberately
omitted from descriptor enumeration. The apps add these Boolean controls when
State 43 matches the base revision. Until then their values are unavailable.
Coaching/O-hold writes the same persisted Automatic Hints key through the existing
mutation owner and reports its ordinary persistence revision.

Firmware 1.0 reserves
State key 47 and Ordered Settings mutation indices 48 and 49, which reject as
unsupported. Existing trial values under `PIECE_ANIMATION_STYLE`,
`P1_PIECE_ANIMATION_STYLE` and `P2_PIECE_ANIMATION_STYLE` survive settings load
and save as opaque, inactive data. The 84-byte Settings base and live-palette State 46
remain active.

CPU difficulty uses the same `VS_CPU_LEVEL` authority in the app and board Quick
menu. App changes update the board's displayed value even while the CPU row is
already open, including its icon-to-number handoff. Board adjustments update the
app's confirmed slider value. A finger-owned app drag keeps its preview through
incoming State, then resolves to acknowledged board truth on release or rejection.

Intermediate app previews use the same Ordered receipt without requesting a
confirming State read. Explicit board rejection or an interrupted write reports
failure to the caller and support counters; it does not replace the finger-owned
preview or add retries. A replaced connection cannot complete the prior write.

Hint, Undo, New Game and owner-local Coaching use shared Ordered opcode `25`
on the same current connection. Firmware validates the fixed five-byte body,
then invokes the existing `ControlMutationService`; asynchronous Undo/New Game
retain the Ordered position until their coordinator emits a terminal result.
The app emits its existing pending/terminal control events from that one
connection transaction and uses Home State as live Coaching/Undo authority.
A fresh connection requests a new snapshot. A write that was accepted before
disconnect may still take effect. Read the new board state before retrying.
The [connection wire reference](../spec/connection_session_wire.md) defines
the session endpoints, acknowledgement and reconnection rules.

## Descriptor discovery

Read characteristic `6f2a20d1-89df-4ac6-a9f2-53f6f7db0102` on service
`6f2a20d1-89df-4ac6-a9f2-53f6f7db0101`. Firmware supplies chunks of
descriptors. Each object contains `it` (items), `nx` (next cursor) and `dn`
(complete). Firmware advances the cursor on each read. Start at index zero,
accept contiguous indices and publish the list only after `dn: true`.
If a chunk fails, discard the partial list, drain to the sequence boundary
and retry once on the same connection. Reopening Setup reuses the complete
descriptors for that connection. Edits still need a confirmed settings snapshot.

## Response Schema

Each enumerate item uses short JSON keys:

- `k` (string): setting key (stable identifier)
- `i` (number): current zero-based app-visible descriptor index
- `t` (string): value type (`u8`, `u32`, `bool`, `enum`, `str`)
- `c` (string): category label for grouping
- `v` (number | bool | string): current value
- `df` (number | bool | string): default value
- `mn` (number, optional): numeric minimum
- `mx` (number, optional): numeric maximum
- `opts` (string[], optional): allowed values for enum settings
- `d` (string, optional): user-facing description

Only settings intended for companion-app use are included.

Visible descriptor order is append-only. Existing clients must build the
notification index map from the enumerated `i` values instead of inferring
indices from keys. The former P1-X enable and hold descriptors retain reserved
retired indices 26 and 27; neither is enumerated or mutable.
`BOARD_SETUP_ASSISTANCE` remains at index 28 as a default-true Bool in the
Behavior category, followed by `MINIMAL_ANIMATIONS` at index 29.
`SETTLE_ANIM_STYLE` is a persisted Enum in Animation at index 30. Its options
are `landing_flash` (0), `mini_orbit` (1), `ripple` (2, default), `none` (3),
and `rainbow_orbit` (4). None disables optional placement and restore effects.
Move-confirmation policy and required physical guidance remain separate. These settings use the same Ordered edit and State readback as other settings.
The app shows Placement effect only when enumerated, in Board lights, with no
second Advanced Settings entry.

### Hint thinking style

`HINT_THINKING_STYLE` appends after existing visible descriptors as a persisted
Display Enum: stored/wire options `foxie_sweep` (0), `player_clockwise` (1),
`none` (2), `beachball` (3) and `cauldron_brewing` (4). Fresh/reset/unset
preferences use `cauldron_brewing`; all explicit saved alternatives retain their
values. App Board lights labels it **Hint thinking
style** and uses wrapping choice pills ordered None, Clockwise in player color, Litch Sweep,
then Beachball and Cauldron Brewing. Cauldron uses only the requesting human's O
in their selected color while a manual Hint is pending; CPU work keeps Beachball
when this style is selected. Beachball rotates rainbow hues across the four D-pad LEDs and
uses a static rainbow with Minimal Animations. It uses
the existing mutation/persistence owner. Shared-session live authority appends
the first `u16` in State code 39 and mutation index 39; original 80-byte Settings
prefix, indices 0..38, retired slots and Settings domain epoch 2 are unchanged. The app requires
all nine same-identity fragments. See the
[wire contract](../spec/connection_session_wire.md).

### Pawn promotion

`PROMOTION_MODE` appends after all existing visible descriptors as a persisted
Behavior Enum with options `queen` and `choose`, default `queen`. The app shows
Promotion with Queen / Choose as short named choices in Behavior, using its
existing acknowledged settings editor and live-state confirmation. With Queen selected, promotion follows move confirmation automatically. With Choose selected, the player selects one of four pieces and confirms with a fresh O press. Changing this
setting affects the next new promotion; restored pending promotions reopen Choose.

This is Settings domain epoch **2**: Ordered opcode24 body version2, promotion
mutation index40, and a strict 84-byte retained snapshot with four-byte code39
tail. All nine fragments must have the same identity. A malformed tail or an
unsupported mutation version fails validation. See the [wire contract](../spec/connection_session_wire.md).

### Colors at the two board ends

`P1_END_PIECE_WHEEL` and `P2_END_PIECE_WHEEL` store the near and far colors.
`P1_PIECE_WHEEL` and `P2_PIECE_WHEEL` are the corresponding same-numbered
aliases in the descriptor list. Changing `GAME_FIRST_PLAYER` assigns players
to ends while the stored colors stay at those ends. Play also applies
`BOARD_ROTATE` when mapping squares. Litchcraft uses physical rotation and
keeps its canvas orientation independent of player assignment.

Firmware keeps the two hues at least 32 steps apart on the 256-step wheel.
A conflicting request takes the nearest allowed hue. On a tie, firmware
subtracts 32 from the opposite hue, wrapping around the wheel. After an
Applied Checkpoint, the app confirms an adjusted hue from a fresh, complete
Settings State on the same connection at the result revision or newer. The
pair must contain the expected hue and the opposite hue known at submission.
When the adjustment yields the stored hue, firmware retains the same bytes
and revision. Reading those nine fragments again confirms the edit.

The persisted `PLAYER_PALETTE_V1` marker records synchronization of the end
slots and aliases. When loading a record without that marker, firmware keeps
a canonical slot when present and imports its same-numbered alias when
missing. Loading and resaving artwork, games or settings preserves their
stored data formats. See [saved settings and game state](saved_game_data.md#persisted-game-state).

### Automatic brightness

`AUTO_BRIGHTNESS` is appended after `SETTLE_ANIM_STYLE`; deployed descriptor
indices remain unchanged. It is a visible persisted boolean, default true,
using ordinary deferred persistence and existing acknowledged settings writes.
The app shows its Connected switch only when the setting is available. With
Auto on, `BRIGHTNESS` is the saved maximum and ambient adjustment dims within it;
with Auto off, the same level is steady manual brightness. Toggling Auto never
changes `BRIGHTNESS`. False does not disable either ambient sensor or its raw
diagnostics.

### Light-square appearance

The retired `BLE_CONNECTION_INDICATOR` and `V3_BUTTON_LED_EMULATION` descriptors
retain historical indices 32 and 33. Neither is enumerated, persisted, notified,
or mutable. Loading saved settings removes only those obsolete keys; compact
State writes zero in both reservations and later field positions stay unchanged.

Three persisted Display descriptors append after those reserved slots.
They use the existing acknowledged settings endpoint and ordinary deferred
persistence:

- `LIGHT_SQUARE_MODE` is an enum with `white`, then `color`; default `white`.
- `LIGHT_SQUARE_HUE` is a `u32` continuous wheel value `0..255`; default `0`.
- `LIGHT_SQUARE_BRIGHTNESS` is a `u32` intensity from `1..8`. Through firmware 1.0.4 the default was `8`. Starting in 1.0.5, `4` gives the previous default brightness, `1` gives a faint glow, and `5..8` brighten the background further. Display brightness `0` turns the background off. White and Color use the same range.

Their visible indices are 34, 35, and 36 respectively. The existing
`WHITE_SQUARES_ON` boolean remains the sole on/off setting. Brightness therefore
does not include an overlapping Off value. Mode and brightness apply together:
White and Color retain the same saved intensity when switching between them.
Hue remains persisted while White is selected, but affects output only in Color
mode. Hue and Brightness use the existing coalesced settings writer for live
board updates during a drag; release confirms the latest value. Incoming values
and old acknowledgements cannot replace the finger-owned draft.
The app omits controls whose descriptors are unavailable.
All resulting output continues through global/ambient brightness, RGBW
conversion, and current limiting.

## Capacity and a larger catalog for other games

The 1.0.6 registry has 57 flash-resident descriptors. Of these, 53 are marked for persistence and four are retired. Legacy discovery exposes 35 active settings across 39 stable indices including the retired positions. Other values, including the six assistance preferences, have explicit typed access. These counts describe the registry. The saved document also contains data outside the registry, including board identity, owner records, recovery state and chess history. [Descriptor list](../../include/modules/detail/settings_catalog.inc) · [Access rules](../../src/settings_registry.cpp) · [Board ownership journal](../../src/board_owner_add_journal.cpp)

| Existing limit | What it protects |
| --- | --- |
| 9,600 B per JSON arena | Live settings, the game coordinator's candidate snapshot and the storage worker's private writer have separate arenas. The existing maximum-schema regression requires at least 2,048 B of headroom for its current-format fixture after reloading owned strings. |
| 5,375 B of serialized JSON in a queued save | The 5,376 B snapshot includes its terminator. A resident snapshot lets settings persist while artwork owns the shared transfer buffers. |
| 8,191 B of serialized file data | Streamed file I/O requires a size below 8,192 B. This limit also covers existing recovery files. The product stores `/settings.json` on LittleFS. Native Bluetooth bonds use a separate NVS partition. |
| 64 legacy notification slots and 64 descriptor-page reads per app attempt | These are independent limits. A page can contain multiple descriptors. Current live Settings uses an 84-byte base across nine fragments, with additional typed fields for specific settings. |

The existing maximum-schema fixture covers 128 undo entries, embedded legacy artwork, manufacturing evidence and per-player preferences. S3 keeps current artwork in its flash frame store. A separate host fixture exercised the S3 settings layout with full-width preferences and manufacturing fields, 128 history entries, the owner journal, a matching game-log pointer and support counters. Both records passed the current save and reload path. [Store-only artwork](../../src/firmware_litchcraft_persistence_runtime.cpp) · [Store limits](../../lib/cortex/include/fxc/settings_store.hpp) · [Worker buffers](../../include/firmware/settings_persistence_worker.hpp)

| S3-format fixture on host | Serialized JSON | Space left in worker snapshot | Space left under file limit | Estimated space left in S3 JSON arena |
| --- | ---: | ---: | ---: | ---: |
| Classic | 4,174 B | 1,201 B | 4,017 B | 3,793 B |
| Duck, including 128 Duck undo pairs | 4,703 B | 672 B | 3,488 B | 3,252 B |

The Classic line remained active through 129 legal plies with 130 distinct position keys. The serializer retained its last 128 moves. The serialized lengths are measured. The S3 arena column uses the target compiler's 16-byte ArduinoJson slot, the fixture's slot count and its owned strings. The 64-bit host uses 32-byte slots and measured 1,524 B and 967 B remaining after reload. The queued snapshot is the first capacity constraint in these two cases. Future additions must account for unknown keys, older records and free space to finish an interrupted save. [Existing maximum-schema test](../../test/test_undo_history_persistence_roundtrip/test_main.cpp) · [App discovery](../../app/lib/src/services/litch_ble_service.dart) · [State codec](../../include/modules/settings_state_wire_codec.hpp)

A separate migration test loaded an older file containing embedded artwork, settings, game and manufacturing data. The Duck file occupied 5,253 B. Preparing boot statistics briefly brought its serialized form to 5,406 B. The subsequent S3 Store-only initialization removed the legacy artwork key and reduced it to 4,304 B before the fixture checked the worker snapshot limit. Removing the key did not immediately reclaim its allocation in the host JSON arena. The Classic file similarly went from 4,724 B to 4,877 B and then to 3,775 B. This older-file case excluded the owner-add journal and game-log pointer, which were present in the current-format cases above. [Boot integration](../../src/firmware_litchcraft_persistence_runtime.cpp) · [Store-only migration](../../src/litchcraft_persistence.cpp)

Legacy Bluetooth notifications now compare the 26 numeric or Boolean values directly and retain the full 32-byte comparison cell for each of the nine text-valued settings. The cache layout comes from the same descriptors that firmware enumerates. It keeps the 64-position protocol limit, retired indices and pending-notification retries. On the S3 this saves **1,712 bytes** of resident storage without changing the JSON arenas, file format, value sizes or app protocol. [Cache layout](../../include/modules/detail/settings_snapshot_layout.hpp) · [Change detection](../../src/ble_settings_notify.cpp)

### Design option

Keep the current chess keys, descriptor indices and wire snapshots as the compatibility interface. Give a new game's catalog its own stable ID and schema version. Compile its descriptor names, defaults, types and constraints into flash. Store explicit user choices in a separately versioned LittleFS file. An explicit choice must survive a later change to the default even if the original choice equalled the old default. Preserve unknown records when a newer file passes through an older reader.

Use an on-flash page index and a bounded page buffer. Keep values used on every input or LED frame in a small typed RAM cache, and load other values on the storage worker. Coalesce ordinary edits, acknowledge must-save edits only at their documented durability point, and publish a checksummed generation after its data is durable. Retain the previous generation until recovery can verify the new one. This makes the working RAM depend on page size, hot values and outstanding edits. Adding 1,000 cold descriptors need not add 1,000 resident values or slow the frame loop. Flash space, write amplification and recovery time still grow with the data. [Current persistence worker](../../src/settings_persistence_worker.cpp) · [Current mutation path](../../src/control_mutation_settings.cpp)

Extend discovery with a negotiated catalog identifier, revision and explicit cursor. The app can request only a page or group it needs, cache metadata by game and schema, and fetch or subscribe to values by stable ID. Preserve access permissions and reconnect semantics for each value. A game with more settings can use this extension while older clients retain the present descriptor and State contracts. The board's identity, pairing and protected settings need a common owner across all binaries. [Existing session](connection_session_wire.md) · [Application boundaries](reusable_board_services.md)

For a sizing example, 1,024 choices consisting of 512 booleans, 256 one-byte enums and 256 full-width unsigned integers require 1,472 bytes per dense value snapshot. This includes a presence bit per choice to distinguish a user value from a default. Two copies with an assumed 32-byte header each total **3,008 logical flash bytes**. The same mix at 4,096 entries totals **11,840 bytes**. Text, file allocation, indexing, checksums beyond the assumed header, migration scratch and filesystem free space require their own budgets. The existing S3 layout leaves 332,345 logical bytes shared among settings, filesystem metadata and recovery after maximum artwork and both game-log slots. That space also serves the existing firmware. An on-device, near-full write and rollback test is needed before promising a catalog size for a build. [Flash budget](../../include/modules/litchcraft_frame_store.hpp) · [S3 partition layout](../../tools/partitions/partitions-8MB-ota-spiffs.csv)

A host experiment exercised a different trade-off. A streaming format with an individual record for every explicit four-byte choice used **16,420 bytes per bank at 1,024 overrides** and **65,572 bytes at 4,096**. Both used the same **588-byte declared workspace**, including a 512-byte transfer buffer. The reader recovered the previous complete bank after a simulated interrupted publication, preserved unknown records over two saves, and distinguished an explicit value from a deliberate reset through two changes in schema defaults. The experiment used host memory to stand in for flash. S3 stack and filesystem overhead, indexed lookup latency, write amplification and actual power-loss recovery remain to be measured.
