# Portable chess worker for connected boards

`litch_hint` is a small C ABI over the pinned Litch-Max engine and the firmware's
shared policy headers. It supports Classic requests, Duck compound turns and
Duck placement. It does not own a board, BLE session, physical action, application
visibility, or the decision to reveal coaching. The board remains authoritative.

A handle owns one persistent background thread, one fixed search workspace, a
single replaceable pending request and one value-result mailbox. `submit` copies
its inputs; `poll` reads values; `stop` invalidates the result immediately and
lets the same worker unwind. A new request supersedes the old generation. No
search runs on a Flutter/UI caller, no callback crosses into Dart, and there is
no unbounded queue. Destroy after excluding other API calls, off the UI thread.

The public header defines fixed-width versioned layouts. Native request IDs must
increase for each handle; use an app-local 64-bit generation, not a reconnecting
board's potentially reset wire counter. Keep the board/session/position identity
outside the engine and check it again before returning any move. Stop on position
change, disconnection, backgrounding or loss of provider ownership.

## Search policy

The board supplies purpose, effective/selected level, quick profile, work limits,
seed, authoritative reversible clock, complete opening prefix where available,
and Duck phase/origin. `ResolveClassicSearchConfig` and
`SampleClassicNoviceMove` are the same headers used by firmware. Native compile
flags select its Rust NNUE/mate-threat/major-piece/reverse-futility/quick-level
policy. Both versions use one worker and the same embedded transposition table.

The legacy `litch_hint_submit` caps each request at 600ms including queue and
setup. The optional `litch_hint_submit_v2` entry uses the same request and
result structs. CPU can use up to 250ms. Hint and Coaching can use up to
5000ms with a caller-supplied publication minimum. V2 Classic Hint and
Coaching use a 16 KiB logical recursion allowance on the phone worker, up to
the existing 31-ply limit. CPU and v1 requests retain the embedded allowance.

With both 1.0.6 peers, the foreground app subscribes to settled human positions
and submits them to this worker before Hint is pressed. The board sends CPU
requests at the configured level and checks each returned move against the
physical position. A previous board with the v1 capability uses one-result
requests. Firmware without the engine capability uses its own search.

One submission retains scored completed roots, prefers Full over Preliminary,
and suppresses Seed results. Polling the same native request exposes those roots
after the publication floor. A naturally completed search can wait for the floor
without spending more nodes. The minimum begins at search invocation, after
Classic import and book lookup.

CPU requests publish only after native work completes. Their chosen novice move
and the scored analyzed root are distinct fields. A consumer must not attach the
analyzed score to a different sampled move. `NO_RESULT` leaves the board free
to select a local move. A timely, legal phone choice takes priority over the
board’s ponder cache. The board can reuse a qualified ponder result when it
falls back to local play. Pure FEN parsing/import avoids the retained global
ClassicGame lane.

For a Classic Level 11 computer move, firmware 1.0.6 requests up to 67,759 nodes
and 16 plies. The phone uses those limits and the existing 250 ms CPU deadline.
A search that finishes naturally can return early. If the phone runs out of time
before completing the requested work, it reports no result so the board can take
over. The five-second Hint and Coaching path is separate.

Duck compound results include the complete chess move and Duck destination;
king capture explicitly has no Duck placement. Placement-only results have no
chess move or invented evaluation. The after-chess FEN has already advanced the
side to move, matching the production placement API. Squares use `a8=0` through
`h1=63`, with 255 absent. All returned decisions still require board validation.

FEN counters are storage metadata; the separate halfmove field is authoritative,
with 65535 explicitly unknown. A complete standard-start prefix can order an
opening-book move after the engine verifies it. It does not provide pre-root
repetition history: the current search API has no such input, and results state
that limitation. Classic raw scores, mate plies and Duck pawn1000 values retain
separate kinds and perspectives.

## Play responsiveness during phone search

A signed Flutter harness on an iPhone 11 Pro Max ran the 1.0.6 Play screen,
board widget and native search worker at 60 Hz. Each condition had three
five-second blocks with the same animation and 28 injected Flutter taps per
block. All 252 taps produced a frame that painted the selected square.

| Native workload | Tap to paint, p95 | Tap to paint, maximum | Flutter build, p95 | Raster, p95 |
| --- | ---: | ---: | ---: | ---: |
| Idle | 20.54 ms | 21.33 ms | 4.52 ms | 5.07 ms |
| Repeated 250 ms CPU searches | 16.71 ms | 17.63 ms | 0.99 ms | 1.42 ms |
| Five-second Hint | 17.13 ms | 17.52 ms | 0.99 ms | 1.09 ms |

The longest of 2,690 consecutive in-block frame intervals was 16.82 ms.
The worker completed 57 CPU searches with a median of 252.3 ms. Each of the
three Hints published a first update within 253 ms and finished within
5,003 ms. Both search conditions stayed under 18 ms from tap dispatch to
selection paint. Physical touch, display scanout and Bluetooth delivery to the
board need separate measurements.

## 250 ms Classic CPU on iPhone 11 Pro Max

Two earlier native builds played Stockfish 17.1 on the same iPhone 11 Pro Max.
Each engine had 250 ms per move. Litch used its Level 11 CPU policy and the
embedded search table. Stockfish used its nominal 2800 setting, one thread
and 16 MiB of hash. The research build seeded Stockfish’s limited-strength
random choice per game to make the replay reproducible and kept the upstream
selection formula. Stockfish retained its table between moves in a game.
Litch used its ordinary opening-prefix policy. Each build played the same
six openings with both colors.

| Litch-Max revision | Litch wins | Draws | Losses | Score |
| --- | ---: | ---: | ---: | ---: |
| `237816ca` | 3 | 2 | 7 | 4/12 |
| `aab97910` | 1 | 2 | 9 | 2/12 |

Stockfish reported reaching its depth-11 selection point on 699 of 702 turns
in the first match and all 803 in the second. Both Litch builds used the
embedded CPU recursion budget. These small samples describe the 250 ms CPU
player in those revisions. The five-second Hint has a separate search policy
and separate measurements below.

## Five-second Classic Hint on iPhone 11 Pro Max

In the 120-position comparison, Litch-Max and unrestricted Stockfish 19 each
had five seconds on the same phone. They chose the same final move 67 times.
A separate referee put their moves within half a percentage point of expected
score on 113 positions. Litch used a 5,120-byte table and Stockfish used
16 MiB. [Full results and search conditions](../../../docs/release/litch_firmware_1.0.6.md#five-second-classic-hints-on-an-iphone-11-pro-max)

### Earlier 30-position referee study

An iOS harness ran the production v2 Manual Hint on an iPhone 11 Pro Max.
It recorded the first scored hint, the hint at one second and the final hint
from the same request. The first hint was available within 300 ms on all 30
positions. Six positions came from existing benchmark and tactical cases. The
other 24 included six each from the opening, middlegame, late middlegame and
endgame. The positions had 2–46 legal moves each.

Stockfish 19 searched each position independently with one thread, 16 MiB hash
and its strength limiter off. For move scoring, a separate cleared search
included every phone choice, Stockfish's first choice and both nominal 2800
reference moves. Scores came from the deepest completed iteration where every
candidate had a score with both UCI bound flags clear. Expected score
counts a win as one point and a draw as half a point, from the side to move.
The same comparison can be repeated with recorded moves and a Stockfish UCI
binary. [Position referee](../../../tools/elo/README.md#referee-recorded-positions)

| Stockfish search budget per position | First hint matched | One-second hint matched | Five-second hint matched | Final hint within 1 percentage point of Stockfish's choice | Within 5 points |
| --- | ---: | ---: | ---: | ---: | ---: |
| 500,000 nodes | 15/30 | 21/30 | 20/30 | 28/30 | 29/30 |
| 2 million nodes | 14/30 | 20/30 | 19/30 | 27/30 | 29/30 |

At 10 million nodes, unrestricted Stockfish chose the five-second iPhone move
on 20 of the 30 positions. Its own first choice changed on five positions
compared with the 500,000-node search.

At 2 million nodes, thinking beyond the first hint improved expected score in
four positions and tied in 26. The largest improvement came when the phone
changed `5.c4` to `5.d4`, gaining 32.65 percentage points. The largest missed
opportunity was the exposed-queen position. Stockfish scored `17.b4` at 50%,
the phone's `17.Qe3` at 0.1%, and the board's independently recorded
five-second hint `17.Rac1` at 10.65%. On the other shared board position, the
Italian opening, both devices chose `d3`. [Board Hint measurements](../../../tools/elo/short_s3/README.md)

For the nominal 2800 comparison, Stockfish 19 selected a move twice per
position, with a fresh process and one second for each choice. Every search
reported depth 14 or greater, past the depth-11 selection point for that
setting. Against the mean of the two choices per position, the phone's final
hint scored higher on eight positions, equally on 19 and lower on three at
the 2-million-node grading budget. The mean difference was −0.58 percentage
points. Resampling the 30 position-level differences gave a 95% interval from
−4.6 to +2.1 points. These figures describe the selected positions. Playing
strength is measured separately with complete color-reversed games.
[Stockfish 19 strength control](https://github.com/official-stockfish/Stockfish/blob/sf_19/src/search.h#L227-L248)

### What the phone adds over a five-second board hint

The S3 Hint replay matched the board's displayed move at both recorded work
endpoints on all six calibration positions. The 30-position comparison then
used the conservative S3 allowance of 26,112 nodes per hint, the FEN's
reversible clock, seed 1 and an empty opening prefix on every position. The
phone moves came from the physical iPhone. The two exact-FEN board measurements
above agreed with the S3 model. [S3 Hint calibration](../../../tools/elo/short_s3/README.md)

At 2 million Stockfish nodes the phone matched the unrestricted first choice on
19/30 positions and the S3 model on 13/30. The recorded phone move matched the
modeled board move on 15/30. A common-depth comparison scored the phone higher
on four positions, equally on 24 and lower on two. The average phone gain was 1.93 percentage
points of expected game score, with a 95% position-bootstrap interval of −0.30
to +4.75. Its largest gain was `14.d4` in a middlegame where the board model
chose `14.Qg3` (30.3% versus 1.35%). The exposed-queen position favored the
board's `17.Rac1` by 10.55 points.

### Playing the five-second hint in complete games

A Mac replay of the iPhone search matched all 30 recorded final decisions,
depths and scores at equal work. A 2,994 ms host budget fitted to phone work
then matched the iPhone move on 14/14 held-out timed positions and completed
depth on 13/14. Median absolute node-count error was 5.98%, with a 90th
percentile of 10.21%.

This calibrated host player scored **4 wins, 4 draws and 4 losses** against
Stockfish 19 at nominal 2800 with one second per move, one thread and 64 MiB
hash. The six openings were played with colors reversed. Their mean scores
were 0%, 50%, 50%, 50%, 100% and 50%. The overall 50% score has a nominal
performance estimate of 2800. An exhaustive paired bootstrap over these six
openings gave a 95% interval of 25–75% (2609–2991 nominal). A conservative
finite-sample bound spans 0–100%. One nonforced Stockfish move ended exactly at
the depth-11 selection threshold. Excluding its entire opening pair left the
score at 50% across five pairs. All 12 games in this paragraph ran on the Mac.

## Build and checks

Use `-DLITCH_HINT_SHARED=ON` for a loadable Android library, otherwise the target
is static. Archives are emitted under `<build>/lib`; use a temporary build folder.
`-DLITCH_HINT_BUILD_TESTS=ON` enables lifecycle, cancellation, publication-floor,
CPU-policy and Duck-phase fixtures. The implementation uses C++17 and standard
threads; platform packaging is documented in `PACKAGING.md`. The shared module
and engine must use the same C++ runtime when linked into an application.
