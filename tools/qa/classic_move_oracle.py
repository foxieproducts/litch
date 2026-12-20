#!/usr/bin/env python3
"""Play seeded Classic games to terminal and compare every legal move with python-chess."""
import argparse
import collections
import ctypes as ct
import hashlib
import json
from pathlib import Path
import random
import subprocess
import tempfile

import chess


def build_bridge(engine, work, source=Path(__file__).with_suffix(".cpp")):
    subprocess.run(["cmake", "-S", str(engine), "-B", str(work / "build"), "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_POSITION_INDEPENDENT_CODE=ON", "-DBUILD_TESTING=OFF"], check=True)
    subprocess.run(["cmake", "--build", str(work / "build"), "--parallel", "2"], check=True)
    bridge = work / (source.stem + ".so")
    subprocess.run(["c++", "-O2", "-std=c++17", "-shared", "-fPIC", "-I" + str(engine / "include"),
                    "-I" + str(engine / "vendor/mcu-max/src"),
                    "-I" + str(engine / "third_party/foxie_embedded/include"),
                    str(source), str(work / "build/liblitch_max.a"),
                    "-o", str(bridge)], check=True)
    return bridge


class Oracle:
    def __init__(self, bridge):
        self.lib = ct.CDLL(str(bridge))
        self.lib.oracle_reset.argtypes = self.lib.oracle_play.argtypes = [ct.c_char_p]
        self.lib.oracle_reset.restype = self.lib.oracle_play.restype = ct.c_bool
        self.lib.oracle_fen.argtypes = [ct.c_char_p, ct.c_size_t]
        self.lib.oracle_fen.restype = ct.c_bool
        self.lib.oracle_moves.argtypes = [ct.POINTER(ct.c_uint16), ct.c_uint, ct.POINTER(ct.c_uint)]
        self.lib.oracle_moves.restype = ct.c_int
        self.moves = (ct.c_uint16 * 256)()
        self.flags = ct.c_uint()
        self.fen = ct.create_string_buffer(128)

    def compare(self, board, check_fen):
        moves = list(board.legal_moves)
        size = self.lib.oracle_moves(self.moves, len(self.moves), ct.byref(self.flags))
        expected = sorted(m.from_square | m.to_square << 6 | (m.promotion or 0) << 12 for m in moves)
        flags = int(board.turn) | int(board.is_check()) << 1
        if not moves:
            flags |= int(board.is_checkmate()) << 2 | int(board.is_stalemate()) << 3
        if size != len(expected) or sorted(self.moves[:size]) != expected or self.flags.value != flags:
            raise ValueError(f"legal moves, side or terminal state differ at {board.fen()}")
        if check_fen:
            if not self.lib.oracle_fen(self.fen, len(self.fen)):
                raise ValueError("failed to export a Classic position")
            # The retained game API delegates reversible and fullmove counters to its caller.
            actual = chess.Board(self.fen.value.decode()).fen().split()[:4]
            if actual != board.fen().split()[:4]:
                raise ValueError(f"game export differs at {board.fen()}: {actual}")
        return moves


def terminal(board, moves):
    if not moves:
        return "checkmate" if board.is_check() else "stalemate"
    if board.is_insufficient_material():
        return "insufficient_material"
    if board.halfmove_clock >= 100:
        return "fifty_moves"
    if board.is_repetition(3):
        return "threefold_repetition"
    return None


def campaign(oracle, seed, first, games):
    counts = collections.Counter()
    for number in range(first, first + games):
        rng = random.Random(seed + number * 97)
        board = chess.Board()
        if not oracle.lib.oracle_reset(chess.STARTING_FEN.encode()):
            raise ValueError("failed to start a Classic game")
        try:
            while True:
                moves = oracle.compare(board, board.ply() % 32 == 0)
                counts["positions"] += 1
                counts["legal_moves_compared"] += len(moves)
                outcome = terminal(board, moves)
                if outcome:
                    counts[outcome] += 1
                    break
                played = rng.choice(moves)
                counts["castles"] += board.is_castling(played)
                counts["en_passant"] += board.is_en_passant(played)
                if played.promotion:
                    counts["promote_" + chess.piece_name(played.promotion)] += 1
                if not oracle.lib.oracle_play(played.uci().encode()):
                    raise ValueError(f"game rejected a legal move {played} at {board.fen()}")
                board.push(played)
        except ValueError as error:
            raise ValueError(f"seed {seed}, game {number}, ply {board.ply()}: {error}") from error
        counts["games"] += 1
        if counts["games"] % 1000 == 0:
            print(f"completed {counts['games']} games and {counts['positions']} positions", flush=True)
    return dict(counts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine-source", type=Path, default=Path(__file__).resolve().parents[2] / "lib/litch-max")
    parser.add_argument("--seed", type=int, default=20261119)
    parser.add_argument("--start-game", type=int, default=0)
    parser.add_argument("--games", type=int, default=100)
    args = parser.parse_args()
    if args.start_game < 0 or args.games < 1:
        parser.error("use a nonnegative first game and a positive game count")
    engine = args.engine_source.resolve(strict=True)
    revision = subprocess.check_output(["git", "-C", str(engine), "rev-parse", "HEAD"], text=True).strip()
    dirty = bool(subprocess.check_output(["git", "-C", str(engine), "status", "--porcelain"]))
    with tempfile.TemporaryDirectory(prefix="litch-rules-") as work:
        bridge = build_bridge(engine, Path(work))
        library_sha = hashlib.sha256(bridge.read_bytes()).hexdigest()
        oracle = Oracle(bridge)
        counts = campaign(oracle, args.seed, args.start_game, args.games)
    print(json.dumps(dict(engine=revision, source_dirty=dirty, bridge_sha256=library_sha,
                          python_chess=chess.__version__, seed=args.seed,
                          start_game=args.start_game, counts=counts), sort_keys=True))


if __name__ == "__main__":
    main()
