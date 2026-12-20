# Litch firmware 1.0.6

Surprise, motherducker. Your skeletons went to chess school.

## What’s new

- **Stronger Classic chess.** With up to 11 seconds per move on the board, Level 11 rated about 500 Elo points higher than the original engine in separate benchmarks. Litch-Max 1.1.0 uses a trained neural network (NNUE) for computer moves, Hint and Coaching. You can play offline or connect the app to speed up the calculation.
- **Starting over.** When X and Circle pulse green as you put pieces back, hold them together at the same end for one second to start a new game. Release either button before the green lights fill the edge to cancel. The usual two-second hold still works during ordinary play.
- **Endgame decisions.** In Classic, the engine can save a losing game by claiming a threefold draw. In Duck Chess, it uses a new [king and rook endgame table](../../lib/litch-max/tools/duck_rook/README.md) and checks recent moves for repeated sequences.
- **Phone-assisted play.** With the 1.0.6 companion app open and connected, your phone can calculate Classic and Duck computer moves and prepare a hint before you ask. A small phone icon marks a suggestion the board received. Hints can improve for up to five seconds.
- **Clearer move guidance.** The first visible chess pieces fade up at startup. The lights ease into the computer’s turn, hold its chosen piece and destination steady, then blend into the next turn. Knights and the duck have clearer paths. Capture-promotions keep the destination lit even if you lift the captured piece first.
- **More control over timing.** Move settling defaults to two seconds. Choose **No settling** to accept a move as soon as the sensors confirm it. Automatic takebacks default to one second and can be set to 1–10 seconds or turned off in **Setup → Game behavior → Assistance**.
- **Resume a position.** Choose a move in Game Review or paste a Classic FEN in the 1.0.6 app. The board guides piece placement. You can pause for Litchcraft and return to that game. Quick Setup also follows your end when the board is rotated.
- **Choose where to use Litchcraft.** If pieces are on the board when you enter Litchcraft, keep them in place and paint in the app, or clear them to paint on the board. Play returns to the paused game.
- **Resume firmware updates.** The app shows elapsed time and can continue from a checkpoint the board verifies after a Bluetooth interruption. If recovery stalls, **Contact Support** opens a report. The report can include the cause of a recent board restart when available.

[Complete firmware update notes](firmware_notes.md#106) · [Companion app changes](../../app/assets/releases/app_store_notes.json)

The engine and hardware measurements below describe the specific study builds cited in their methods. They were not rerun on the final combined 1.0.6 app and firmware revision.

## What the Stockfish ratings mean

The [original Litch-Max 1.0.0 benchmark](../../lib/litch-max/README.md#shipped-100-calibration) estimated **1,928 Elo** against Stockfish 17.1. The new estimate is about **2,480** against Stockfish 19. We describe the difference as roughly 500 points because the tests used different opponents, openings and search budgets. A direct match between the engines could give a different result.

At the new Level 11 work limit, Litch-Max scored **19 wins, 5 draws and 12 losses** in 36 desktop games. It played each of 18 openings in both colors against Stockfish 19 set to 2,200, 2,400 or 2,600. Stockfish used one thread and one second per move. The estimate is about **2,480 on Stockfish’s nominal scale** (95% interval 2,365–2,614). This small study used a fixed search budget calibrated from the board. It does not establish a FIDE rating or a score against unrestricted Stockfish.

The earlier 2,516 estimate used a one-minute board budget and 222 games. The two studies used different opening samples, so their estimates do not measure the cost of shortening a move.

### Earlier one-minute study

Classic Level 11 measured **2,516 on Stockfish 19’s nominal Elo scale** (95% interval 2,437–2,601). The 222 desktop games used 111 openings played in both colors. Litch had the search work measured for one worker on a 240 MHz S3 at its one-minute setting. Stockfish had one second per move, one thread and 64 MiB of hash. A separate 72-game head-to-head at each engine’s board-calibrated budget gave Litch-Max 1.1.0 **51 wins, 21 draws and no losses** against the shipped 1.0.0 engine. On the physical board, median completed depth across six positions rose from 6 to 11 plies. [Match method and results](../../tools/elo/README.md) · [Engine design, credits and benchmarks](../../lib/litch-max/README.md)

### Approachable Classic levels

Levels 1–10 replied in 9–48 ms at the median for each level on the same six board positions. A separate calibration against Lucas Chess novice opponents put Level 1 around 340 and Level 10 around 1,310 on that pool’s scale. [Novice opponents and calibration](../../tools/elo/README.md#novice-opposition)

### Five-second Classic hints on an iPhone 11 Pro Max

Litch and unrestricted Stockfish 19 each searched 120 positions on the same phone for five seconds using one worker. Litch used a 5 KiB table and Stockfish used 16 MiB. They chose the same move on 67 positions. A deeper referee search put their moves within half a percentage point of expected score on 113 positions. Litch’s first scored hint arrived in 252 ms at the median. This study measured individual move quality. A playing rating requires scored games. [Phone hint implementation](../../app/native/litch_hint/README.md)

## Firmware and Bluetooth

The S3 build uses ESP-IDF 6.1.1 and GCC 15.2 with the shipping Bluetooth address policy. In matched scalar searches the new SDK and compiler used 1.95% less time at fixed work. The firmware keeps one chess search worker and all 24 secondary Bluetooth buffers. Artwork and settings changes freed roughly 4 KiB of static RAM without reducing settings capacity. On an iPhone 11 Pro Max, uploading a 146-frame artwork with a 300 kB editable file took 4.5 seconds through board confirmation. The encoded transfer was 113,442 bytes. [S3 build](../../tools/idf6/README.md) · [Search memory](../../lib/litch-max/docs/hardware_and_search.md) · [Settings capacity](../spec/ble_settings_interface.md#capacity-and-a-larger-catalog-for-other-games)

## Validation

The C++ evaluator matched its upstream Rust reference on 6,074 positions. Independent checks cover Classic and Duck rules, saved games, physical move corrections and undo. Jan Blaha and the ESP32 Rust Chess project supplied the trained network and search that made this port possible. [Reference checks](../../lib/litch-max/tools/nnue_reference/README.md) · [Historical regressions](../testing/historical/README.md) · [Credits](../../ACKNOWLEDGEMENTS.md#the-chess-engines-behind-litch)
