#!/usr/bin/env python3
"""Generate a reproducible, disjoint 12-ply panel from the pinned CC0 openings."""

import argparse
import csv
import hashlib
import io
import json
from pathlib import Path

import chess
import chess.pgn


SOURCE = "lichess-org/chess-openings@48a8c0e733facfdc9a3723fe882e51ec28014074"
DEFAULT_SALT = "Litch-RFP-independent-20261128"
FILES = {
    "a": "3282e4c9155289a29224f9a85fba0decb46efa35c2fa5e39662d2ac48fb0f793",
    "b": "2744a3890879bd9dce79093147fe5b6c3a9d9d42a3388af698e67b6829be1c48",
    "c": "447bbd4b15d68067b150faf12bf66aa14b18582cf80d736aaa7c0081131806ef",
    "d": "1cf4057a8aece94f27bb3f278ad410ee2844831a642364eeceaafa091dbcceda",
    "e": "48c6f6645b031a5937c8386839debab0e2e48837251687ba1afb6369677f8546",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help=f"local CC0 opening TSVs from {SOURCE}")
    parser.add_argument("--salt", default=DEFAULT_SALT)
    parser.add_argument("--pairs", type=int, default=32)
    parser.add_argument("--first-id", type=int, default=1000)
    parser.add_argument("--exclude", type=Path, action="append", default=[],
                        help="Exclude opening lines and positions present in this extra panel")
    args = parser.parse_args()
    if args.pairs < 1 or args.first_id < 0:
        parser.error("use a positive pair count and non-negative first opening ID")
    old_moves = []
    excluded = [Path(__file__).with_name("classic_strength_1_0.json"), *args.exclude]
    for path in excluded:
        previous = json.loads(path.read_text())
        old_moves.extend(tuple(item["uci_moves"].split()) for item in previous["openings"])
    old_positions = set()
    for line in old_moves:
        board = chess.Board()
        for move in line:
            board.push_uci(move)
            old_positions.add(board.epd())

    eligible = {}
    for family, digest in FILES.items():
        data = (args.checkout / f"{family}.tsv").read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            parser.error(f"{family}.tsv differs from {SOURCE}")
        for row in csv.DictReader(io.StringIO(data.decode("utf-8")), delimiter="\t"):
            game = chess.pgn.read_game(io.StringIO(row["pgn"]))
            moves = tuple(move.uci() for move in game.mainline_moves())[:12]
            if len(moves) < 12 or any(moves[:len(old)] == old or old[:12] == moves for old in old_moves):
                continue
            board = chess.Board()
            for move in moves:
                board.push_uci(move)
            position = board.epd()
            if position in old_positions or board.outcome(claim_draw=True):
                continue
            line = " ".join(moves)
            rank = hashlib.sha256((args.salt + " " + line).encode()).hexdigest()
            if position not in eligible or rank < eligible[position][0]:
                eligible[position] = (rank, family, row["name"], line)

    chosen = []
    unused = []
    for index, family in enumerate("abcde"):
        quota = args.pairs // 5 + (index < args.pairs % 5)
        candidates = sorted(row for row in eligible.values() if row[1] == family)
        chosen.extend(candidates[:quota])
        unused.extend(candidates[quota:])
    if len(chosen) < args.pairs:
        chosen.extend(sorted(unused)[:args.pairs - len(chosen)])
    if len(chosen) != args.pairs:
        parser.error("the excluded panels leave too few distinct eligible positions")
    openings = [dict(id=args.first_id + i, family=family, name=name, uci_moves=line)
                for i, (_, family, name, line) in enumerate(chosen)]
    manifest = dict(source=SOURCE, openings=openings)
    if args.exclude or args.salt != DEFAULT_SALT or args.pairs != 32 or args.first_id != 1000:
        manifest.update(salt=args.salt, excluded_sha256=[hashlib.sha256(p.read_bytes()).hexdigest() for p in excluded])
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
