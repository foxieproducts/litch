import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).parents[1]))
from historical_protocol import historical_fit
from paired_panel import RECEIPT, completed_pair_scores
from replay_classic_1_0 import replay


class HistoricalGridTest(unittest.TestCase):
    def test_both_colors_and_finished_results_are_required(self):
        white = {"result": "1-0", "termination": "normal"}
        black = {"result": "0-1", "termination": "resignation"}
        self.assertEqual(completed_pair_scores({"games": [white, black]}), [1., 1.])
        for games in ([white], [white, black, white], [white, dict(black, result="?")],
                      [white, dict(black, result="*")], [white, dict(black, termination="engine forfeit")]):
            with self.subTest(games=games):
                self.assertIsNone(completed_pair_scores({"games": games}))

    def test_original_650_games_reproduce_the_published_fit(self):
        receipt = json.loads(RECEIPT.read_text())
        matches = []
        for opening in receipt["openings"]:
            for level, opponent, white, black in opening["pairs"]:
                games = [dict(result=table[outcome], termination="normal") for table, outcome in (
                    ({"W": "1-0", "D": "1/2-1/2", "L": "0-1"}, white),
                    ({"W": "0-1", "D": "1/2-1/2", "L": "1-0"}, black))]
                matches.append(dict(id=opening["id"], level=level, opponent_rating=opponent, games=games))

        self.assertEqual(len(matches), 325)
        old = replay(receipt, draws=128)
        self.assertEqual(old["wdl"][11], [81, 13, 56])
        actual = historical_fit(matches, draws=128)
        self.assertEqual(actual["L11"]["estimate"], 1927.8)
        self.assertEqual(actual["L1"]["estimate"], "-inf")
        for player, (point, low, high) in old["rating_estimate_low_high"].items():
            with self.subTest(player=player):
                self.assertEqual(actual[player]["estimate"], point)
                self.assertEqual(actual[player]["paired_bootstrap_95"], [low, high])

        matches[-1]["games"].pop()
        self.assertIsNone(historical_fit(matches, draws=1))
