"""Cutoff and history contracts for the opt-in, physical-work calibrated Hint player."""

import json
import os
from pathlib import Path
import subprocess
import unittest


@unittest.skipUnless(os.environ.get("LITCH_UCI_HINT_SAMPLE_PATH"), "requires the cold Hint sample player build")
class ColdHintPlayer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.uci = Path(os.environ["LITCH_UCI_HINT_SAMPLE_PATH"]).resolve(strict=True)

    def samples(self, commands):
        result = subprocess.run([str(self.uci)], input="\n".join(["uci", *commands, "quit"]) + "\n",
                                text=True, capture_output=True, check=True, timeout=15)
        rows = [json.loads(s.removeprefix("info string ")) for s in result.stdout.splitlines()
                if s.startswith("info string {")]
        moves = [s.split()[1] for s in result.stdout.splitlines() if s.startswith("bestmove ")]
        self.assertEqual(len(rows), len(moves))
        for r, move in zip(rows, moves):
            self.assertEqual((r["seed"], r["max_nodes"], r["max_depth"], r["min_calculation_ms"],
                              r["max_think_ms"], r["sample_ms"]), (1, 0, 0, 500, 90000, 5000))
            self.assertTrue(r["preflight"] and r["search_started"] and r["cold"] and r["continuous"])
            self.assertFalse(r["invalid_publication"])
            self.assertEqual(move, r["displayable_move"] or "0000")
        return rows

    def test_the_last_node_of_a_full_root_counts_and_same_position_go_is_cold(self):
        setup = ["position startpos"]
        reference, = self.samples([*setup, "go nodes 20000"])
        n = reference["published_root_nodes"]
        prior, exact, repeated = self.samples([*setup, "setoption name Seed value 193", f"go nodes {n - 1}",
                                               f"go nodes {n}", f"go nodes {n}"])
        self.assertLess(prior["completed_root_depth"], exact["completed_root_depth"])
        self.assertEqual(exact["completed_root_nodes"], n)
        self.assertEqual((reference["published_move"], reference["published_score"]),
                         (exact["published_move"], exact["published_score"]))
        self.assertEqual(exact, repeated)

    def test_hidden_seed_and_trusted_reversible_clock(self):
        naked, canonical, imported = self.samples([
            "position startpos", "go nodes 1", "position startpos moves e2e4 g8f6", "go nodes 2000",
            "position fen rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 66 50", "go nodes 2000"])
        self.assertEqual((naked["displayable_move"], naked["best_score_valid"], naked["played_source"]),
                         ("", False, "unavailable"))
        self.assertEqual((canonical["opening_history"], canonical["opening_plies"], canonical["reversible_halfmoves"]),
                         (True, 2, 1))
        self.assertEqual((imported["opening_history"], imported["reversible_halfmoves"]), (False, 65535))

    def test_promotion_has_separate_visible_squares_and_solved_search_stops_early(self):
        promoted, solved = self.samples([
            "position fen 7N/P5k1/8/8/8/8/8/7K b - - 0 1 moves g7h8", "go nodes 20000",
            "position fen k7/8/2K5/8/8/8/8/n1R5 w - - 0 1 moves c1a1", "go nodes 20000"])
        self.assertEqual((promoted["published_move"], promoted["displayable_squares"]), ("a7a8q", "a7a8"))
        self.assertLess(solved["final_nodes"], solved["requested_nodes"])
        self.assertEqual(solved["final_nodes"], solved["nodes"])
        self.assertEqual(solved["completed_move"], solved["displayable_move"])
        self.assertTrue(solved["completed_score_valid"])


if __name__ == "__main__":
    unittest.main()
