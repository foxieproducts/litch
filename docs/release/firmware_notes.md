## 1.0.8

- Lift or place a piece to wake supported boards. Piece wake is on by default. Return all 32 pieces to their starting squares and leave them in place for two seconds to start a new game. This also works after startup or wake. You can still hold X and Circle to start manually.

## 1.0.7

- Resolved minor visual display issues with placement effects, settling animations, and movement cues.

## 1.0.6

- Surprise, motherducker. Your skeletons went to chess school.
- Quick Setup stays facing you when you change board rotation or swap player ends.
- Hold X for one second to open Quick Setup while the board is asking you to swap the kings and queens.
- Classic Level 11 now thinks for up to 11 seconds per move on the board. In separate benchmarks, its estimated rating was about 500 Elo points higher than the original engine’s. A connected phone can do the same search faster.
- In Classic, Litch-Max 1.1.0 can spot a draw by threefold repetition and use it to escape a loss. Levels 1–10 reply quickly, with gentler play at the early levels. Hint and Coaching use the new engine on the board. Thank you to Jan Blaha and the ESP32 Rust Chess project for the trained network and search behind this upgrade.
- When you start putting pieces back, look for X and Circle pulsing green. Hold both at the same end until the green lights fill the edge of the board, about one second. During ordinary play, the same hold takes about two seconds.
- In Duck Chess, the computer is better at finishing rook endgames and avoiding repeated moves that lead nowhere.
- With the 1.0.6 companion app open and connected, your phone can calculate computer moves and prepare hints while you think in Classic and Duck. Tap Hint to see the current suggestion. The phone can refine it for up to five seconds. A small phone icon on Play marks a suggestion the board received from your phone. The board can also calculate moves on its own.
- The first visible chess pieces fade up at startup. As your move finishes, the lights ease toward the computer’s side. When it chooses a move, the thinking light settles into a steady marker. You can lift the indicated piece immediately. The destination stays lit as you put it down, and the next turn’s lights begin blending in.
- Choose **No settling** in the 1.0.6 app to accept a completed move as soon as the board confirms the pieces are stable. The default is two seconds.
- You now have one second by default to start taking back a just-finished move on the board. In **Setup → Game behavior → Assistance**, choose a window of 1–10 seconds or **Off**. With automatic takebacks off, tap X to undo during play.
- With the 1.0.6 companion app, choose a move in Game Review or paste a Classic FEN to start from that position on your Litch. The board lights guide you through placing and checking the pieces.
- Open Litchcraft during a game. If pieces are on the board, choose **Use app only** to leave them in place or remove them to paint on the board. An empty board opens your artwork directly. Choose **Play** to return to your game and follow the lights if you need to put pieces back.
- Firmware updates show elapsed time and can resume from a point the board verifies after a Bluetooth interruption. If repeated attempts make no progress, tap **Contact Support** in the app. When the board finishes writing the update, the perimeter glows green for half a second, then fades before the board restarts.
- On an empty board, hold X and Circle together at either end for about 1.5 seconds, then release to switch between Play and Litchcraft. Your game stays saved.
- The lights choose a clearer route for knights and the Duck. Each group of LEDs holds briefly as the movement crosses a square or turns a corner.
- When your pawn captures and promotes, you can lift the captured piece first and still see the square where your pawn should land.

## 1.0.5

- With Stored artwork selected, an empty board now plays your saved animation once at startup, then returns to Play or Litchcraft automatically.
- Light-square brightness now ranges from a faint glow at 1 to a brighter maximum at 8. Level 4 matches the previous default. The steps are easier to see in both White and Color, even with automatic brightness on.

## 1.0.4

- Pair another phone even when old Bluetooth addresses have filled the board’s memory. Clear Pairings and Factory Reset remove saved phone keys and addresses.
- Identify and Identify All return to the game display when the board numbers expire.
- Undo dims the board and highlights the piece to move back.
- Capture hints keep pulsing on the piece to remove when you request the same hint again.

## 1.0.3

- Improved movement animation cues.

## 1.0.2

Initial release

Play Classic or Duck Chess with a friend or against 11 computer levels. Lift a piece to see its legal moves light up. Ask for a hint, take back a move, or play with the built-in chess clock.

Use the Foxie Litch app to review saved games, adjust the board lights, and display your own Litchcraft artwork and animations.
