#!/usr/bin/env python3
"""Play the original 650-game rating schedule with a separately measured candidate."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import tempfile

import chess.engine
import numpy as np

from paired_panel import RECEIPT, completed_pair_scores, reference_work, run_pair, summarize_reference_work, summarize_samples
from replay_classic_1_0 import fit
from run_match import score_for_a
from s3_work_budget import S3WorkBudget, file_sha, read_capture


def measurement_identity(work):
    """Allow reuse only if both captures contain identical physical work for this level."""
    receipt, _ = read_capture(work.model["receipt"], work.model.get("receipt_panel"))
    samples = []
    for job in sorted(receipt["runs"], key=lambda r: r["case"]):
        if job["level"] != work.level:
            continue
        final = job["final"]
        samples.append([job["case"], final["final_nodes"], final["final_ms"], final["stop"],
                        final["completed_depth"], final["profiles"]["requested"]])
    encoded = json.dumps(samples, sort_keys=True, separators=(",", ":")).encode()
    return {"image": work.model["image"], "policy": work.policy, "nodes": work.nodes,
            "evaluator": work.evaluator, "search": work.search_policy,
            "physical_rows_sha256": hashlib.sha256(encoded).hexdigest()}


def fitted_ratings(counts, points, names, edges):
    """Identify separated players explicitly before applying the original expected-score fit."""
    reference = names.index("S1320")
    values = np.full((len(counts), len(names)), np.nan)
    groups = {}
    for batch, (n, p) in enumerate(zip(counts, points)):
        # Directed wins and both directions for draws. A finite contrast requires
        # paths in both directions between the player and the fixed reference.
        reach = [1 << i for i in range(len(names))]
        for (a, b), games, score in zip(edges, n, p):
            if score > 0:
                reach[a] |= 1 << b
            if score < games:
                reach[b] |= 1 << a
        for k in range(len(names)):
            for i in range(len(names)):
                if reach[i] & (1 << k):
                    reach[i] |= reach[k]
        finite = []
        for i in range(len(names)):
            beats = bool(reach[i] & (1 << reference))
            loses = bool(reach[reference] & (1 << i))
            if beats and loses:
                finite.append(i)
            elif beats:
                values[batch, i] = np.inf
            elif loses:
                values[batch, i] = -np.inf
        groups.setdefault(tuple(finite), []).append(batch)

    values[:, reference] = 1320
    for component, samples in groups.items():
        variables = [i for i in component if i != reference]
        if not variables:
            continue
        eligible = [j for j, (a, b) in enumerate(edges) if a in component and b in component]
        design = np.zeros((len(eligible), len(variables)))
        for r, j in enumerate(eligible):
            a, b = edges[j]
            if a != reference:
                design[r, variables.index(a)] = 1
            if b != reference:
                design[r, variables.index(b)] = -1
        estimates = fit(counts[np.ix_(samples, eligible)], points[np.ix_(samples, eligible)], design)
        values[np.ix_(samples, variables)] = estimates
    return values


def encoded_rating(value):
    if np.isnan(value):
        return None
    if np.isinf(value):
        return "+inf" if value > 0 else "-inf"
    return round(float(value), 1)


def historical_fit(matches, draws=10000):
    """Fit only complete original assignments, with the 1.0 opening-cluster bootstrap."""
    template = json.loads(RECEIPT.read_text())["openings"]
    expected = {(o["id"], level, opponent) for o in template for level, opponent, _, _ in o["pairs"]}
    actual = {(r["id"], r["level"], r["opponent_rating"]) for r in matches}
    if actual != expected or len(matches) != len(expected):
        return None
    names = [f"L{n}" for n in range(1, 12)] + ["S1320", "S1600", "S1800", "S2000"]
    labels = sorted({(r["level"], r["opponent_rating"]) for r in matches})
    edges = [(names.index(f"L{level}"), names.index(f"S{opp}")) for level, opp in labels]
    counts = np.zeros((75, len(edges)))
    points = np.zeros_like(counts)
    for r in matches:
        j = labels.index((r["level"], r["opponent_rating"]))
        scores = completed_pair_scores(r)
        if scores is None:
            return None
        counts[r["id"], j] += 2
        points[r["id"], j] += sum(scores)

    estimate = fitted_ratings(counts.sum(axis=0, keepdims=True), points.sum(axis=0, keepdims=True),
                              names, edges)[0]
    strata = [np.arange(25)] + [np.array([o["id"] for o in template[25:] if o["pairs"][0][1] == sf])
                                for sf in (1800, 2000)]
    rng = np.random.default_rng(20261119)
    fitted = []
    for start in range(0, draws, 256):
        weights = [np.bincount(np.concatenate([rng.choice(g, len(g), replace=True) for g in strata]), minlength=75)
                   for _ in range(min(256, draws - start))]
        fitted.append(fitted_ratings(np.einsum("bo,oe->be", weights, counts),
                                     np.einsum("bo,oe->be", weights, points), names, edges))
    boot = np.concatenate(fitted)
    ratings = {}
    for i, name in enumerate(names):
        column = boot[:, i]
        # Missing connectivity gives no bound in that draw. Assign the worst
        # endpoint separately to each tail. Use the ordinary linear percentile
        # when its two neighboring sample values are finite.
        bounds = []
        for quantile, missing in ((.025, -np.inf), (.975, np.inf)):
            ordered = np.sort(np.where(np.isnan(column), missing, column))
            index = (len(ordered) - 1) * quantile
            lower, upper = ordered[int(np.floor(index))], ordered[int(np.ceil(index))]
            if lower == upper or np.isfinite(lower) and np.isfinite(upper):
                endpoint = lower if lower == upper else lower + (index % 1) * (upper - lower)
            else:
                endpoint = lower if quantile < .5 else upper
            bounds.append(encoded_rating(endpoint))
        ratings[name] = {"estimate": encoded_rating(estimate[i]), "paired_bootstrap_95": bounds,
                         "finite_bootstraps": int(np.isfinite(column).sum()), "bootstrap_draws": draws}
    return ratings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--stockfish", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--levels", nargs="+", type=int, choices=range(1, 12), default=range(1, 12))
    parser.add_argument("--reuse", type=Path, action="append", default=[],
                        help="Completed subset on identical physical samples and executable (repeatable)")
    parser.add_argument("--merge-only", action="store_true",
                        help="Require every assignment to be present in validated subsets or the checkpoint")
    parser.add_argument("--pgn-dir", type=Path, help="Temporary annotated games for exact lower-level replay")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.jobs < 1 or args.output.exists() or len(args.levels) != len(set(args.levels)):
        parser.error("use a positive worker count, distinct levels and a fresh output")
    prior = json.loads(RECEIPT.read_text())
    openings = prior["openings"]
    schedule = [(o, level, opponent) for o in openings for level, opponent, _, _ in o["pairs"] if level in args.levels]
    engine, sf = args.engine.resolve(strict=True), args.stockfish.resolve(strict=True)
    with chess.engine.SimpleEngine.popen_uci(str(sf)) as ref:
        if ref.id.get("name") != "Stockfish 17.1":
            parser.error("the historical protocol requires Stockfish 17.1")
    budgets = {level: S3WorkBudget(args.model, level, engine) for level in args.levels}
    if any(work.level11_deadline_only for work in budgets.values()):
        parser.error("the original assignment protocol requires its historical four-position work rule")
    config = {"engine_sha256": file_sha(engine), "stockfish_sha256": file_sha(sf), "schedule_sha256": file_sha(RECEIPT)}
    measurements = {str(l): measurement_identity(work) for l, work in budgets.items()}
    checkpoint = args.output.with_suffix(".checkpoint.jsonl")
    header = dict(config, measurements=measurements)
    if args.pgn_dir:
        args.pgn_dir.mkdir(parents=True, exist_ok=True)
        header["pgn_directory"] = str(args.pgn_dir.resolve())
        marker = args.pgn_dir / "historical-campaign.json"
        identity = dict(header, checkpoint=str(checkpoint.resolve()))
        if marker.exists():
            if json.loads(marker.read_text()) != identity:
                parser.error("PGN directory belongs to a different campaign")
        elif any(args.pgn_dir.iterdir()):
            parser.error("use an empty PGN directory for a new campaign")
        else:
            with marker.open("x") as stream:
                json.dump(identity, stream, indent=2)
    def key(r):
        return r["id"], r["level"], r["opponent_rating"]
    matches = {}
    assignments = {(o["id"], level, opponent) for o, level, opponent in schedule}
    subsets = []

    def remember(pair):
        assignment = key(pair)
        if (assignment not in assignments or pair["seed"] != 20261119 + 97 * pair["id"]
                or completed_pair_scores(pair) is None):
            raise ValueError(f"invalid historical opening pair {assignment}")
        if assignment in matches and matches[assignment] != pair:
            raise ValueError(f"conflicting results for historical opening pair {assignment}")
        matches[assignment] = pair

    for path in args.reuse:
        subset = json.loads(path.read_text())
        if subset["configuration"] != config or any(measurements.get(k) != val for k, val in subset["measurements"].items()):
            parser.error("reused game results require the same executables, options, and measured six-position work")
        for pair in subset["matches"]:
            remember(pair)
        record = {"sha256": file_sha(path), "games": 2 * len(subset["matches"])}
        if "mirror" in subset:
            record["mirror"] = subset["mirror"]
        subsets.append(record)
    if checkpoint.exists():
        with checkpoint.open("r+b") as data:
            if json.loads(data.readline()) != header:
                parser.error("checkpoint belongs to a different campaign")
            while True:
                position = data.tell()
                line = data.readline()
                if not line:
                    break
                # A process may stop mid-write. Complete records end in a newline.
                if not line.endswith(b"\n"):
                    data.seek(position)
                    data.truncate()
                    break
                r = json.loads(line)
                remember(r)
    else:
        with checkpoint.open("x") as data:
            print(json.dumps(header), file=data)

    def play(task):
        opening, level, opponent = task
        players = [(engine, {"Difficulty": level, "LitchCpuPolicy": True},
                    chess.engine.Limit(nodes=budgets[level].nodes), budgets[level]),
                   (sf, {"UCI_LimitStrength": True, "UCI_Elo": opponent, "Threads": 1, "Hash": 64},
                    chess.engine.Limit(time=1.0), None)]
        if args.pgn_dir:
            destination = args.pgn_dir / f"level-{level}"
            destination.mkdir(exist_ok=True)
            # Commit the two PGNs together with their pair's hashes before the
            # checkpoint. An interrupted pair can safely replace its orphaned files.
            with tempfile.TemporaryDirectory(dir=destination) as temp:
                pair, samples = run_pair(opening, players, 1000, Path(temp))
                for i, color in enumerate(("white", "black")):
                    name = f"opening-{opening['id']}-a-{color}.pgn"
                    staged = Path(temp) / name
                    pair["games"][i]["pgn_sha256"] = file_sha(staged)
                    staged.replace(destination / name)
        else:
            pair, samples = run_pair(opening, players, 1000, None)
        pair.update(level=level, opponent_rating=opponent, host=summarize_samples(samples[0]))
        # Keep these small numeric rows in the temporary checkpoint so the
        # final-grid distribution also includes games reused from a subset.
        pair["stockfish_work"] = [reference_work(v) for v in samples[1]]
        return pair

    remaining = [item for item in schedule if (item[0]["id"], *item[1:]) not in matches]
    if args.merge_only and remaining:
        parser.error(f"merge requires {len(remaining)} additional opening pairs")
    with ThreadPoolExecutor(max_workers=args.jobs) as pool, checkpoint.open("a") as data:
        for pair in pool.map(play, remaining):
            remember(pair)
            print(json.dumps(pair), file=data, flush=True)
            print(f"{len(matches)}/{len(schedule)} opening {pair['id']} L{pair['level']} SF{pair['opponent_rating']}", flush=True)
    ordered = [matches[o["id"], level, opponent] for o, level, opponent in schedule]
    wdl = {}
    for level in args.levels:
        tally = Counter(score_for_a(g["result"], k == 0) for r in ordered if r["level"] == level
                        for k, g in enumerate(r["games"]))
        wdl[str(level)] = [tally[i] for i in (1., .5, 0.)]
    result = {"configuration": config, "measurements": measurements, "games": 2 * len(ordered),
              "wdl_by_level": wdl, "historical_joint_fit": historical_fit(ordered), "matches": ordered}
    if subsets:
        result["reused_subsets"] = subsets
    by_opponent = {}
    for opponent in sorted({r["opponent_rating"] for r in ordered}):
        samples = [row for r in ordered if r["opponent_rating"] == opponent for row in r["stockfish_work"]]
        by_opponent[str(opponent)] = summarize_reference_work(samples)
    result["stockfish_by_nominal_setting"] = by_opponent
    with args.output.open("x") as stream:
        json.dump(result, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(wdl)


if __name__ == "__main__":
    main()
