# Support reports

**Contact Support** prepares an editable report in your mail app. Describe what happened, review the diagnostic text and attachments, then send the email when you are ready. You can remove any information or close the draft without sending it.

Connecting shows **Contact Support** after three seconds. If the selected
board makes no progress for three seconds, the app retries in the same panel.
Each replacement can finish the phone’s Bluetooth connection procedure.
**Cancel** stops retries and returns to the board list. **Contact Support**
stops retries and opens a report for that board. A live connection can supply
diagnostics while the report is open. Close the report to return to the board list.

During an automatic retry, the app may read the earlier OTA incident once
after the same authorized board reboots. It can keep that one incident in
app memory for up to 10 minutes and label it as prior evidence in Support.
The app does not write a persistent incident log.

Reports can include the app and operating system versions, Bluetooth permission status, recent actions and errors, and board firmware information when available. The [app privacy policy](../../app/assets/privacy/foxie_litch_privacy_policy.md) describes what support receives and how long it is kept. See [Support](../../SUPPORT.md) for the contact address.


## Collection and access

The app uses one ten-second deadline for the three read-only requests. Each
reply echoes its request ID. A timeout may leave an issued Bluetooth operation
in progress. The collector reports busy until that operation finishes.
Changing connections discards the old results. Loss of owner proof suppresses
private data even if the response arrived before the native send completed.

| Section | Request | Reply |
| --- | --- | --- |
| Public health | 0x45, kind 0 | 106 bytes, version 2. Field validity indicates which observations are available. |
| Private action history | 0x44, kind 0 | 80-byte header and at most 20 typed 20-byte rows. |
| Private incident | 0x44, kind 1 | 136 bytes, or 180 with the crash extension below. |

Litch permits only the public section before owner verification and in
recovery mode. Support does not pair, reconnect or override update traffic.
The separate same-owner OTA retry read has a 700 ms deadline. Raw console
text and local trace files are separate from these packets. The
[app service](../../app/lib/src/services/litch_ble_service.dart) and
[firmware capture adapter](../../src/firmware_support_diagnostics.cpp)
supply product policy and hardware observations to Cortex.

## Optional private incident crash evidence

For private opcode 0x44, kind 1, a six-byte request with a nonzero request ID
of the form `0xD1000000 | counter24` opts into a 44-byte extension. The full
request ID is echoed unchanged. A validated previous-boot panic from the same
ELF is required. Otherwise the response remains 136 bytes. Older firmware,
ordinary requests, history and public responses keep their existing layout.

The 180-byte response appends version (1), flags, core and raw IDF panic
category as bytes. Core and category use 255 when unknown. Flag bits 0–7
indicate valid exception cause, executable PC, executable return PC, healthy
memory sample, OTA active at sampling, abort, valid ELF identity, and
classified SDK reason. Bits 0 and 7 are mutually exclusive. Eight little-endian u32 values follow at extension offsets
4, 8, 12, 16, 20, 24, 28 and 32 for cause, PC, return PC, sample uptime in
milliseconds, free internal heap, minimum internal heap, loop task stack
high-water bytes and OTA received bytes. Offsets 36–43 contain the first
eight raw ELF SHA-256 bytes. Unavailable values are zero.

Memory and OTA values describe the last healthy sample, normally every
250 ms. They can help localize a crash and do not establish an out-of-memory
cause. Abort and pseudo exceptions do not supply an architectural cause.
An abort caller PC is included only for a validated SDK address format.
Decode executable addresses using the matching ELF.

With bit 7 set, the cause word contains an SDK classification. Values 1–7
mean unhandled debug, double exception, unhandled kernel, coprocessor,
interrupt watchdog CPU0, interrupt watchdog CPU1, and cache error.
For an abort, 0x100 means assertion, 0x101 FreeRTOS stack overflow, 0x102
stack smashing, 0x103 allocation failure, and 0x104 explicit abort().
Unknown reasons remain unclassified. A caller PC is emitted for an assertion
or abort only when the exact SDK address format and executable range validate.
No task name, raw detail text, or register dump is returned.
