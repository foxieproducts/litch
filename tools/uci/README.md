# Litch UCI Runner

`litch_uci` exposes the production Litch chess engine through the Universal
Chess Interface for local matches and Elo experiments. It is a headless host
tool and has no SDL dependency.

## Build

First follow the [recursive checkout instructions](../../README.md#building-or-repairing-litch) to obtain the pinned Litch-Max submodule. From the repository root:

```bash
cmake -S tools/uci -B build/uci
cmake --build build/uci --target litch_uci -j2
```

The executable is `build/uci/litch_uci`.

### Litch-Max 1.1 candidate

Build a separate binary for each measurement group. The flags select the same
Classic evaluator, CPU policy and deadline used by the firmware adapter.

```bash
cmake -S tools/uci -B /tmp/litch-uci-quick -DCMAKE_BUILD_TYPE=Release \
  -DLITCH_CLASSIC_NNUE=ON -DLITCH_CLASSIC_QUICK_LEVELS=ON \
  -DLITCH_CLASSIC_LEVEL11_MS=60000
cmake --build /tmp/litch-uci-quick --parallel 2
```

The default build uses the handcrafted evaluator and shipped CPU profiles.
Set only `LITCH_CLASSIC_NNUE=ON` to compare NNUE at the shipped search and
difficulty settings. The board, the UCI runner, and continuous Hint all use
the selected evaluator for live Classic scores. Opening-book records retain
their original score and offline provenance.

Add `-DLITCH_CLASSIC_SEARCH_1_1=ON` to the NNUE build for Group C. It guides
king-and-queen or king-and-rook against a bare king. Seed and deeper search
receive the same policy and authoritative reversible-move count.
For the separate reverse-futility experiment, add
`-DLITCH_CLASSIC_REVERSE_FUTILITY=ON`. Its search-policy identifier includes
`rfp`, and the default build leaves this experiment disabled.

Add `-DLITCH_CLASSIC_RUST_SEARCH=ON` to an NNUE build to select the C++ port
of ESP32 Rust Chess for iterative search. UCI and the board's USB benchmark
report `search_policy=esp32-rust-search-v1` and the separate
`major_piece_conversion` setting. The historical S3 targets were
`litch-esp32s3-rust` and `litch-esp32s3-rust-30` for scalar evaluation, or
`litch-esp32s3-rust-pie` and `litch-esp32s3-rust-pie-30` for the guarded
S3 kernel. These targets use the port's lone-king evaluation, quick Classic
profiles and the production OTA layout. Adding `-DLITCH_CLASSIC_MATE_THREAT=ON`
to the Rust search enables two extra plies near an actual mate-in-one threat.
The corresponding search ID is `esp32-rust-search-mate-threat-v1`. The scalar
targets end in `-rust-mate` and `-rust-mate-30`, and the S3 kernel targets end
in `-rust-mate-pie` and `-rust-mate-pie-30`.

The 1.0.6 S3 build selects the scalar mate-threat profile in the ESP-IDF
project. For historical runs, firmware commit
`66345da54a612c0f3eb39464ac4554e7fb2e1aaa` contains the older `platformio.ini`
target definitions. `litch-esp32s3-handcrafted` selects the handcrafted
evaluator, original search and Classic CPU settings. `litch-esp32s3-nnue-original`
changes only the evaluator. The `-nnue` family keeps the C1 search and the
`-rust` family keeps the unextended port. Use the firmware and engine commits
in the relevant receipt to reproduce its executable. [Native S3 build](../idf6/README.md)

With `LITCH_CLASSIC_QUICK_LEVELS=ON`, levels 1–2 search one static ply
(256 nodes, 100 ms maximum) and levels 3–10 search two (4,096 nodes, 300 ms
maximum). Each level starts at its configured strength on the first move.
The lower levels sometimes play a legal move sampled with the replay seed.
Held-out games against Lucas Chess novice opponents placed these ten levels
between 342 and 1,311 on that pool’s rating scale. The
board dispatches the CPU when the human move has settled, occupancy matches
and the engine is free.

Level 11 keeps the best completed analysis. The quick policy accepts a wall
target of 30,000 or 60,000 ms. Search stops 250 ms before that target to leave
time for the next deadline check, unwinding, and cue delivery. Physical
move latency includes the board services that run concurrently.

The 30,000 and 60,000 ms options reproduce earlier experiments. In firmware
1.0.6 the board applies a separate Classic Level 11 cap to computer turns and
pondering. It allows up to 10,750 ms of search plus 250 ms for finishing and
presenting the move. Local and connected searches share a ceiling of 67,759
nodes and 16 plies. With the Level 11 CPU policy selected, `go nodes 67759`
reproduces the work ceiling without simulating board time.

In CPU JSON, `played_source=novice` marks a sampled choice. Its
`best_score_valid` is false. `searched_move`, `root_kind` and
`completed_root_depth` describe the analysis that actually finished.
`evaluation_backend`, `search_policy` and `cpu_policy_id` identify the build
settings. `max_depth` is the requested profile or command ceiling.
`completed_root_depth` is the depth that actually finished. The Rust search
also bounds each recursion path for the ESP32-S3 worker stack.
`stack_limited_nodes` counts nonterminal leaves statically evaluated when
that stack allowance ran out, including work in an interrupted iteration.
USB `game bench status` reports the counter when final worker statistics are
available. The UCI CPU sample reports it for the completed request.
With `setoption name MeasureLatency value true`, `host_latency_us` spans
preflight through move selection and `host_search_us` covers the engine poll.
Both timers run on the host.

## Try a position

The following position has exactly one legal move. The runner should print `bestmove a8b8`.

```bash
printf 'uci\nisready\nposition fen k7/8/2K5/8/8/8/8/R7 b - - 0 1\ngo nodes 128 depth 1\nquit\n' \
  | build/uci/litch_uci
```

CPU first completes a reply-aware preliminary comparison of up to two ordinary
plies, using static leaves within the requested depth ceiling. It then starts
its usual quiescence-inclusive Full search at depth one. Final JSON includes
`preliminary_only`; a tagged preliminary depth two followed by Full depth one
is stage precedence, not a monotonic depth or guaranteed strength improvement.
The production profile allows up to 16,384 nodes for the first preliminary
root, ending on its completion. An explicit `go nodes` ceiling also clamps that
reserve, so a calibrated host work budget cannot buy extra first-root work.

The JSON reports both limits and actual work. An interrupted Full search can
retain its complete preliminary result. Exhaustion before any complete root
retains the production allocation-free ranked legal Seed decision. Seed has
completed depth zero and is distinct from a completed searched root. Terminal
positions still return `bestmove 0000`. Cancellation and time limits remain
active; continuous Hint uses its own production policy.

See [the Elo harness](../elo/README.md) for match examples.

## Shipped board CPU policy for matches

The default runner uses the full selected search profile. Enable
`setoption name LitchCpuPolicy value true` to reproduce the board’s CPU move selection, including the opening search ramp. Classic level 1 completes one
static ply with a 256-node ceiling; level 2 completes two static plies with a
4,096-node ceiling, including the opponent's reply. Neither continues into Full
search or quiescence. Every level retains its best completed move; no deliberate
random replacement occurs. Unfinished roots retain the legal Seed. It calls the same production selection helper and captures a
legal Seed before search admission, retaining it after search/start failure.

`position startpos moves ...` establishes complete opening history. The first
three CPU turns use the existing ramp in [vs_cpu_difficulty.hpp](../../include/modules/vs_cpu_difficulty.hpp); level 11 uses
profiles 3, 7, then 11. Levels 1–3 have no ramp. Every committed move by either
side evolves the production seed. Imported `position fen ...` positions use the
full selected profile, including an imported initial FEN. `ucinewgame` clears
history and restores the configured base seed. Setting `Seed` after a position
recomputes its replay seed. Uppercase promotion suffixes and implicit Queen
promotions normalize to the board's canonical UCI text before seed evolution.
The replay also supplies the board's opening-book prefix (through sixteen plies)
and reversible-move clock. Imported history has an unknown clock until a retained
pawn move or capture establishes it; a FEN clock alone is not treated as proof.

CPU JSON records report selected/profile levels, actual search limits, replay
seed, game knowledge, workspace payload, decision provenance, searched move,
`best_score` and `best_score_valid` in Classic centipawns,
selection rejection and the legacy `novice_substitution` key (always false).
`static_leaf_only` identifies the configured novice horizon; completed-root
provenance still distinguishes its actual static work from Seed fallback. `decision_source` is
0=Search, 1=Book, 2=Seed; `root_kind` is 0=Unavailable, 1=Book,
2=ClassicPreliminary, 3=ClassicFull, 4=DuckCompound, 5=Seed. A legal Seed with
depth zero is valid. `go nodes` and `go depth` strictly limit the profile.
The `classic-fast-deadlines-v3` policy, reported as `cpu_policy_id`, gives Classic
levels 1–11 deadlines of 900, 900, 630, 1,400, 2,800, 4,900, 7,000, 10,500,
17,500, 28,000 and 60,000 ms. Each level also has node and depth ceilings.
In this host profile, the selected level sets the deadline throughout the
opening ramp. Level 11 keeps its deadline even while using profile 3 or 7.
Static searches, forced moves and searches that reach their depth limit
can finish earlier. An explicit `go movetime` overrides the deadline
for host experiments. Continuous Hint mode runs its own search.

For S3 comparisons, run full-profile searches on the board and use the measured
work as the host node budget. Measure elapsed time, heap and stack use on the
board itself.

The executable regression suite requires the Elo tools' Python dependencies:

```bash
LITCH_UCI_PATH="$PWD/build/uci/litch_uci" \
  LITCH_UCI_QUICK_PATH=/tmp/litch-uci-quick/litch_uci \
  python3 -m unittest discover -s tools/uci/tests -v
```

It exercises the actual CLI across levels 1–11, both CPU colors, opening stages,
imported positions, new-game reset, seed option ordering, promotion replay and
unavailable analysis.

## Production continuous hints

For first-result reliability, `hintfirst N` runs the production engine's continuous
search only through its first completed scored Full root, under a diagnostic node
cap `N` (1..16,000,000) and the existing 90-second deadline. It reports first
publication work, provenance, completed roots, and host microseconds separately
from later refinement. Each probe starts fresh, including repeated same-FEN
commands. This command measures search work. The board separately controls when
it first displays a hint, including its 500 ms minimum delay. When the node cap
is reached without a completed, scored root, the command reports a miss.

The seeded legal-play screen uses one engine process and stops at the first
missing, illegal, or unanalysed result. It deduplicates rule positions, records
legal replay histories, excludes actual terminal games, and checks mate and
stalemate controls separately. Its default 5,000 positions use an 8-million-node
per-position cap, a 600-million-node total cap, and a 600-second host limit:

```bash
.venv/bin/python tools/uci/hint_reliability.py --engine build/uci/litch_uci \
  --output /tmp/litch-hint-results.jsonl
```

The sample checks hint availability and the legality of moves. Imported FENs have
no opening-book history. Use games against human or engine opponents to measure
playing strength.

`setoption name ContinuousHint value true` makes `go movetime N` return the
production background hint mailbox at N milliseconds (500..90000), before
cleanup. It bypasses CPU difficulty/node caps. No completed candidate returns
0000; this mode does not fabricate a fallback. Opponent mode remains default.

The host-only `hintbench 1000 3000 10000 30000 90000` command samples all waits
within one uninterrupted search and emits JSON `info string` records.
`sample_ms` includes observation scheduling delay; nodes are the last engine
callback observation. `calculation_ms_observed` freezes when worker completion
is first observed (1ms polling, not hardware CPU time). `search_active=false`
shows natural/safety exhaustion before the deadline. `completed_root_depth`
travels atomically with the published move, so wall-time samples identify the
completed iteration without reading mutable engine state. A missing result has
depth zero. See the Elo harness for measurement limits and paired match methodology.

`hintbenchnodes 1024 4096 16384 65536 262144` starts fresh analysis of the current
FEN and samples one production continuous search at observed node boundaries.
It emits `hint_node_sample`
records with the requested budget, observed nodes, completed root depth and
published move. Callbacks can observe a boundary late; use `nodes_observed`,
not the requested number, for comparisons. All samples share one search, and
the final node budget stops it. Classic search reports ordinary chess plies.
Human Hint accepts scored completed roots under its worker-owned 500 ms
first-reveal rule; it has no depth-five floor and never reveals a Seed.
The runner samples on the search thread. The results measure work in nodes.

### Replaying a five-second ESP32-S3 Hint

Build a separate host player for the cold Classic Hint strength measurement.
The build directory and physical captures can stay in temporary storage.

```sh
cmake -S tools/uci -B "$scratch/hint-uci" -DCMAKE_BUILD_TYPE=Release \
  -DLITCH_HINT_SAMPLE_PLAYER=ON -DLITCH_CLASSIC_NNUE=ON -DLITCH_CLASSIC_QUICK_LEVELS=ON \
  -DLITCH_CLASSIC_SEARCH_1_1=ON -DLITCH_CLASSIC_REVERSE_FUTILITY=ON \
  -DLITCH_CLASSIC_RUST_SEARCH=ON -DLITCH_CLASSIC_MATE_THREAT=ON -DLITCH_CLASSIC_LEVEL11_MS=60000
cmake --build "$scratch/hint-uci"
```

Each `go nodes N` samples a fresh, unrestricted production Hint after `N`
charged nodes on the current position. Use a board capture to choose `N`. The
player restores the board's opening-history and reversible-clock rules through
the ordinary UCI position replay. It fixes the Hint seed at 1 and uses the
90-second search window and 500 ms first-release floor. The host advances the
release clock at the first progress callback because the five-second sample is
already past that floor. First-publication and UI timings come from hardware.
The host lets the search cross the sample boundary before cancellation so a
root completing exactly at the boundary can still publish. `nodes` describes
the sampled work and `final_nodes` includes the subsequent unwind.

The JSON `hint_sample` records the most recent scored root, the eligible
publication, and the two squares a stable, unheld Hint can display. `bestmove`
uses that publication, including its engine-selected promotion piece. The
physical guidance shows the source and destination squares. A sample with no
eligible cue returns `bestmove 0000`. Repeated requests clear retained analysis.

`tools/elo/replay_short_horizon.py` binds a capture to its instrumented S3
image and host binary, then compares both work brackets for each five-second
Hint. The same script checks the ordinary CPU player's final compute and played
moves for the separate nine-second run. Supply `--instrumentation` to verify
the diagnostic source patch. Pass `--live`, `--saved-game`, and
`--home-gatt` together to check the genuine saved-game Hint against the
admitted app notification and its replayed move history.
