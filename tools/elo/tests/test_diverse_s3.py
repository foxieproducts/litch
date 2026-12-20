import unittest
from unittest.mock import patch
from tools.elo.diverse_s3 import capture


class DiverseCaptureTests(unittest.TestCase):
    def setUp(self):
        self.host = dict(cpu_policy="test", evaluation_backend="nnue", search_policy="rust", fixed_nodes=65536)
        self.expected = dict(case=2, name="diag11_kiwipete", side="w", move="e2a6", score=-52,
                             depth=5, nodes=65536, stack_limited_nodes=1391)
        self.row = dict(self.host, case=2, name="diag11_kiwipete", level=11, request=9, active=False,
                        state="done", cancel=False, final_valid=True, final_nodes_valid=True, final_nodes=65536,
                        score_valid=True, root="ClassicFull", units="ClassicPawn100", perspective="w", score=-52,
                        depth=5, completed_depth=5, worker_stack_valid=True, worker_stack_free=1300,
                        final_ms=3000, quiescent_ms=3001, latest_move="e2a6", completed_move="e2a6",
                        final_compute_move="e2a6", stop="node_cap", stack_limited_nodes=1391,
                        profiles={"requested": {"node_ceiling": 65536}})

    def run_rows(self, rows, cancel=False, minimum_stack=None):
        def command(_link, text):
            return {"game bench fixed 2": ["bench: started compute-only fixed-work"],
                    "game bench status": [], "game bench stop": ["bench: cancellation requested"]}[text]
        with patch.object(capture, "query", side_effect=command), \
                patch.object(capture, "read_bench", side_effect=rows), patch.object(capture.time, "sleep"):
            return capture.run_sample(None, self.expected, self.host, cancel, minimum_stack)

    def test_comparison_records_an_actual_score_difference(self):
        self.assertEqual(self.run_rows([self.row])["differences"], {})
        different = self.run_rows([dict(self.row, score=-50)])
        self.assertEqual(different["differences"], {"score": {"board": -50, "host": -52}})

    def test_rejects_historic_panel_and_mismatched_perspective(self):
        for changed in (dict(name="historical_1000_2_ply32"), dict(perspective="b")):
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                self.run_rows([dict(self.row, **changed)])

    def test_cancel_requires_live_work_and_release_without_final_move(self):
        clean = dict(self.row, state="canceled", cancel=True, stop="canceled", final_valid=False)
        self.assertEqual(self.run_rows([dict(self.row, active=True), clean], True)["state"], "canceled")
        with self.assertRaises(ValueError):
            self.run_rows([self.row], True)
        with self.assertRaises(ValueError):
            self.run_rows([dict(self.row, active=True), dict(clean, final_valid=True)], True)

    def test_requested_development_floor_stops_owned_active_request_and_waits_for_quiescence(self):
        active = dict(self.row, active=True, quiescent_ms=None)
        final = dict(self.row, state="canceled", cancel=True, final_valid=False)
        replies = [["bench: started compute-only fixed-work"], [], ["bench: cancellation requested"], []]
        with patch.object(capture, "query", side_effect=replies) as calls, \
                patch.object(capture, "read_bench", side_effect=[active, final]), patch.object(capture.time, "sleep"):
            with self.assertRaisesRegex(ValueError, "retired after stack headroom 1300 B"):
                capture.run_sample(None, self.expected, self.host, minimum_stack_free_bytes=1536)
        self.assertEqual([call.args[1] for call in calls.call_args_list],
                         ["game bench fixed 2", "game bench status", "game bench stop", "game bench status"])
