import base64
import json
from pathlib import Path
import sys
import tempfile
import unittest

import chess
import chess.pgn

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import classic_endgame_panel as panel


PROFILE = dict(cpu_policy_id="classic-quick-v2-60s", evaluation_backend="nnue",
               search_policy="rust-mate", major_piece_conversion=True)


def make_game(root_fen, moves, root_moves=(), seed=20261216):
    root_board = chess.Board(root_fen)
    board = root_board.copy()
    for token in root_moves:
        board.push_uci(token)
    game = chess.pgn.Game.from_board(board)
    node = game.end()
    clock = 0 if root_board.fen() == chess.STARTING_FEN else 65535
    position_seed = seed
    for token in root_moves:
        move = chess.Move.from_uci(token)
        clock = panel.next_uci_clock(root_board, move, clock)
        root_board.push(move)
        position_seed = panel.next_seed(position_seed, token)
    prefix_active = board.root().fen() == chess.STARTING_FEN and not any(
        chess.Move.from_uci(token).promotion for token in root_moves)
    for uci in moves:
        move = chess.Move.from_uci(uci)
        expected_prefix = prefix_active and board.ply() <= 16
        sample = dict(cpu_sample=True, cpu_policy=True, selected_level=11, profile_level=11,
                      max_nodes=367432, seed=position_seed, reversible_halfmoves=clock,
                      best_score_valid=True, played_source="search", searched_move=uci,
                      opening_history=expected_prefix,
                      opening_plies=board.ply() if expected_prefix else 0, nodes=1234,
                      completed_root_depth=4, best_score=24, **PROFILE)
        payload = json.dumps(dict(string=json.dumps(sample))).encode()
        node = node.add_variation(move)
        node.comment = "litch_info_b64 " + base64.urlsafe_b64encode(payload).decode()
        clock = panel.next_uci_clock(board, move, clock)
        board.push(move)
        if move.promotion:
            prefix_active = False
        position_seed = panel.next_seed(position_seed, uci)
    game.headers.update(Result="*", Termination="unfinished: ply limit")
    return game


class SeedClockTests(unittest.TestCase):
    def test_seed_evolves_and_imported_fen_clock_stays_unknown(self):
        self.assertEqual(panel.next_seed(20261216, "e2e4"), 847103736)
        board = chess.Board("4k3/8/8/8/4K3/8/8/R7 w - - 0 1")
        move = chess.Move.from_uci("a1a7")
        self.assertEqual(panel.next_uci_clock(board, move, 65535), 65535)
        board = chess.Board("8/4k3/8/8/8/4P3/4K3/8 w - - 0 1")
        move = chess.Move.from_uci("e3e4")
        self.assertEqual(panel.next_uci_clock(board, move, 65535), 0)

    def test_incomplete_game_is_not_adjudicated_as_draw(self):
        fen = "4k3/8/8/8/4K3/8/8/R7 w - - 0 1"
        row = dict(id="root", fen=fen, moves=[])
        game = make_game(fen, ["a1a7"])
        with self.assertRaisesRegex(ValueError, "unfinished before configured cap"):
            panel.audit_game(row, game, "*", 367432, 20261216, 2,
                             PROFILE, PROFILE, True)

    def test_fen_root_game_replays_full_moves_and_accepts_real_cap(self):
        fen = "4k3/8/8/8/4K3/8/8/R7 w - - 0 1"
        row = dict(id="root", fen=fen, moves=[])
        game = make_game(fen, ["a1a7", "e8f8"])
        audited = panel.audit_game(row, game, "*", 367432, 20261216, 2,
                                   PROFILE, PROFILE, True)
        self.assertEqual(audited["adjudication"], "ply_cap")
        self.assertEqual(audited["plies"], 2)

    def test_startpos_roster_history_binds_seed_clock_and_prefix(self):
        roots = ["e2e4", "e7e5"]
        row = dict(id="opening", fen=chess.STARTING_FEN, moves=roots)
        game = make_game(chess.STARTING_FEN, ["g1f3", "b8c6"], root_moves=roots)
        audited = panel.audit_game(row, game, "*", 367432, 20261216, 2,
                                   PROFILE, PROFILE, True)
        self.assertEqual(audited["plies"], 2)

    def test_direct_candidate_points_preserve_candidate_orientation(self):
        self.assertEqual(panel._score("1-0", True), 1.0)
        self.assertEqual(panel._score("1-0", False), 0.0)
        self.assertEqual(panel._score("0-1", False), 1.0)
        self.assertEqual(panel._score("1/2-1/2", True), 0.5)
        self.assertIsNone(panel._score("*", True))  # cap remains an unscored game

    def test_roster_rejects_illegal_history(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "roster.json"
            path.write_text(json.dumps({"roots": [dict(id="x", fen=chess.STARTING_FEN,
                                                       moves=["e2e5"])]}))
            with self.assertRaisesRegex(ValueError, "illegal roster history"):
                panel.load_roster(path)

    def test_bootstrap_is_deterministic(self):
        values = [0.0, 0.5, 1.0, 0.5]
        self.assertEqual(panel.bootstrap_ci(values, 20261216), panel.bootstrap_ci(values, 20261216))

    def test_checked_in_64_root_fixture_has_ordered_legal_inputs(self):
        fixture = Path(__file__).resolve().parents[1] / "classic_endgame_roots_64.jsonl"
        lines = fixture.read_text().splitlines()
        self.assertEqual(len(lines), 64)
        rows = [json.loads(line) for line in lines]
        self.assertTrue(all(set(row) == {"id", "fen", "stratum"} for row in rows))
        expected_ids = ([f"E{i:02d}" for i in range(1, 17)]
                        + [f"H-{i:02d}" for i in range(1, 49)])
        self.assertEqual([row["id"] for row in rows], expected_ids)
        self.assertTrue(all(isinstance(row["stratum"], str) and row["stratum"] for row in rows))
        roster, loaded = panel.load_roster(fixture)
        self.assertEqual(roster["format"], "jsonl")
        self.assertEqual([row["id"] for row in loaded], expected_ids)
        self.assertEqual(len(loaded), 64)


if __name__ == "__main__":
    unittest.main()
