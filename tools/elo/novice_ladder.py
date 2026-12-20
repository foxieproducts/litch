#!/usr/bin/env python3
"""Measure ten Classic CPU levels against independently published Lucas Chess rungs."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path

import chess.engine

from paired_panel import RECEIPT, anchored_rating, run_pair, select_openings, summarize_samples
from run_match import score_for_a
from s3_work_budget import S3WorkBudget, file_sha


# Two preselected opponents bracket each product target on the Lucas scale.
# See the opponent configuration and its limitations in README.md.
RUNGS = (("Wolf", 221), ("Lion", 383), ("Rat", 488), ("Snake", 503), ("Bear", 556),
         ("Crocodile", 691), ("Hippo", 854), ("Rhino", 959), ("Shark", 1063),
         ("Bulldog", 1131), ("Knight", 1200), ("Eagle", 1298), ("Steven", 1400))
MATCHUPS = ((0, 1), (1, 2), (3, 4), (4, 5), (5, 6),
            (6, 7), (7, 8), (8, 9), (9, 10), (11, 12))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--irina", type=Path, required=True)
    parser.add_argument("--irina-book", type=Path, required=True)
    parser.add_argument("--model", type=Path, help="Full independent physical capture model for this build")
    parser.add_argument("--verify-static-against", type=Path,
                        help="Replay every Litch turn and compare the move, score, depth, and nodes")
    parser.add_argument("--pairs", type=int, default=24, help="Distinct opening pairs per level")
    parser.add_argument("--offset", type=int, default=0, help="Offset in the fixed 75-opening permutation")
    parser.add_argument("--opening-receipt", type=Path, default=RECEIPT)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--levels", nargs="+", type=int, choices=range(1, 11), default=range(1, 11))
    parser.add_argument("--opponents", nargs=2, choices=[name for name, _ in RUNGS],
                        help="Choose the two Lucas anchors for a single-level comparison")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.pairs < 2 or args.offset < 0 or args.jobs < 1:
        parser.error("invalid pair count, offset, or worker count")
    if args.opponents and (len(args.levels) != 1 or len(set(args.opponents)) != 2):
        parser.error("a custom bracket needs one selected level and two distinct opponents")
    if args.output.exists():
        parser.error("output already exists")
    irina, book, engine = (p.resolve(strict=True) for p in (args.irina, args.irina_book, args.engine))
    with chess.engine.SimpleEngine.popen_uci(str(irina)) as opponent:
        if opponent.id.get("name") != "Irina 0.24":
            parser.error("this opponent table requires Irina 0.24")
    openings = select_openings(args.opening_receipt, args.offset, args.pairs)
    levels = {}
    budgets = {level: S3WorkBudget(args.model, level, engine) for level in args.levels} if args.model else {}
    brackets = {level: [RUNGS[i] for i in MATCHUPS[level - 1]] for level in args.levels}
    if args.opponents:
        published = dict(RUNGS)
        brackets[args.levels[0]] = [(name, published[name]) for name in args.opponents]

    def play(task):
        level, index = task
        opening = openings[index]
        personality, anchor = brackets[level][index % 2]
        options = {"Personality": personality, "OwnBook": personality in ("Rat", "Snake", "Knight", "Steven"),
                   "OwnBookFile": str(book)}
        budget = budgets.get(level)
        players = [(engine, {"LitchCpuPolicy": True, "Difficulty": level},
                    chess.engine.Limit(nodes=budget.nodes if budget else 4096), budget),
                   (irina, options, chess.engine.Limit(depth=2 if personality in ("Rat", "Snake") else 1), None)]
        pair, samples = run_pair(opening, players, 1000, None, args.verify_static_against)
        pair.update(opponent=personality, opponent_rating=anchor)
        return pair, samples[0]

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for level in dict.fromkeys(args.levels):
            pairs, moves = [], []
            for pair, sample in pool.map(play, [(level, i) for i in range(args.pairs)]):
                pairs.append(pair)
                moves.extend(sample)
            wdl = Counter(score_for_a(game["result"], color == 0)
                          for pair in pairs for color, game in enumerate(pair["games"]))
            levels[level] = {"wdl": [wdl[x] for x in (1, .5, 0)],
                             "lucas_rating": anchored_rating(pairs), "host": summarize_samples(moves), "pairs": pairs}
            print(level, levels[level]["wdl"], levels[level]["lucas_rating"], flush=True)
    report = {"engine_sha256": file_sha(engine), "irina_sha256": file_sha(irina),
              "s3_model_sha256": file_sha(args.model) if args.model else None,
              "static_control_sha256": file_sha(args.verify_static_against) if args.verify_static_against else None,
              "book_sha256": file_sha(book), "opening_receipt_sha256": file_sha(args.opening_receipt),
              "offset": args.offset, "pairs_per_level": args.pairs, "levels": levels}
    with args.output.open("x") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")
    return int(any(v["lucas_rating"] is None for v in levels.values()))


if __name__ == "__main__":
    raise SystemExit(main())
