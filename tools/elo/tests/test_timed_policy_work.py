import json
from pathlib import Path
import sys
import unittest

import chess

sys.path.insert(0, str(Path(__file__).parents[1]))
from s3_work_budget import CalibrationInvalid
from timed_policy_work import TimedPolicyBudget


class TimedHintTest(unittest.TestCase):
    def test_legal_cpu_move_cannot_pass_as_displayable_hint(self):
        budget = TimedPolicyBudget.__new__(TimedPolicyBudget)
        budget.kind, budget.nodes, budget.sha256 = "hint-5s", 20000, "test"
        budget.certificate = {"search_policy": "port"}
        position = chess.Board()
        move = chess.Move.from_uci("e2e4")
        hint = {"hint_sample": True, "hint_policy": "cold-classic-hint-5s-v1", "sample_ms": 5000,
                "min_calculation_ms": 500, "max_think_ms": 90000, "max_nodes": 0, "max_depth": 0,
                "requested_nodes": 20000, "nodes": 19968, "cold": True, "continuous": True, "seed": 1,
                "opening_history": True, "opening_plies": 0, "reversible_halfmoves": 0,
                "evaluation_backend": "nnue", "search_policy": "port", "invalid_publication": False,
                "played_source": "search", "displayable_move": "e2e4", "displayable_squares": "e2e4",
                "publications_through_cutoff": 5}
        def verify(sample, played=move):
            return budget.validate({"string": json.dumps(sample)}, position, played)
        self.assertEqual(verify(hint)["observed_nodes"], 19968)
        for change in ({"hint_sample": False, "cpu_sample": True}, {"sample_ms": 6000},
                       {"cold": False}, {"displayable_squares": "d2d4"}, {"displayable_move": ""},
                       {"nodes": 20001}, {"publications_through_cutoff": 0}, {"reversible_halfmoves": 65535}):
            with self.subTest(change=change), self.assertRaises(CalibrationInvalid):
                verify(dict(hint, **change))
