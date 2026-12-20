#!/usr/bin/env python3
"""Focused tests for the standalone 200-turn study driver."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import duck_coach_200 as study


class RosterTests(unittest.TestCase):
    def test_recreates_frozen_roster_and_counts(self):
        data = study.roster_bytes()
        self.assertEqual(hashlib.sha256(data).hexdigest(), study.ROSTER_SHA)
        roster = study.make_roster()
        self.assertEqual({name: sum(row["split"] == name for row in roster["rows"])
                          for name in "ABC"}, {"A": 24, "B": 8, "C": 24})
        for split, target in (("B", 1), ("C", 3)):
            rows = [row for row in roster["rows"] if row["split"] == split]
            for adv in ("white", "black"):
                for mover in ("white", "black"):
                    for blocked in (False, True):
                        self.assertEqual(sum(row["advantaged"] == adv and row["mover"] == mover
                                             and row["duck_blocks_advantaged_pseudo_move"] == blocked
                                             for row in rows), target)

    def test_arm_flags_are_seat_specific(self):
        self.assertEqual(study._flags_for_arm("prior"), (True, False))
        self.assertEqual(study._flags_for_arm("new"), (True, True))
        with self.assertRaises(ValueError):
            study._flags_for_arm("unknown")


class MetricTests(unittest.TestCase):
    def test_outcomes_keep_caps_separate_from_natural_results(self):
        row = {"advantaged": "white"}
        self.assertEqual(study._outcome(row, {"winner": "white", "exact_cycle_period": 2,
                         "piece_cycle_period": None, "turns": [{}, {}]}),
                         dict(conversion=1, loss=0, cap=0, exact_ever=1, piece_ever=0,
                              win_by_48=1, win_by_200=1, turns=2, elapsed_ms=0))
        self.assertEqual(study._outcome(row, {"winner": None, "exact_cycle_period": None,
                         "piece_cycle_period": 4, "turns": [{}] * 200}),
                         dict(conversion=0, loss=0, cap=1, exact_ever=0, piece_ever=1,
                              win_by_48=0, win_by_200=0, turns=200, elapsed_ms=0))

    def test_cluster_bootstrap_is_reproducible(self):
        values = [1.0, 0.0, -1.0, 0.5]
        self.assertEqual(study._bootstrap(values), study._bootstrap(values))
        self.assertEqual(len(study._bootstrap(values)), 2)

    def test_mixed_panel_passes_history_both_seats_and_progress_only_to_new(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            prior = root / "prior"
            new = root / "new"
            prior.write_text("prior")
            new.write_text("new")
            prior.chmod(0o755)
            new.chmod(0o755)
            output = root / "out"
            called = []

            def fake_play(row, white, black, ms, limit, output, label, white_sha, black_sha,
                          white_history=False, black_history=False, white_progress=False,
                          black_progress=False):
                called.append((row["id"], dict(white_history=white_history,
                    black_history=black_history, white_progress=white_progress,
                    black_progress=black_progress)))
                return {"id": row["id"]}

            args = type("Args", (), dict(split="B", prior=prior,
                prior_sha=study.sha(prior), new=new, new_sha=study.sha(new),
                white_arm="new", black_arm="prior", label="check", output=output,
                jobs=2, limit=200))()
            with mock.patch.object(study, "play", autospec=True, side_effect=fake_play):
                study.run_panel(args)
            self.assertEqual(len(called), 8)
            for _, kwargs in called:
                self.assertTrue(kwargs["white_history"])
                self.assertTrue(kwargs["black_history"])
                self.assertTrue(kwargs["white_progress"])
                self.assertFalse(kwargs["black_progress"])
            summary = json.loads((output / "summary.json").read_text())
            self.assertEqual(summary["white_arm"], "new")
            self.assertEqual(summary["black_arm"], "prior")
            self.assertTrue(summary["white_progress"])
            self.assertFalse(summary["black_progress"])


if __name__ == "__main__":
    unittest.main()
