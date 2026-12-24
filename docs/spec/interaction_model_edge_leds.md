# Board controls and edge LEDs

Each player has a direction pad and two face buttons. The firmware maps the physical ends of the board to the players after placement or a board rotation. For inputs, menu navigation and what each light means during play, see the [board controls guide](../controls_and_menu.md). For pin assignments and the V3.31 perimeter and button LEDs, see the [controls map](../hardware/controls.md) and [LED topology](../hardware/led_topology.md).

Firmware menu options and wraparound selection are defined in the [menu controller](../../include/modules/menu_controller.hpp).

## Move and capture guidance

The mover's perimeter animation remains visible through ordinary handling and settling. When the acknowledged turn changes sides, the outgoing motion fades down as the incoming player's motion rises over 280 ms. Both retain their own color, orientation and motion phase during the handoff. When the computer chooses a move, its source and destination light immediately and reach full brightness over 260 ms. Its perimeter motion settles over 240 ms into four steady lights at the computer’s end. Lifting the indicated piece starts a 180 ms fade on the marker and the source rail. The fitted direction pad’s two seat lights follow the same handoff. Selecting **None** for the turn animation keeps the perimeter dark.

The destination’s outer lights stay visible while the computer’s piece is placed. Over 200 ms they take on the mover’s piece color, then fade into the board over 360 ms. Once the board has confirmed the move, the next player can lift a piece immediately. The light transition continues while they play.

On a V3.3 board, a horizontal sweep enters an empty square on the near side LED, passes through the two inward-facing LEDs, then exits on the far side LED. A vertical sweep uses the top and bottom LEDs with the two side LEDs between them. A diagonal crosses from its incoming pair to its outgoing pair. At a bend, light passes directly between the edges that meet at the turn. Each group holds at its peak. The crossfade takes the middle half of the interval between peaks, and the surrounding glow is at most one eighth of the moving head. Travel takes 480 ms per step, with a 900 ms minimum, followed by a 240 ms hold at the destination. The board rotates the entire path and each square’s emitters together.

A knight uses the clearer of the two L-shaped paths and takes its long leg first when equally clear. It can split the long leg around the short step when that passes fewer occupied squares. The Duck follows a direct line when clear and can take a short route around a piece. A rook, bishop, queen, pawn or king follows the line of its actual move. When an intervening piece is unavoidable, its inward LEDs keep the piece or pickup indication and its outward LEDs carry the passing light. A capture victim keeps its removal cue. A legal square regains its ordinary indication as the sweep passes. Minimal Animations uses steady guidance.

In Duck chess, a manual Hint or Coaching shows the piece move first. The occupied Duck keeps its ordinary yellow piece lights while the player moves the chess piece. When the board accepts the chess move and asks for the Duck, its yellow route starts at the Duck and shows the suggested landing. This order also applies to captures and to steady guidance in Minimal Animations.

On the captured piece’s square, each 1,200 ms cycle starts with both inward LEDs at the piece’s full configured color. They fade to black over 100 ms and stay off for the rest of the cycle. The outer lights stay off during the fade and for another 20 ms. They flash bright amber together from 120 to 240 ms and from 360 to 480 ms, staying dim amber between the flashes and until the next cycle. Each bright flash requests 1.5 times the ordinary emitter brightness, subject to available current and the output ceiling.

The piece to move keeps its longer pickup blink, on for 600 ms in each 800 ms cycle. With Minimal Animations, the captured piece’s outer lights stay orange and its inward lights stay steady in the piece’s color. The removal cue ends as soon as the captured piece is lifted. Once the capturing piece lands, its square shows the mover’s settling cue. In en passant the captured pawn and the landing occupy different squares, and each has its own cue.

If a player lifts the opposing piece first, each legal capturer takes a turn showing its path. The inward LEDs on the vacated square stay dark. An en passant path ends on the pawn's actual landing square. Returning the opposing piece cancels the paths. Lifting a legal capturer selects its landing. With Minimal Animations the available capturers stay marked until the player chooses one.

## Returning pieces for a new game

When the setup cue is active, all 32 starting squares use the same player colors and orientation as a new game. The outer lights on the starting rows stay dimmer than the missing-piece markers in the middle. On a newly occupied starting square, the piece lights breathe gently about half a cycle out of phase with the green X and Circle lights. Minimal Animations keeps these cues steady.

Undo takes priority over setup guidance. Pressing X alone leaves the green buttons at their normal brightness until Undo takes over. Pressing Circle during setup guidance briefly brightens both buttons. Moving a piece back during Undo keeps the return instructions visible. Holding X and Circle at the same end still requests New Game after one second during setup guidance or about two seconds during ordinary play. A manual hold takes priority over the automatic countdown. Releasing either button early cancels the hold.

Picking up opposing pieces while putting them away can look like the start of a capture. If all pieces return to the starting rows and a previously empty home square is filled, an unfinished ordinary capture no longer blocks the countdown. Partial setups keep their normal capture guidance.

During new-game guidance, a live change to all 32 starting squares occupied and all other squares empty starts a one-second hold. Over the following second, the X and Circle pairs pulse bright green twice in sync while green fills the perimeter clockwise. Each light stays on as the leading edge moves past it. Minimal Animations shows steady green instead. At the end, a fresh matching scan requests New Game once. Any intervening lift cancels the sequence, and a new return starts from zero.

After the reset succeeds, the full ring and both button pairs stay green for 500 ms, then fade into the normal game lights over 250 ms. This replaces the ordinary setup-complete sweep. The first pickup immediately gives control to the new game, even during the hold or fade.

On boot or wake, a full starting layout that differs from a saved game with accepted moves requests a fresh sensor scan. The countdown starts only after the startup display finishes and a fresh scan confirms the full layout under the same guidance rules. A matching saved position, a partial setup, an ordinary legal move, Undo, and guided restoration of a saved game do not authorize this reset. A new game uses the same game identity and clock initialization rules as the manual request. The board can start without a phone.
