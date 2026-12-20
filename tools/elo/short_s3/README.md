# Five-second Hint and nine-second CPU on the development S3

This optional experiment uses the qualified PIE worker, historical six positions and saved-game admission guard. `probe.patch` holds the exact instrumentation used for this measurement. It applies to firmware `32f353b201469b1a78906a09d8b589a6ebdc71f1`, which pins Litch-Max `25c87bb57226b13ae3d5e205f980ccbe1eb419f0`. Build in a temporary checkout with the normal pinned ESP32 tools and libraries.

```sh
study_dir=$(mktemp -d)
git clone --local . "$study_dir/firmware"
git -C "$study_dir/firmware" checkout --detach 32f353b201469b1a78906a09d8b589a6ebdc71f1
git -C "$study_dir/firmware" -c protocol.file.allow=always \
  -c submodule.lib/litch-max.url="$PWD/lib/litch-max" submodule update --init -- lib/litch-max
git -C "$study_dir/firmware" apply "$PWD/tools/elo/short_s3/probe.patch"
python3 "$study_dir/firmware/tools/pio/verify_litch_max.py" "$study_dir/firmware" \
  --source-sha 32f353b201469b1a78906a09d8b589a6ebdc71f1
pio run -d "$study_dir/firmware" -e litch-esp32s3-rust-mate-pie
```

Use the project's exact-device app-only development flash procedure. Supply the rebuilt binary to the reader for runtime digest verification. This diagnostic image holds automatic Hint in RAM on initial boot. `game bench resumehint` releases it once for that boot. To observe an actual human turn, connect the admitted companion before releasing the hold, capture Home assistance transitions, and read `game hint stats` and `game bench shortstatus` after the worker retires. The latter retains board-clock data at request plus 5,000 ms, including the last candidate accepted by the real Hint coordinator. Firmware diagnostics project FEN counters as `0 1`. Use the actual reversible clock from retained history in the host replay.

Run the reader from the checkout containing these tools. Set `app` to the exact development `.bin`, `port` and `serial` to the designated board, `hint_uci` to the corresponding cold-Hint replay executable, and `cpu_uci` to the matching finite C2 60-second-profile executable. Preserve results in temporary storage.

```sh
python3 tools/elo/short_s3/capture.py hint5 --port "$port" --device "$serial" \
  --firmware "$app" --uci "$hint_uci" --output "$study_dir/hint5.json"
python3 tools/elo/short_s3/capture.py cpu9 --port "$port" --device "$serial" \
  --firmware "$app" --uci "$cpu_uci" --output "$study_dir/cpu9.json"
```

Both fixtures use the ordinary `StartThink` and `PollClassicThinkProgress` search with a copied immutable root. Fixture admission prepares an independent legal-move list while the board keeps the player's real position. Each search starts cold, with the known historical halfmove clock, an empty opening prefix and no retained candidate or ponder floor.

The Hint fixture uses seed 1, continuous analysis, a 90,000 ms window and the normal 500 ms publication floor. The device timestamps completed roots, eligible publications and the latest scored move consumed by a stable, requested-Hint simulation. Only a genuine saved-game Home capture observes delivery to the player. The search emits work updates every 64 nodes and at completed roots. `cutoff.before_nodes` and `cutoff.after_nodes` bracket 5,000 ms on the board. A naturally exhausted search has the exact final work at the cutoff and an empty upper sample. In the other positions the instrument requests cancellation around 5,200 ms. `final` records that later stopping work and the total stack-limited leaf count. A fixed-work host replay gives the guard count at either endpoint.

The CPU fixture uses seed 5 and a 9,000 ms ceiling from admission. It runs the production Level 11 legal move selector after the worker becomes quiescent. `final.final_compute_move` and `cutoff.played_move` record the searched and selected move. The stored promotion suffix belongs to engine UCI. The physical Hint presentation carries source and destination squares. Both fixtures leave the player's move queue and persisted position under the live game coordinator.

The physical work model uses the minimum across cases 1, 2, 3 and 6. Use the lower work endpoint for the five-second Hint. Certify each endpoint against the frozen host UCI before running paired games. The historical short-study receipt and companion commands are documented in the [engine calibration guide](../README.md).
