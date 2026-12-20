#!/usr/bin/env python3
"""Estimate a timed policy's strength from direct games against three calibrated opponents."""
import argparse
import json
from pathlib import Path

import numpy as np

from paired_panel import completed_pair_scores, performance
from s3_work_budget import file_sha


def pair_points(pair):
    scores = completed_pair_scores(pair)
    if scores is None:
        raise ValueError("every rated opening requires both completed colors")
    return sum(scores) / 2


def elo_difference(points):
    with np.errstate(divide="ignore", invalid="ignore"):
        return 400 * np.log10(np.divide(points, 1 - points))


def encode(value):
    if np.isnan(value):
        return None
    if np.isinf(value):
        return "+inf" if value > 0 else "-inf"
    return round(float(value), 1)


def estimate(value, draws):
    # Treat unidentified draws as unbounded at each tail.
    low = np.quantile(np.where(np.isnan(draws), -np.inf, draws), .025, method="inverted_cdf")
    high = np.quantile(np.where(np.isnan(draws), np.inf, draws), .975, method="inverted_cdf")
    return {"estimate": encode(value), "paired_bootstrap_95": [encode(low), encode(high)],
            "finite_bootstrap_draws": int(np.isfinite(draws).sum())}


def reference_fit(panel, rng, count):
    pts = np.asarray([pair_points(p) for p in panel["pairs"]])
    ratings = np.asarray([p["opponent_rating"] for p in panel["pairs"]])
    groups = [np.flatnonzero(ratings == rating) for rating in sorted(set(ratings))]
    rows = np.concatenate([rng.choice(g, size=(count, len(g))) for g in groups], axis=1)
    return performance(ratings[None, :], pts[None, :])[0], performance(ratings[rows], pts[rows])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for label in ("vs-a60", "vs-c230", "vs-gnu", "a60-reference", "c230-reference", "gnu-reference"):
        parser.add_argument("--" + label, type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("use a fresh output")
    paths = [args.vs_a60, args.vs_c230, args.vs_gnu, args.a60_reference, args.c230_reference, args.gnu_reference]
    matches = [json.loads(path.read_text()) for path in paths]
    direct, references = matches[:3], matches[3:]
    first = direct[0]["players_ab"][0]
    identity = ("sha256", "options", "arguments", "limit", "s3_model_sha256", "timed_policy")
    if (first.get("timed_policy") != "hint-5s" or not first.get("s3_model_sha256") or
            any(any(d["players_ab"][0].get(k) != first.get(k) for k in identity) for d in direct) or
            len({d["opening_receipt_sha256"] for d in direct}) != 1):
        parser.error("direct matches must use the same certified five-second Hint and reserved opening corpus")
    sf = references[0]["stockfish_sha256"]
    gnu = references[2]
    if references[1]["stockfish_sha256"] != sf or gnu["players_ab"][1]["sha256"] != sf:
        parser.error("the three opponents require the same Stockfish benchmark")
    reference_sf = gnu["players_ab"][1]
    if (reference_sf["options"] != {"Threads": 1, "Hash": 64, "UCI_Elo": 2600, "UCI_LimitStrength": True}
            or reference_sf["limit"] != "Limit(time=1.0)" or not gnu["resolved_without_forfeits"]):
        parser.error("GNU's reference must be the one-second 2600 bridge")
    anchors = [references[0]["engine_sha256"], references[1]["engine_sha256"], gnu["players_ab"][0]["sha256"]]
    if any(d["players_ab"][1]["sha256"] != a or not d["resolved_without_forfeits"] for d, a in zip(direct, anchors)):
        parser.error("unmatched opponent binary or incomplete direct match")
    if (any(d["players_ab"][1]["s3_model_sha256"] != ref["s3_model_sha256"] or
            d["players_ab"][1]["limit"] != f"Limit(nodes={ref['node_budget']})"
            for d, ref in zip(direct[:2], references[:2])) or
            any(direct[2]["players_ab"][1].get(k) != gnu["players_ab"][0].get(k) for k in identity)):
        parser.error("each opponent must use the same calibrated settings as in its anchor games")
    groups = [{p["id"] for p in r["pairs"]} for r in references]
    target = [{p["id"]: pair_points(p) for p in d["pairs"]} for d in direct]
    if (set(target[0]) != set(target[1]) or not set(target[2]).issubset(target[0]) or
            any(len(t) != len(d["pairs"]) for t, d in zip(target, direct)) or
            any(groups[i] & groups[j] for i in range(3) for j in range(i)) or
            any(set(target[0]) & group for group in groups)):
        parser.error("direct openings must match and all three anchor calibrations must be independently reserved")
    rng = np.random.default_rng(20261119)
    count = 10000
    fitted = [reference_fit(panel, rng, count) for panel in references[:2]]
    g = np.asarray([pair_points(p) for p in gnu["pairs"]])
    fitted.append((2600 + elo_difference(g.mean()),
                   2600 + elo_difference(rng.choice(g, size=(count, len(g))).mean(axis=1))))
    # The first two references use all openings, and GNU uses a subset. Resample
    # each opening once across every direct matchup in which it was played.
    common = sorted(target[2])
    extra = sorted(set(target[0]) - set(common))
    draws = rng.choice(common, size=(count, len(common)))
    full = np.concatenate([draws, rng.choice(extra, size=(count, len(extra)))], axis=1) if extra else draws
    sampled = []
    observed = []
    results = {}
    for i, name in enumerate(("A60", "C230", "GNU")):
        selected = np.vectorize(target[i].__getitem__, otypes=[float])(draws if i == 2 else full)
        sampled.append(selected)
        actual = np.asarray(list(target[i].values()))
        observed.append(actual)
        baseline, uncertainty = fitted[i]
        results[name] = {"opponent": estimate(baseline, uncertainty), "wdl": direct[i]["wdl_a"],
                         "relative": direct[i]["strength"],
                         "via_opponent": estimate(baseline + elo_difference(actual.mean()),
                                                  uncertainty + elo_difference(selected.mean(axis=1)))}

    known = np.concatenate([np.full(len(v), fitted[i][0]) for i, v in enumerate(observed)])
    varied = np.concatenate([np.repeat(fitted[i][1][:, None], pts.shape[1], axis=1)
                             for i, pts in enumerate(sampled)], axis=1)
    all_points = np.concatenate(sampled, axis=1)
    ok = np.isfinite(varied).all(axis=1)
    pooled_draws = np.full(count, np.nan)
    pooled_draws[ok] = performance(varied[ok], all_points[ok])
    pooled = (performance(known[None, :], np.concatenate(observed)[None, :])[0]
              if np.isfinite(known).all() else np.nan)
    if np.isfinite(pooled):
        for i, name in enumerate(results):
            expected = 1 / (1 + 10 ** ((fitted[i][0] - pooled) / 400))
            results[name]["observed_minus_pooled_expected_score_pp"] = round(100 * (observed[i].mean() - expected), 2)
    report = {"scale": "Conditional on Stockfish 17.1 nominal settings at one thread, 64 MiB and one second per move.",
              "model": "Expected-score fit across A60, C230 and GNU; intervals resample the three independent opponent calibrations and both colors of each shared direct opening.",
              "bootstrap_draws": count, "candidate_sha256": direct[0]["players_ab"][0]["sha256"],
              "input_sha256": [file_sha(path) for path in paths], "calibrated_opponents": results,
              "pooled_conditional_performance": estimate(pooled, pooled_draws)}
    with args.output.open("x") as stream:
        json.dump(report, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(report["pooled_conditional_performance"])


if __name__ == "__main__":
    main()
