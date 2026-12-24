# Using the board controls

Each end of a V3.3 or V3.31 board has four direction buttons, X and Circle. Controls at your end follow your player when you swap player ends. Open **About → Litch Manual** in the app for the illustrated guide.

## Play

| What you want to do | Board control |
| --- | --- |
| Show or hide a suggested move | Tap Circle on your turn. Follow the lights from the suggested piece to its destination. |
| Turn Coaching on or off for your side | Hold Circle for one second. With Coaching on, hints appear automatically on your turns. |
| Undo a move | Tap X and return the pieces to the squares the board lights. Tap X again while the guidance is active to cancel. |
| Open Quick Setup | Hold X for one second. Press Left or Right to choose an item, Up or Down to change it, and X to close. To close from Bluetooth without clearing, first select another item. The Bluetooth pairing-clear item closes as soon as clearing succeeds, while its brief success lights finish. The menu also closes after ten seconds of inactivity. |
| Start a new game | When X and Circle pulse green for setup, put all the pieces back in their starting positions. You can also hold X and Circle together at the same end for one second during setup guidance or about two seconds during ordinary play. |
| Adjust your player color | Press Up or Down at your end when no menu is open. |

During setup the board can mark the two starting king squares. Place the pieces in their starting positions. An unexpected occupied square gets its own correction cue. During Undo, the board dims and highlights the piece to move back. Follow the return-square lights. If the move captured a piece, return the mover first, then replace the captured piece where indicated.

The default takeback window is one second. Start returning your just-finished move within that window to undo it on the board. In the app, open **Setup → Game behavior → Assistance → Takeback grace period** to choose 1–10 seconds or **Off**. The X button also works when automatic takebacks are off.

When the board detects that you’re putting pieces back for a new game, X and Circle pulse green at both ends. Each player’s two starting rows light up in their color. As the buttons dim, the pieces you’ve put back gently brighten. The starting rows stay dimmer than the empty squares in the middle where the current game expects pieces.

Once all 32 starting squares are occupied and the middle is clear, leave the pieces in place for one second. X and Circle pulse bright green together twice at both ends as green fills the edge clockwise over the next second. Lifting a piece during either second stops the countdown. Putting it back starts the two seconds over.

The new game is ready as soon as the edge fills. The green lights stay on for half a second and then fade. You can make your first move right away. With Minimal Animations, the lights stay steady during the countdown.

To start a new game manually, hold X and Circle at the same end until the green lights fill the edge. Release either button early to cancel the hold. X alone still starts Undo, and Circle still works for Hint. Undo and restoring a saved position follow their own lights.

If you put all the pieces back while the board is off or asleep, the same countdown starts after the startup animation. If the pieces still match your saved game, you can keep playing it.

When a hint or computer move calls for a capture, look for a brief flash of the opposing piece’s color under that piece, followed by two amber flashes around it. This pattern repeats until you lift the captured piece. The longer blink shows which piece to move. With Minimal Animations, the outer lights stay orange and the piece keeps its steady color.

If you lift the opposing piece first, follow the moving lights from a friendly piece that can capture it. Returning the opposing piece cancels the choice. When your piece lands, its lights show it settling.

In Duck chess, follow the hint for your chess piece first. Once the board accepts that move, yellow lights show where to move the Duck.

In the app, **Setup → Confirm moves** defaults to **After 2 seconds**. Choose **No settling** to accept a completed placement as soon as the sensors confirm it. The board still plays your selected **Placement effect**, including on captures. Automatic Coaching and the lights showing which piece can make a capture wait until the previous move’s lights finish. This also applies when you place the computer’s piece. Captures still need the captured piece removed, castling needs both pieces in place, and a Duck turn ends when the Duck lands. **Confirm with Circle button** keeps its one-second confirmation after you press Circle.

Quick Setup lets you adjust the computer opponent, player ends, brightness, light-square lighting, board rotation and game clock. The clock pauses while the menu is open. See the [clock presets](spec/timer_semantics.md).

The menu stays facing the end where you opened it, even if you change board rotation or swap player ends. You can also hold X to open it during the king/queen swap cue. You can reverse the rotation until you lift the first king or queen. After that, finish the swap before changing orientation again.

When the board prompts for pairing, press **X and Circle** together at the same end within ten seconds. After the board accepts the press, app 1.0.4 allows up to forty seconds for the phone's pairing prompt and the board to save the pairing.

In the board list, **Identify** briefly lights a number on one board. **Identify All** shows the listed numbers on supported boards in turn. Each number clears after about three seconds. For paired boards running firmware 1.0.4, the four-character board ID matches across Android and iOS.

If your phone cannot connect, open **Connection help** while finding a board, while connecting, or when the app says it couldn’t confirm your Litch. First disconnect any other phone or tablet using that board. If trouble persists, forget the correct Foxie Litch board in your phone’s Bluetooth settings: on iPhone or iPad, choose **Settings → Bluetooth → ⓘ → Forget This Device**; on Samsung, choose **Settings → Connections → Bluetooth → gear → Unpair**. On other Android phones, look under **Connected devices** or **Bluetooth** and choose **Forget** or **Unpair** for your board. If the board is not listed, continue with its physical steps.

To clear saved phones on the board you control, enter Play, hold **X** for about one second, then use **Left/Right** to select **Bluetooth**. At the same end, hold **X and Circle** together for two seconds. Release both at the blue-and-orange animation, then wait for **three success flashes**. This removes all phones, tablets and other devices saved on that board. The game and other settings stay intact. Return to **Foxie Litch**, select the correct board and try connecting again in the app. The app never clears the board’s saved pairings automatically.

## Promotion

With **Promotion → Queen**, replace a pawn reaching the last rank with a queen. With **Promotion → Choose**, use Left and Right to cycle through Queen, Rook, Bishop and Knight. Press Circle to confirm the piece shown on the board.

## Litchcraft face controls

With firmware 1.0.6 and the board empty, hold X and Circle together at either end for about 1.5 seconds, then release to switch between Play and Litchcraft. You can do this during setup or a game. The board keeps your position. To switch back using the buttons, lift the brush and any remaining pieces first.

Either end edits the same artwork. Tap X to undo or Circle to redo. Hold X for one second to erase the displayed frame, then tap X to undo the erase if needed. Hold Circle for one second to switch between Paint and Erase. Up and Down adjust color. Left and Right open or step through the palette. Use the app for animation frames and playback.

With the 1.0.6 app and firmware, open **Litchcraft** during a game. If the clock is running, wait for the app to confirm it’s paused before removing any pieces. If the app can’t confirm the pause, try again or go back to **Play**. Choose **Use app only** to leave the pieces in place and return control to the board. The clock can resume. To paint on the board, remove the pieces when prompted. Choose **Play** and follow the lights to put each piece back. Lights in each player’s color mark missing pieces, and amber marks pieces to remove. Once the pieces settle on their squares, the board plays its setup-complete sweep and resumes the same turn. To keep editing before placement is complete, open **Litchcraft** again and remove any pieces you have placed.

To start over during return placement, choose **New game** in Play and confirm. Once you have placed a piece, you can also start over by holding X and Circle together at the same end for about two seconds. If you just used X and Circle to leave the editor, release both buttons before starting the new hold. On earlier firmware that asks for confirmation to resume play, check the pieces, hold Circle alone at either end for 1.5 seconds and release when the green check appears.

## Sleep

On V3 and V3.3/V3.31 boards, lifting or placing a piece wakes the board by
default. In **Setup → Advanced Settings → Hardware**, you can turn **Wake on
piece movement** and **Wake on board movement** on or off independently.
Each uses a little more power while the board sleeps. Turn both off to save
the most power.

Choose **Connected → Sleep** in the app. Wait for the board to save and go dark. Press any direction button to wake it and release the button as the board restarts. Settings and the saved game reload on wake. See the [control map](hardware/controls.md#sleep--wake-behavior) for other wake inputs by revision.

## Boot recovery

If the board starts with a repeating perimeter pattern and gameplay is unavailable, open **Setup** in the app to see the board health and recovery options. To retry a boot while keeping settings and saved games, hold Circle alone for about 1.5 seconds. If the problem returns, use **Contact Support** and include the pattern you saw.

A recovery reset deletes personal settings, game data and phone pairings. It retains readable board identity, validated hardware-test evidence, calibration and power-protection state. To choose that reset while already in boot recovery, hold X and Circle together at the same end for five seconds and keep holding through the final two-second confirmation. Release either button before completion to cancel. Bluetooth cleanup resumes after a power interruption before a new phone can pair. For firmware installation, see [USB installation and recovery](release/ci_foundation.md#usb-installation-and-recovery).

## Hardware test mode

Newly assembled V3.3 and V3.31 boards enter the built-in inspection at first startup. Holding Up during power-on requests another inspection. The [blank-board programming guide](release/factory_programming.md#functional-test) explains the lights, controls, sensors and wireless check.
