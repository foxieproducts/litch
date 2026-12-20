#!/usr/bin/env python3
"""Measure a Classic level at explicit work against several Stockfish 17.1 settings."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path

import chess.engine

from paired_panel import (RECEIPT, anchored_rating, reference_work, run_pair, select_openings,
                          summarize_reference_work, summarize_samples)
from run_match import score_for_a
from s3_work_budget import S3WorkBudget, file_sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    work = parser.add_mutually_exclusive_group(required=True)
    work.add_argument("--model", type=Path, help="Physical model for this executable and deadline")
    work.add_argument("--nodes", type=int, help="Fixed host work independent of board time")
    parser.add_argument("--stockfish", type=Path, required=True)
    parser.add_argument("--settings", type=int, nargs="+", default=[2000, 2200, 2400])
    parser.add_argument("--level", type=int, choices=range(1, 12), default=11)
    parser.add_argument("--pairs-per-setting", type=int, default=12)
    parser.add_argument("--offset", type=int, default=36)
    parser.add_argument("--opening-receipt", type=Path, default=RECEIPT)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    count = args.pairs_per_setting * len(args.settings)
    if (count < 1 or args.jobs < 1 or args.offset < 0 or
            len(args.settings) != len(set(args.settings)) or args.output.exists()):
        parser.error("use distinct ratings, a positive number of pairs, a valid offset and a fresh output")
    engine, sf = (p.resolve(strict=True) for p in (args.engine, args.stockfish))
    if args.nodes is not None and args.nodes < 1:
        parser.error("fixed work must be positive")
    budget = S3WorkBudget(args.model, args.level, engine) if args.model else None
    nodes = budget.nodes if budget else args.nodes
    with chess.engine.SimpleEngine.popen_uci(str(sf)) as reference:
        if reference.id.get("name") != "Stockfish 17.1":
            parser.error("this campaign reproduces the Stockfish 17.1 settings")
        for target in args.settings:
            reference.options["UCI_Elo"].parse(target)
    openings = select_openings(args.opening_receipt, args.offset, count)
    def play(index):
        opening = openings[index]
        target = args.settings[index % len(args.settings)]
        players = [(engine, {"Difficulty": args.level, "LitchCpuPolicy": True},
                    chess.engine.Limit(nodes=nodes), budget),
                   (sf, {"UCI_LimitStrength": True, "UCI_Elo": target, "Threads": 1, "Hash": 64},
                    chess.engine.Limit(time=1.0), None)]
        pair, samples = run_pair(opening, players, 1000, None)
        pair["opponent_rating"] = target
        return pair, samples
    pairs, moves, reference_moves = [], [], []
    work_by_setting = {target: [] for target in args.settings}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for pair, (sample, reference_sample) in pool.map(play, range(count)):
            pairs.append(pair)
            moves.extend(sample)
            reference_moves.extend(reference_sample)
            work_by_setting[pair["opponent_rating"]].extend(map(reference_work, reference_sample))
            print(pair["id"], pair["opponent_rating"], [g["result"] for g in pair["games"]], flush=True)
    scores = {}
    for target in args.settings:
        tally = Counter(score_for_a(game["result"], color == 0) for pair in pairs
                        if pair["opponent_rating"] == target for color, game in enumerate(pair["games"]))
        scores[str(target)] = [tally[s] for s in (1, .5, 0)]
    result = {"stockfish_sha256": file_sha(sf), "engine_sha256": file_sha(engine),
              "s3_model_sha256": budget.sha256 if budget else None, "node_budget": nodes, "level": args.level,
              "opening_receipt_sha256": file_sha(args.opening_receipt), "wdl_by_nominal_rating": scores,
              "nominal_stockfish_performance": anchored_rating(pairs), "host": summarize_samples(moves),
              "stockfish_host": summarize_samples(reference_moves),
              "stockfish_by_nominal_setting": {rating: summarize_reference_work(work)
                                               for rating, work in work_by_setting.items()}, "pairs": pairs}
    with args.output.open("x") as stream:
        json.dump(result, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(scores, result["nominal_stockfish_performance"])
    return int(result["nominal_stockfish_performance"] is None)


if __name__ == "__main__":
    raise SystemExit(main())
