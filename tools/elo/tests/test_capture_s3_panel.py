import json
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from tools.elo import capture_s3_panel as capture


class CaptureTests(unittest.TestCase):
    def test_timestamp_wrap_and_unavailable_full_root(self):
        lines = ["bench: compute_only=1 case=2 level=1 request=4 active=0 state=done cancel=0",
                 "bench: requested level=1 node_ceiling=256",
                 "bench: effective level=1 node_ceiling=256", "bench: stack_limited_nodes=2",
                 "bench: request_ms=4294967294 preflight=1/4294967295 start=1/0 poll=1/0 "
                 "first_publication=1/0 full=0/0 full3=0/0 final=1/3 quiescent=1/4"]
        status = capture.read_bench(lines)
        self.assertEqual((status["preflight_ms"], status["final_ms"], status["quiescent_ms"]), (1, 5, 6))
        self.assertIsNone(status["full_ms"])
        self.assertFalse(status["active"])
        self.assertEqual(status["profiles"]["effective"]["node_ceiling"], 256)
        self.assertEqual(status["stack_limited_nodes"], 2)

    def test_resume_rejects_another_executable_before_opening_board(self):
        with TemporaryDirectory() as directory:
            output = Path(directory) / "capture.json"
            saved = {"runs": [], "result": "IN_PROGRESS", "uci_sha256": "old"}
            output.write_text(json.dumps(saved))
            with patch.object(capture, "open_console") as open_board:
                with self.assertRaisesRegex(ValueError, "different uci_sha256"):
                    capture.record_checkpoints(SimpleNamespace(output=output, resume=True),
                                               {**saved, "uci_sha256": "new"})
                open_board.assert_not_called()
            self.assertEqual(json.loads(output.read_text()), saved)

    def test_worker_quiescence_can_precede_coordinator_final_move(self):
        board = ("digest", "nonce", "version")
        final = {"case": 2, "name": "historical_1000_2_ply32", "level": 4, "request": 17, "quiescent_ms": 42, "active": False,
                 "state": "done", "cancel": False, "final_valid": True, "final_nodes_valid": True,
                 "final_ms": 41, "final_compute_move": "e2e4", "profiles": {"effective": {}}}
        before_copy = {**final, "final_valid": False, "final_compute_move": "unavailable"}
        with patch.object(capture, "query", return_value=["bench: started compute-only"]), \
                patch.object(capture, "identity", return_value=board), \
                patch.object(capture, "game_fingerprint", return_value="game"), \
                patch.object(capture, "read_bench", side_effect=[before_copy, final]), \
                patch.object(capture.time, "sleep"):
            self.assertEqual(capture.run_sample(None, 2, 4, board, {}, 1)["final"], final)

    def test_requested_pie_must_have_passed_its_worker_self_test(self):
        board = ("digest", "nonce", "version")
        final = {"case": 2, "name": "historical_1000_2_ply32", "level": 11,
                 "request": 7, "quiescent_ms": 10, "active": False,
                 "state": "done", "cancel": False, "final_valid": True, "final_nodes_valid": True,
                 "final_ms": 10, "final_compute_move": "e2e4", "profiles": {"effective": {}},
                 "pie_core0": "failed"}
        with patch.object(capture, "query", return_value=["bench: started compute-only"]), \
                patch.object(capture, "identity", return_value=board), \
                patch.object(capture, "game_fingerprint", return_value="game"), \
                patch.object(capture, "read_bench", return_value=final):
            with self.assertRaisesRegex(ValueError, "did not qualify"):
                capture.run_sample(None, 2, 11, board, {"hardware_kernel": "s3-pie"}, 1)
            with self.assertRaisesRegex(ValueError, "declares scalar"):
                capture.run_sample(None, 2, 11, board, {"hardware_kernel": "scalar"}, 1)
            final["pie_core0"] = "ready"
            self.assertEqual(capture.run_sample(None, 2, 11, board,
                                                {"hardware_kernel": "s3-pie"}, 1)["final"], final)


if __name__ == "__main__":
    unittest.main()
