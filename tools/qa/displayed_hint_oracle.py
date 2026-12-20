#!/usr/bin/env python3
"""Check the actual native V3.3 board's foreground chess Hint and staged Duck relocation."""
import argparse
from collections import Counter
import hashlib
import itertools
import json
from pathlib import Path
import random
import subprocess
import time

import chess
from duck_move_oracle import DuckBoard, turns

NO_DUCK = 255


def classic_positions(seed, game):
    rng = random.Random((seed << 32) ^ game)
    board = chess.Board()
    while True:
        legal = list(board.legal_moves)
        if not legal or board.is_insufficient_material() or board.halfmove_clock >= 100 or board.is_repetition(3):
            return
        if board.ply():
            yield board.ply(), NO_DUCK, board.fen(en_passant="fen")
        captures = [move for move in legal if board.is_capture(move)]
        favor_capture = game % 3 != 0 and captures and rng.random() < 0.72
        board.push(rng.choice(captures if favor_capture else legal))


def positions(variant, seed, first_game, stride):
    for game in itertools.count(first_game, stride):
        if variant == "classic":
            for ply, duck, fen in classic_positions(seed, game):
                yield game, ply, duck, fen
        else:
            for ply, (board, duck, _, move) in enumerate(turns(seed, game)):
                if move is not None:
                    yield game, ply, duck ^ 56, board.fen(en_passant="fen")


def check(row, report, counts, source_leds, endpoints=False):
    game, ply, duck, fen = row
    fields = report.split()
    if endpoints and fields.pop() != "held-target":
        raise ValueError("executable did not verify the held destination")
    if source_leds and fields.pop() != "source-leds":
        raise ValueError("executable did not verify both source LED phases")
    _, reported_game, reported_ply, reported_duck, uci, duck_from, duck_to, sequence = fields
    if (int(reported_game), int(reported_ply), int(reported_duck)) != (game, ply, duck) or int(sequence) < 1:
        raise ValueError("wrong position identity or missing output frame")
    board = chess.Board(fen) if duck == NO_DUCK else DuckBoard(fen)
    move = chess.Move.from_uci(uci)
    legal = board.legal_moves if duck == NO_DUCK else board.moves_with_duck(duck ^ 56)
    if move not in legal:
        raise ValueError(f"illegal displayed move {uci}")
    start, end = int(duck_from), int(duck_to)
    counts["shown_chess_moves"] += 1
    counts["white" if board.turn else "black"] += 1
    counts["captures"] += board.is_capture(move)
    counts["castles"] += board.is_castling(move)
    counts["en_passant"] += board.is_en_passant(move)
    counts["promotions"] += move.promotion is not None
    if endpoints:
        counts["held_destinations"] += 1
        counts["capture_promotion_landings"] += bool(move.promotion and board.is_capture(move))
    captured_king = board.piece_type_at(move.to_square) == chess.KING
    if duck == NO_DUCK or captured_king:
        if start != NO_DUCK or end != NO_DUCK:
            raise ValueError("unexpected Duck relocation")
        if duck == NO_DUCK:
            counts["checked"] += board.is_check()
        else:
            counts["king_captures"] += 1
    else:
        board.push(move)
        if start != duck or end == start or not 0 <= end < 64 or board.piece_at(end ^ 56) is not None:
            raise ValueError(f"illegal displayed Duck relocation {start} -> {end}")
        counts["shown_duck_relocations"] += 1
    counts["positions"] += 1
    return f"{game} {ply} {duck} {fen} {uci} {start} {end}\n"


def run(args):
    program = args.program.resolve(strict=True)
    backend, policy = subprocess.check_output([program, "--identity"], text=True).strip().split()
    if args.expect_policy and policy != args.expect_policy:
        raise ValueError(f"expected search policy {args.expect_policy} but executable selects {policy}")
    seed = args.seed if args.seed is not None else (20261129 if args.variant == "classic" else 20261128)
    rows = positions(args.variant, seed, args.start_game, args.game_stride)
    rows = itertools.islice(rows, args.skip, args.skip + args.positions)
    counts = Counter()
    digest = hashlib.sha256()
    start = time.monotonic()
    source_leds = args.source_leds or args.endpoints
    command = [program]
    if args.endpoints:
        command.append("--endpoints")
    elif source_leds:
        command.append("--source-leds")
    while chunk := list(itertools.islice(rows, args.batch)):
        request = "".join(f"{game} {ply} {duck} {fen}\n" for game, ply, duck, fen in chunk)
        result = subprocess.run(command, input=request, capture_output=True, text=True)
        if result.returncode:
            raise ValueError(f"after {counts['positions']} positions: {result.stderr.strip()}")
        reports = [line for line in result.stdout.splitlines() if line.startswith("H ")]
        if len(reports) != len(chunk):
            raise ValueError(f"expected {len(chunk)} displayed positions, received {len(reports)}")
        for row, report in zip(chunk, reports):
            try:
                digest.update(check(row, report, counts, source_leds, args.endpoints).encode())
            except ValueError as error:
                raise ValueError(f"seed={seed}, input={row}, report={report}") from error
        if args.log_every and counts["positions"] % args.log_every < len(chunk):
            print(f"checked {counts['positions']} {args.variant} positions", flush=True)
    if counts["positions"] != args.positions:
        raise ValueError(f"expected {args.positions} positions, got {counts['positions']}")
    return dict(variant=args.variant, seed=seed, start_game=args.start_game, game_stride=args.game_stride,
                skip=args.skip, elapsed_s=round(time.monotonic() - start, 3), counts=counts,
                evaluator=backend, search_policy=policy, program_sha256=hashlib.sha256(program.read_bytes()).hexdigest(),
                source_leds=source_leds, held_destinations=args.endpoints,
                python_chess=chess.__version__, summary_sha256=digest.hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--program", type=Path, required=True, help="native test_displayed_hint_oracle_manual executable")
    parser.add_argument("--variant", required=True, choices=("classic", "duck"))
    parser.add_argument("--positions", type=int, default=1000)
    parser.add_argument("--seed", type=int)
    parser.add_argument("--start-game", type=int, default=0)
    parser.add_argument("--game-stride", type=int, default=1)
    parser.add_argument("--skip", type=int, default=0, help="skip this many generated nonterminal positions")
    parser.add_argument("--batch", type=int, default=512)
    parser.add_argument("--log-every", type=int, default=10000)
    parser.add_argument("--expect-policy", help="reject an executable built with another Classic search policy")
    parser.add_argument("--source-leds", action="store_true", help="sample the shown mover's semantic and mapped LED cadence")
    parser.add_argument("--endpoints", action="store_true",
                        help="also lift the mover and verify capture-removal and destination emitters")
    args = parser.parse_args()
    if min(args.positions, args.batch, args.game_stride) < 1 or min(args.start_game, args.skip, args.log_every) < 0:
        parser.error("positions, batch and stride must be positive; start, skip and log interval must be nonnegative")
    print(json.dumps(run(args), sort_keys=True))


if __name__ == "__main__":
    main()
