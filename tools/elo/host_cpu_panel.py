#!/usr/bin/env python3
"""Play the six firmware benchmark positions through the host CPU policy."""
import argparse
import json
from pathlib import Path
import re
import statistics
import time

import chess
import chess.engine
import numpy as np

from s3_work_budget import file_sha


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path)
    parser.add_argument("--nodes", type=int, default=1800000, help="Ceiling, additionally clamped by CPU level")
    parser.add_argument("--levels", nargs="+", type=int, choices=range(1, 12), default=range(1, 12))
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.nodes < 1 or args.repetitions < 1 or args.output.exists():
        parser.error("positive nodes and repetitions, and a new output path, are required")
    source = Path(__file__).resolve().parents[2] / "src" / "engine_benchmark.cpp"
    positions = re.findall(r'\{\s*"([A-Za-z0-9_]+)"\s*,\s*"([^"]+)"\s*,', source.read_text())
    if len(positions) != 6:
        raise ValueError("the production benchmark cases changed; verify their names and FENs")
    samples = []
    path = args.engine.resolve(strict=True)
    with chess.engine.SimpleEngine.popen_uci(str(path), timeout=120) as engine:
        options = {"LitchCpuPolicy": True, "Seed": 5}
        if "MeasureLatency" in engine.options:
            options["MeasureLatency"] = True
        engine.configure(options)
        for level in args.levels:
            engine.configure({"Difficulty": level})
            for _ in range(args.repetitions):
                for name, fen in positions:
                    board = chess.Board(fen)
                    begin = time.monotonic_ns()
                    result = engine.play(board, chess.engine.Limit(nodes=args.nodes),
                                         game=object(), info=chess.engine.INFO_BASIC)
                    elapsed_ms = (time.monotonic_ns() - begin) / 1000000
                    if result.move not in board.legal_moves:
                        raise ValueError(f"illegal result at {name}, level {level}")
                    diagnostic = json.loads(result.info["string"])
                    samples.append({"position": name, "level": level, "move": result.move.uci(),
                                    "host_ms": elapsed_ms, "diagnostic": diagnostic})
            panel = [s["host_ms"] for s in samples if s["level"] == level]
            print(f"{level}: host median {statistics.median(panel):.2f} ms, p95 {np.percentile(panel, 95):.2f} ms")
    with args.output.open("x") as stream:
        json.dump({"engine_sha256": file_sha(path), "panel_source_sha256": file_sha(source),
                   "requested_nodes": args.nodes, "samples": samples}, stream, indent=2)
        stream.write("\n")


if __name__ == "__main__":
    main()
