#!/usr/bin/env python3
"""Run color-reversed games on distinct openings from the immutable 1.0 receipt."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import contextlib
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
from typing import NamedTuple, Optional

import chess.engine
import numpy as np

from run_match import elo_from_score, make_limit, pair_interval, parse_uci_options, play_one_game, score_for_a
from s3_work_budget import S3WorkBudget, file_sha
from timed_policy_work import TimedPolicyBudget


RECEIPT = Path(__file__).with_name("classic_strength_1_0.json")


class MoveSample(NamedTuple):
    host_ms: float
    nodes: Optional[int]
    depth: Optional[int]
    ceiling_ms: Optional[int]
    cpu_policy: Optional[str]
    backend: Optional[str]
    novice_substitution: Optional[bool]
    admission_to_decision_us: Optional[int]
    poll_search_us: Optional[int]
    stop_reason: Optional[int]
    search_policy: Optional[str]
    stack_limited_nodes: Optional[int]
    reported_ms: Optional[float]
    reported_nps: Optional[int]


def distribution(values):
    if not values:
        return None
    return {"median": statistics.median(values), "p95": float(np.percentile(values, 95)),
            "max": max(values)}


def reference_work(sample):
    return [sample.host_ms, sample.reported_ms, sample.nodes, sample.reported_nps]


def summarize_reference_work(rows):
    fields = ("host_round_trip_ms", "uci_reported_ms", "nodes", "uci_reported_nps")
    result = {field: distribution([row[i] for row in rows if row[i] is not None])
              for i, field in enumerate(fields)}
    full = [row for row in rows if row[1] is not None and row[1] >= 950 and row[3] is not None]
    result.update(moves=len(rows), moves_with_at_least_950ms=len(full))
    for index, label in ((2, "nodes"), (3, "nps")):
        values = [row[index] for row in full if row[index] is not None]
        result[label + "_at_least_950ms"] = (
            dict(zip(("p05", "median", "p95"), map(float, np.percentile(values, (5, 50, 95)))))
            if values else None)
    return result


def select_openings(receipt, offset, pairs):
    corpus = json.loads(receipt.read_text())["openings"]
    if (not 0 <= offset < len(corpus) or not 1 <= pairs <= len(corpus) or
            len({r["id"] for r in corpus}) != len(corpus) or
            len({r["uci_moves"] for r in corpus}) != len(corpus)):
        raise ValueError("opening corpus, offset or pair count cannot supply distinct paired lines")
    stride = 17 if math.gcd(17, len(corpus)) == 1 else 1
    return [corpus[(3 + stride * (offset + i)) % len(corpus)] for i in range(pairs)]


def ratings(pair_scores):
    mean = float(np.mean(pair_scores))
    rng = np.random.default_rng(20261119)
    draws = rng.choice(pair_scores, size=(10000, len(pair_scores))).mean(axis=1)
    lo, hi = np.percentile(draws, (2.5, 97.5))
    # For degenerate results the sample bootstrap has zero variance. Always report
    # the bounded-score interval too, which still gives a meaningful one-sided bound.
    bounded = pair_interval(pair_scores)
    def convert(score):
        elo = elo_from_score(score)
        return round(elo, 1) if math.isfinite(elo) else ("-inf" if elo < 0 else "+inf")
    return {"score": mean, "delta_elo": convert(mean),
            "paired_bootstrap_95": [convert(lo), convert(hi)],
            "paired_hoeffding_95": [convert(bounded[0]), convert(bounded[1])]}


def performance(opponents, points):
    """MLE conditional on benchmark ratings. Each row is a bootstrap draw."""
    # Bracket in Elo and bisect the monotone expected score equation.
    target = points.sum(axis=-1)
    lo = np.full(len(target), -15000.0)
    hi = np.full(len(target), 15000.0)
    for _ in range(42):
        mid = (lo + hi) / 2
        expected = (1 / (1 + 10 ** ((opponents - mid[:, None]) / 400))).sum(axis=-1)
        lo = np.where(expected < target, mid, lo)
        hi = np.where(expected >= target, mid, hi)
    return np.where(target == 0, -np.inf,
                    np.where(target == points.shape[-1], np.inf, (lo + hi) / 2))


def completed_pair_scores(pair):
    games = pair["games"]
    if len(games) != 2 or any(g["termination"] not in ("normal", "resignation") for g in games):
        return None
    scores = [score_for_a(game["result"], color == 0) for color, game in enumerate(games)]
    return scores if None not in scores else None


def anchored_rating(pairs):
    scores = []
    opponents = []
    for pair in pairs:
        values = completed_pair_scores(pair)
        if values is None:
            return None
        scores.append(float(np.mean(values)))
        opponents.append(pair["opponent_rating"])
    points = np.array(scores)
    anchors = np.array(opponents)
    estimate = performance(anchors[None, :], points[None, :])[0]
    rng = np.random.default_rng(20261119)
    samples = []
    for anchor in sorted(set(opponents)):
        group = np.flatnonzero(anchors == anchor)
        samples.append(rng.choice(group, size=(10000, len(group))))
    indices = np.concatenate(samples, axis=1)
    draws = performance(anchors[indices], points[indices])
    # Select observed bootstrap values directly so infinite endpoints survive.
    bounds = np.quantile(draws, [0.025, 0.975], method="inverted_cdf")
    def value(v):
        return round(float(v), 1) if np.isfinite(v) else ("-inf" if v < 0 else "+inf")
    return {"estimate": value(estimate), "paired_bootstrap_95": [value(x) for x in bounds],
            "outside_opponent_span": bool(estimate < min(anchors) or estimate > max(anchors))}


def run_pair(opening, players, max_plies, pgn_dir, verify_a=None):
    ident = opening["id"]
    seed = 20261119 + 97 * ident
    moves = opening["uci_moves"].split()
    samples = [[], []]
    def observe(is_a, board, result, elapsed):
        raw = result.info.get("string", "")
        diagnostic = json.loads(raw) if raw.startswith("{") else {}
        if is_a and verify_a:
            control = shadow.play(board, players[0][2], game=shadow_game, info=chess.engine.INFO_BASIC)
            reference = json.loads(control.info["string"])
            fields = ("nodes", "static_leaf_only", "searched_move", "best_score", "best_score_valid",
                      "completed_root_depth", "novice_substitution", "played_source")
            if control.move != result.move or any(reference[k] != diagnostic[k] for k in fields):
                raise RuntimeError(f"static A/control mismatch on opening {ident}, ply {board.ply()}: {board.fen()}")
        samples[0 if is_a else 1].append(MoveSample(
            elapsed * 1000, diagnostic.get("nodes", result.info.get("nodes")),
            diagnostic.get("completed_root_depth", result.info.get("depth")),
            diagnostic.get("max_think_ms"), diagnostic.get("cpu_policy_id"),
            diagnostic.get("evaluation_backend"), diagnostic.get("novice_substitution"),
            diagnostic.get("host_latency_us"), diagnostic.get("host_search_us"),
            diagnostic.get("stop_reason"), diagnostic.get("search_policy"),
            diagnostic.get("stack_limited_nodes"),
            result.info["time"] * 1000 if "time" in result.info else None, result.info.get("nps"),
        ))

    results = []
    for a_white in (True, False):
        with contextlib.ExitStack() as stack:
            engines = []
            for side, (path, options, _, _) in enumerate(players):
                # Optional deterministic seed for the standalone Irina test build.
                env = dict(os.environ, IRINA_MATCH_SEED=str(seed + side))
                command = path if isinstance(path, list) else str(path)
                engine = stack.enter_context(chess.engine.SimpleEngine.popen_uci(command, env=env, timeout=120))
                game_options = dict(options)
                if "Seed" in engine.options:
                    game_options.setdefault("Seed", seed)
                if "MeasureLatency" in engine.options:
                    game_options.setdefault("MeasureLatency", True)
                engine.configure(game_options)
                engine.ping()
                engines.append(engine)
                if side == 0 and verify_a:
                    shadow_game = object()
                    shadow = stack.enter_context(chess.engine.SimpleEngine.popen_uci(str(verify_a), timeout=120))
                    shadow.configure(game_options)
            result, game = play_one_game(*engines, players[0][2], players[1][2],
                                         "", moves, a_white, max_plies,
                                         work_budget=players[0][3], work_budget_b=players[1][3],
                                         observe_move=observe, retain_diagnostics=bool(pgn_dir),
                                         info=chess.engine.INFO_BASIC)
        line = " ".join(m.uci() for m in game.mainline_moves())
        results.append({"result": result, "termination": game.headers["Termination"],
                        "moves_sha256": hashlib.sha256(line.encode("ascii")).hexdigest()})
        if pgn_dir:
            color = "white" if a_white else "black"
            game.headers.update(OpeningId=str(ident), Seed=str(seed))
            with (pgn_dir / f"opening-{ident}-a-{color}.pgn").open("x") as stream:
                print(game, file=stream)
    return {"id": ident, "seed": seed, "games": results}, samples


def summarize_samples(moves):
    elapsed = [r.host_ms for r in moves]
    counted = [r for r in moves if r.nodes is not None]
    return {
        "moves": len(moves), "host_round_trip_ms": distribution(elapsed),
        "host_admission_to_decision_us": distribution([r.admission_to_decision_us for r in moves
                                                       if r.admission_to_decision_us is not None]),
        "host_search_us": distribution([r.poll_search_us for r in moves if r.poll_search_us is not None]),
        "nodes": distribution([r.nodes for r in counted]),
        "completed_depth": distribution([r.depth for r in counted if r.depth is not None]),
        "aggregate_nodes_per_host_second": (1000 * sum(r.nodes for r in counted) / sum(r.host_ms for r in counted)
                                             if counted else None),
        "host_round_trips_over_declared_search_ms": sum(r.ceiling_ms is not None and r.host_ms > r.ceiling_ms
                                                        for r in moves),
        "cpu_policy_ids": sorted({r.cpu_policy for r in moves if r.cpu_policy}),
        "evaluation_backends": sorted({r.backend for r in moves if r.backend}),
        "search_policies": sorted({r.search_policy for r in moves if r.search_policy}),
        "stop_reasons": dict(Counter(r.stop_reason for r in moves if r.stop_reason is not None)),
        "stack_limited_nodes": distribution([r.stack_limited_nodes for r in moves if r.stack_limited_nodes is not None]),
        "uci_reported_ms": distribution([r.reported_ms for r in moves if r.reported_ms is not None]),
        "uci_reported_nps": distribution([r.reported_nps for r in moves if r.reported_nps is not None]),
        "novice_substitutions": sum(r.novice_substitution is True for r in moves),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for side in ("a", "b"):
        parser.add_argument(f"--engine-{side}", required=True, type=Path)
        parser.add_argument(f"--engine-arg-{side}", action="append", default=[],
                            help="Argument for the external engine executable, e.g. --engine-arg-b=--uci")
        parser.add_argument(f"--uci-{side}", action="append", default=[], metavar="KEY=VALUE")
        parser.add_argument(f"--{side}-s3-work", type=Path)
        parser.add_argument(f"--{side}-timed-work", type=Path, help="Five-second Hint or nine-second CPU certificate")
        for flag in ("nodes", "depth", "movetime-ms"):
            parser.add_argument(f"--{side}-{flag}", type=int)
    for flag in ("nodes", "depth", "movetime-ms"):
        parser.add_argument(f"--{flag}", type=int)
    parser.add_argument("--pairs", type=int, default=18)
    parser.add_argument("--offset", type=int, default=0)
    parser.add_argument("--opening-receipt", type=Path, default=RECEIPT)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--max-plies", type=int, default=1000)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--pgn-dir", type=Path, help="Optional new directory for fully annotated PGNs")
    args = parser.parse_args()
    if args.jobs < 1 or args.max_plies < 1:
        parser.error("use a positive job count and ply limit")
    if args.output.exists():
        parser.error("output already exists")
    players, manifest = [], []
    for side in ("a", "b"):
        path = getattr(args, "engine_" + side).resolve(strict=True)
        options = parse_uci_options(getattr(args, "uci_" + side))
        arguments = getattr(args, "engine_arg_" + side)
        model_path = getattr(args, side + "_s3_work")
        timed_path = getattr(args, side + "_timed_work")
        budget = None
        if model_path or timed_path:
            if arguments:
                parser.error("a board-calibrated UCI executable takes no process arguments")
            if any(getattr(args, key) is not None for k in ("nodes", "depth", "movetime_ms")
                   for key in (k, side + "_" + k)):
                parser.error("each calibrated side uses its own measured work limit")
            if timed_path:
                budget = TimedPolicyBudget(timed_path, path, options, model_path)
            elif options.get("LitchCpuPolicy") is True:
                budget = S3WorkBudget(model_path, options.get("Difficulty"), path)
            else:
                parser.error("S3 CPU work requires production CPU policy")
            limit = chess.engine.Limit(nodes=budget.nodes)
        else:
            if not any(getattr(args, key) is not None for k in ("nodes", "depth", "movetime_ms")
                       for key in (k, side + "_" + k)):
                parser.error("supply explicit work/time limits for both sides")
            limit = make_limit(args, side)
        players.append(([str(path), *arguments] if arguments else path, options, limit, budget))
        manifest.append({"binary": str(path), "sha256": file_sha(path), "options": options,
                         "arguments": arguments, "limit": str(limit), "s3_model_sha256": budget.sha256 if budget else None})
        if timed_path:
            manifest[-1]["timed_policy"] = budget.kind
            if model_path:
                manifest[-1]["normal_cpu_model_sha256"] = file_sha(model_path)
    if args.pgn_dir:
        args.pgn_dir.mkdir()
    selected = select_openings(args.opening_receipt, args.offset, args.pairs)
    all_samples, pairs = [[], []], []
    with ThreadPoolExecutor(max_workers=args.jobs) as executor:
        futures = [executor.submit(run_pair, o, players, args.max_plies, args.pgn_dir) for o in selected]
        for future in futures:
            pair, samples = future.result()
            pairs.append(pair)
            for side in (0, 1):
                all_samples[side].extend(samples[side])
            print(f"opening {pair['id']}: " + " ".join(g["result"] for g in pair["games"]), flush=True)
    outcome, pair_scores = Counter(), []
    valid = True
    for pair in pairs:
        if len(pair["games"]) != 2:
            valid = False
        scores = []
        for i, game in enumerate(pair["games"]):
            score = score_for_a(game["result"], i == 0)
            if score is None or game["termination"] not in ("normal", "resignation"):
                valid = False
            if score is not None:
                outcome[score] += 1
                scores.append(score)
        if len(scores) == 2:
            pair_scores.append(statistics.mean(scores))
    summary = {"players_ab": manifest, "opening_receipt_sha256": file_sha(args.opening_receipt),
               "wdl_a": [outcome[s] for s in (1, .5, 0)], "resolved_without_forfeits": valid,
               "strength": ratings(pair_scores) if valid else None,
               "host_ab": [summarize_samples(samples) for samples in all_samples],
               "pairs": pairs}
    with args.output.open("x") as stream:
        json.dump(summary, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(json.dumps({k: summary[k] for k in ("wdl_a", "strength", "host_ab")}))
    return 0 if valid else 1


if __name__ == "__main__":
    raise SystemExit(main())
