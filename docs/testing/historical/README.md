# Correctness and verification: Litch and Litch-Max

Litch checks chess rules, game history and physical interactions at separate
layers. Litch-Max supplies Classic and Duck move generation; production firmware
owns gameplay, recovery and persistence; Virtual Litch connects that firmware to
simulated sensors and the real app. This corpus lets users inspect the evidence
and other board or engine makers reuse the same difficult positions and histories.

This local qualification covers the Litch firmware 1.0.6 candidate with the
Litch-Max 1.1.0 engine. Publication remains on hold.
[Recorded results and configuration](qualification.json) identify tested revisions;
[coverage](coverage.json) connects every research record to checks and limitations.

## What has been checked

| Layer | Executed evidence | What it establishes |
| --- | --- | --- |
| Litch-Max | 27 CTest suites passed | Engine regressions, including 37 new state and Duck metadata cases |
| Production firmware on host | 356 native suites passed (406 reported test cases) | Existing gameplay, persistence, protocol and interaction checks; includes 32 new historical journeys |
| Historical catalog, production search policy | 75/75 result rows passed | 62 rule scenarios and 13 native suites; required individual cases actually executed |
| Classic differential games | 1,000 games; 339,002 positions; 7,631,543 legal moves compared | Complete move-set agreement with the pinned independent reference |
| Duck differential games | 1,000 games; 118,428 positions | Move masks and transitions agree with the independent Duck model |
| App | 4,212 baseline bodies; 80 affected bodies across 11 files passed, none skipped | Broad integration baseline plus targeted checks of subsequent counter and attribution changes |

These are different units, not numbers to add together. That historical campaign
added 131 engine/rules/firmware scenario IDs; aggregate suites include those cases.
Random games use seed `20261203`. The compact result record distinguishes the
baseline, production-policy gate and subsequent app validation. Host tests do
not measure real-board latency or prove every possible chess position correct.
Subsequent Duck-hint and Classic-outcome regressions have separate inputs,
before/after results and tested revisions in the results file's `follow_up` entry.
That follow-up verifies all 358 current native suites and nine affected app tests.
The private-history probe checked 110 recorded turns in 440 ordinary visits and
440 visits with a prior chess hint; those histories are not distributed.

## Independent expectations and intentional rules

Classic comparisons use `python-chess==1.999` (`chess==1.11.2`), published perft
fixtures, replayed histories and the [FIDE Laws](https://handbook.fide.com/chapter/e012023).
Checks include complete legal move sets, check/mate/stalemate, resulting state,
make/unmake and illegal-move rejection without mutation. History and firmware
adjudication have their own assertions. Reference disagreements and malformed
source positions are retained and explained, rather than silently repaired.

Litch automatically applies threefold repetition and the 100-halfmove threshold.
FIDE normally makes threefold/50 moves claimable and fivefold/75 moves automatic.
New timeout and resignation results are draws when a conservative proof establishes
that the opponent cannot possibly mate. This differs from being unable to *force*
mate: two knights, for example, can still mate. Dead-position recognition includes
material proofs and a bounded proof for fixed pawn structures, not every possible
dead position. Completed historical results retain their recorded outcome.

Duck expectations combine the [inventor's rules](https://duckchess.com/),
[PyChess's description](https://www.pychess.org/variants/duck) and the independently
implemented oracle pinned by the source digest. The duck blocks paths, a turn has
piece and duck phases, kings can be captured, and orthodox check restrictions do
not apply. The immobile (“fowled”) side wins. Classic draw rules are not silently
assumed to apply to Duck.

Physical journeys vary capture order, castling order, illegal en passant,
intermediate sliding squares, interrupted duck placement, correction, Undo and
restoration. Existing suites also exercise ownership, clocks, assistance,
lighting, stale asynchronous results and app reconnection. Each coverage entry
states the actual assertions: engine legality alone does not verify a physical
journey. Sensors observe lifts and placements, so touch-move and hand use cannot
be enforced. Lift/return, Undo and rook-first castling remain supported. The clock
starts with the first legal pickup and pauses for correction, menus and physical
CPU execution; optional Hint and Coaching remain available. These are casual-play choices, not tournament certification.

## Research and corrections

The corpus records 89 distinct source URLs in 92 source entries, 71 unique
historical issues and one duplicate report, plus eight reference/control records.
Among the 71 issues, available reproduction evidence is exact for 15,
reconstructed for nine, generalized for 27 and incomplete for 20. These describe
source evidence, not 71 successfully reproduced failures. Forty-two search rounds
span board makers, libraries, engines and rules; boundaries and inaccessible
sources remain in the search logs. Historical reports do not establish another
product's current behavior or comparative reliability.

[ChessUp](chessup.json), [other boards](boards.json), [libraries](libraries.json)
and [rules/engine history](rules.json) retain source URLs, dates, versions,
original inputs, expected behavior and uncertainty. [The catalog](catalog.json)
separates exact input reuse from tested behavior: checking a tablebase report's
FEN for legal moves, for example, does not verify its distance-to-mate result.

The work exposed Duck en-passant and castling guards missing for inconsistent
custom metadata, and Classic counter errors on import and fresh-owner restore.
Corrections preserve the existing setup, persistence and gameplay contracts.
A related app attribution correction handles Home's projected counters while
preserving the exact request checksum contract. Root causes, before/after evidence
and commits are recorded in the results. Follow-up corrections cover Classic
timeout/resignation draws, provably closed pawn positions, and a missing human
Duck-placement hint after restoring an unfinished turn. Four save/restart cases
reproduced missing guidance that Undo/replay recovered; nine controlled background
search schedules retained guidance correctly. Private histories contained no
hint-event log, so they cannot establish the exact cause of the original incident.
Shared regressions use synthetic positions. Test-fixture and stale-binary errors
are recorded separately from product defects.

## Reproduce or contribute

From the repository root, use the dependencies and build flags in the
[QA runbook](../../../tools/qa/README.md) and [recorded configuration](qualification.json):

```sh
python3 tools/qa/historical_regressions.py --validate
python3 tools/qa/historical_regressions.py --case CLASSIC-CHESSUP-MATE-EP
python3 tools/qa/historical_regressions.py --build-native --require-complete
./litch test native --all
```

Validation checks metadata only. The complete invocation builds its native runner
and emits a JSON receipt binding source, corpus, references, configuration and
executed cases. Reusing an arbitrary binary with `--native-runner` is useful during
development but cannot pass the source-bound completeness gate. Missing,
unsupported and unverified checks are not passes. Keep raw logs/builds temporary;
batch relevant cases after related changes instead of repeatedly running everything.
The last command runs the current native suites, including the follow-up cases.

Other implementations can reuse the JSON FENs, histories, expected behavior and
case IDs with an adapter to their engine or board interface. The existing Classic
and Duck bridge interfaces show the required observations; this is not a generic
UCI runner. Color reversal exchanges colors and reflects ranks together with
side, castling and en-passant metadata; arbitrary rotations are not equivalent.

To add a case, preserve the primary source and unknown details, check duplicates,
establish expected behavior independently, and label reconstruction explicitly.
Add the smallest regression plus meaningful variants at an existing test seam;
update catalog, coverage and results. Keep tests with fixes and preserve evidence
that they failed before and passed afterward.

Real Hall-sensor behavior, radio timing, flash/power interruption, S3 latency,
memory and power impact require a later physical-board window. Private, deleted,
image-only and underspecified reports remain limited. The corpus is reproducible
evidence for its stated scope, not an exhaustive reliability guarantee.
