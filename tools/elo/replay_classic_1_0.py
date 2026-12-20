#!/usr/bin/env python3
"""Recompute the published 1.0 rating fit and the six-position S3 panel."""
import argparse
from collections import Counter
import json
from pathlib import Path

import numpy as np


def fit(counts, points, design):
    """Bradley–Terry expected scores with a fixed Stockfish 1320 intercept."""
    log_odds = np.zeros((len(counts), design.shape[1]))
    for _ in range(32):
        z = np.clip(np.einsum("bp,ep->be", log_odds, design), -35, 35)
        probability = 1 / (1 + np.exp(-z))
        gradient = np.einsum("be,ep->bp", points - counts * probability, design)
        weight = counts * probability * (1 - probability)
        information = np.einsum("ei,be,ej->bij", design, weight, design)
        # Some bootstrap samples perfectly separate one of the weaker players.
        # This diagonal stabilizes the Newton step without adding score points.
        diagonal = np.arange(design.shape[1])
        information[:, diagonal, diagonal] += 1e-10
        step = np.linalg.solve(information, gradient[..., None])[..., 0]
        log_odds += np.clip(step, -3, 3)
        if np.max(np.abs(gradient)) < 1e-8:
            break
    return 1320 + log_odds * 400 / np.log(10)


def replay(receipt, draws=10000):
    openings = receipt["openings"]
    if [o["id"] for o in openings] != list(range(75)):
        raise ValueError("expected the original 75 numbered openings")
    rows = [pair for opening in openings for pair in opening["pairs"]]
    players = [f"L{n}" for n in range(2, 12)] + ["S1600", "S1800", "S2000"]
    # Level one lost every game. Its MLE is unbounded, so it contributes no
    # information about the strengths of the remaining players.
    if any((w, b) != ("L", "L") for level, _, w, b in rows if level == 1):
        raise ValueError("expected the historical all-loss first level")
    edges = sorted({(n, sf) for n, sf, _, _ in rows if n != 1})
    design = np.zeros((len(edges), len(players)))
    for i, (level, sf) in enumerate(edges):
        design[i, players.index(f"L{level}")] = 1
        if sf != 1320:
            design[i, players.index(f"S{sf}")] = -1
    counts = np.zeros((75, len(edges)))
    points = np.zeros_like(counts)
    wdl = {n: Counter() for n in range(1, 12)}
    for i, opening in enumerate(openings):
        for level, sf, white, black in opening["pairs"]:
            wdl[level].update((white, black))
            if level != 1:
                edge = edges.index((level, sf))
                counts[i, edge] += 2
                points[i, edge] += sum({"W": 1, "D": .5, "L": 0}[s] for s in (white, black))

    estimate = fit(counts.sum(axis=0, keepdims=True), points.sum(axis=0, keepdims=True), design)[0]
    strata = [np.arange(25)] + [
        np.array([o["id"] for o in openings[25:] if o["pairs"][0][1] == sf])
        for sf in (1800, 2000)]
    rng = np.random.default_rng(20261119)
    estimates = []
    for start in range(0, draws, 256):
        weights = []
        for _ in range(min(256, draws - start)):
            indices = np.concatenate([rng.choice(g, len(g), replace=True) for g in strata])
            weights.append(np.bincount(indices, minlength=75))
        estimates.append(fit(np.einsum("bo,oe->be", weights, counts),
                             np.einsum("bo,oe->be", weights, points), design))
    low, high = np.percentile(np.concatenate(estimates), [2.5, 97.5], axis=0)
    ratings = {name: [round(v, 1) for v in values]
               for name, values in zip(players, zip(estimate, low, high))}
    physical = {}
    for level in range(1, 12):
        panel = [row for row in receipt["board_samples"] if row[1] == level]
        nodes, ms, depths = np.array([row[2:5] for row in panel]).T
        ceiling = receipt["litch_time_ceilings_ms_by_level"][level - 1]
        physical[level] = dict(median_nodes=float(np.median(nodes)), median_depth=float(np.median(depths)),
                               median_nps=float(np.median(nodes * 1000 / ms)),
                               median_ms=float(np.median(ms)), p95_ms=float(np.percentile(ms, 95)),
                               max_ms=int(max(ms)), over_deadline=int(sum(ms > ceiling)))
    return {"wdl": {n: [c[k] for k in "WDL"] for n, c in wdl.items()},
            "rating_estimate_low_high": ratings, "physical": physical}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=Path, default=Path(__file__).with_name("classic_strength_1_0.json"))
    print(json.dumps(replay(json.loads(parser.parse_args().receipt.read_text())), indent=2))
