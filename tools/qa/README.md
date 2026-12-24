# App and firmware integration tests

The test runner exercises the Flutter app against the native board implementation. Use `python3 tools/qa/interactive_sync.py --help` to see the supported profiles.

For Classic Level 11, check the local turn, ponder, initial phone request, late
phone connection and fallback. Compare node and depth limits, exercise a timed-out
phone response, and keep Hint, Coaching, Duck and levels 1–10 as controls.

For new-game guidance, return a piece to a vacant starting square while the game
no longer matches. Check both button banks, the dimmer home rows, the single-button
pulse and normal actions, early release, and a single reset after one second with
both buttons held. Check that normal moves and ordinary resets, empty-board
Litchcraft entry and guided position restoration retain their own behavior.

## Historical failure qualification

The [Litch and Litch-Max correctness guide](../../docs/testing/historical/README.md)
connect public source reports to explicit test inputs and related production
coverage. Validate provenance without running gameplay with
`python3 tools/qa/historical_regressions.py --validate`. Select a small family with
repeatable `--case ID` arguments from
[the execution catalog](../../docs/testing/historical/catalog.json).

The complete catalog runs through the existing Classic/Duck bridges and the
aggregate native runner:

```sh
python3 tools/qa/historical_regressions.py --build-native --require-complete
```

Use the match requirements below plus `chess==1.11.2`, CMake and a C++17 compiler. Builds and raw child output are disposable; stdout is a JSON receipt
binding source, corpus, reference version, configuration, selected cases and
executed bodies. The default host build uses the handcrafted Classic policy. To
qualify the host equivalent of the shipping Rust/NNUE policy, set
`CXXFLAGS` to the selected firmware
policy defines, as recorded in [qualification.json](../../docs/testing/historical/qualification.json). Host PIE fallback does
not measure Xtensa assembly or S3 performance.

`--native-runner` permits development reuse, but cannot satisfy
`--require-complete` because its source linkage is unverified. A missing runner
is unverified, not passed. The historical C++ firmware suites join the existing
native aggregate automatically; the engine suites join Litch-Max CTest. Run
those wider suites and the app/board profiles below when relevant. The historical
receipt complements local release validation; it neither publishes anything nor
replaces hardware, app, firmware-image or source-bundle qualification.

## Compare complete Classic move sets

The Classic rules oracle starts each game through the firmware library’s `ClassicGame` facade. At every ply it compares the search position’s complete legal move list, including all four promotion choices, with python-chess. It also checks the side to move, check, mate and stalemate, verifies make/unmake restoration during enumeration, and compares exported board state every 32 plies. A seeded legal move advances both engines. Games run to an actual draw or checkmate. A failure reports its seed, game number, ply and position. The helper builds in a temporary directory using the pinned engine, CMake, a C++17 compiler and the Python packages in [the match requirements](../elo/requirements.txt).

```sh
python3 tools/qa/classic_move_oracle.py --games 20000 --seed 20261119
```

For a single game, pass `--games 1 --start-game N` with the same seed. [Oracle runner](classic_move_oracle.py) · [Native rules bridge](classic_move_oracle.cpp)

## Compare Hall moves and terminal adjudication

The optional Classic Hall campaign drives a native V3.3 VirtualLitch session through piece lifts, captures, placements, castling and promotion controls. After each committed move, python-chess independently checks the position, side, check, mate, stalemate, halfmove clock and repetition count. Timed games also check the running side and a 37 ms idle interval. Endpoints check the Home result and the winner/outcome encoded by the settings snapshot. The suite provides a synthetic game ID. The existing bounded-Hint fixture runs the actual engine with a depth-five limit for incidental background Hint work because virtual time stands still during synchronous polling.

Use the [match Python requirements](../elo/requirements.txt) and build the manual suite with the firmware profile to be checked. These commands select the 30-second NNUE Rust-search candidate.

```sh
scratch=$(mktemp -d)
export LITCH_NATIVE_BUILD_DIR="$scratch/build" CMAKE_BUILD_PARALLEL_LEVEL=1
export CXXFLAGS='-DLITCH_CLASSIC_NNUE=1 -DLITCH_CLASSIC_QUICK_LEVELS=1 -DLITCH_CLASSIC_SEARCH_1_1=1 -DLITCH_CLASSIC_REVERSE_FUTILITY=1 -DLITCH_CLASSIC_RUST_SEARCH=1 -DLITCH_CLASSIC_MATE_THREAT=1 -DLITCH_CLASSIC_LEVEL11_MS=30000'
python3 tools/native/run.py -f test_classic_hall_terminals_manual --build-only
python3 tools/qa/classic_hall_terminals.py --driver "$scratch/build/bin/test_classic_hall_terminals_manual"
```

The default replays fixed mate/draw fixtures and four seeded complete games from the starting position on a single lane at 20% duty. The JSON output records the firmware policy, binary and trace hashes, per-cause totals and actual special moves. This covers native Hall and control observations, adjudication and encoded snapshots. Physical sensors, actual board time and flash durability have separate hardware tests.

## Check complete Duck games

Duck has a neutral, uncapturable blocker. The independent Python model allows castling through attack, requires clear paths and allows king capture. The runner compares every source square's destination mask, mobility, the selected move's capture result and the entire resulting FEN with the public Litch-Max Duck API. A game ends at king capture or when the side to move has no move and wins by fowling. Both independent rules runners use the match requirements above.

```sh
python3 tools/qa/duck_move_oracle.py --games 10000 --seed 20261128
```

To investigate a recorded Duck game, build the opt-in
`test_duck_hint_history_manual` suite with `python3 tools/native/run.py -f
test_duck_hint_history_manual --build-only --build-dir /tmp/build`.
Then run `python3 tools/qa/duck_hint_history.py --program /tmp/build/bin/test_duck_hint_history_manual
/tmp/game.json`. Input needs contiguous `positions` (`ply`, `fen`, `duckSquare`)
and `transitions` (`side`, `from`, `to`, `duckFrom`, `duckTo`, optional `promotion`);
squares use a8=0. Keep personal histories outside the repository.

Every recorded turn runs in both a continuous game and a fresh session, with
manual Hint and Coaching. The probe checks the chosen placement, Home and mapped
LEDs, then tries Undo/replay if guidance is missing. `--prime prior` also requests
a chess hint before playing the recorded move. This uses the bounded search
fixture described below and does not establish asynchronous or physical timing.
Incomplete visits fail separately from missing hints; raw output stays on stdout.

## Verify visible board hints

The optional native V3.3 fixture restores each sampled position, submits its Hall occupancy and presses the current player's O button. It requires agreement between the rendered move and Home. For a compound Duck move it follows the chess move via Hall observations, selects an underpromotion through the buttons when necessary, then verifies the revealed Duck relocation in Home and on the mapped physical LEDs. Python checks the displayed suggestion against independent rules.

The simulation uses the first completed Classic root at one ply and the existing 4,096-node Duck journey budget. Its manual clock removes the search minimum so the synchronous worker can return. Pass `--source-leds` to check that the still-present mover's semantic and mapped V3.3 Piece LEDs switch off and on during the two Hint cue phases. Physical timing and deeper refinements require separate tests.

Use `--endpoints` to include that source check, lift the mover through the Hall interface, and check the held destination on the semantic frame and both V3.3 Piece emitters. For captures the fixture first verifies the amber removal rails and extinguished victim, removes the captured piece, and then checks the landing. It restores the pickup before playing the same suggestion through the Duck relocation stage. The independent rules oracle counts capture-promotion landings separately.

```sh
qa_build="$(mktemp -d)"
export LITCH_NATIVE_BUILD_DIR="$qa_build"
export CXXFLAGS="-DLITCH_CLASSIC_NNUE=1 -DLITCH_CLASSIC_QUICK_LEVELS=1 -DLITCH_CLASSIC_SEARCH_1_1=1 -DLITCH_CLASSIC_REVERSE_FUTILITY=1 -DLITCH_CLASSIC_RUST_SEARCH=1 -DLITCH_CLASSIC_MATE_THREAT=1 -DLITCH_CLASSIC_LEVEL11_MS=60000"
python3 tools/native/run.py -f test_displayed_hint_oracle_manual --build-only
python3 tools/qa/displayed_hint_oracle.py --program "$qa_build/bin/test_displayed_hint_oracle_manual" --variant classic --positions 1000 --expect-policy esp32-rust-search-mate-threat-v1
python3 tools/qa/displayed_hint_oracle.py --program "$qa_build/bin/test_displayed_hint_oracle_manual" --variant duck --positions 1000 --expect-policy esp32-rust-search-mate-threat-v1
```

The default seeds are 20261129 for Classic and 20261128 for Duck. To reproduce the 6,006,535-position campaign, run each variant with four disjoint game streams using `--game-stride 4` and `--start-game` values 0, 1, 2 and 3. For Classic use 1,185,684 positions per stream except stream 3, which uses 1,185,683. For Duck use 315,950 each. The count includes one chess suggestion per presented position. The receipt reports the additional displayed Duck stages separately. Each invocation prints its game range parameters, binary identity, counters and deterministic output digest.

## Reproduce the independent Undo run

With the same native build flags, compile the existing opt-in long suite. It writes its working fixture under the current directory's `build` folder. The selected game range starts immediately after the 2,500-game default suite.

```sh
qa_undo="$(mktemp -d)"
LITCH_NATIVE_BUILD_DIR="$qa_undo/host" python3 tools/native/run.py -f test_fuzz_undo_redo_long --build-only
mkdir -p "$qa_undo/build"
(cd "$qa_undo" && LITCH_FUZZ_GAMES=20000 LITCH_FUZZ_START_GAME=2500 LITCH_FUZZ_MAX_PLIES=24 LITCH_FUZZ_SEED=3237998146 "$qa_undo/host/bin/test_fuzz_undo_redo_long")
```

## Interactive sync backend preparation

First follow the [recursive checkout instructions](../../README.md#building-or-repairing-litch) to obtain the pinned Litch-Max submodule. The full app suite uses a virtual board, a native artwork runner, a saved-game history fixture, and two host builds of the phone engine. The older engine exercises the app against a library that only exports its original v1 interface.

Run this in a dedicated shell from the repository root on macOS or Linux with a C++17 host compiler, CMake 3.20 or later and the project's Flutter SDK installed. Use a checkout with Git history for both repositories. Build outputs are disposable. The host build fetches ArduinoJson 6.21.5 and Unity 2.6.1. For an offline build, set `LITCH_ARDUINOJSON_DIR` and `LITCH_UNITY_DIR` to their respective source directories containing `src/`. The shell retains `qa_root`, `qa_work` and the backend exports for focused runs.

```sh
set -eu
qa_root="$PWD"
qa_work=$(mktemp -d)
qa_native_build="$qa_work/native"
python3 tools/native/run.py -f test_all_native \
  -f test_virtual_litch_app_bridge_manual --build-only --build-dir "$qa_native_build"
export LITCHCRAFT_NATIVE_RUNNER="$qa_native_build/bin/test_all_native"
export LITCH_VIRTUAL_BRIDGE="$qa_native_build/bin/test_virtual_litch_app_bridge_manual"
# The native fixture writes to build/ relative to its working directory.
# A fresh directory prevents an old fixture from masking a failed export.
qa_fixture=$(mktemp -d "$qa_work/history.XXXXXX")
mkdir "$qa_fixture/build"
(cd "$qa_fixture" && LITCH_NATIVE_TEST_FILTER=test_game_history_rolling_tail "$LITCHCRAFT_NATIVE_RUNNER")
export LITCH_HISTORY_REBASE_WIRE="$qa_fixture/build/test_history_rebase_segments.jsonl"
test -s "$LITCH_HISTORY_REBASE_WIRE"

v1_product=90f042b3df8fc7c64ac211921f78da537dcdde43
v1_engine=$(git rev-parse "${v1_product}:lib/litch-max")
mkdir -p "$qa_work/v1-src/lib/litch-max"
git archive "$v1_product" app/native/litch_hint include | tar -xf - -C "$qa_work/v1-src"
git -C lib/litch-max archive "$v1_engine" | tar -xf - -C "$qa_work/v1-src/lib/litch-max"
cmake -S app/native/litch_hint -B "$qa_work/current" -DCMAKE_BUILD_TYPE=Release -DLITCH_HINT_SHARED=ON
cmake -S "$qa_work/v1-src/app/native/litch_hint" -B "$qa_work/v1" -DCMAKE_BUILD_TYPE=Release -DLITCH_HINT_SHARED=ON
cmake --build "$qa_work/current" --target litch_hint --parallel 2
cmake --build "$qa_work/v1" --target litch_hint --parallel 2
case "$(uname -s)" in
  Darwin) library=liblitch_hint.dylib ;;
  Linux)  library=liblitch_hint.so ;;
esac
export LITCH_VIRTUAL_NATIVE_ENGINE="$qa_work/current/lib/$library"
export LITCH_VIRTUAL_LEGACY_ENGINE="$qa_work/v1/lib/$library"

(cd app && flutter pub get --enforce-lockfile && flutter gen-l10n)
./litch app test --all
```

The local default runs all app suites with six Flutter workers. Both the local
and unfiltered runs check the five backends and report completed bodies,
skipped cases and failures. For unfiltered qualification, use
`LITCH_DEV_FAST=0 ./litch app test --all` or
`python3 tools/qa/interactive_sync.py --profile full`. Explicit reporter
or concurrency options also use the unfiltered path, for example
`./litch app test --all -- --reporter expanded --concurrency=4`.

The native aggregate and virtual board share one CMake build. For focused
development, keep the shell open so the five backend paths stay available.
After native edits, rerun the two-target build above and generate the history
fixture in a fresh directory. Rebuild the phone library if its inputs change.

The focused runner resolves the repository from its own path. This command
runs the virtual board Craft journey from any working directory.

```sh
python3 "$qa_root/tools/qa/interactive_sync.py" --profile focused \
  --test test/virtual_litch_mode_latency_test.dart \
  --plain-name 'Craft and Play preserve artwork and the held game across partial placement'
```

The focused command checks that the requested body ran with its required
backend. Use the full gate for qualification.

The local default, also available directly as
`python3 tools/qa/interactive_sync.py --profile local-parallel`, schedules
every discovered test file in one Flutter invocation. It divides the long interactive sync journey into 16 groups
that Flutter can run in separate isolates. Temporary entry points live
under `app/.dart_tool` and are removed when the command finishes. Every
group and every other suite must run a body. Missing backends, failed or
skipped cases, and missing required names fail the run. The report combines
the groups under the original file name and labels the run `local-parallel`.

Directly selecting the journey file still runs all its groups in their
original order. CI uses the existing qualification paths. Local parallel
runs do not produce CI shard receipts.

For a shorter board integration run, use `python3 tools/qa/interactive_sync.py --profile bridge` with the virtual board, artwork runner and history fixture prepared. Ordinary widget tests can be selected directly with `./litch app test -- test/<file>_test.dart`.
