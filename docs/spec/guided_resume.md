# Guided position resume and artwork suspension (v1)

The normal firmware provider is `GamePersistenceCoordinator`. Its transport is
an additive native ConnectionSession domain, available only to an authenticated
owner. An older app need not understand the new State; an older board rejects
Ordered probe 29 and never receives a console-based fallback.

A resumed position is a **new branch**, with a new game ID, revision 1 and ply 0.
The source archive is immutable and remains in the app. Six FEN fields, side to
move, castling rights, en passant and a completed Duck turn's separate square are
preserved. Prior repetitions and the old Undo prefix are not invented. Source
ply/provenance remain in the app. The archive gate must acknowledge the prior
current line before replacement; ArchiveRequired never means discard it.

FEN counters use the existing codec's full uint32 range: halfmove 0–4294967295,
fullmove 1–4294967295. Continuation saturates at that maximum rather than wrapping.
The imported root and retained journal own those counters even when the engine
normalizes its FEN text or the bounded Undo history rolls forward.

An archive position cannot represent a pending Duck half-turn. Suspending the
current game for artwork instead retains the actual coordinator, interaction,
CPU guidance, Duck half-turn and clock owners; it does not replace them with FEN.

## Wire

Object `0x46` uses the existing v1 fragment framing: version byte 1, flags bit 0
Begin/bit 1 End, then a little-endian uint16 total length on Begin, then bytes.
The total is exactly 85 bytes. Minimum-MTU fragmentation is supported. A valid
complete Object is semantically processed before its native credit is retired;
a refusal is reflected in State rather than an unbounded Object retry.

| Offset | Bytes | Meaning |
| --- | --- | --- |
| 0 | 1 | Version 1 |
| 1 | 1 | Variant: Classic 1, Duck 2 |
| 2 | 1 | Explicit new timer preset 0–6 (0 off) |
| 3 | 4 | Nonzero request ID |
| 7 | 16 | Expected current board game ID |
| 23 | 8 | Expected current line revision |
| 31 | 2 | Source ply, 0–4096 |
| 33 | 43 | Existing GameHistory Position codec |
| 76 | 4 | White milliseconds, or zero |
| 80 | 4 | Black milliseconds, or zero |
| 84 | 1 | Bit 0: actual archived clock balances present; other bits zero |

Actual balances require Classic, a nonzero timer preset and positive balances.
Otherwise both balances must be zero and the app explicitly chooses a new clock
or no clock. Board/partial/Duck archives do not have historical clock balances.

Ordered opcode 29 has six body bytes: request uint32, operation byte, flags byte.
Operations: 0 Probe (no mutation), 1 BeginSetup, 2 Commit, 3 Cancel,
4 SuspendToCraft, 5 ReturnFromCraft, 6 ConfirmReturn, 7 DiscardHeldGame.
Probe with bit 0 set checks automatic placement support without changing State.
A successful Ordered acknowledgement advertises support. Probe with flags
4 independently advertises guided Craft's clear-before-brush admission and
the occupied clear prompt in artwork State 1. Probe values cannot be combined.
An older board
rejects the flagged probe and still accepts the original unflagged probe.
BeginSetup with bit 0 set authorizes replacing the current game when the
target squares are occupied and settled. BeginSetup with zero flags retains
the older app's final Commit, whose bit 0 confirms the types and colors.
ConfirmReturn with bit 0 remains available to older clients.
Probe with flags 2 advertises current-placement New game support without
checking a hold or changing State. Flags 3 are reserved on Probe. Clients
negotiate flags 2 before checking admission. An older board rejects the probe
as Malformed. For DiscardHeldGame, zero flags checks support or
the receipt for the specified hold. Bit 0 confirms the user's explicit choice
to abandon that held game on an empty board. Value 2 checks admission at
the current settled placement in Reconcile or Setup. Value 3 confirms that
choice for the same hold. Both require archive admission for the current
line. Earlier boards reject values 2 and 3 as Malformed. Remaining bits are
reserved.

State 47 has ten body bytes: request uint32, phase, reason, flags, variant,
source/current ply uint16. Phases: 0 Idle, 1 Prepared, 2 Setup, 3 Committed,
4 Reconcile, 5 Craft, 6 Saving. Reasons: 0 None, 1 Invalid, 2 Busy, 3 Stale,
4 ArchiveRequired, 5 Storage, 6 Mismatch, 7 IdentityRequired, 8 Unsupported.
Flags: bit 0 settled matching occupancy; bit 1 final app confirmation
needed for a legacy Setup; bit 2 pre-root history unknown; bit 3 archived balances supplied;
bit 4 Craft active within the transaction. State is retained and republished on
reconnect. Runtime packet epoch/owner checks remain in the native envelope.

## Lifecycle and interruption

Upload produces Prepared without pausing or changing the current game. A
separate explicit BeginSetup checks the current game/revision again, quiesces
search, pauses the clock, and places physical input under a modal hold. The
original game and interaction stay in their existing owners. The app must wait
through Saving for Setup before asking the user to arrange pieces. Guided Hall
observations update occupancy and correction lighting but cannot commit moves.

After an authorized automatic BeginSetup, the board requests a fresh Hall
scan when the target settles, including when the pieces were already in place.
Hall sensors measure occupancy. The target provides piece types and colors.
The board rechecks replacement admission, imports the branch, and remains held in Saving
until the exact saved-document receipt arrives. Save queue acceptance is not a
durability receipt. Failed snapshot composition never publishes a new terminal
marker with the previous game. A post-application failure remains held and
retryable in Saving; it is not reported as rollback to the old game. A later
older receipt cannot overwrite acknowledgement of a newer saved generation.
Generation exhaustion refuses replacement before changing the game.

Cancel Prepared returns to Idle. Cancel Setup retains the original game in
Reconcile. Empty target squares show the expected player's color on their
side lights, or yellow for the Duck. Placing a piece lights its center in
that color and restores the square's normal background. Extra pieces use
the ordinary opening setup's correction guidance.

The same game resumes automatically when a healthy, fresh Hall scan
matches the settled target and storage acknowledges the return. If a piece
is lifted during the write, the board waits for placement to settle again.
Opening setup and restored positions use the same placement check and play
the same setup-complete animation once. The original turn, history and clock
resume automatically. Older apps can still send ConfirmReturn for the same
request after completion.
Cancel in Idle retires that request ID, preventing a late completed upload of
that ID from preparing another target. Terminal commit and Craft request replay
cannot create another branch or reenter artwork. Native stream deduplication
continues to bind exact bytes and outcomes.

SuspendToCraft from Idle uses a fresh ID and freezes the existing game.
SuspendToCraft from Setup or Reconcile uses the same ID and retains the target.
Craft requests a fresh Hall scan. Until an empty board is observed, every
occupied square remains blocked from painting, including pieces moved while
clearing. ConnectionSession artwork State 1 byte 4 bit 6 indicates that the
first scan is pending. Once it arrives, bit 5 indicates that pieces still
need to be removed. State 23 reports the current Hall mask from
the active input owner. Once cleared, the next placement paints normally.
Revisiting Craft after placing and removing pieces uses the current Hall
mask and the same artwork.
ReturnFromCraft, including a local exit, returns to that Setup or Reconcile;
ordinary chess is still held. A different target cannot silently replace an
active setup/Craft transaction. Explicitly return and finish reconciliation first.

The compact durable hold marker references the current saved game. On cold
restart, an unfinished setup or Craft session returns to held reconciliation of
that game; the uncommitted target is deliberately discarded. A previously saved
active canvas cannot take input ownership over this recovery. Artwork content
continues through its existing store. A completed commit restores the new game.
No duplicate full-game snapshot or second engine workspace is allocated.

For DiscardHeldGame with flags 0 or 1, Reconcile requires this hold's ID
and confirmation requires a settled empty board. With flags 2 or 3, Setup
and Reconcile can also retain a partially occupied board. Confirmation
captures the current settled mask and requires a new matching Hall scan.
A changed mask leaves the original target and game held. A same-end
X+Circle hold for two seconds on an occupied placement uses the same
confirmation. The occupancy must stay unchanged throughout the hold.
On an empty board a 1.5-second hold and release toggles artwork after a
fresh empty Hall scan. A live or completed game is suspended first. An
existing held placement keeps its original request and return target.
Physical exit from the editor requires lifting every brush. The app can
still send its existing Exit command with pieces down. Both buttons must
be released before that end can start a new-game gesture.
The board commits the ordinary fresh
game and the terminal receipt for this hold together. Saving keeps chess
held. An interrupted write restores the previous hold on boot, while a
committed write restores the new game and the same receipt. Repeating
confirmation for that receipt never creates another game. After Idle, use the
zero-flags check to distinguish discard from an ordinary return, then wait
for fresh empty Setup before requesting the usual artwork Enter. Older
firmware rejects operation 7 as Malformed. Its existing return and artwork
operations retain the game.

Physical firmware behavior still requires a separately authorized hardware
qualification; native/virtual tests do not establish optical or radio timing.
