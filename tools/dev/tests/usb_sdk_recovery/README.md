# Testing native USB recovery

Run the host fixture from the repository root with the pinned ESP-IDF,
TinyUSB, and ArduinoJson source trees available:

```sh
IDF_PATH=/path/to/esp-idf-v6.1.1 \
LITCH_TINYUSB_DIR=/path/to/tinyusb-db48be663bc5ee8b7958fce005f42b7689090642 \
LITCH_ARDUINOJSON_DIR=/path/to/ArduinoJson-6.21.5 \
python3 tools/dev/check_usb_sdk_recovery.py
```

The runner verifies those source versions and the TinyUSB file hashes in
[manifest.json](manifest.json). It compiles the pinned TinyUSB device core,
CDC, FIFO, and common sources against the host fixture. If the device core is
unpatched, the runner applies the same
[reset and SETUP patch](../../../idf6/tinyusb-reset-setup.patch) to a temporary
copy before compiling. It never edits the dependency source tree. Pass
`--idf-path`, `--tinyusb-root`, or `--json-include` instead of setting the
matching environment variable when useful. `--output` may point to a temporary
file; `--baseline-root <checkout>` compares that checkout's USB recovery code
against the same SDK source and fixture.

The historical TinyUSB sources under `sdk/` retain their upstream copyright
and MIT notices. For the historical patched device core, use the commit and
path recorded in `manifest.json` with `git show <commit>:<path>`. The active
fixture uses the TinyUSB revision pinned in `tools/idf6/dependencies.json`.

The fixture checks reset admission, setup ordering, FIFO/CDC cleanup, queue
saturation, stale acknowledgements, and recovery through controlled host
controller events. It does not validate physical USB enumeration or electrical
timing.
