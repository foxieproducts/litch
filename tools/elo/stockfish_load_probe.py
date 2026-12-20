#!/usr/bin/env python3
"""Repeat identical one-second Stockfish searches to measure host contention."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import statistics
import time

import chess
import chess.engine
import numpy as np

from paired_panel import RECEIPT
from s3_work_budget import file_sha


SETTINGS = (1320, 1600, 1800, 2000, 2400, 2600, 2800, 3000)
POSITIONS = (3, 22, 39, 61)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stockfish", type=Path, required=True)
    parser.add_argument("--label", required=True, help="Which other benchmark jobs are active")
    parser.add_argument("--jobs", type=int, default=1, help="Concurrent single-threaded probe processes")
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--compare", type=Path, help="Earlier probe with the same positions and search settings")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.jobs < 1 or args.repetitions < 1:
        parser.error("use positive jobs and repetitions, and a new output")
    sf = args.stockfish.resolve(strict=True)
    openings = {o["id"]: o["uci_moves"] for o in json.loads(RECEIPT.read_text())["openings"]}
    cells = [(rating, POSITIONS[(i + shift) % len(POSITIONS)]) for i, rating in enumerate(SETTINGS)
             for shift in (0, 1)]
    configuration = {"stockfish": "Stockfish 17.1", "stockfish_sha256": file_sha(sf),
                     "threads": 1, "hash_mib": 64, "movetime_ms": 1000, "limit_strength": True,
                     "opening_receipt_sha256": file_sha(RECEIPT), "cells": [list(v) for v in cells],
                     "repetitions": args.repetitions, "machine_architecture": platform.machine()}
    previous = None
    if args.compare:
        previous = json.loads(args.compare.read_text())
        if previous["configuration"] != configuration:
            parser.error("comparison requires equal binary, settings, positions and repetitions")

    def search(task):
        repetition, rating, ident = task
        board = chess.Board()
        for move in openings[ident].split():
            board.push_uci(move)
        with chess.engine.SimpleEngine.popen_uci(str(sf)) as engine:
            if engine.id.get("name") != configuration["stockfish"]:
                raise ValueError("expected Stockfish 17.1")
            engine.configure({"Threads": 1, "Hash": 64, "UCI_LimitStrength": True, "UCI_Elo": rating,
                              "Clear Hash": None})
            engine.ping()
            start = time.monotonic_ns()
            result = engine.play(board, chess.engine.Limit(time=1), game=object(), info=chess.engine.INFO_BASIC)
            elapsed = (time.monotonic_ns() - start) / 1e6
            if result.move not in board.legal_moves:
                raise ValueError("missing or illegal Stockfish reference move")
        return {"repetition": repetition, "rating": rating, "opening_id": ident, "move": result.move.uci(),
                "host_ms": elapsed, "uci_ms": result.info["time"] * 1000, "nodes": result.info["nodes"],
                "nps": result.info["nps"], "depth": result.info["depth"]}

    # Rotate ordering across repetitions so one setting does not always see a
    # single phase of the other jobs. Each search starts a fresh engine.
    tasks = [(rep, *cells[(i + 5 * rep) % len(cells)])
             for rep in range(args.repetitions) for i in range(len(cells))]
    start_time = datetime.now(timezone.utc).isoformat()
    load = os.getloadavg()
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        samples = list(pool.map(search, tasks))
    medians = {}
    for rating, ident in cells:
        group = [r for r in samples if r["rating"] == rating and r["opening_id"] == ident]
        medians[f"{rating}-{ident}"] = {k: statistics.median(r[k] for r in group)
                                       for k in ("host_ms", "uci_ms", "nodes", "nps", "depth")}
    report = {"configuration": configuration, "label": args.label, "jobs": args.jobs,
              "started_utc": start_time, "finished_utc": datetime.now(timezone.utc).isoformat(),
              "load_averages_before": load, "load_averages_after": os.getloadavg(),
              "logical_cpus": os.cpu_count(), "samples": samples, "cell_medians": medians}
    if previous:
        ratios = [row["nps"] / previous["cell_medians"][k]["nps"] for k, row in medians.items()]
        report["comparison"] = {"earlier_label": previous["label"], "earlier_sha256": file_sha(args.compare),
                                "nps_ratio_current_to_earlier_p05_median_p95":
                                    np.percentile(ratios, [5, 50, 95]).tolist()}
    with args.output.open("x") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(f"{len(samples)} searches, median per-cell NPS {statistics.median(m['nps'] for m in medians.values()):.0f}")
    if previous:
        print(report["comparison"])


if __name__ == "__main__":
    main()
