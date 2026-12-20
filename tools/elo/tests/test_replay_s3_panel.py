import re
import unittest
from pathlib import Path
import chess
from tools.elo.replay_s3_panel import CLOCK_WITNESSES, compare
from tools.elo.s3_work_budget import HISTORICAL_ROOTS


class ReplayTests(unittest.TestCase):
    def test_real_legal_sequences_restore_all_six_board_positions_and_clocks(self):
        source = (Path(__file__).resolve().parents[3] / "src/engine_benchmark.cpp").read_text()
        roots = dict(re.findall(r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"', source))
        self.assertEqual(set(roots), set(HISTORICAL_ROOTS))
        for name, (fen, moves, seed) in zip(HISTORICAL_ROOTS, CLOCK_WITNESSES):
            with self.subTest(name=name):
                board = chess.Board(fen)
                for i, text in enumerate(moves.split()):
                    move = chess.Move.from_uci(text)
                    self.assertTrue(board.is_legal(move))
                    self.assertEqual(board.is_zeroing(move), i == 0)
                    board.push(move)
                    h = 2166136261
                    for byte in text.encode():
                        h = ((h ^ byte) * 16777619) & 0xffffffff
                    seed = (seed ^ (h + 0x9e3779b9 + (seed << 6) + (seed >> 2))) & 0xffffffff or 1
                self.assertEqual(board.fen().split()[:5], roots[name].split()[:5])
                self.assertEqual(seed, 5)

    def test_counts_physical_vs_searched_move_separately_from_novice_choice(self):
        row = dict(case=1, name=HISTORICAL_ROOTS[0], level=1, final_compute_move="d2d4", latest_move="d2d4",
                   completed_move="d2d4", root="ClassicPreliminary", score_valid=True, score=17, depth=1,
                   completed_depth=1, full_depth=0, preliminary_depth=1, perspective="w", final_nodes=34,
                   stack_limited_nodes="0", stop="exhausted", final_ms=2)
        native = dict(row, cap=34, clock=4, host_ms=1, completed_root_nodes=34, stack_limited_nodes=0)
        uci = dict(searched_move="d2d4", completed_root_depth=1, root_kind=2, nodes=34, stack_limited_nodes=0, best_score_valid=False,
                   reversible_halfmoves=4, novice_substitution=True)
        observed = compare(row, native, (uci, "b1c3"), (dict(uci, reversible_halfmoves=65535), "b1c3"))
        self.assertFalse(observed["worker_differences"])
        self.assertFalse(observed["uci"]["differences"])
        self.assertFalse(observed["uci"]["score_comparable"])
        self.assertEqual(observed["uci"]["played_move"], "b1c3")
        changed = compare(dict(row, score=18), native, (uci, "b1c3"), (uci, "b1c3"))
        self.assertEqual(changed["worker_differences"], {"score": [18, 17]})
