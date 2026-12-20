#!/usr/bin/env python3
"""Compare independently audited paired Duck Coach study directories."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import random
import statistics

from duck_coach_audit import audit
from duck_coach_match import ROSTER_SHA, require, sha


def load(path, rows, roster_sha):
    summary = json.loads((path / "summary.json").read_text())
    require(summary["roster_sha256"] == roster_sha and summary["count"] == len(rows),
            "wrong roster or count")
    records = {}
    for row in rows:
        r = json.loads((path / (row["id"] + "-" + summary["label"] + ".json")).read_text())
        require(r["id"] == row["id"] and r["label"] == summary["label"]
                and all(r[k] == summary[k] for k in ("ms", "limit", "white_sha256", "black_sha256"))
                and all(r.get(k, False) == summary.get(k, False)
                        for k in ("white_history", "black_history")), "record binding mismatch")
        audit(row, r)
        records[row["id"]] = r
    return summary, records


def outcome(row, record):
    winner = record["winner"]
    return dict(conversion=int(winner == row["advantaged"]),
                loss=int(winner is not None and winner != row["advantaged"]),
                unresolved_exact=int(winner is None and record["exact_cycle_period"] is not None),
                unresolved_other=int(winner is None and record["exact_cycle_period"] is None),
                cap=int(winner is None),
                exact_cycle=int(record["exact_cycle_period"] is not None),
                piece_cycle=int(record["piece_cycle_period"] is not None),
                transient_exact=int(winner is not None and record["exact_cycle_period"] is not None))


def interval(values, seed=20261215, draws=10000):
    require(bool(values), "empty bootstrap")
    rng = random.Random(seed)
    n = len(values)
    samples = sorted(sum(values[rng.randrange(n)] for _ in range(n)) / n for _ in range(draws))
    return [samples[249], samples[9749]]


def group(rows, old, new, nw, nb):
    a = [outcome(r, old[r["id"]]) for r in rows]
    b = [outcome(r, new[r["id"]]) for r in rows]
    metrics = {k: dict(old=sum(x[k] for x in a), new=sum(x[k] for x in b),
                       paired_delta_mean=statistics.mean(y[k]-x[k] for x,y in zip(a,b)),
                       paired_delta_ci95=interval([y[k]-x[k] for x,y in zip(a,b)]))
               for k in a[0]}
    points = []
    wdl = Counter()
    by_color = {c: Counter() for c in ("white", "black")}
    for row in rows:
        scores = []
        for records, color in ((nw, "white"), (nb, "black")):
            winner = records[row["id"]]["winner"]
            score = .5 if winner is None else float(winner == color)
            scores.append(score)
            result = "draw_sensitivity" if score == .5 else "win" if score == 1 else "loss"
            wdl[result] += 1
            by_color[color][result] += 1
        points.append(sum(scores) / 2)
    depth = {}
    for name, records in (("old", old), ("new", new)):
        vals = {"advantaged": [], "lone": []}
        for row in rows:
            for turn in records[row["id"]]["turns"]:
                vals["advantaged" if turn["side"] == row["advantaged"] else "lone"].append(turn["depth"])
        depth[name] = {k: statistics.median(v) if v else None for k,v in vals.items()}
    return dict(roots=len(rows), outcomes=metrics, median_depth=depth,
                head_to_head=dict(wdl=dict(wdl), by_color={k: dict(v) for k,v in by_color.items()},
                                  mean_candidate_score=statistics.mean(points),
                                  root_bootstrap_ci95=interval(points)))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("old", "new", "new-white", "new-black"):
        p.add_argument("--"+name, type=Path, required=True)
    p.add_argument("--roster", type=Path, default=Path(__file__).with_name("duck_coach_roster.json"))
    args = p.parse_args()
    require(sha(args.roster) == ROSTER_SHA, "roster mismatch")
    summaries = [json.loads((path / "summary.json").read_text())
                 for path in (args.old, args.new, args.new_white, args.new_black)]
    old_s, new_s, nw_s, nb_s = summaries
    require(all(s["split"] == old_s["split"] and s["ms"] == old_s["ms"]
                and s["limit"] == old_s["limit"] for s in summaries), "incompatible panels")
    old_sha, new_sha = old_s["white_sha256"], new_s["white_sha256"]
    require(old_sha != new_sha and old_s["black_sha256"] == old_sha
            and new_s["black_sha256"] == new_sha
            and (nw_s["white_sha256"], nw_s["black_sha256"]) == (new_sha, old_sha)
            and (nb_s["white_sha256"], nb_s["black_sha256"]) == (old_sha, new_sha),
            "arm identities do not match")
    require(not old_s.get("white_history", False) and not old_s.get("black_history", False)
            and new_s.get("white_history") is True and new_s.get("black_history") is True
            and nw_s.get("white_history") is True and not nw_s.get("black_history", False)
            and nb_s.get("black_history") is True and not nb_s.get("white_history", False),
            "candidate history settings mismatch")
    rows = json.loads(args.roster.read_text())["rows"]
    if old_s["split"] == "slow-dev":
        ids = ("dev-Q-1", "dev-RR-2", "dev-RRB-3")
        lookup = {r["id"]: r for r in rows}
        rows = [lookup[i] for i in ids]
    else:
        rows = [r for r in rows if r["split"] == old_s["split"]]
    require(bool(rows) and all("advantaged" in r for r in rows), "requires one-sided material roots")
    loaded = [load(path, rows, ROSTER_SHA)[1]
              for path in (args.old, args.new, args.new_white, args.new_black)]
    groups = {"all": rows}
    for field in ("material", "advantaged", "mover"):
        for value in sorted({r[field] for r in rows}):
            groups[field + "=" + value] = [r for r in rows if r[field] == value]
    print(json.dumps(dict(bootstrap=dict(unit="root", draws=10000, seed=20261215),
                          groups={k: group(v, *loaded) for k,v in groups.items()}),
                     sort_keys=True, indent=2))


if __name__ == "__main__":
    main()
