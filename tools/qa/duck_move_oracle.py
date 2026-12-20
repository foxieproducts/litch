#!/usr/bin/env python3
"""Compare complete random Duck games with an independent neutral-blocker python-chess model."""
import argparse
from collections import Counter
import ctypes as ct
import hashlib
import json
from pathlib import Path
import random
import subprocess
import tempfile

import chess
from classic_move_oracle import build_bridge


class DuckBoard(chess.Board):
    def generate_castling_moves(self, from_mask=chess.BB_ALL, to_mask=chess.BB_ALL):
        # Duck castling needs its pieces, rights and empty path, even in check.
        rank = 0 if self.turn else 7
        king = chess.square(4, rank)
        if not self.kings & self.occupied_co[self.turn] & from_mask & chess.BB_SQUARES[king]:
            return
        own_rooks_with_rights = self.castling_rights & self.rooks & self.occupied_co[self.turn]
        for rook_file, king_file in ((0, 2), (7, 6)):
            rook, target = chess.square(rook_file, rank), chess.square(king_file, rank)
            if (own_rooks_with_rights & chess.BB_SQUARES[rook] and to_mask & chess.BB_SQUARES[target]
                    and not self.occupied & chess.between(king, rook)):
                yield chess.Move(king, target)

    def moves_with_duck(self, duck):
        # The Duck blocks rays and pawn pushes. It is never a capturable piece.
        bit = chess.BB_SQUARES[duck]
        if self.occupied & bit:
            raise ValueError("duck overlaps a chess piece")
        self.occupied |= bit
        try:
            return list(self.generate_pseudo_legal_moves(to_mask=chess.BB_ALL ^ bit))
        finally:
            self.occupied ^= bit


def turns(seed, number):
    """Yield each position, legal moves and seeded action, including a fowled terminal."""
    rng = random.Random((seed << 32) ^ number)
    board = DuckBoard()
    duck = rng.choice(list(chess.scan_forward(chess.BB_ALL ^ board.occupied)))
    while True:
        moves = board.moves_with_duck(duck)
        move = rng.choice(moves) if moves else None
        yield board, duck, moves, move
        if move is None or board.piece_type_at(move.to_square) == chess.KING:
            return
        board.push(move)
        available = chess.BB_ALL ^ (board.occupied | chess.BB_SQUARES[duck])
        duck = rng.choice(list(chess.scan_forward(available)))


class DuckOracle:
    def __init__(self, library):
        self.lib = ct.CDLL(str(library))
        self.lib.duck_moves.argtypes = [ct.c_char_p, ct.c_uint8, ct.POINTER(ct.c_uint64)]
        self.lib.duck_moves.restype = ct.c_bool
        self.lib.duck_has_move.argtypes = [ct.c_char_p, ct.c_uint8]
        self.lib.duck_has_move.restype = ct.c_bool
        self.lib.duck_play.argtypes = [ct.c_char_p, ct.c_uint8, ct.c_char_p, ct.c_char_p, ct.c_size_t]
        self.lib.duck_play.restype = ct.c_int
        self.targets = (ct.c_uint64 * 64)()
        self.after = ct.create_string_buffer(160)

    def check(self, board, duck, moves, move):
        fen = board.fen(en_passant="fen").encode()
        duck_litch = duck ^ 56  # Litch a8=0; python-chess a1=0.
        # Including the full board also checks zero destinations for the
        # opponent, the Duck itself and empty sources.
        if not self.lib.duck_moves(fen, duck_litch, self.targets):
            raise ValueError("destination query rejected")
        expected = [0] * 64
        for allowed in moves:
            expected[allowed.from_square ^ 56] |= 1 << (allowed.to_square ^ 56)
        if list(self.targets) != expected or self.lib.duck_has_move(fen, duck_litch) != bool(moves):
            raise ValueError("legal destinations or fowling differ")
        if move is None:
            return
        captured_king = board.piece_type_at(move.to_square) == chess.KING
        captured = self.lib.duck_play(fen, duck_litch, move.uci().encode(), self.after, len(self.after))
        board.push(move)
        try:
            if captured != int(captured_king) or self.after.value != board.fen(en_passant="fen").encode():
                raise ValueError(f"capture or resulting six-field FEN differs after {move.uci()}")
        finally:
            board.pop()


def run(oracle, seed, first, games):
    counts = Counter()
    digest = hashlib.sha256()
    for game in range(first, first + games):
        for ply, (board, duck, moves, move) in enumerate(turns(seed, game)):
            try:
                oracle.check(board, duck, moves, move)
            except ValueError as err:
                raise ValueError(f"seed={seed} game={game} ply={ply} duck={chess.square_name(duck)} {board.fen()}") from err
            counts["positions"] += 1
            if move is None:
                counts["fowled"] += 1
                counts["winner_white" if board.turn else "winner_black"] += 1
                break
            counts["plies"] += 1
            counts["captures"] += board.is_capture(move)
            counts["promotions"] += move.promotion is not None
            counts["castles"] += board.is_castling(move)
            counts["en_passant"] += board.is_en_passant(move)
            digest.update(f"{game} {ply} {duck} {move.uci()}\n".encode())
            if board.piece_type_at(move.to_square) == chess.KING:
                counts["king_captured"] += 1
                counts["winner_white" if board.turn else "winner_black"] += 1
            else:
                counts["relocations"] += 1
        counts["max_plies"] = max(counts["max_plies"], ply + (move is not None))
        counts["games"] += 1
        if counts["games"] % 1000 == 0:
            print(f"completed {counts['games']} Duck games and {counts['positions']} positions", flush=True)
    return counts, digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine-source", type=Path, default=Path(__file__).resolve().parents[2] / "lib/litch-max")
    parser.add_argument("--seed", type=int, default=20261128)
    parser.add_argument("--start-game", type=int, default=0)
    parser.add_argument("--games", type=int, default=100)
    args = parser.parse_args()
    if args.games < 1 or args.start_game < 0:
        parser.error("supply a positive game count and nonnegative first game")
    engine = args.engine_source.resolve(strict=True)
    revision = subprocess.check_output(["git", "-C", str(engine), "rev-parse", "HEAD"], text=True).strip()
    with tempfile.TemporaryDirectory(prefix="litch-duck-oracle-") as scratch:
        bridge = build_bridge(engine, Path(scratch), Path(__file__).with_suffix(".cpp"))
        counts, path_hash = run(DuckOracle(bridge), args.seed, args.start_game, args.games)
    print(json.dumps(dict(engine=revision, seed=args.seed, first_game=args.start_game,
                          python_chess=chess.__version__, path_sha256=path_hash, counts=counts), sort_keys=True))


if __name__ == "__main__":
    main()
