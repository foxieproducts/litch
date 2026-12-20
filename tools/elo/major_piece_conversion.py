#!/usr/bin/env python3
"""Measure KQK and KRK conversions against exact, longest-distance Gaviota defense."""

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import random

import chess
import chess.engine
import chess.gaviota

from run_match import played_outcome


SOURCE = "https://github.com/niklasf/python-chess/tree/a617bec5330f3d34b61b77ed985641a719e61c39/data/gaviota"
TABLES = {
    "kqk.gtb.cp4": "a307f2f0e5a799695128c9b22976e42650956954036555e01acb60702ee17f5f",
    "krk.gtb.cp4": "63da8d852f6afe1f84ca5ee72d389185c5f32b8f3d3396d43443af492db3f909",
}


def cases(tablebase, per_bin):
    rng = random.Random(20261128)
    for piece, bins in [(chess.ROOK, ((9, 15), (21, 29))), (chess.QUEEN, ((5, 9), (13, 19)))]:
        for lo, hi in bins:
            for attacker in (chess.WHITE, chess.BLACK):
                chosen = 0
                while chosen < per_bin:
                    strong, weak, major = rng.sample(range(64), 3)
                    board = chess.Board(None)
                    board.turn = attacker
                    board.set_piece_at(strong, chess.Piece(chess.KING, attacker))
                    board.set_piece_at(weak, chess.Piece(chess.KING, not attacker))
                    board.set_piece_at(major, chess.Piece(piece, attacker))
                    if board.is_valid():
                        distance = tablebase.probe_dtm(board)
                        if lo <= distance <= hi:
                            yield board, attacker, piece, distance
                            chosen += 1


def longest_defense(board, tablebase):
    def priority(move):
        board.push(move)
        distance = tablebase.probe_dtm(board)
        board.pop()
        # The attacker is now to move. Take a draw when possible, otherwise
        # maximize the plies before checkmate. Break ties deterministically.
        return distance <= 0, distance, move.uci()

    return max(board.legal_moves, key=priority)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True, help="Litch UCI executable")
    parser.add_argument("--gaviota", type=Path, required=True, help=f"directory with KQK and KRK from {SOURCE}")
    parser.add_argument("--nodes", type=int, default=8192)
    parser.add_argument("--per-bin", type=int, default=3, help="starts per piece, DTM range and color")
    args = parser.parse_args()
    if min(args.per_bin, args.nodes) < 1:
        parser.error("nodes and per-bin must be positive")
    for name, expected in TABLES.items():
        if hashlib.sha256((args.gaviota / name).read_bytes()).hexdigest() != expected:
            parser.error(f"{name} differs from {SOURCE}")
    engine_path = args.engine.resolve()
    games = []
    with chess.gaviota.open_tablebase(str(args.gaviota)) as tables, \
         chess.engine.SimpleEngine.popen_uci(str(engine_path)) as engine:
        engine.configure({"Difficulty": 11, "LitchCpuPolicy": True, "Seed": 20261119})
        for board, attacker, piece, distance in cases(tables, args.per_bin):
            initial = board.fen()
            outcome = played_outcome(board)
            while outcome is None:
                if board.turn == attacker:
                    move = engine.play(board, chess.engine.Limit(nodes=args.nodes), game=initial).move
                    if move not in board.legal_moves:
                        raise ValueError(f"illegal selection at {board.fen()}")
                else:
                    move = longest_defense(board, tables)
                board.push(move)
                outcome = played_outcome(board)
            games.append(dict(fen=initial, piece=chess.piece_symbol(piece), start_dtm=distance,
                              plies=board.ply(), termination=outcome.termination.name,
                              converted=outcome.winner == attacker))
    print(json.dumps(dict(executable_sha256=hashlib.sha256(engine_path.read_bytes()).hexdigest(),
                          table_source=SOURCE, nodes=args.nodes, per_bin=args.per_bin,
                          converted=sum(game["converted"] for game in games),
                          terminations=dict(Counter(game["termination"] for game in games)),
                          games=games), indent=2))


if __name__ == "__main__":
    main()
