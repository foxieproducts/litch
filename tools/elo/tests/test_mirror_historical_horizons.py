import base64
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, patch

import chess
import chess.engine
import chess.pgn

sys.path.insert(0, str(Path(__file__).parents[1]))
from mirror_historical_horizons import verify_game
from s3_work_budget import file_sha


class MirrorHistoricalTest(unittest.TestCase):
    def test_identical_moves_still_require_identical_search_evidence(self):
        line = "f2f3 e7e5 g2g4 d8h4"
        board = chess.Board()
        for move in line.split():
            board.push_uci(move)
        game = chess.pgn.Game.from_board(board)
        game.headers.update(OpeningId="0", Seed="20261119", White="A", Black="B", Termination="normal")
        source = {"static_leaf_only": True, "nodes": 20, "completed_root_depth": 1, "best_score": 0,
                  "seed": 12345, "cpu_policy_id": "classic-quick-v2-60s", "host_latency_us": 21}
        for index, node in enumerate(game.mainline()):
            if index % 2 == 0:
                info = json.dumps({"string": json.dumps(source)}).encode()
                node.comment = "litch_info_b64 " + base64.urlsafe_b64encode(info).decode()
        budget = MagicMock(nodes=256, level=1)
        with tempfile.TemporaryDirectory() as directory:
            pgn = Path(directory) / "game.pgn"
            pgn.write_text(str(game) + "\n")
            expected = {"result": "0-1", "termination": "normal", "pgn_sha256": file_sha(pgn),
                        "moves_sha256": hashlib.sha256(line.encode()).hexdigest()}
            with patch("mirror_historical_horizons.chess.engine.SimpleEngine.popen_uci") as launch:
                engine = launch.return_value.__enter__.return_value
                def replay(score):
                    diagnostic = dict(source, best_score=score, cpu_policy_id="classic-quick-v2-30s",
                                      host_latency_us=213)
                    engine.play.side_effect = [chess.engine.PlayResult(chess.Move.from_uci(m), None,
                                                info={"string": json.dumps(diagnostic)}) for m in ("f2f3", "g2g4")]
                    return verify_game(pgn, expected, {"id": 0, "uci_moves": ""}, chess.WHITE,
                                       budget, budget, Path("test-engine"))
                self.assertEqual(replay(0)[0]["decisions"], 2)
                with self.assertRaisesRegex(ValueError, "changed a decision"):
                    replay(1)
