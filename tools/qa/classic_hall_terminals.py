"""Drive the V3.3 Hall coordinator through complete games and check each state against python-chess."""
import argparse
from collections import Counter
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import random
import subprocess
import time
import chess


@contextmanager
def firmware(binary):
    proc = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
    try:
        yield proc
    finally:
        proc.stdin.close()
        if proc.wait(timeout=10) != 0:
            raise RuntimeError("firmware Hall driver exited with an error")


def position_key(board):
    return " ".join(board.fen(en_passant="legal").split()[:4])


def state(board, repetition):
    if board.is_checkmate():
        return 0, "checkmate", 1, 1, 2 if board.turn else 1
    if board.is_stalemate():
        return 1, "stalemate", 2, 2, 3
    if board.is_insufficient_material():
        return 4, "insufficient_material", 3, 2, 3
    if repetition >= 3:
        return 2, "threefold_repetition", 3, 2, 3
    if board.halfmove_clock >= 100:
        return 3, "fifty_moves", 3, 2, 3
    return 0, "ongoing", 0, 0, 0


def encode_move(board, move):
    source, target = move.from_square, move.to_square
    capture = target if board.is_capture(move) else None
    if board.is_en_passant(move):
        capture = target - 8 if board.turn else target + 8
    rook_from = rook_to = None
    if board.is_castling(move):
        rank = chess.square_rank(source)
        kingside = chess.square_file(target) == 6
        rook_from, rook_to = (chess.square(file, rank) for file in ((7, 5) if kingside else (0, 3)))
    squares = [64 if s is None else s ^ 56 for s in (source, target, capture, rook_from, rook_to)]
    return "M " + " ".join(map(str, squares)) + " " + (chess.piece_symbol(move.promotion) if move.promotion else "-")


def fixtures(seed, random_games):
    # Canonical starts include genuine White and Black mate and a capture.
    for name, moves in [
            ("fools-mate", "f2f3 e7e5 g2g4 d8h4"), ("scholars-mate", "e2e4 e7e5 f1c4 b8c6 d1h5 g8f6 h5f7"),
            ("knight-return", "g1f3 g8f6 f3g1 f6g8 " * 2)]:
        yield name, chess.Board(), moves.split(), None
    # Legal and expired EP rights affect repetition differently after the same knight cycle.
    for name, pawn in [("ep-inert", "8"), ("ep-legal", "3p4")]:
        fen = f"4k1n1/8/8/8/{pawn}/8/4P3/4K1N1 w - - 0 1"
        line = ("e2e4 " + "g8f6 g1f3 f6g8 f3g1 " * 2 + ("g8f6" if name == "ep-legal" else "")).split()
        yield name, chess.Board(fen), line, None
    castle = chess.Board("1n2k3/8/8/8/8/8/8/1N2K2R w K - 0 1")
    castle_line = ("e1g1 " + "b8a6 b1a3 a6b8 a3b1 " * 2).split()
    yield "white-castle-repetition", castle.copy(stack=False), castle_line, None
    black_line = [chess.Move(m.from_square ^ 56, m.to_square ^ 56).uci() for m in map(chess.Move.from_uci, castle_line)]
    yield "black-castle-repetition", castle.mirror(), black_line, None
    # Four color/file transforms of one-ply decisive endgames and a long,
    # seeded nonrepeating rook ending. All roots begin with a real zero clock.
    ends = [("stalemate", "7k/5K2/4Q3/8/8/8/8/8 w - - 0 1", "e6g6"),
            ("dead-capture", "4k3/4n3/3B4/8/8/8/8/K7 w - - 0 1", "d6e7"),
            ("fifty", "1r4k1/8/8/8/8/8/8/1R4K1 w - - 0 1", None)]
    for name, fen, uci in ends:
        for variant in range(4):
            board = chess.Board(fen)
            move = chess.Move.from_uci(uci) if uci else None
            if variant & 1:
                board = board.mirror()
                if move: move = chess.Move(move.from_square ^ 56, move.to_square ^ 56)
            if variant & 2:
                board = board.transform(chess.flip_horizontal)
                if move: move = chess.Move(move.from_square ^ 7, move.to_square ^ 7)
            yield f"{name}-{variant}", board, [move.uci()] if move else None, random.Random(seed + 37 * variant)
    for game in range(random_games):
        yield f"uniform-start-{game}", chess.Board(), None, random.Random(seed + 97 * game)


def campaign(proc, seed, count, duty):
    totals = Counter()
    trace = hashlib.sha256()
    def command(text):
        proc.stdin.write(text + "\n")
        proc.stdin.flush()
        return proc.stdout.readline().rstrip()
    profile = command("P")
    for name, board, line, rng in fixtures(seed, count):
        seen = Counter()
        sent = "R " + board.fen()
        for ply in range(1201):
            started = time.monotonic()
            response = command(sent)
            if "\t" not in response:
                raise ValueError(f"{name} ply {ply}: missing worker reply for {sent}, {board.fen()}")
            fen, raw = response.rstrip().split("\t")
            clock, repeat, check, mate, stale, draw, home, running, timeout, active, occupancy, archive, winner, paused, white_ms, black_ms = map(int, raw.split())
            key = position_key(board)
            seen[key] += 1
            reason, label, home_expected, outcome, won = state(board, seen[key])
            expected = (key, board.halfmove_clock, seen[key], int(board.is_check()), int(board.is_checkmate()),
                        int(board.is_stalemate()), reason, home_expected, int.from_bytes(board.occupied.to_bytes(8, "little"), "big"), outcome, won)
            actual = (position_key(chess.Board(fen)), clock, repeat, check, mate, stale, draw, home, occupancy, archive, winner)
            if actual != expected or board.is_repetition(3) != (seen[key] >= 3):
                raise ValueError(f"{name} ply {ply} {board.fen()}: observed {actual}, expected {expected}")
            if timeout or (home_expected and running) or (ply and not home_expected and (not running or active != int(not board.turn))):
                raise ValueError(f"{name} ply {ply}: wrong timer, running={running} active={active} timeout={timeout}")
            if ply:
                # Test the clock independently of time spent picking up and settling a piece.
                # An idle 37 ms frame charges only the active side of a running clock.
                next_fen, next_raw = command("T").split("\t")
                next_values = list(map(int, next_raw.split()))
                expected_times = [white_ms, black_ms]
                if running and not paused:
                    expected_times[int(not board.turn)] -= 37
                if (next_fen != fen or next_values[:-2] != list(map(int, raw.split()))[:-2]
                        or next_values[-2:] != expected_times):
                    raise ValueError(f"{name} ply {ply}: idle timer expected {expected_times}, received {next_values[-2:]}")
                totals["idle_clock_probes"] += 1
            totals["positions"] += 1
            trace.update(f"{name}\t{ply}\t{sent}\t{actual}\n".encode())
            if label != "ongoing":
                if line is not None and ply != len(line):
                    raise ValueError(f"{name} adjudicated before its full legal sequence")
                totals[label] += 1
                totals["games"] += 1
                break
            if line is not None:
                move = chess.Move.from_uci(line[ply])
            else:
                moves = sorted(board.legal_moves, key=chess.Move.uci)
                if name.startswith("fifty-"):
                    candidates = []
                    for m in moves:
                        if board.is_zeroing(m):
                            continue
                        board.push(m)
                        if seen[position_key(board)] < 2 and not board.is_checkmate() and not board.is_stalemate():
                            candidates.append(m)
                        board.pop()
                    moves = candidates
                move = rng.choice(moves)
            if not board.is_legal(move):
                raise ValueError(f"{name} ply {ply}: invalid fixture move {move}")
            sent = encode_move(board, move)
            totals["plies"] += 1
            totals["captures"] += board.is_capture(move)
            totals["en_passant"] += board.is_en_passant(move)
            totals["castles"] += board.is_castling(move)
            totals["promotions"] += bool(move.promotion)
            board.push(move)
            # One serial lane. Also cap its duty cycle on hosts without a nice entitlement.
            time.sleep((time.monotonic() - started) * (1 / duty - 1))
        else:
            raise ValueError(f"{name}: game did not terminate in 1200 plies")
    return {**totals, "trace_sha256": trace.hexdigest(), "python_chess": chess.__version__, "seed": seed,
            "firmware_policy": profile, "driver_sha256": hashlib.sha256(Path(proc.args[0]).read_bytes()).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--driver", type=Path, required=True, help="native test_classic_hall_terminals_manual executable")
    parser.add_argument("--seed", type=int, default=20261128)
    parser.add_argument("--random-games", type=int, default=4)
    parser.add_argument("--duty", type=float, default=0.2, help="fraction of one host lane used between plies")
    args = parser.parse_args()
    if not 0 < args.duty <= 1 or args.random_games < 0:
        parser.error("use 0 < duty <= 1 and a nonnegative random game count")
    with firmware(args.driver.resolve(strict=True)) as proc:
        print(json.dumps(campaign(proc, args.seed, args.random_games, args.duty), sort_keys=True))


if __name__ == "__main__":
    main()
