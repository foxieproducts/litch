#!/usr/bin/env python3
"""Compare recorded chess moves using fixed-work Stockfish WDL scores."""
from __future__ import annotations

import argparse
import json
import statistics
import time
from pathlib import Path
from typing import Any

import chess
import chess.engine

try:  # Also support direct execution from the tools/elo directory.
    from .s3_work_budget import file_sha
except ImportError:
    from s3_work_budget import file_sha


SCHEMA = "litch.position-referee.v1"
INFO = chess.engine.INFO_SCORE | chess.engine.INFO_PV | chess.engine.INFO_BASIC


def expected_score_x2000(wdl: list[int]) -> int:
    """Return integer expected score on a 2,000-unit scale (2*W + D)."""
    if len(wdl) != 3 or any(type(value) is not int or value < 0 for value in wdl):
        raise ValueError(f"invalid UCI WDL triplet: {wdl!r}")
    if sum(wdl) != 1000:
        raise ValueError(f"UCI WDL must sum to 1000: {wdl!r}")
    return 2 * wdl[0] + wdl[1]


def paired_delta_x2000(scores: dict[str, dict[str, Any]], left_move: str, right_move: str) -> int:
    """Return direct expected-score change in integer WDL units."""
    return scores[right_move]["wdl_expected_x2000"] - scores[left_move]["wdl_expected_x2000"]


def _position(row: dict[str, Any]) -> tuple[str, chess.Board, dict[str, str]]:
    name, fen, choices = row.get("name"), row.get("fen"), row.get("choices")
    if not isinstance(name, str) or not name or not isinstance(fen, str):
        raise ValueError("each position needs a non-empty name and six-field FEN")
    if len(fen.split()) != 6:
        raise ValueError(f"{name}: expected a six-field FEN")
    if not isinstance(choices, dict) or not choices:
        raise ValueError(f"{name}: choices must map labels to UCI moves")
    board = chess.Board(fen)
    if not board.is_valid():
        raise ValueError(f"{name}: invalid FEN")
    if board.fen() != fen:
        raise ValueError(f"{name}: python-chess would normalize the supplied FEN")
    normalized = {}
    for label, raw_move in choices.items():
        if not isinstance(label, str) or not label or not isinstance(raw_move, str):
            raise ValueError(f"{name}: choices must map non-empty labels to UCI moves")
        try:
            move = chess.Move.from_uci(raw_move)
        except ValueError as error:
            raise ValueError(f"{name}: invalid UCI move {raw_move!r}") from error
        if move not in board.legal_moves:
            raise ValueError(f"{name}: illegal recorded move {raw_move!r}")
        normalized[label] = move.uci()
    return name, board, normalized


def _engine(executable: Path, timeout: float, threads: int, hash_mib: int) -> chess.engine.SimpleEngine:
    engine = chess.engine.SimpleEngine.popen_uci(str(executable), timeout=timeout)
    try:
        required = {"Threads", "Hash", "UCI_ShowWDL", "Clear Hash", "MultiPV"}
        missing = required - engine.options.keys()
        if missing:
            raise ValueError(f"UCI engine lacks required options: {sorted(missing)}")
        options = {"Threads": threads, "Hash": hash_mib, "UCI_ShowWDL": True}
        if "UCI_LimitStrength" in engine.options:
            options["UCI_LimitStrength"] = False
        engine.configure(options)
        engine.configure({"Clear Hash": None})
        return engine
    except BaseException:
        engine.quit()
        raise


def _unrestricted(executable: Path, board: chess.Board, nodes: int, threads: int,
                  hash_mib: int, timeout: float) -> dict[str, Any]:
    engine = _engine(executable, timeout, threads, hash_mib)
    try:
        started = time.monotonic()
        result = engine.play(board, chess.engine.Limit(nodes=nodes), info=INFO)
        elapsed = time.monotonic() - started
        if result.move is None:
            raise ValueError("unrestricted search returned no move")
        info = result.info
        return {
            "bestmove": result.move.uci(),
            "nodes": info.get("nodes"),
            "depth": info.get("depth"),
            "elapsed_seconds": elapsed,
        }
    finally:
        engine.quit()


def _score_info(info: dict[str, Any], turn: chess.Color) -> dict[str, Any] | None:
    pv = info.get("pv")
    score, wdl = info.get("score"), info.get("wdl")
    if not pv or score is None or wdl is None:
        return None
    relative = score.pov(turn)
    relative_wdl = wdl.pov(turn)
    wins, draws, losses = relative_wdl.wins, relative_wdl.draws, relative_wdl.losses
    triplet = [wins, draws, losses]
    return {
        "depth": info.get("depth"),
        "multipv": info.get("multipv", 1),
        "move": pv[0].uci(),
        "score_kind": "mate" if relative.mate() is not None else "cp",
        "score": relative.score(mate_score=100000),
        "score_bound": "lowerbound" if info.get("lowerbound") else ("upperbound" if info.get("upperbound") else None),
        "wdl": triplet,
        "wdl_expected_x2000": expected_score_x2000(triplet),
        "nodes": info.get("nodes"),
        "pv": [move.uci() for move in pv],
    }


def _candidate_search(executable: Path, board: chess.Board, nodes: int, candidates: list[str],
                      threads: int, hash_mib: int, timeout: float) -> dict[str, Any]:
    engine = _engine(executable, timeout, threads, hash_mib)
    try:
        moves = [chess.Move.from_uci(move) for move in candidates]
        started = time.monotonic()
        iteration_rows = []
        with engine.analysis(board, chess.engine.Limit(nodes=nodes), multipv=len(moves),
                             root_moves=moves, info=INFO) as analysis:
            for info in analysis:
                scored = _score_info(info, board.turn)
                if scored is not None:
                    iteration_rows.append(scored)
            best = analysis.wait()
        elapsed = time.monotonic() - started
        bestmove = best.move.uci() if best.move is not None else None
        if bestmove not in candidates:
            raise ValueError("candidate search returned a move outside its root set")
        depth, scores = select_common_iteration(iteration_rows, candidates)
        final_info = analysis.info
        return {
            "bestmove": bestmove,
            "nodes": final_info.get("nodes"),
            "elapsed_seconds": elapsed,
            "common_depth": depth,
            "multi_pv": len(moves),
            "score_frame": "FEN side to move",
            "moves": scores,
        }
    finally:
        engine.quit()


def select_common_iteration(rows: list[dict[str, Any]], candidates: list[str]) -> tuple[int, dict[str, dict[str, Any]]]:
    """Choose the highest depth with exactly one unbounded WDL line per root."""
    wanted = set(candidates)
    by_depth: dict[int, dict[int, dict[str, Any]]] = {}
    for row in rows:
        depth, multipv = row.get("depth"), row.get("multipv")
        if isinstance(depth, int) and isinstance(multipv, int):
            by_depth.setdefault(depth, {})[multipv] = row

    for depth in sorted(by_depth, reverse=True):
        at_depth = by_depth[depth]
        if set(at_depth) != set(range(1, len(candidates) + 1)):
            continue
        roots = [row["move"] for row in at_depth.values()]
        if set(roots) != wanted or len(set(roots)) != len(candidates):
            continue
        if any(row["score_bound"] is not None or row["wdl"] is None for row in at_depth.values()):
            continue
        by_move = {row["move"]: row for row in at_depth.values()}
        return depth, {move: by_move[move] for move in sorted(wanted)}
    summary = [(depth, sorted(rows_at_depth)) for depth, rows_at_depth in sorted(by_depth.items())]
    raise ValueError(f"no complete unbounded WDL iteration for {candidates}; observed={summary[-4:]}")


def summarize_pairs(rows: list[dict[str, Any]], pairs: list[tuple[str, str]]) -> dict[str, Any]:
    summary = {}
    for left, right in pairs:
        label = f"{left}={right}"
        matched = [row for row in rows if label in row["paired_comparisons"]]
        differences = [row["paired_comparisons"][label]["right_minus_left_x2000"] for row in matched]
        if not differences:
            raise ValueError(f"paired choices {label} never occur together")
        summary[label] = {
            "positions": len(differences),
            "same_move_positions": sum(row["paired_comparisons"][label]["same_move"] for row in matched),
            "positive_positions": sum(value > 0 for value in differences),
            "zero_positions": sum(value == 0 for value in differences),
            "negative_positions": sum(value < 0 for value in differences),
            "sum_right_minus_left_x2000": sum(differences),
            "median_right_minus_left_x2000": statistics.median(differences),
            "min_right_minus_left_x2000": min(differences),
            "max_right_minus_left_x2000": max(differences),
            "mean_right_minus_left_expected_points": sum(differences) / (2000 * len(differences)),
            "mean_right_minus_left_percentage_points": 100 * sum(differences) / (2000 * len(differences)),
        }
    return summary


def parse_pair(value: str) -> tuple[str, str]:
    if "=" not in value:
        raise argparse.ArgumentTypeError("pairs use LABEL_A=LABEL_B")
    left, right = value.split("=", 1)
    if not left or not right or left == right:
        raise argparse.ArgumentTypeError("pairs require two different non-empty labels")
    return left, right


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="JSON with positions [{name, fen, choices}]")
    parser.add_argument("--uci", type=Path, required=True, help="UCI executable")
    parser.add_argument("--output", type=Path, required=True, help="temporary JSON result path")
    parser.add_argument("--nodes", type=int, required=True, help="fresh unrestricted and MultiPV node cap")
    parser.add_argument("--pair", action="append", type=parse_pair, default=[], help="compare LABEL_A=LABEL_B")
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--hash-mib", type=int, default=16)
    parser.add_argument("--timeout", type=float, default=120.0, help="UCI response timeout in seconds")
    args = parser.parse_args()
    if min(args.nodes, args.threads, args.hash_mib) <= 0 or args.timeout <= 0:
        parser.error("nodes, threads, hash-mib, and timeout must be positive")
    executable = args.uci.resolve(strict=True)
    document = json.loads(args.input.read_text())
    positions = document.get("positions") if isinstance(document, dict) else None
    if not isinstance(positions, list) or not positions:
        parser.error("input must contain a non-empty positions array")
    prepared = [_position(row) for row in positions]
    names = [name for name, _, _ in prepared]
    if len(set(names)) != len(names):
        parser.error("position names must be unique")

    pairs = args.pair
    rows = []
    engine_name = None
    for index, (name, board, choices) in enumerate(prepared, 1):
        top = _unrestricted(executable, board, args.nodes, args.threads, args.hash_mib, args.timeout)
        candidates = sorted(set(choices.values()) | {top["bestmove"]})
        candidate = _candidate_search(executable, board, args.nodes, candidates,
                                      args.threads, args.hash_mib, args.timeout)
        engine_name = engine_name or Path(args.uci).name
        paired = {}
        for left, right in pairs:
            if left not in choices or right not in choices:
                continue
            left_move, right_move = choices[left], choices[right]
            scores = candidate["moves"]
            paired[f"{left}={right}"] = {
                "left_move": left_move,
                "right_move": right_move,
                "same_move": left_move == right_move,
                "left_score_x2000": scores[left_move]["wdl_expected_x2000"],
                "right_score_x2000": scores[right_move]["wdl_expected_x2000"],
                "right_minus_left_x2000": paired_delta_x2000(scores, left_move, right_move),
            }
        rows.append({"name": name, "fen": board.fen(), "top": top,
                     "candidate_search": {key: value for key, value in candidate.items() if key != "moves"},
                     "recorded_choices": choices, "paired_comparisons": paired,
                     "candidate_scores": candidate["moves"]})
        print(f"{index}/{len(prepared)} {name}: top={top['bestmove']} depth={candidate['common_depth']}", flush=True)

    output = {
        "schema": SCHEMA,
        "input_sha256": file_sha(args.input),
        "uci_sha256": file_sha(executable),
        "uci_name": engine_name,
        "nodes_per_search": args.nodes,
        "threads": args.threads,
        "hash_mib": args.hash_mib,
        "choice_labels": sorted(set().union(*(choices.keys() for _, _, choices in prepared))),
        "pair_labels": [f"{left}={right}" for left, right in pairs],
        "wdl_expected_score": "integer x2000 = 2*W + D; expected points = x2000/2000",
        "candidate_method": "fresh unrestricted top; fresh MultiPV over all recorded choices plus top; highest common unbounded WDL iteration",
        "positions": rows,
        "paired_summary": summarize_pairs(rows, pairs) if pairs else {},
    }
    args.output.write_text(json.dumps(output, indent=2) + "\n")
    print(json.dumps({"output": str(args.output), "positions": len(rows),
                      "paired_summary": output["paired_summary"]}, indent=2))


if __name__ == "__main__":
    main()
