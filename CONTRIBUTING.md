# Contributing

We welcome pull requests for the board firmware, companion app, hardware designs and documentation. Changes to the Classic or Duck chess engine belong in the standalone [Litch-Max repository](https://github.com/foxieproducts/litch-max).

## Open a pull request

Fork the repository on GitHub and clone your fork with the pinned engine. Replace `YOUR-USERNAME` with your GitHub username. [Fork Litch](https://github.com/foxieproducts/litch/fork)

```sh
git clone --recurse-submodules https://github.com/YOUR-USERNAME/litch.git
cd litch
git switch -c my-change
```

Commit your changes and push the branch with `git push -u origin my-change`. Open a pull request from that branch into `foxieproducts/litch:main`. Describe what changed and how you checked it. For a board or phone issue, include the board revision or mobile platform and steps to reproduce it. When a change needs both repositories, link the two pull requests and update `lib/litch-max` in the Litch pull request to the merged engine commit.

Foxie’s original software, hardware designs and documentation each have their own license. If you bring in third-party work, credit its authors, link the source and preserve its license notices. [Software license](LICENSE) · [Hardware license](LICENSE-HARDWARE) · [Documentation license](LICENSE-DOCUMENTATION) · [Third-party notices](THIRD_PARTY_NOTICES.md)

For help with a board or the companion app, contact support. Report security or conduct concerns privately using the instructions below. [Support](SUPPORT.md) · [Security policy](SECURITY.md) · [Code of conduct](CODE_OF_CONDUCT.md)

## Firmware and app checks

The **Firmware and app smoke tests** pull request check compiles the firmware image reader against a host fixture and checks the app’s console command list against the firmware. To run it locally, use Python 3 and a C++17 compiler available as `c++`. Run this from the repository root.

```sh
python3 -m unittest -v tools.dev.tests.test_firmware_digest_worker tools.qa.tests.test_console_command_inventory
```

GitHub may ask a maintainer to approve the workflow run for a first-time contributor. For a mobile change, run the relevant Flutter tests as well. The app guide includes the pinned Flutter version and a command for running a single test. [App setup and tests](app/README.md#building-from-source)

Start with the [firmware setup](README.md#building-or-repairing-litch). With that environment active, run the opening pawn journey on the host.

```sh
./litch test native --filter test_empty_piece_led_virtual_litch_journey
```

The pawn journey checks destination lights, move history and the side to move. Select another `test/test_*` suite when working on a different area. [Follow a pawn from e2 to Play](docs/e2e4.md)

### Faster local builds

Use the usual commands for local iteration. The defaults apply when `CI`
is unset or empty. Set `LITCH_DEV_FAST=0` for the reference paths in the
last column.

| Command | Local default | Reference run |
| --- | --- | --- |
| `./litch test native --all` | Three suites at a time in separate temporary directories | Serial Debug build and run without automatic precompiled headers or optimization |
| `./litch app test --all` | Six Flutter workers with the longest journey split into 16 groups | Original unfiltered Flutter discovery |
| `./litch build s3` | Reuse verified local build files for this checkout | Fresh temporary build directory |

For a focused change, repeat the same `--filter` command after each edit.
The native runner verifies the pinned engine, configures the requested
targets and keeps Debug assertions. It enables a standard-library
precompiled header and adds `-O1` unless you supply an optimization level.
Sanitizer and coverage builds keep their own flags and skip automatic
precompiled headers. Use `LITCH_NATIVE_PCH=0` to check for missing includes.
If you switch compilers, use a fresh `LITCH_NATIVE_BUILD_DIR`.

Native results appear in registry order. To run one suite at a time with
the same compiler settings, use `./litch test native --all --suite-jobs 1`.
The maximum is eight workers. Filters and fixture exports default to serial.
Set `CMAKE_BUILD_PARALLEL_LEVEL` separately to limit compiler jobs.

[Prepare the five Flutter backends](tools/qa/README.md#interactive-sync-backend-preparation)
before either app run. See the [S3 build guide](tools/idf6/README.md#incremental-development-builds)
for cache checks and clean rebuilds.

### Litch-Max 1.1.0 validation

The 1.1.0 validation exercises the actual network against the original Rust evaluator, incremental make/undo against full refresh, and the S3 vector implementation against scalar. Independent Classic rules testing covered 20,000 complete games, 6,843,392 positions and 153,097,760 legal moves. Separate campaigns exercised 10,000 Duck games and 20,000 Classic games with physical corrections and undo. The board tests also exercise CPU, Hint and Coach with saved history, buttons, LEDs and concurrent Bluetooth. [Board validation and results](docs/release/litch_firmware_1.0.6.md#validation) · [Reproducible checks](tools/qa/README.md)

The current Classic Level 11 study uses a fixed work limit calibrated to an 11-second board turn. Earlier studies compared 30- and 60-second budgets. Keep each result with the engine, opening sample and clock used to measure it. [Calibration tools and commands](tools/elo/README.md) · [Engine credits](ACKNOWLEDGEMENTS.md#the-chess-engines-behind-litch)

### 1.0 test coverage

The Flutter suite exercises Android and iOS app behavior, including interrupted Bluetooth writes, reconnects, firmware updates and saved games. Its board-to-app tests run the firmware on a virtual board that accepts Hall sensor and button input. Board tests cover castling, en passant, promotions and the four Classic draw conditions. We tested king-removal resignation with all five end-of-game animations and with Minimal Animations enabled. [App and firmware test setup](tools/qa/README.md)

For 1.0, we played 20,000 randomized Classic games to the board’s end conditions and 10,000 Duck games. A separate 20,000-game Classic run exercised Undo, canceled moves, extra pieces and missing pieces. We independently checked all **6,006,535** displayed hints for legality, including the duck placement when required. A separate comparison checked the engine’s legal moves in **4,742,735** Classic positions.

We measured playing strength by playing each opening from both sides against Stockfish 17.1. The 1.0 configuration played 650 games across eleven levels, including 150 at level 11. Its first 550 games paired 25 openings with both colors at each level. It scored 81 wins, 13 draws and 56 losses at level 11, for an estimated **1,928 Elo** (95% interval **1,753–2,153**). [Match scores and test conditions](tools/elo/classic_strength_1_0.json) · [Ratings and measured board speed](https://github.com/foxieproducts/litch-max/blob/9594558de4a95065d455e996471affb188b08a99/README.md#classic-playing-strength)

## Building the included engine

The firmware pins the standalone Litch-Max engine at `lib/litch-max`. Initialize an existing checkout with `git submodule update --init --recursive`. Read `lib/litch-max/README.md` in that checkout for the API and backends at the pinned revision. Keep build output outside the engine source tree. The library includes the trained network and supports an offline build with CMake 3.20 or newer and C11/C++17 compilers. [Recursive checkout instructions](README.md#building-or-repairing-litch)

```sh
cmake -S lib/litch-max -B build/litch-max -DCMAKE_BUILD_TYPE=Release
cmake --build build/litch-max --parallel 2
ctest --test-dir build/litch-max --output-on-failure
```

These are host engine tests. For a library-only build, configure with `-DBUILD_TESTING=OFF`. The separately maintained [Litch-Max repository](https://github.com/foxieproducts/litch-max) also contains examples and engine documentation.
