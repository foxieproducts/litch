# Measuring chess engine strength

Build the [UCI runner](../uci/README.md) and install the Python packages in [requirements.txt](requirements.txt). These tools run Classic chess searches on the host computer. Host timings measure the host, and node counts describe search work. A comparison against Stockfish applies to Classic chess.

## Fixed-work endgame panels

`classic_endgame_panel.py` runs one self-play game per roster root or two
color-reversed direct games per root. It reuses `run_match.play_one_game` for
legal UCI history and played-position draw adjudication. The wrapper verifies
the executable SHA, Level 11 CPU diagnostics, node limit, deterministic seed
evolution, reversible-clock semantics, searched move, legal replay, and
natural result. Configured ply caps are recorded as unfinished and excluded
from the score interval. Direct-panel intervals resample paired roots, with
capped pairs counted separately. Results describe fixed-node host comparisons
and do not estimate physical-board timing.

The checked-in 64-root endgame input is
[`classic_endgame_roots_64.jsonl`](classic_endgame_roots_64.jsonl). Each line
contains one `id`, six-field `fen`, and `stratum`. The runner also accepts JSON
rosters with a `roots` array containing optional legal UCI `moves`. A root's
`seed` overrides the CLI seed.
Optional `--expected-a` and `--expected-b` files hold JSON objects of expected
UCI diagnostic fields; observed profile identity must also stay constant for
each arm throughout a run. The tool stores PGNs and a replayable receipt only
under the requested fresh output directory.

```sh
ROSTER64=tools/elo/classic_endgame_roots_64.jsonl

python3 tools/elo/classic_endgame_panel.py \
  --mode self --roster "$ROSTER64" \
  --engine-a "$CANDIDATE" --sha-a "$CANDIDATE_SHA" \
  --engine-b "$CANDIDATE" --sha-b "$CANDIDATE_SHA" \
  --nodes 367432 --seed 20261216 --max-plies 100 --jobs 3 \
  --output "$OUT_SELF"

python3 tools/elo/classic_endgame_panel.py \
  --mode direct --candidate b --roster "$ROSTER64" \
  --engine-a "$BASELINE" --sha-a "$BASELINE_SHA" \
  --engine-b "$CANDIDATE" --sha-b "$CANDIDATE_SHA" \
  --nodes 367432 --seed 20261216 --max-plies 100 --jobs 3 \
  --output "$OUT_DIRECT"
```

## Sample hints

Supply a JSON list of positions with an `id` and a FEN for each. The sampler records hint choices during one continuous search. Use the same positions and search budgets when comparing versions.

```sh
python3 tools/elo/sample_hints.py --engine build/uci/litch_uci \
  --positions positions.json --output hint_samples.jsonl
```

## Referee recorded positions

Use `position_referee.py` for finite-work move-quality checks over a JSON `positions` array. Each row has `name`, a six-field `fen`, and a `choices` map from labels to UCI moves. It uses the repository's `python-chess` UCI stream, starts a fresh engine and clears its hash for the unrestricted top search and candidate search, and searches all recorded choices plus that fresh top at the same node cap. It grades only the highest completed depth with one unbounded WDL line for every candidate; partial, upper-bound, lower-bound, or mixed-depth rows are discarded.

```sh
python3 tools/elo/position_referee.py --input decisions.json --uci "$SF19" \
  --nodes 500000 --pair first=final --output "$scratch/position-referee.json"
```

The input shape is `{"positions":[{"name":"sample","fen":"... six FEN fields ...","choices":{"first":"e2e4","final":"d2d4"}}]}`. With `--pair first=final`, a positive value means the final move earned a higher expected score for the side to move. The summary includes positions with both labels. It uses the integer `2*W + D` on a 2,000-unit scale, so identical moves score exactly zero difference. Use these results to compare decisions on the supplied FENs. To estimate playing strength, run complete games with colors reversed.

## Play paired matches

[run_match.py](run_match.py) runs UCI engines against each other and writes PGN. Use `python3 tools/elo/run_match.py --help` for engine options, openings, time controls and game count. [s3_work_budget.py](s3_work_budget.py) converts a matching board calibration into search budgets when comparing the host engine against work measured on an ESP32-S3.

Calibration receipts identify their CPU policy. `classic-fast-deadlines-v3`
uses the shorter Classic deadlines documented by the [UCI runner](../uci/README.md#board-cpu-policy-for-matches)
and requires a complete six-position, eleven-level capture. Its host diagnostics
must report the same `cpu_policy_id`. Historical `classic-v1` and
`classic-static-novice-v2` receipts retain their original limits and validation.
Models pin the receipt and UCI executable hashes; a new executable needs a
matching model. The minimum observed work across complex panel positions is a
fixed-node host comparison budget, not a universal board deadline or a product
node ceiling. Static novice horizons retain their explicit caps unless the
capture records an earlier deadline.

### 11-second Classic CPU estimate

The work ceiling uses the median of 18 full-deadline S3 measurements. At 6.3032
nodes per millisecond, 10,750 ms gives 67,759 nodes after rounding. Actual
throughput varies by position. The board can hit its time limit first.

Litch-Max 1.1 used its single-worker Classic CPU policy, stock H128 and a fixed
67,759-node limit on the host. Strength-limited Stockfish 19 used one second per
move, one thread and 64 MiB of hash. Each setting had six openings played in
both colors.

| Stockfish 19 setting | Litch wins | Draws | Losses | Points |
| --- | ---: | ---: | ---: | ---: |
| 2,200 | 8 | 1 | 3 | 8.5/12 |
| 2,400 | 7 | 2 | 3 | 8/12 |
| 2,600 | 4 | 2 | 6 | 5/12 |
| Total | 19 | 5 | 12 | 21.5/36 |

The fitted estimate is 2,483 on Stockfish’s nominal scale. Resampling openings
with both colors together gave a 95% interval of 2,365–2,614. These games
estimate strength at a fixed work limit. They do not measure the physical
board’s move latency. The earlier 30- and 60-second trials keep their original
clocks.

## Reproduce the 1.1 comparisons

Build each UCI executable in Release mode. Use a temporary directory for binaries, receipts and optional PGNs. Record each engine commit, firmware commit and build flags alongside its executable SHA-256. In the examples below, `$A` is the shipped handcrafted executable, `$B` enables NNUE with the original search, and `$C60` and `$C30` use the candidate search and its two CPU deadlines. The [1.1 receipt](classic_strength_1_1.json) identifies each measured candidate. C1 adds major-piece conversion and reverse futility pruning to the original search. C2 uses the C++ port of the upstream Rust search with the mate-threat guard. Each search and deadline uses its own executable and board calibration. Run the historical joint fit directly from the immutable receipt with `python3 tools/elo/replay_classic_1_0.py`. NumPy 2.0.2 reproduces the 10,000 stratified opening bootstraps.

```sh
python3 tools/elo/paired_panel.py --engine-a "$B" --engine-b "$A" \
  --uci-a Difficulty=11 --uci-a LitchCpuPolicy=true \
  --uci-b Difficulty=11 --uci-b LitchCpuPolicy=true \
  --nodes 8192 --pairs 18 --output "$scratch/equal-nodes-B-A.json"
```

Repeat with C against B and A. The original 18-pair screen uses opening IDs `(3 + 17 * i) % 75`, one base seed `20261119 + 97 * id` per pair, and both colors. The second screen uses 131,072 nodes. For new opening corpora, `--opening-receipt` accepts distinct numbered UCI move lines. The runner starts fresh engines per game and records W/D/L, move work, host latency and opening-cluster intervals. Unfinished games and engine faults invalidate a rating. A sweep or identical score on every opening can give a degenerate bootstrap interval. The companion Hoeffding interval reflects the finite number of pairs.

For board-time comparisons, generate a model for each measured executable and deadline. The full panel has six cases at each of eleven levels. A versioned `level11` capture contains all six cases at level 11 and admits matches only at that level. Versioned receipts bind the host binary SHA-256, board image identity, evaluator, search policy and CPU profile. A static horizon uses its explicit cap unless the complex-position panel encountered a deadline. A full search uses the minimum measured work across cases 1, 2, 3 and 6.

The physical sampler needs pyserial 3.5 in the Python environment running it. Set `$PORT` and `$SERIAL` to the development board's USB CDC path and USB serial number. Set `$APP` to the installed application binary and `$COMMIT` to its full firmware commit. For the C2 hardware run, include `--engine-source` with its firmware gitlink, `--hardware-kernel s3-pie` and `--instrumentation-sha256` with the digest of the applied diagnostic changes. The ordinary benchmark requires a stopped clock and a terminal game. Building with `-DLITCH_S3_CALIBRATION=1` also admits an idle human turn or an untouched queued CPU move, reports worker stack headroom, and lets physical input preempt the sample.

When measuring Bluetooth alongside search on macOS, rediscover the Litch service after a firmware change and verify the board identity through the owner session. During an S3 comparison, the Mac assigned the board a different peripheral identifier. The board reported `ownedOther` and `wrongConnection` with `canAddPhone` set. Starting the ordinary additional-device pairing flow and pressing X and Circle at the same end restored authenticated Home and saved-game reads. The existing phone pairing was retained. Record any pairing step separately from the latency samples on an established link. [Pairing controls](../../docs/controls_and_menu.md#play) · [Owner session states](../../app/lib/src/models/owner_pairing_session.dart)

Replay each board result at its actual node count using the same reversible clock and seed to compare the firmware worker with the tournament executable. Six additional fixed-work positions exercise a forced en passant evasion, a rook underpromotion, a clock-sensitive draw, tactical defense, castling rights and cancellation. [Board replay and additional positions](diverse_s3/README.md)

```sh
python3 tools/elo/capture_s3_panel.py --port "$PORT" --device "$SERIAL" \
  --firmware "$APP" --candidate "$COMMIT" --uci "$C30" \
  --cpu-policy classic-quick-v2-30s --evaluation-backend nnue \
  --search-policy esp32-rust-search-mate-threat-v1 --scope full \
  --output "$scratch/C30-board.json"
```

```sh
python3 tools/elo/s3_work_budget.py --receipt "$scratch/C30-board.json" \
  --uci "$C30" --output "$scratch/C30-model.json"
python3 tools/elo/paired_panel.py --engine-a "$C30" --engine-b "$A" \
  --uci-a Difficulty=11 --uci-a LitchCpuPolicy=true \
  --uci-b Difficulty=11 --uci-b LitchCpuPolicy=true \
  --a-s3-work "$scratch/C30-model.json" --b-s3-work "$scratch/A60-model.json" \
  --pairs 36 --offset 36 --output "$scratch/C30-A60.json"
```

Repeat for C60–A60 and C60–C30 using their own two models on identical openings. These host games model the amount of work completed on the board. Report physical elapsed time, depth, NPS and deadline misses from the board samples themselves. For a separate estimate conditional on nominal Stockfish 17.1 opponent ratings, use `stockfish_panel.py --engine "$C60" --model "$scratch/C60-model.json" --stockfish "$SF" --output "$scratch/C60-stockfish.json"`. Its default 36 pairs split evenly across 2000, 2200 and 2400, with one Stockfish thread, 64 MiB of hash and one second per move. The historical fit estimated its stronger Stockfish settings jointly with Litch while fixing the 1320 setting.

To replay a stored panel, pass `--receipt tools/elo/classic_strength_1_1.json --panel A60` to `s3_work_budget.py` with the matching executable. The model pins that panel's content independently of the other campaigns in the receipt. Stockfish 17.1 derives its nominal skill levels from a fit to Stash on the CCRL Blitz scale. The one-second opponents here define a distinct benchmark. Stockfish's weakened move choices can vary between runs. [Stockfish 17.1 skill calibration](https://github.com/official-stockfish/Stockfish/blob/sf_17.1/src/search.h)

`historical_protocol.py` replays the exact 1.0 assignment of opponents and colors. The 25 shared openings give each of 11 levels 50 games. Fifty extra opening pairs bring Level 11 to 150 games and the whole schedule to 650. It records completed pairs to a temporary checkpoint alongside the chosen output so an interrupted run can resume. The joint expected-score fit fixes the Stockfish 1320 reference, keeps both colors together and uses the original bootstrap strata. An all-loss or all-win row can have an unbounded estimate. If the results do not connect a player to the fixed reference, its Elo is unidentified. Run the 60-second historical panel first, then the full grid for the selected profile.

```sh
python3 tools/elo/historical_protocol.py --engine "$C60" --model "$scratch/C60-model.json" \
  --stockfish "$SF" --levels 11 --jobs 4 --output "$scratch/C60-historical-L11.json"
python3 tools/elo/historical_protocol.py --engine "$C60" --model "$scratch/C60-full-model.json" \
  --stockfish "$SF" --reuse "$scratch/C60-historical-L11.json" \
  --jobs 4 --output "$scratch/C60-historical-all.json"
```

The 1,000-game comparison shares 500 original games across the two static lower-level profiles and plays all 150 original Level 11 assignments on each deadline. The final 200 games use fresh openings. At 60 seconds, 12 paired openings per setting test Stockfish 2400, 2600 and 2800, followed by 48 independent pairs against 2600. At 30 seconds, four paired openings per setting test 2400, 2600, 2800 and 3000. The original Level 11 assignments add 78 games against the 2000 setting per deadline. Each Stockfish search requests one second on one thread with 64 MiB of hash. The receipt records measured Stockfish times, node counts and throughput by setting.

For the shared 500, run `historical_protocol.py --levels 1 2 3 4 5 6 7 8 9 10` with one full model and `--pgn-dir "$scratch/lower-pgn"`. Keep its annotated PGNs in temporary storage. Replay every turn with the other executable and its own full S3 model. This verifies the original result, full move history, selected moves, search scores, work and provenance for both profiles. Both original grids use the same 500 Stockfish games when every low-level decision matches.

```sh
python3 tools/elo/mirror_historical_horizons.py --source "$scratch/C60-lower.json" \
  --source-engine "$C60" --source-model "$scratch/C60-full-model.json" \
  --engine "$C30" --model "$scratch/C30-full-model.json" --pgn-dir "$scratch/lower-pgn" \
  --output "$scratch/C30-lower.json"
python3 tools/elo/historical_protocol.py --engine "$C30" --model "$scratch/C30-full-model.json" \
  --stockfish "$SF" --merge-only --reuse "$scratch/C30-lower.json" --reuse "$scratch/C30-historical-L11.json" \
  --output "$scratch/C30-historical-all.json"
```

For external confirmation, `search_holdout.py` generates distinct 12-ply positions from the pinned Lichess ECO files. Use `--salt`, `--pairs`, `--first-id` and repeated `--exclude` opening receipts to reserve independent panels. Pass each panel via `--opening-receipt` to `stockfish_panel.py` or `paired_panel.py`. Both support the same seed and color conventions. The separate GNU Chess 6.2.5 comparison uses a full-strength single-threaded Fruit-family engine. CCRL reported 2660 ±32 over 346 games under its archived 40 moves in two minutes conditions. Our one-second-per-move GNU and Stockfish head-to-head provides a local scale check under the match conditions. [GNU source release](https://ftp.gnu.org/gnu/chess/gnuchess-6.2.5.tar.gz) · [CCRL rating](https://computerchess.org.uk/402.archive/rating_list_all.html) · [CCRL test conditions](https://computerchess.org.uk/402.archive/about.html)

The 1.1 receipt includes the selected opening IDs and UCI moves. To replay its external panels directly, expand the coordinates and timed certificates into an existing temporary directory. The coordinates preserve exact game assignments. The receipt also records the digest of each original selection manifest.

```sh
python3 - "$scratch" <<'PY'
import hashlib, json, sys
from pathlib import Path
out = Path(sys.argv[1])
data = json.loads(Path("tools/elo/classic_strength_1_1.json").read_text())
for name, panel in data["external_openings"].items():
    lines = [[o["id"], o["uci_moves"]] for o in panel["openings"]]
    assert hashlib.sha256(json.dumps(lines, separators=(",", ":")).encode()).hexdigest() == panel["opening_id_and_uci_sha256"]
    (out / (name + ".json")).write_text(json.dumps({"openings": panel["openings"]}))
for name, entry in data["short_decision_horizons"]["certificates"].items():
    raw = (json.dumps(entry["certificate"], indent=2) + "\n").encode()
    assert hashlib.sha256(raw).hexdigest() == entry["file_sha256"]
    (out / (name + "-certificate.json")).write_bytes(raw)
PY
```

Use `--offset 0` for all three upper panels. For 60 seconds, supply `--opening-receipt "$scratch/upper-main.json" --settings 2400 2600 2800 --pairs-per-setting 12`. For 30 seconds, supply `--opening-receipt "$scratch/upper-main-30.json" --settings 2400 2600 2800 3000 --pairs-per-setting 4`. Repeat the 60-second test on `upper-replication.json` with `--settings 2600 --pairs-per-setting 48`. Each uses the corresponding executable and measured S3 model.

Extract GNU's release archive into `$scratch` after verifying its SHA-256 against the strength receipt. In its extracted directory, run `./configure --disable-nls --without-readline` and `make -j2`. From the firmware root, link the archive's unmodified search library with `c++ -O2 tools/elo/gnuchess_uci.cpp "$scratch/gnuchess-6.2.5/src/engine/libengine.a" -o "$scratch/gnu-uci"`. This entry point directs GNU's UCI stream to the tournament process. Set `OwnBook=false` and `Hash=64` for GNU. To reproduce a reserved corpus directly from the strength receipt, extract its object with e.g. `jq '.external_openings["upper-replication"]' tools/elo/classic_strength_1_1.json > "$scratch/replication.json"`.

To measure host latency separately, run `python3 tools/elo/host_cpu_panel.py --engine "$C60" --repetitions 3 --output "$scratch/C60-host-latency.json"`. The command plays the six firmware benchmark positions at every selected CPU level and records both the diagnostic and elapsed UCI round-trip time.

For the Level 11 deadline sensitivity, add `--level11-deadline-only` when generating each side’s S3 model. Among the four complex positions, this takes the minimum work of the positions that actually reached the time cutoff. The ordinary four-position model includes positions that naturally finish early. The sensitivity uses the same paired openings and the same production depth limit as the original head-to-head. The historical Stockfish runner requires the ordinary four-position model.

## Five-second Hint and nine-second CPU

The two timed experiments each use a six-position S3 capture and an executable that reproduces its selected moves. The cold Hint player samples the ordinary continuous Hint request at five seconds. Its UCI output identifies the legal move represented by the displayed squares, including the scored promotion piece. Normal game play supplies the reversible clock and opening history. The nine-second CPU uses the production Level 11 player and a separately measured work limit. A timed certificate records each position's work bracket, physical move and verified host move, together with the image and source digests. Both players use the smallest lower work bound from complex cases 1, 2, 3 and 6.

```sh
python3 tools/elo/timed_policy_work.py --physical "$scratch/hint5-physical.json" \
  --replay "$scratch/hint5-exact-replay.json" --uci "$HINT" --output "$scratch/hint5-certificate.json"
python3 tools/elo/timed_policy_work.py --physical "$scratch/cpu9-physical.json" \
  --replay "$scratch/cpu9-exact-replay.json" --uci "$C60" --output "$scratch/cpu9-certificate.json"
python3 tools/elo/paired_panel.py --engine-a "$HINT" --uci-a Seed=1 \
  --a-timed-work "$scratch/hint5-certificate.json" \
  --engine-b "$A" --uci-b Difficulty=11 --uci-b LitchCpuPolicy=true --b-s3-work "$scratch/A60-model.json" \
  --opening-receipt "$scratch/snapshot-holdout.json" --pairs 36 --offset 0 --output "$scratch/hint5-A60.json"
python3 tools/elo/paired_panel.py --engine-a "$C60" --uci-a Difficulty=11 --uci-a LitchCpuPolicy=true \
  --a-s3-work "$scratch/C60-full-model.json" --a-timed-work "$scratch/cpu9-certificate.json" \
  --engine-b "$A" --uci-b Difficulty=11 --uci-b LitchCpuPolicy=true --b-s3-work "$scratch/A60-model.json" \
  --opening-receipt "$scratch/snapshot-holdout.json" --pairs 36 --offset 0 --output "$scratch/cpu9-A60.json"
```

Repeat the Hint comparison against the measured C30 profile at 36 pairs and GNU Chess at 24 pairs with its one-second settings. `snapshot_rating.py` uses the three direct match files together with the separate A60 and C30 Stockfish brackets and the GNU–Stockfish 2600 bridge. Its intervals include opening-cluster uncertainty in both the new games and the three opponent calibrations.

The nine-second CPU bridge combines 72 games against the shipped one-minute
engine with 48 games calibrating that opponent against nominal Stockfish
settings. Resampling both sets of opening pairs over 20,000 draws gives 2,296
(95% interval 2,173–2,429). The five-second Hint estimate uses its own
continuous-analysis player. The 30- and 60-second CPU estimates use direct
Stockfish opposition. [Measured work, match records and intervals](classic_strength_1_1.json)

## Stockfish throughput under load

The Stockfish load probe compares one-second searches on identical opening/setting pairs. Run the first command during the tournament and the second after the other search jobs finish. Each of the 48 searches starts a fresh one-thread process with a cleared 64 MiB transposition table. The paired node-rate ratios compare the host’s delivered work across those two conditions.

```sh
python3 tools/elo/stockfish_load_probe.py --stockfish "$SF" --label tournament --output "$scratch/sf-loaded.json"
python3 tools/elo/stockfish_load_probe.py --stockfish "$SF" --label quiet-serial \
  --compare "$scratch/sf-loaded.json" --output "$scratch/sf-quiet.json"
```

The separate 24-position game-phase check covers six samples each from the
opening, middlegame, late middlegame and ending. For each setting it records
the first reported iteration beyond Stockfish 17.1's strength-selection depth.
All 24 searches reached that milestone by 28 ms at 2600, 278 ms at 2800
and 721 ms at 3000. Each sample had the tournament's one-second allowance,
one thread and 64 MiB of hash. The receipt includes each position and ply
under `stockfish_load_probe.selection_depth_by_game_phase`.
[Positions, timing and verification of the 1,000-game schedule](classic_strength_1_1.json)

## Tactical choices at matched work

`tactical_audit.py` selects 64 Win At Chess positions, 80 positions from the original Hint corpus and six firmware regression positions. Set `$WAC` to `tools/suites/wacnew.epd` from tinychess commit `dfa7fc7f45f4741827cb5be51342f4140669ce63`. The selector verifies the EPD digest and reconstructs the original Hint inputs. Keep the position manifest, moves and referee cache in temporary storage. [Pinned Win At Chess source](https://github.com/Timmy6942025/tinychess/blob/dfa7fc7f45f4741827cb5be51342f4140669ce63/tools/suites/wacnew.epd)

```sh
python3 tools/elo/tactical_audit.py select --wac "$WAC" --output "$scratch/tactics.json"
python3 tools/elo/tactical_audit.py clocks --manifest "$scratch/tactics.json" --output "$scratch/clocks.json"
python3 tools/elo/tactical_audit.py play --name C260 --engine "$C60" --s3-model "$scratch/C60-model.json" \
  --manifest "$scratch/tactics.json" --output "$scratch/C260-imported.json"
python3 tools/elo/tactical_audit.py play --name C260 --engine "$C60" --s3-model "$scratch/C60-model.json" \
  --manifest "$scratch/tactics.json" --clocks "$scratch/clocks.json" \
  --imported-control "$scratch/C260-imported.json" --output "$scratch/C260-known.json"
```

Repeat both play commands for A60 and C230 using their own executables and models. The known-clock replay establishes the reversible halfmove count through legal moves in each unmodified tournament executable. Grade all players together against the same set of root alternatives. Supply `--reference-grades` for each earlier grading receipt when adding alternatives, and `--syzygy` to use local endgame tables.

```sh
python3 tools/elo/tactical_audit.py grade --stockfish "$SF" --manifest "$scratch/tactics.json" \
  --choices "$scratch/A60-known.json" "$scratch/C230-known.json" "$scratch/C260-known.json" \
  --cache "$scratch/tactical-reference.sqlite" --output "$scratch/tactical-grade.json"
```

## Novice opposition

Lucas Chess R6 publishes ratings for Irina 0.24 personalities from 100 to 1490. The ladder uses two named opponents per Litch level, drawn from the 221–1400 rungs. Follow the Lucas competition depth settings and use Irina's pinned book for the personalities that enable it. Ratings here describe the Lucas scale. Intervals condition on the published ratings. Rung-to-rung uncertainty and differences between human rating pools remain outside those intervals. [Lucas Chess ratings](https://github.com/lukasmonk/lucaschessR6/blob/9b1c1d073423f67e5f99c439918913d4f32caa5c/bin/Code/QT/QTDialogs.py#L882-L906) · [Competition depths](https://github.com/lukasmonk/lucaschessR6/blob/9b1c1d073423f67e5f99c439918913d4f32caa5c/bin/Code/Competitions/ManagerElo.py#L292-L297) · [Personality book settings](https://github.com/lukasmonk/lucaschessR6/blob/9b1c1d073423f67e5f99c439918913d4f32caa5c/bin/Code/Engines/SelectEngines.py#L126-L141)

```sh
git clone https://github.com/lukasmonk/irina.git "$scratch/irina-source"
git -C "$scratch/irina-source" checkout e71f37077f362889c8a3684a3f091e0ddda35e01
python3 tools/elo/build_irina_reference.py --source "$scratch/irina-source" \
  --output "$scratch/irina-seeded"
python3 tools/elo/novice_ladder.py --engine "$C60" --irina "$scratch/irina-seeded" \
  --irina-book "$scratch/irina-source/irina.bin" --offset 36 --pairs 39 \
  --output "$scratch/novice-holdout.json"
```

Add `--model "$scratch/C60-model.json"` to use the full, independently measured board calibration. Without a model, the runner requests a ceiling of 4,096 nodes and the production CPU policy applies each level's static horizon. The held-out 39 pairs per level are disjoint from the 36 opening pairs reserved for choosing the CPU settings. The test-only Irina build seeds both personality choices and transposition keys from the opening. Add `--verify-static-against "$CONTROL"` to compare every Litch move, score, depth and node count against a second build on the identical board. The host benchmark launches Irina as an external UCI process. [Irina source](https://github.com/lukasmonk/irina/tree/e71f37077f362889c8a3684a3f091e0ddda35e01)
