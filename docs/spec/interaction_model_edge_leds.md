# Board controls and edge LEDs

Each player has a direction pad and two face buttons. The firmware maps the physical ends of the board to the players after placement or a board rotation. For inputs, menu navigation and what each light means during play, see the [board controls guide](../controls_and_menu.md). For pin assignments and the V3.31 perimeter and button LEDs, see the [controls map](../hardware/controls.md) and [LED topology](../hardware/led_topology.md).

Firmware menu options and wraparound selection are defined in the [menu controller](../../include/modules/menu_controller.hpp).

## Move and capture guidance

The mover's perimeter animation remains visible through ordinary handling and settling. When the acknowledged turn changes sides, the outgoing motion fades down as the incoming player's motion rises over 280 ms. Both retain their own color, orientation and motion phase during the handoff. When the computer chooses a move, its source and destination light immediately and reach full brightness over 260 ms. Its perimeter motion settles over 240 ms into four steady lights at the computer’s end. Lifting the indicated piece starts a 180 ms fade on the marker and the source rail. The fitted direction pad’s two seat lights follow the same handoff. Selecting **None** for the turn animation keeps the perimeter dark.

The destination’s outer lights stay visible while the computer’s piece is placed. Over 200 ms they take on the mover’s piece color, then fade into the board over 360 ms. Once the board has confirmed the move, the next player can lift a piece immediately. The light transition continues while they play.

On a V3.3 board, a horizontal sweep enters an empty square on the near side LED, passes through the two inward-facing LEDs, then exits on the far side LED. A vertical sweep uses the top and bottom LEDs with the two side LEDs between them. A diagonal crosses from its incoming pair to its outgoing pair. At a bend, light passes directly between the edges that meet at the turn. Each group holds at its peak. The crossfade takes the middle half of the interval between peaks, and the surrounding glow is at most one eighth of the moving head. Travel takes 480 ms per step, with a 900 ms minimum, followed by a 240 ms hold at the destination. The board rotates the entire path and each square’s emitters together.

A knight uses the clearer of the two L-shaped paths and takes its long leg first when equally clear. It can split the long leg around the short step when that passes fewer occupied squares. The Duck follows a direct line when clear and can take a short route around a piece. A rook, bishop, queen, pawn or king follows the line of its actual move. When an intervening piece is unavoidable, its inward LEDs keep the piece or pickup indication and its outward LEDs carry the passing light. A capture victim keeps its removal cue. A legal square regains its ordinary indication as the sweep passes. Minimal Animations uses steady guidance.

In Duck chess, a manual Hint or Coaching shows the piece move first. The occupied Duck keeps its ordinary yellow piece lights while the player moves the chess piece. When the board accepts the chess move and asks for the Duck, its yellow route starts at the Duck and shows the suggested landing. This order also applies to captures and to steady guidance in Minimal Animations.

For a shown capture, both outer lights on the opposing piece's square pulse amber together twice. Each pulse lasts 120 ms, with a 120 ms gap and an 840 ms pause after the second pulse. The rails stay dim amber between pulses. Each bright pulse requests 1.5 times the ordinary emitter brightness, subject to available current and the output ceiling.

Every 500 ms, both inward LEDs start at the captured piece’s full configured color, fade to zero over 250 ms and stay dark for the remaining 250 ms. This cycle runs alongside the amber flashes and follows the same brightness and current limits as ordinary pieces. Minimal Animations keeps the outer lights steady orange and the inward lights steady in the piece’s color. The removal cue ends as soon as the captured piece is lifted. Once the capturing piece lands, its square shows the mover's settling cue. In en passant the captured pawn and the landing occupy different squares, and each has its own cue.

If a player lifts the opposing piece first, each legal capturer takes a turn showing its path. The inward LEDs on the vacated square stay dark. An en passant path ends on the pawn's actual landing square. Returning the opposing piece cancels the paths. Lifting a legal capturer selects its landing. With Minimal Animations the available capturers stay marked until the player chooses one.

## Returning pieces for a new game

When the setup cue is active, all 32 starting squares use the same player colors and orientation as a new game. The outer lights on the starting rows stay dimmer than the missing-piece markers in the middle. On a newly occupied starting square, the piece lights breathe gently about half a cycle out of phase with the green X and Circle lights. Minimal Animations keeps these cues steady.

Undo takes priority over setup guidance. Pressing X alone leaves the green buttons at their normal brightness until Undo takes over. Pressing Circle during setup guidance briefly brightens both buttons. Moving a piece back during Undo keeps the return instructions visible. A new game requires a deliberate hold of X and Circle at the same end for one second during guided setup or about two seconds during ordinary play. Releasing either button early cancels the hold.
