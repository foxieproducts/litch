"""Focused offline checks. Set DUCK_COACH_DRIVER to the built driver path."""

import json
import os
import subprocess
import unittest


@unittest.skipUnless(os.environ.get("DUCK_COACH_DRIVER"), "set DUCK_COACH_DRIVER")
class DuckCoachDriverTest(unittest.TestCase):
    def test_persistent_cold_snapshots_and_visibility_floor(self):
        opening = "d4 rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
        terminal = "d4 4k3/4Q3/8/8/8/8/8/K7 w - - 0 1"
        requests = [f"1 {opening}", f"650 {opening}", f"650 {terminal}",
                    f"650 {terminal}", "bad input"]
        process = subprocess.run([os.environ["DUCK_COACH_DRIVER"]],
                                 input="\n".join(requests) + "\n", text=True,
                                 capture_output=True, check=True)
        rows = [json.loads(line) for line in process.stdout.splitlines()]
        self.assertEqual(len(rows), len(requests))
        self.assertEqual(rows[0]["error"], "no_scored_publication_before_cutoff")
        self.assertRegex(rows[1]["move"], r"^[a-h][1-8][a-h][1-8][qrbn]?$")
        self.assertRegex(rows[1]["duck"], r"^[a-h][1-8]$")
        for row in rows[1:4]:
            self.assertLessEqual(499000, row["published_us"])
            self.assertLessEqual(row["published_us"], 650000)
            self.assertGreaterEqual(row["first_firmware_ms"], 500)
            self.assertGreaterEqual(row["published_firmware_ms"], 500)
            self.assertGreaterEqual(row["elapsed_us"], row["published_us"])
            self.assertGreater(row["depth"], 0)
        for row in rows[2:4]:
            self.assertEqual((row["move"], row["duck"], row["captured_king"]), ("e7e8", "-", True))
        self.assertEqual(rows[4]["error"], "invalid_input")

    def test_previous_move_can_be_blocked_by_current_duck(self):
        fen = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
        requests = [f"650 c3 {fen} prev=b1c3", f"650 c3 {fen} prev=e2e4",
                    f"650 c3 {fen} prev=b1c3 extra"]
        process = subprocess.run([os.environ["DUCK_COACH_DRIVER"]],
                                 input="\n".join(requests) + "\n", text=True,
                                 capture_output=True, check=True)
        rows = [json.loads(line) for line in process.stdout.splitlines()]
        self.assertEqual(rows[0]["repeated_move"], "b1c3")
        self.assertEqual(rows[1]["error"], "invalid_previous_move")
        self.assertEqual(rows[2]["error"], "invalid_input")


if __name__ == "__main__":
    unittest.main()
