# Current single-worker C++ and pinned upstream Rust UCI diagnostic

This optional source-only diagnostic is separate from the historical 25c87bb harness one directory above. It pins firmware `242b7744892343fa9757b022c9fe6f54b1e0c63a`, its current Litch-Max engine `370570d8d44170af8cd27925c209f3df967f64d3`, and upstream Rust Chess `86d351b5ce89d990fbda38f4ac86dda63473ddb5`. It is not product firmware, and it does not stage or flash a device. It provides UCI on Mac and a USB UCI bridge to one operator-staged S3. Build results, receipts and game data belong in a temporary directory.

Each search starts cold, with no past game-history array supplied to either engine. UCI `position startpos` or `position fen` plus legal `moves` is replayed to construct the current FEN/halfmove clock; the full move history is available to the external adjudicator but not passed into search. The C++ `product` arm uses the imported-position single-worker L11 compute profile and an immediate seed, but omits opening book/ramp, live board services, pondering and the full production journey. `raw` is the standalone port configuration; `rust` is the pinned original. `Engine` selects the arm, `RustTT` selects 320/426/1365 entries. C++ uses 320 × 16 = 5120 bytes; Rust's 426 × 12 = 5112 is the primary byte match, and 320 entries is a sensitivity. Rust SearchTables and task memory are much larger than the product's 11,600-byte shared workspace/8,192-byte worker stack. A common 64 KiB diagnostic stack and one core do not make actual memory use equal or prove production fit.

## Prepare and build

From the repository root, supply clean pinned `FIRMWARE_CHECKOUT`, `RUST_CHESS_CHECKOUT`, a disposable `SCRATCH` directory and authorized twelve-hex-digit `BENCH_DEVICE_SERIAL`:

```sh
python3 tools/elo/s3_engine_compare/prepare.py --profile current \
  --firmware "$FIRMWARE_CHECKOUT" --upstream "$RUST_CHESS_CHECKOUT" --out "$SCRATCH/bench"
(cd "$SCRATCH/bench/bridge" && RUSTFLAGS='-C llvm-args=-disable-lsr' \
  cargo build --locked --release -Z build-std=core --target xtensa-esp32s3-none-elf)
(cd "$SCRATCH/bench/app" && BENCH_DEVICE_SERIAL="$BENCH_DEVICE_SERIAL" pio run -e bench-o3)
```

Use the toolchain versions documented in the parent README. Validate the full application image, embedded ELF and runtime digests before staging. The operator must preserve and later verify OTA slot bytes, selector, bonds and game. No bootloader, partition table or NVS write is authorized by this harness; SDK storage wrappers count/refuse calls. The UCI bridge verifies the supplied image against the operator's manifest and live device/ELF prefix/boot nonce, core, frequency and storage counter. Since live status exposes only an ELF prefix, full runtime readback/identity is the staging operator's responsibility. Same-board UCI, stop, deadlines and task watermarks must be physically verified for the specific image before interpreting games; fake protocol tests do not establish hardware behavior.

For the Mac build, first build the Rust bridge for the host and the pinned C++ library in separate temporary output directories:

```sh
(cd "$SCRATCH/bench/bridge" && cargo build --locked --release)
cmake -S "$FIRMWARE_CHECKOUT/lib/litch-max" -B "$SCRATCH/engine" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$SCRATCH/engine" -j 4
c++ -O3 -std=c++17 -DLITCH_CLASSIC_NNUE=1 -DLITCH_CLASSIC_QUICK_LEVELS=1 \
  -DLITCH_CLASSIC_SEARCH_1_1=1 -DLITCH_CLASSIC_REVERSE_FUTILITY=1 \
  -DLITCH_CLASSIC_RUST_SEARCH=1 -DLITCH_CLASSIC_MATE_THREAT=1 \
  -I "$SCRATCH/bench/bridge" -I "$FIRMWARE_CHECKOUT/include" \
  -I "$FIRMWARE_CHECKOUT/lib/litch-max/include" -I "$FIRMWARE_CHECKOUT/lib/litch-max/src" \
  -I "$FIRMWARE_CHECKOUT/lib/litch-max/vendor/mcu-max/src" \
  -I "$FIRMWARE_CHECKOUT/lib/litch-max/third_party/foxie_embedded/include" \
  tools/elo/s3_engine_compare/current/uci_worker.cpp "$SCRATCH/engine/liblitch_max.a" \
  "$SCRATCH/bench/bridge/target/release/liblitch_rust_bench.a" -o "$SCRATCH/uci-worker"
python3 tools/elo/s3_engine_compare/current/uci_mac.py --worker "$SCRATCH/uci-worker"
```

Requires python-chess. The bridge starts a fresh worker per move; Mac timing includes process/transport overhead in addition to the requested search time, and differs from the S3. Capture actual per-move wall time and report background load; do not extrapolate a short Mac or 250 ms S3 trial to a 60 s L11 game.

## Physical operation and tests

Requires python-chess and pyserial. The operator stages and validates the diagnostic first, preserving recovery artifacts. Run `s3_smoke.py` with `--port`, `--device`, `--firmware`, `--manifest`, `--receipt`; it checks both pinned start-position fixed-node results, a stop, and a short deadline. The operator should additionally replay original/holdout fixed-work controls and verify stack/heap before games. A separate `s3_matches.py` accepts the same arguments except `--bridge-receipt` replaces `--receipt`, plus `--schedule`, `--openings` and `--events`. The schedule must be frozen before results; it defines controls and reversed-color short/long/SF games. Each completed move is checkpointed; an interrupted or cap-limited game is unfinished and unscored. The runner never flashes or restores the board itself.

`uci_s3.py` supports `uci`, `isready`, `setoption`, `position`, `go nodes`, `go movetime`, `stop`, and `quit`. It starts a fresh 64 KiB worker per move. The S3 adapter includes FEN transfer and request setup in its wall deadline; cooperative cancellation can overrun and measured wall time must be retained. A missing completed/seed result is explicitly flagged `FATAL_NO_COMPLETED_RESULT` and must not be scored as ordinary engine play. UCI allows a legal transport fallback for interrupted searches; the paired runner rejects that flagged result. UCI adjudication uses standard checkmate/stalemate/draw rules; search history limitations above remain.

Run `python3 tools/elo/s3_engine_compare/current/test_uci_s3.py` and `test_uci_mac.py` for the fake protocol tests. This is not a physical test. All paths, identities, image hashes and status checks are operator-supplied at runtime.

The current profile applies `current/overlay.patch` to the shared historical template in the disposable output; the default historical profile and generated historical files remain unchanged. `prepare.py` uses the same checkout and gitlink validation for both profiles. Formatting changes in the source overlay do not authorize reuse of hashes from a previous build.

Before the match, prepare an openings JSON with the schema `{"openings": [{"id": 1, "fen": "<six-field FEN>"}, ...]}` and at least 24 unique, legal, nonterminal FENs. Freeze the intended opening set and selection before seeing results. Then generate the schedule and bind the exact current firmware, openings, bridge, runner and Stockfish executable:

```sh
python3 tools/elo/s3_engine_compare/current/generate_schedule.py \
  --firmware "$IMAGE" --openings "$OPENINGS" --stockfish "$STOCKFISH" \
  --output "$SCRATCH/schedule.json"
python3 tools/elo/s3_engine_compare/current/s3_matches.py \
  --port "$PORT" --device "$BENCH_DEVICE_SERIAL" --firmware "$IMAGE" \
  --manifest "$ROLLBACK_MANIFEST" --bridge-receipt "$SCRATCH/bridge.jsonl" \
  --schedule "$SCRATCH/schedule.json" --openings "$OPENINGS" --stockfish "$STOCKFISH" \
  --events "$SCRATCH/match.jsonl" --part controls
```

Use a fresh bridge receipt on every invocation, and keep the same events file to resume. The runner validates all frozen input hashes before opening the board and binds the schedule digest to the checkpoint; a changed image, Stockfish executable, openings, bridge or runner is rejected on both initial launch and resume. Re-run the generator before any match if the source or input changes. Schedule, outputs and recovery material are temporary. Physical serial, stop and HWM behavior must be verified on the staged image before games.

For the native worker, `stack_guard=-2` identifies a production immediate-seed result when interruption prevented a complete search; it is not a stack watermark. A generic first-legal transport fallback is flagged fatal and must not be scored. Timers are canceled and joined before another request is admitted; signaling a worker that has already exited is harmless. Verify actual pre-depth-1 behavior in the staged hardware smoke and keep timeout overruns in the per-move wall receipts.

## Consolidated adapter contract

The current native/S3 adapters and runners have import-safe `main(argv=None)` entry points. Physical binding uses the repository `open_console(port, USB serial)` helper (exclusive port, normalized exact identity, no reset/flash), then validates the staged image, boot nonce,240MHz, worker configuration and zero storage attempts before enabling diagnostics. The cold adapter rejects a stock-profile image.

New captures include both result-ready and final idle-verified wall time. Results bind the exact transmitted work limit and reject duplicates. End-of-input stops and joins the search before the final idle query; a protocol failure prevents reuse and never emits a successful completion receipt. Exhausting a movetime during FEN/history setup refuses the search instead of launching an extra1ms search. Cooperative cancellation and serial transport may still overrun; runners record and reject clock failures as unscored. No new scheduling reserve is subtracted from the search policy.

`--max-wall-seconds` bounds admission: before startup it reserves45s for initialization and15s for cleanup, and before each move it requires room for the requested clock plus15s. It pauses checkpoints without scoring unfinished games. This is not a guarantee that a malfunctioning board can be forcibly stopped by the deadline; timeout/idle failure requires operator recovery and is reported as failure. Stockfish is an explicit `--stockfish` argument, with no machine-specific default.

The runner requires the bridge's final unchanged-boot/idle/storage-zero completion receipt. These source changes require a newly generated schedule and fresh bridge receipt; use the original frozen scripts, binaries and manifests to reproduce earlier measurements. Do not relabel historical results with the new driver hashes.

Offline tests use Python3.9+ with `chess` (tested1.11.2) and `pyserial` (tested3.5), from a complete firmware checkout:

```sh
python3 tools/elo/s3_engine_compare/current/test_uci_s3.py
python3 tools/elo/s3_engine_compare/current/test_uci_mac.py
python3 tools/elo/s3_engine_compare/current/test_s3_matches.py
python3 tools/elo/s3_engine_compare/stock/test_uci_s3.py
python3 tools/elo/s3_engine_compare/stock/test_matches.py
```

These tests never open hardware. The stock protocol tests synthesize image metadata and serial replies and no longer need a physical firmware artifact.

The executable `current/uci_s3.py` and `stock/uci_s3.py` now delegate to one
`uci_session.py` beside their directories. `CurrentProfile` and `StockProfile`
isolate the default TT, firmware profile check, game reset, stock history
replay/validation, live TT-change restriction and maximum movetime. The serial
admission, cancellation, receipt, idle and UCI parsing logic is shared. Both
schedule generators and runners bind its digest in addition to the entry-point
and runner digests; a missing or changed shared digest is rejected before serial
is opened. Regenerate schedules after this source refactor. Historical profile
templates and previously frozen sources/binaries/manifests remain unchanged.
Run `python3 tools/elo/s3_engine_compare/test_uci_session.py` for the additional
shared-policy and read-only admission tests.
