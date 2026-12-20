# Six additional fixed-work S3 positions

Panel `2026-11-28-v1` was frozen before search measurements. Cases 1–6 are a separate diagnostic image's local IDs. The historical Elo calibration uses its own six named roots. The comparison receipt has a distinct schema and cannot be supplied as an Elo work model.

| ID | Position and independent selection criterion |
| --- | --- |
| 1 | Black faces the color-reversed finite-mate regression. The rules-only mate proof distinguishes the defenses ...Qf8 and ...Nxd5 from the losing ...Rf8 line with White's quiet threat. The separate strength regression uses 225,000 and 300,000 nodes. |
| 2 | White to move in Kiwipete, with 48 legal moves and all four castling rights. |
| 3 | Black is checked by the pawn that just played d2–d4. Its only legal evasion is e4xd3 en passant. |
| 4 | White's c7–c8=Q stalemates. The rook underpromotion preserves a forced win. |
| 5 | Black has exactly two king moves in KPK. Both reach the 100-halfmove draw threshold. |
| 6 | White to move in the Queen's Gambit Declined after 1.d4 d5 2.c4 e6 3.Nc3 Nf6 4.Bg5 Be7 5.e3 O-O 6.Nf3 h6 7.Bh4 b6 8.Bd3 Bb7 9.O-O Nbd7. The position has 42 legal moves. |

The native generator passes each six-field FEN through Litch-Max's FEN decoder and position importer. It transfers the reversible clock separately, as the firmware benchmark does. Both native and physical fixed-work runs use Level 11, seed 5, the production benchmark preflight, one worker and 65,536 nodes. A proven mate, exhausted depth or draw can end earlier. The native host uses its regular thread and monotonic clock.

Build from the firmware checkout that owns the candidate engine pin. Select the same deadline as the board. These flags match the 1.1 Rust-search/mate-threat firmware.

```sh
scratch=$(mktemp -d)
cmake -S tools/elo/diverse_s3 -B "$scratch/build" -DCMAKE_BUILD_TYPE=Release \
  -DLITCH_CLASSIC_NNUE=ON -DLITCH_CLASSIC_RUST_SEARCH=ON -DLITCH_CLASSIC_MATE_THREAT=ON \
  -DLITCH_CLASSIC_SEARCH_1_1=ON -DLITCH_CLASSIC_REVERSE_FUTILITY=ON \
  -DLITCH_CLASSIC_QUICK_LEVELS=ON -DLITCH_CLASSIC_LEVEL11_MS=60000
cmake --build "$scratch/build" --target diverse_s3_panel
"$scratch/build/diverse_s3_panel" host > "$scratch/host.json"
"$scratch/build/diverse_s3_panel" emit > "$scratch/engine_benchmark.cpp"
```

For an optional physical run, the board owner uses a separate temporary calibration checkout and the selected S3 backend. Substitute the emitted file only for `src/engine_benchmark.cpp` there. Preserve the usual submodule checks, build settings and normal calibration option `LITCH_S3_CALIBRATION=1`. The release and historical calibration builds keep their original roots.

Once that diagnostic image is installed on the development board, run the following from the matching source checkout with the board idle and its game clock stopped.

```sh
python3 tools/elo/diverse_s3/capture.py --port "$PORT" --device "$SERIAL" \
  --firmware "$DIAGNOSTIC_BIN" --firmware-source "$FIRMWARE_COMMIT" \
  --host "$scratch/build/diverse_s3_panel" --output "$scratch/comparison.json"
```

The collector verifies the installed image, boot continuity, saved-game fingerprint, root names, configured policy and node cap. It compares the scored move, score from the side to move, completed depth, charged nodes and stack-guard hits. Each board row includes request-to-final time and the worker's lifetime stack high-water mark. The separate cancellation of case 2 reports an upper bound that includes USB polling. Native wall time, physical board time and the node cap are reported independently. Each position gets one run. The maximum describes this six-position sample.

## Replaying the historical S3 work on a Mac

The companion executable links the firmware's original benchmark root table. For each recorded row, it restores the position and reversible clock and runs the normal worker at that row's exact final node count. This checks completed work and search output independently of either processor's wall time.

```sh
cmake --build "$scratch/build" --target historical_s3_replay
python3 tools/elo/replay_s3_panel.py --receipt "$BOARD_CAPTURE" \
  --replay "$scratch/build/historical_s3_replay" --uci "$FROZEN_MATCH_UCI" \
  --output "$scratch/per-row-comparison.json"
```

A named panel in the compact strength document can be selected with `--panel`. Its capture must include the scored root fields. The raw three-case 65,536-node qualification capture is also supported. The comparison uses the unchanged tournament executable twice. First a short legal history with a pawn move or capture establishes the benchmark's exact reversible clock. The seed advances to 5 and the FEN prefix suppresses opening-book history. These legal histories reproduce the relevant state of each benchmark setup. The other run imports the final FEN directly and reports the tournament's ordinary unknown-clock behavior as a control. The rules test checks legal moves, side, all pieces, castling rights, en passant and the resulting halfmove clock for each sequence. Fullmove numbering does not enter Classic search.

The report compares the normal worker's score, depth, move, charged nodes, root publication and recorded stack-guard hits. It also compares the tournament's searched move, depth, work and explicitly valid score. A novice-selected move and its score validity are recorded separately. A fixed-work match of these samples supports reproducing their searches. An equal-time tournament still uses the independently calibrated per-level node allowance and paired openings.
