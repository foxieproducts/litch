# Rust and C++ search on one ESP32-S3

This diagnostic runs the original Rust engine, the raw C++ port, and the board's C++ Level 11 search configuration on one 240 MHz core. The application includes a 64 KiB benchmark task. The normal board services run in a separate firmware image.

## Build

Prepare clean checkouts of firmware `945f90dd2fa673a4e3337d355dfc0ce81942c487`, its pinned Litch-Max submodule `25c87bb57226b13ae3d5e205f980ccbe1eb419f0`, and ESP32 Rust Chess `86d351b5ce89d990fbda38f4ac86dda63473ddb5`. The preparation script checks the revisions and links their sources into a disposable build directory. Each engine uses the network in its own checkout. [Pinned network and credits](../../../lib/litch-max/vendor/esp32-rust-chess/README.md)

The recorded Rust toolchain used Espressif's Xtensa rustc 1.95.0-nightly, commit `95e5bda868c960c607597bc03ed9e8f0ad26226d`, LLVM 21.1.3 and rust-src. Cargo uses optimization level 3, one codegen unit and fat LTO. The C++ engine uses GCC Xtensa 8.4.0+2021r2-patch5 at `-O3` in PlatformIO espressif32 6.12.0 and Arduino 3.20017.241212+sha.dcc1105b. The Rust flag below reproduces the tested loop optimization settings.

From the firmware repository root, set `FIRMWARE_CHECKOUT` and `RUST_CHESS_CHECKOUT` to the pinned checkouts and `BENCH_DEVICE_SERIAL` to the development board's twelve lowercase hexadecimal digits.

```sh
scratch=$(mktemp -d)
python3 tools/elo/s3_engine_compare/prepare.py \
  --firmware "$FIRMWARE_CHECKOUT" --upstream "$RUST_CHESS_CHECKOUT" --out "$scratch/bench"
(cd "$scratch/bench/bridge" && RUSTFLAGS='-C llvm-args=-disable-lsr' \
  cargo build --locked --release -Z build-std=core --target xtensa-esp32s3-none-elf)
(cd "$scratch/bench/app" && BENCH_DEVICE_SERIAL="$BENCH_DEVICE_SERIAL" pio run -e bench-o3)
```

## Capture

The board operator stages the diagnostic in the inactive OTA slot, verifies the complete staged image and saves the original slot contents and selectors for restoration. The collector opens the application USB port exclusively, identifies the board, checks the ELF prefix against the supplied image and binds each run to its boot nonce. Raw captures go to the temporary directory. The normal game, bonds and settings can be verified again on restoration.

```sh
image="$scratch/bench/app/.pio/build/bench-o3/firmware.bin"
python3 tools/elo/s3_engine_compare/capture.py smoke scalar \
  --port "$PORT" --device "$BENCH_DEVICE_SERIAL" --firmware "$image" --output "$scratch/smoke.jsonl"
python3 tools/elo/s3_engine_compare/capture.py suite scalar --rounds 3 --nodes 8192 --ms 250 --depth 4 \
  --port "$PORT" --device "$BENCH_DEVICE_SERIAL" --firmware "$image" --output "$scratch/suite.jsonl"
python3 tools/elo/s3_engine_compare/analyze.py "$scratch/suite.jsonl"
python3 tools/elo/s3_engine_compare/test_capture.py
```

Collect the scalar series first. Enabling the upstream SIMD path lasts until reboot. `suite` covers the original six roots at fixed work, time and depth. `extra` runs the six additional roots. `micro` and `micro-holdout` alternate the arithmetic implementations over seven repetitions. `tt` exercises the original Rust table at 320, 426 and 1,365 entries. Every search starts with a cold table. Arithmetic checksums, legal results, elapsed time, core, clock and storage-write counts travel with the measurements.

## Interpreting results

A 320-entry C++ table uses 5,120 bytes. The corresponding Rust choices use 3,840, 5,112 and 16,380 bytes. Use 320 Rust entries for equal entry count and 426 for nearly equal table bytes. The signed row kernel matches input, arithmetic and output. The full evaluation kernels also include their accumulator strategies. Whole-search measurements include differences in board representation, move generation, move ordering, pruning, table storage and stack guards.

Compare per-position moves and completed depths alongside elapsed time, cycles and nodes. A worker's stack high-water mark accumulates across trials. Heap snapshots bracket each timed operation. The linked image holds two networks, both engines and the common harness together. Its total memory footprint measures that diagnostic configuration. [Product search and memory guide](../../../lib/litch-max/docs/hardware_and_search.md)

## Search evaluator and fresh-task measurements

`micro-search` compares the evaluators each engine calls during search on the six original roots. It measures seven interleaved pairs per root and a signed row control, and checks the paired results for numerical agreement. The Rust search path uses `AccumulatorStack::evaluate`, its RAM output weights and the selected PIE setting. The `micro` forward command measures the upstream generic accumulator evaluator. The two commands capture the cost of different implementations and weight placements.

`fresh-search` creates a fresh 64 KiB task for each implementation and root. Its stack high-water mark covers setup and the measured search. The controller task and the diagnostic's Rust accumulator stack also consume memory. Heap snapshots bracket each operation and can miss short-lived allocations. The analyzer reports early completions separately in equal-node comparisons.

Run both commands in scalar mode first, using the same port, device and image arguments and a fresh output path for each run. `fresh-search` defaults to `--nodes 8192`. Repeat both commands in PIE mode.

## Optional Rust IRAM sensitivity

To measure sensitivity to Rust code placement, this variant moves upstream `.rwtext` functions and their literal pool into ESP-IDF IRAM. The C++ control uses its default placement. Build the Rust archive in a separate Cargo target directory and select it in the application build.

```sh
(cd "$scratch/bench/bridge" && CARGO_TARGET_DIR="$scratch/iram-target" \
  RUSTFLAGS='-C llvm-args=-disable-lsr' cargo build --locked --release \
  -Z build-std=core --target xtensa-esp32s3-none-elf --features upstream-iram)
(cd "$scratch/bench/app" && BENCH_DEVICE_SERIAL="$BENCH_DEVICE_SERIAL" \
  LITCH_BENCH_RUST_IRAM=1 \
  LITCH_BENCH_RUST_ARCHIVE="$scratch/iram-target/xtensa-esp32s3-none-elf/release/liblitch_rust_bench.a" \
  PLATFORMIO_BUILD_DIR="$scratch/iram-pio" pio run -e bench-o3)
```

The build checks that the feature and archive agree and renames code and literal sections together for this IDF linker. Verify `.iram1.litch_rust_nnue` and `.iram1.litch_rust_nnue.literal` inside `.iram0.text` in the final linker map and record IRAM consumption. Verify each image and its embedded ELF digest when staging it.

## Original-engine UCI profile (experimental)

`prepare.py --profile stock` uses the current firmware and engine pins shown in
`prepare.py` and applies a second overlay to the shared template. It preserves
upstream search and its persistent engine/table, supports 1,365 original entries
or 426 near-matched-byte entries, and accepts the position's move history. The
Rust bridge rejects histories longer than 256 plies. The C++ search API tracks
repetitions from the root; the Rust engine also receives pre-root hashes. The
match adjudicator must independently keep the full game history for both.

Build the S3 bridge with `--features upstream-iram` and `LITCH_BENCH_RUST_IRAM=1`
as in the IRAM example. Build the host Rust UCI engine with
`cargo build --release --manifest-path "$scratch/bench/stock-uci/Cargo.toml"`;
its optional positional argument selects 426 or 1365 table entries. The stock
USB adapter is `stock/uci_s3.py`; it requires `python-chess`, `pyserial`, a
staged-image manifest, and exclusive access to the operator-staged port. It
checks identity, image, clock, core and storage counters. `ucinewgame` resets
the original Rust table; switching arms within one running diagnostic leaves it
intact. Restaging or restarting the diagnostic resets it.

This stock profile and its stop, timing and stack reports have been tested
against native and simulated transports only; actual serial behavior, hard
clock overshoot and memory high-water on hardware require physical capture.
The diagnostic has a 64 KiB worker and separate engine allocations, and does
not establish that unchanged Rust fits the product's 11,600-byte search
workspace and 8,192-byte task stack. Original Rust code placement differs from
C++: report each placement and actual per-arm usage with measurements.

`stock/generate_schedule.py` freezes 60:60, 48:60 and 40:60 second
Rust:C++ controls and color-reversed endgames, plus short opening games, for
one of the two table sizes. It binds the image, manifest, bridge and runner
hashes. The serial operator runs `stock/matches.py` with the same paths and a
fresh bridge receipt; `--key` selects predeclared work and `--max-new-plies`
pauses between moves. Checkpoints record each legal move and mark a resumed
session's Rust table reset. An unfinished game at its ply cap is unscored.
Each profile requires a separate process. The one-ply controls are observations,
not games. Use a frozen opening manifest with `id` and complete UCI `moves`
fields; sample order must be fixed before inspecting outcomes.

Run `stock/test_matches.py` and `stock/test_uci_s3.py` for
local fixture checks. These tests do not establish physical-board behavior.

New runner sources also accept `--max-wall-seconds` for bounded move admission and require final verified idle. Clock failures are recorded and leave the game unscored. See `current/README.md` for the revised timing, entry-point, dependency and offline-test contract. Earlier measurements retain their original frozen driver hashes; regenerate schedules for the consolidated drivers.
