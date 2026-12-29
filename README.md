# Foxie Litch

Foxie Litch is an electronic chessboard. Move real pieces, follow the lights on the board, and use the iPhone, iPad or Android app to review games, change settings or paint your own light animations in Litchcraft. This repository contains the app, ESP32 firmware and V3.31 manufacturing files. The launch boards use the V3.3 electrical profile.

<a href="https://certification.oshwa.org/us002895.html"><img src="https://raw.githubusercontent.com/foxieproducts/litch/7523a754586baa33eeb75fbf025fda9ef2606162/docs/images/oshwa-us002895.svg" width="144" alt="OSHWA certified open source hardware, US002895"></a>

**[OSHWA-certified open source hardware · US002895](https://certification.oshwa.org/us002895.html)**

Foxie Litch v3.31 was certified through the Open Source Hardware Association on December 28, 2026. Want to see how the pieces light up without any electronics inside them? Start with the [manufacturing files](manufacturing_models/README.md) and [hardware maps](docs/hardware/hardware_overview.md). The original hardware designs are licensed under [CERN-OHL-S-2.0](LICENSE-HARDWARE).

[Choose your Litch and trim finish at Foxie Products](https://foxieproducts.com/#buy). Explore [board and assembly photos](https://foxieproducts.com/#build), [Play and Game Review screenshots](https://foxieproducts.com/#features), and [Litchcraft on phones and tablets](https://foxieproducts.com/#litchcraft-screenshots).

![Foxie Litch with translucent chess pieces lit purple](docs/images/litch-v3.31/foxie_planet.jpeg)

Photo by Foxie Products, LLC. [Image credits and license](docs/images/README.md)

## Using your board

- For setup, moves, hints, undo and lighting, read the [Litch Manual on the Foxie Products website](https://foxieproducts.com/pages/manual). For the offline manual, tap the logo in the app header to open **About**, then choose **Litch Manual**. The [board controls guide](docs/controls_and_menu.md) also explains the buttons and light cues.
- Returning pieces to their starting squares? When X and Circle pulse green, hold them together at the same end for one second to start a new game. During ordinary play, hold them for about two seconds.
- Use **Play** for a game, **Litchcraft** to edit board artwork, and **Setup** to connect a board or change its settings. See the [companion app guide](app/README.md) and [mobile source downloads](docs/release/README.md#companion-app-source).
- For connection or update problems, use [Contact Support](SUPPORT.md). See [firmware downloads and corresponding source](docs/release/ci_foundation.md) for official update catalogs and relinking instructions.

Read [how Litch and Litch-Max correctness is verified](docs/testing/historical/README.md), including reproducible positions, physical interaction tests and measured coverage.

## Classic CPU difficulty

Firmware 1.0.6 brought **Litch-Max 1.1.0** to the ESP32-S3 board. Its Classic engine looks ahead through legal moves and scores the resulting positions with an **efficiently updatable neural network (NNUE)**. As a piece moves or is captured, the engine updates the affected inputs. The trained weights live in flash, so computer play and hints work offline. Duck chess uses its own evaluator. [How the engine works](lib/litch-max/README.md#search-on-the-esp32-s3)

**Classic Level 11 thinks for up to 11 seconds on the board.** LITCH can finish sooner. With the app connected, your phone can finish the same search faster. You can still play offline.

**Litch-Max 1.1.0 vs. Stockfish 19**

In **550 desktop games**, we tested each Classic level over 25 openings, playing both colors from each position. Level 11 used a search limit of 67,759 nodes per move, calibrated to the board’s 11-second setting. It scored **33 wins, 5 draws and 12 losses** for an estimated **2,580 on Stockfish 19’s nominal Elo scale**.

| Level | Stockfish 19 settings | Litch wins–draws–losses | Stockfish-scale estimate or upper limit |
|---|---|---:|---|
| 1 | 1320 | 0–0–50 | ≤1,150 |
| 2 | 1320 | 0–1–49 | ≤1,160 |
| 3 | 1320–1700 | 0–0–50 | ≤1,310 |
| 4 | 1400–1800 | 0–0–50 | ≤1,410 |
| 5 | 1400–1800 | 1–0–49 | ≤1,430 |
| 6 | 1400–1800 | 0–0–50 | ≤1,410 |
| 7 | 1500–1900 | 0–0–50 | ≤1,510 |
| 8 | 1500–1900 | 1–0–49 | ≤1,530 |
| 9 | 1700–2100 | 0–0–50 | ≤1,710 |
| 10 | 1700–2100 | 0–0–50 | ≤1,710 |
| 11 | 2200–2600 | 33–5–12 | **2,580 (2,480–2,690)** |

**How to read the table.** A ≤ marks a conservative 95% upper limit. Stockfish 19’s lowest setting is 1320. The first ten levels scored too few points to rank them reliably in this test. Level 11’s 95% interval comes from resampling paired openings within each opponent setting. The estimates describe this engine match and don’t establish a human tournament rating. [Match conditions, opponents and earlier results](https://github.com/foxieproducts/litch-max#classic-playing-strength)

In a separate 72-game match at the earlier one-minute board budgets, Litch-Max 1.1.0 scored **51 wins, 21 draws and no losses** against the shipped 1.0.0 engine.

Levels 1–10 are tuned for more approachable play. Their median response times ranged from 9 to 48 ms on the six-position board test. Games against Lucas Chess novice opponents yielded estimates of 342 at Level 1 and 1,311 at Level 10 on that pool’s scale. [Novice levels and calibration](docs/release/litch_firmware_1.0.6.md#approachable-classic-levels)

Jan Blaha’s ESP32 Rust Chess project supplied the trained network, search and S3 arithmetic. Its search lineage includes Timmy6942025’s tinychess and Folkert van Heusden’s Dog. Foxie ported the engine to C++, integrated it with the physical board and measured its play under the board’s limits. [Engine and contributor credits](ACKNOWLEDGEMENTS.md#the-chess-engines-behind-litch)

<details>
<summary>What Litch-Max brings to the board</summary>

- **Two variants, two evaluators.** The portable, open-source C++17 library runs Classic and Duck chess. Its Classic search and trained NNUE evaluator come from Jan Blaha’s ESP32 Rust Chess. An offline opening book covers 408 positions. An exact bitbase handles supported king-and-pawn endings. [Engine features and credits](lib/litch-max/README.md#what-fits-on-the-board)
- **A move before the clock runs out.** A background worker searches within its time, depth and stack limits. It can publish a legal hint first and refine it as time allows. The 1.0.6 S3 build uses scalar inference. Optional S3 vector kernels check their arithmetic against scalar results before use. [Search on the S3](lib/litch-max/docs/hardware_and_search.md)
- **The same position on a bigger machine.** The UCI runner can reproduce an embedded decision at a fixed work budget. Hosts with two execution lanes can opt into parallel search. In the earlier one-minute study against Stockfish 17.1, Level 11 measured 2,651 on that opponent’s nominal scale. [UCI match runner](tools/uci/README.md) · [Parallel search](lib/litch-max/docs/parallel_classic_search.md) · [Current and earlier ratings](https://github.com/foxieproducts/litch-max#classic-playing-strength)

</details>

<details>
<summary>Historical difficulty ratings for Litch-Max 1.0.0</summary>

The Litch 1.0 Classic CPU configuration was evaluated in 650 desktop games against Stockfish 17.1, using search budgets measured on an ESP32-S3 board. The ratings use Stockfish’s 1320 setting as their reference. The table rounds Elo estimates and intervals to the nearest ten.

| Level | Estimated Elo | Approx. 95% interval |
| ---: | ---: | ---: |
| 1 | Not estimated | Not estimated |
| 2 | 1,040 | 920–1,140 |
| 3 | 1,430 | 1,300–1,570 |
| 4 | 1,640 | 1,550–1,760 |
| 5 | 1,620 | 1,470–1,840 |
| 6 | 1,640 | 1,480–1,830 |
| 7 | 1,710 | 1,540–1,920 |
| 8 | 1,750 | 1,590–1,950 |
| 9 | 1,910 | 1,730–2,140 |
| 10 | 1,920 | 1,700–2,180 |
| 11 | 1,930 | 1,750–2,150 |

Each of levels 1–10 played 50 games. Level 11 played 150. Litch played 25 six-ply openings once with each color at all eleven levels, then played 50 more openings with both colors at Level 11.

Level 1 lost all 50 games against Stockfish’s 1320 setting, leaving its rating unestimated. Level 11 scored 81 wins, 13 draws and 56 losses for an estimate of **1,928 Elo** (95% interval **1,753–2,153**).

In firmware 1.0.0, Level 11 had a 60-second search limit and could prepare a reply during the human turn after Hint finished. The matches measured ordinary move search. [Detailed 1.0.0 scores and method](https://github.com/foxieproducts/litch-max/blob/9594558de4a95065d455e996471affb188b08a99/README.md#classic-playing-strength) · [1.0.0 search speed on the board](https://github.com/foxieproducts/litch-max/blob/9594558de4a95065d455e996471affb188b08a99/README.md#search-on-the-esp32-s3) · [Opening scores and board measurements](tools/elo/classic_strength_1_0.json)

</details>

## Building or repairing Litch

| What you need | Where to find it |
| --- | --- |
| V3.31 schematic, editable PCB, Gerbers, BOM and placement data | [PCB files](pcb/README.md) |
| Board layers, trim, buttons, chess pieces and assembly materials | [Manufacturing files](manufacturing_models/README.md) · [V3.31 STEP parts](manufacturing_models/README.md#step-parts) · [V3.31 Production in Onshape](https://cad.onshape.com/documents/36b6c3345bd9da34237c9cc5/v/28bed04f3bcabb4786b0f935/e/386ee92bbe14e6422dd1ab4a) |
| Pins, controls, LEDs, sensors and power | [Hardware maps](docs/hardware/hardware_overview.md) |
| Follow an opening move through firmware and the app | [From the Hall sensor on e2 to Play](docs/e2e4.md) |
| BLE pairing, updates and app-to-board messages | [Technical reference](docs/spec/README.md) |
| Classic and Duck chess rules, search and opening book | [Litch-Max source and safe build instructions](CONTRIBUTING.md#building-the-included-engine) |

To build locally, use macOS or native Linux with Git, Python 3.9 or newer with `venv` and `pip`, and a host C++17 compiler available as `c++`. Clone the repository with its pinned Litch-Max engine submodule:

```sh
git clone --recurse-submodules https://github.com/foxieproducts/litch.git
cd litch
```

For an existing Git checkout, run `git submodule update --init --recursive` from the repository root after checking out the revision you want to build. GitHub's automatic source ZIP does not include submodule contents; use the [corresponding source bundle](docs/release/ci_foundation.md#rebuild-relink-and-install) to rebuild shipped firmware.

Activate Espressif’s ESP-IDF 6.1.1 environment with the Xtensa GCC 15.2.0 toolchain, then run these commands from the repository root.

```sh
./litch bootstrap firmware
./litch doctor --scope firmware
./litch build s3
```

Repeat `./litch build s3` after an edit to reuse verified build files. Use `./litch build s3 --clean` for a fresh build.

Developer and release builds use the same pinned ESP-IDF sources, compiler, board configuration and Bluetooth address policy. See the [ESP-IDF build guide](tools/idf6/README.md) for setup and offline builds. The [contribution guide](CONTRIBUTING.md) covers board-free tests.

For USB installation and recovery, see the [firmware guide](docs/release/ci_foundation.md). For Flutter prerequisites and platform builds, see the [app guide](app/README.md).

## Licenses

Foxie Products, LLC licenses its original software under [MPL 2.0](LICENSE), its functional hardware designs under [CERN-OHL-S-2.0](LICENSE-HARDWARE), and its original documentation and listed photographs under [CC BY-SA 4.0](LICENSE-DOCUMENTATION). These licenses allow commercial use under their respective terms. Foxie reserves its trademarks. Third-party software and artwork carry their own terms.

[Documentation](docs/README.md) · [Third-party notices](THIRD_PARTY_NOTICES.md) · [Release information](docs/release/README.md) · [Acknowledgements](ACKNOWLEDGEMENTS.md) · [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md)

[![EasyEDA Spark 2026](docs/images/brand/easyeda-spark.png)](https://oshwlab.com/activities/easyeda-spark-2026)  [![EasyEDA](docs/images/brand/easyeda.svg)](https://easyeda.com/)

Litch is an [EasyEDA Spark 2026 project](https://oshwlab.com/foxieproducts/litch) designed in [EasyEDA Pro](https://easyeda.com/).

Thanks to EasyEDA and EasyEDA Spark!
