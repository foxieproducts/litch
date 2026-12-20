#!/usr/bin/env python3
import json
from pathlib import Path
import unittest
import chess
from duck_coach_roster import make, SEED, TYPES, DuckBoard
from duck_coach_audit import audit, audit_timing, _audit_selector
from duck_coach_compare import interval, outcome
from duck_coach_match import (exact_key, repeated, sha, ROSTER_SHA, piece_key, previous_move,
                              quiet_move, select_previous, _own_formation, _progress_metrics)


class CoachTests(unittest.TestCase):
    def test_roster(self):
        rows = make()
        self.assertEqual(len(rows), 42)
        self.assertEqual(len({r["id"] for r in rows}), 42)
        self.assertEqual(sha(Path(__file__).with_name("duck_coach_roster.json")), ROSTER_SHA)
        self.assertEqual(rows, json.loads(Path(__file__).with_name("duck_coach_roster.json").read_text())["rows"])
        for split, n in (("dev", 3), ("heldout", 6)):
            for mat in TYPES:
                selected = [r for r in rows if r["split"] == split and r["material"] == mat]
                self.assertEqual(len(selected), n)
                for r in selected:
                    b = DuckBoard(r["fen"])
                    d = chess.parse_square(r["duck"])
                    self.assertFalse(b.piece_at(d))
                    self.assertTrue(b.moves_with_duck(d))
                    self.assertFalse(any(b.piece_type_at(m.to_square) == chess.KING for m in b.moves_with_duck(d)))

    def test_cycle_requires_full_actions_and_boundaries(self):
        self.assertEqual(repeated([0, 1, 0, 1, 0, 1, 0], ["a", "b"] * 3), 2)
        self.assertIsNone(repeated([0, 1, 0, 1, 0, 1, 2], ["a", "b"] * 3))
        self.assertIsNone(repeated([0, 1, 0, 1, 0, 1, 0], ["a", "b", "a", "b", "a", "c"]))

    def test_history_most_recent_and_window(self):
        b = DuckBoard()
        key = piece_key(b)
        self.assertEqual(previous_move([(key, "g1f3")], b), "g1f3")
        self.assertIsNone(previous_move([(key, "g1f3"), (key, None)], b))
        self.assertIsNone(previous_move([(key, "g1f3")] + [(None, None)] * 16, b))
        self.assertEqual(quiet_move(b, chess.Move.from_uci("g1f3")), "g1f3")
        self.assertIsNone(quiet_move(b, chess.Move.from_uci("e2e4")))
        castle = DuckBoard("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1")
        self.assertIsNone(quiet_move(castle, chess.Move.from_uci("e1g1")))
        capture = DuckBoard("4k3/8/8/8/8/8/4r3/4K3 w - - 0 1")
        self.assertIsNone(quiet_move(capture, chess.Move.from_uci("e1e2")))

    def _shuttle_fixture(self, side=chess.WHITE, duck=chess.D4):
        if side:
            board = DuckBoard("k7/8/8/8/8/8/8/Q6K w - - 0 1")
            moves = ("a1a2", "a8b8", "a2b2", "b8c8",
                     "b2a1", "c8d8", "a1a2", "d8e8",
                     "a2b2", "e8f8", "b2a1", "f8g8")
            expected = "a1a2"
        else:
            board = DuckBoard("q6k/8/8/8/8/8/8/K7 b - - 0 1")
            moves = ("a8a7", "a1b1", "a7b7", "b1c1",
                     "b7a8", "c1d1", "a8a7", "d1e1",
                     "a7b7", "e1f1", "b7a8", "f1g1")
            expected = "a8a7"
        history = []
        duck_squares = (chess.D4, chess.E4, chess.D5, chess.E5,
                        chess.C4, chess.C5, chess.F4, chess.F5)
        for ply, uci in enumerate(moves):
            side = board.turn
            move = chess.Move.from_uci(uci)
            self.assertIn(move, board.moves_with_duck(duck))
            metrics = _progress_metrics(board, side)
            history.append((piece_key(board), quiet_move(board, move), None, None, side,
                            _own_formation(board, side), board.clean_castling_rights(),
                            board.ep_square, metrics))
            board.push(move)
            if ply < len(moves) - 1:
                duck = duck_squares[(ply + 1) % len(duck_squares)]
                self.assertNotEqual(duck, duck_squares[ply % len(duck_squares)])
                self.assertFalse(board.piece_at(duck))
        return board, history, duck, expected

    def test_progress_fallback_three_move_loop_and_independent_audit(self):
        board, history, duck, expected = self._shuttle_fixture()
        self.assertEqual(board.turn, chess.WHITE)
        self.assertNotEqual(history[0][0], piece_key(board))
        self.assertEqual(select_previous(history, board, duck, chess.WHITE, True),
                         (expected, "progress"))
        self.assertEqual(_audit_selector(history, board, duck, chess.WHITE, True),
                         (expected, "progress"))

    def test_progress_fallback_handles_black_attacker(self):
        board, history, duck, expected = self._shuttle_fixture(chess.BLACK)
        self.assertEqual(select_previous(history, board, duck, chess.BLACK, True),
                         (expected, "progress"))
        self.assertEqual(_audit_selector(history, board, duck, chess.BLACK, True),
                         (expected, "progress"))

    def test_progress_fallback_refuses_mating_progress_and_invalid_history(self):
        board, history, duck, _ = self._shuttle_fixture()
        board.remove_piece_at(board.king(chess.BLACK))
        board.set_piece_at(chess.B7, chess.Piece(chess.KING, chess.BLACK))
        self.assertIsNotNone(_progress_metrics(board, chess.WHITE))
        self.assertEqual(select_previous(history, board, duck, chess.WHITE, True),
                         (None, "none"))
        board, history, duck, _ = self._shuttle_fixture()
        history[-3] = (*history[-3][:1], None, *history[-3][2:])
        self.assertEqual(select_previous(history, board, duck, chess.WHITE, True),
                         (None, "none"))

    def test_progress_fallback_respects_duck_blocker_and_128_entry_rollover(self):
        board, history, duck, expected = self._shuttle_fixture()
        wrapped = [(None, None)] * 128 + history
        self.assertEqual(select_previous(wrapped, board, duck, chess.WHITE, True),
                         (expected, "progress"))
        self.assertEqual(select_previous(history, board, chess.A2, chess.WHITE, True),
                         (None, "none"))

    def test_tampered_timing_and_hint(self):
        b = DuckBoard()
        duck = chess.D4
        m = b.moves_with_duck(duck)[0]
        b.push(m)
        dest = next(s for s in chess.SQUARES if s != duck and not b.piece_at(s))
        t = dict(ply=0, side="white", move=m.uci(), duck=chess.square_name(dest),
                 captured_king=False, score=2, depth=3, nodes=10, first_ms=499,
                 first_firmware_ms=500, published_firmware_ms=500, published_us=499900,
                 elapsed_us=750000, elapsed_ms=750, overshoot_us=0, wall_ms=750,
                 requested_previous=None, repeated_move=None)
        row = dict(fen=chess.STARTING_FEN, duck="d4")
        record = dict(turns=[t], ms=750, limit=1, winner=None, termination="cap",
                      exact_cycle_period=None, piece_cycle_period=None, white_history=True)
        self.assertEqual(audit(row, record), 1)
        t["previous_selector"] = "none"
        self.assertEqual(audit(row, record), 1)
        for field, value in (("published_us", 750001), ("wall_ms", 1001),
                             ("repeated_move", "g1f3"), ("published_firmware_ms", 751),
                             ("overshoot_us", 1), ("elapsed_ms", 749),
                             ("previous_selector", "progress")):
            with self.subTest(field=field):
                forged = dict(t, **{field: value})
                with self.assertRaises(ValueError):
                    audit(row, dict(record, turns=[forged]))

    def test_bootstrap_and_outcomes(self):
        self.assertEqual(interval([0, 0]), [0, 0])
        self.assertEqual(interval([1, 1]), [1, 1])
        row = dict(advantaged="white")
        rec = dict(winner=None, exact_cycle_period=4, piece_cycle_period=4)
        self.assertEqual(outcome(row, rec)["unresolved_exact"], 1)
        self.assertEqual(outcome(row, dict(rec, winner="black"))["loss"], 1)

    def test_duck_identity(self):
        b = DuckBoard()
        self.assertNotEqual(exact_key(b, chess.D4), exact_key(b, chess.E4))


if __name__ == "__main__":
    unittest.main()
