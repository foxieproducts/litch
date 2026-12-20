#!/usr/bin/env python3
"""Deterministic sparse Duck Coach study roster. No engine evaluations."""
import json
import random
import chess
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "qa"))
from duck_move_oracle import DuckBoard

SEED = 20261215
TYPES = ("Q", "R", "RR", "RRB")

def make():
    rng = random.Random(SEED)
    seen = set()
    rows = []
    for split, count in (("dev", 3), ("heldout", 6)):
        for material in TYPES:
            for i in range(count):
                # Alternating advantage and mover, balanced over the entire split.
                index = len(rows)
                advantaged = chess.WHITE if (i + TYPES.index(material)) % 2 == 0 else chess.BLACK
                mover = chess.WHITE if (i // 2 + TYPES.index(material)) % 2 == 0 else chess.BLACK
                for attempt in range(100000):
                    squares = rng.sample(list(chess.SQUARES), 3 + len(material) + 1)
                    wk, bk, duck = squares[:3]
                    if chess.square_distance(wk, bk) < 3:
                        continue
                    b = DuckBoard(None)
                    b.set_piece_at(wk, chess.Piece(chess.KING, chess.WHITE))
                    b.set_piece_at(bk, chess.Piece(chess.KING, chess.BLACK))
                    for sq, symbol in zip(squares[3:], material):
                        b.set_piece_at(sq, chess.Piece.from_symbol(symbol if advantaged else symbol.lower()))
                    b.turn = mover
                    b.castling_rights = 0
                    b.halfmove_clock = 0
                    b.fullmove_number = 1
                    moves = b.moves_with_duck(duck)
                    if not moves or any(b.piece_type_at(m.to_square) == chess.KING for m in moves):
                        continue
                    b.turn = not mover
                    other = b.moves_with_duck(duck)
                    b.turn = mover
                    if not other or any(b.piece_type_at(m.to_square) == chess.KING for m in other):
                        continue
                    # Include positions in which the Duck blocks a ray as well as unobstructed positions.
                    b.turn = advantaged
                    unblocked = set(b.generate_pseudo_legal_moves())
                    blocked = len(unblocked - set(b.moves_with_duck(duck))) > 0
                    b.turn = mover
                    if blocked != (i % 2 == 0):
                        continue
                    key = (b.fen(en_passant="fen").split()[:4], chess.square_name(duck))
                    key = (tuple(key[0]), key[1])
                    if key in seen:
                        continue
                    seen.add(key)
                    rows.append(dict(id=f"{split}-{material}-{i+1}", split=split, material=material,
                                     advantaged="white" if advantaged else "black",
                                     mover="white" if mover else "black", duck=chess.square_name(duck),
                                     fen=b.fen(en_passant="fen"), duck_blocks_advantaged_ray=blocked))
                    break
                else:
                    raise RuntimeError("roster generation exhausted")
    for i in range(4):
        b = DuckBoard(None)
        squares = rng.sample(list(chess.SQUARES), 6)
        # Both sides retain a rook or queen in these sparse controls.
        for sq, symbol in zip(squares, ("K", "k", "R", "r", "Q")):
            b.set_piece_at(sq, chess.Piece.from_symbol(symbol))
        b.turn = chess.WHITE if i % 2 == 0 else chess.BLACK
        b.castling_rights = 0
        b.halfmove_clock = 0
        b.fullmove_number = 1
        duck = squares[-1]
        rows.append(dict(id=f"control-sparse-{i+1}", split="smoke", material="two-sided",
                         mover="white" if b.turn else "black", duck=chess.square_name(duck),
                         fen=b.fen(en_passant="fen")))
    for i, prefix in enumerate(((), ("e2e4", "e7e5"))):
        b = DuckBoard()
        for u in prefix:
            b.push_uci(u)
        rows.append(dict(id=f"control-normal-{i+1}", split="smoke", material="normal",
                         mover="white" if b.turn else "black", duck="d4" if not prefix else "c4",
                         fen=b.fen(en_passant="fen")))
    return rows

if __name__ == "__main__":
    print(json.dumps(dict(schema=1, seed=SEED, rows=make()), indent=2, sort_keys=True))
