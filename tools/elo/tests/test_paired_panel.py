import json
from pathlib import Path
import sys
import tempfile
import unittest
import numpy as np

sys.path.insert(0, str(Path(__file__).parents[1]))
from paired_panel import RECEIPT, anchored_rating, ratings, select_openings
from historical_protocol import fitted_ratings, historical_fit


class PairedPanelTest(unittest.TestCase):
    def test_openings_and_holdout_are_distinct(self):
        selected = select_openings(RECEIPT, 0, 75)
        self.assertEqual([r["id"] for r in selected[:3]], [3, 20, 37])
        tuned = {r["id"] for r in select_openings(RECEIPT, 0, 36)}
        held = {r["id"] for r in select_openings(RECEIPT, 36, 39)}
        self.assertFalse(tuned & held)
        self.assertEqual(len(tuned | held), 75)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "receipt.json"
            path.write_text(json.dumps({"openings": selected[:17]}))
            self.assertEqual(len({r["id"] for r in select_openings(path, 5, 17)}), 17)
            path.write_text(json.dumps({"openings": selected[:3] * 2}))
            with self.assertRaises(ValueError):
                select_openings(path, 0, 2)

    def test_fixed_anchors_color_reversal_and_unfinished_game(self):
        pairs = [{"opponent_rating": r, "games": [{"result": "1-0", "termination": "normal"},
                                                  {"result": "1-0", "termination": "normal"}]}
                 for r in (300, 700)]
        self.assertEqual(anchored_rating(pairs)["estimate"], 500)
        pairs[1]["games"][1]["termination"] = "engine forfeit"
        self.assertIsNone(anchored_rating(pairs))

    def test_sweeps_have_no_finite_point_estimate(self):
        self.assertEqual(ratings([1, 1])["delta_elo"], "+inf")
        self.assertEqual(ratings([0, 0])["delta_elo"], "-inf")
        self.assertNotEqual(ratings([0.5] * 4)["paired_hoeffding_95"], [0, 0])

    def test_historical_joint_fit_refuses_incomplete_grid_and_handles_separation(self):
        self.assertIsNone(historical_fit([], draws=10))
        names = ['L1', 'L2', 'L3', 'L4', 'S1320', 'S1600']
        edges = [(0, 4), (1, 4), (2, 4), (3, 5)]
        values = fitted_ratings(np.array([[2, 2, 2, 2]]), np.array([[0, 1, 2, 1]]), names, edges)[0]
        self.assertTrue(np.isneginf(values[0]))
        self.assertEqual(values[1], 1320)
        self.assertTrue(np.isposinf(values[2]))
        self.assertTrue(np.isnan(values[3]))
        self.assertTrue(np.isnan(values[5]))
