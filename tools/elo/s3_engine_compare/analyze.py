#!/usr/bin/env python3
"""Summarize completed, device-bound Rust and C++ captures from one S3 session."""

import argparse
from collections import defaultdict
import json
from pathlib import Path
from statistics import median


SEARCH = {"nodes", "ms", "depth"}


def read_capture(path):
    with path.open() as stream:
        events = [json.loads(line) for line in stream if line.strip()]
    if not events or events[0]["event"] != "bound" or events[-1]["event"] != "completed":
        raise ValueError(f"{path} has no completed capture")
    start = events[0]["value"]["status"]
    end = events[-1]["value"]
    for field in ("serial", "nonce", "elf", "mhz", "worker_core"):
        if start[field] != end[field]:
            raise ValueError(f"{path} changed {field} during capture")
    if end["storage_attempts"] != "0":
        raise ValueError(f"{path} reported a storage write")
    rows = [event["value"] for event in events if event["event"] == "result"]
    if not rows:
        raise ValueError(f"{path} contains no measurements")
    return rows


def show_arm(arm, work, tt, rows):
    elapsed = median(r["elapsed_us"] for r in rows)
    hwm = min(r["task_hwm"] for r in rows)
    if work in SEARCH:
        nodes = median(r["nodes"] for r in rows)
        depth = median(r["depth"] for r in rows)
        nps = median(r["nodes"] * 1_000_000 / r["elapsed_us"] for r in rows)
        performance = f"median_nodes={nodes:g} median_depth={depth:g} median_nps={nps:.0f}"
    else:
        cycles = median(r["cycles"] / r["limit"] for r in rows)
        performance = f"median_cycles_per_iteration={cycles:.2f}"
    print(f"{arm} {work} tt={tt} rows={len(rows)} median_us={elapsed:g} "
          f"{performance} lifetime_stack_free_min={hwm}")


def show_pairs(rows):
    groups = defaultdict(lambda: defaultdict(list))
    for row in rows:
        family, phase = row["arm"].rsplit("-", 1)
        if family in ("cpp-raw", "rust") and row["tt"] == 320:
            key = (row["work"], row["case"], row["limit"], phase)
            groups[key][family].append(row)

    comparisons = defaultdict(list)
    for (work, case, limit, phase), arms in groups.items():
        if len(arms["cpp-raw"]) != len(arms["rust"]):
            # The table-size panel deliberately contains only the Rust arm.
            if arms["cpp-raw"] and arms["rust"]:
                raise ValueError(f"unmatched repetitions for {work} case {case} limit {limit}")
            continue
        comparisons[work, phase].extend(zip(arms["cpp-raw"], arms["rust"]))

    for (work, phase), pairs in sorted(comparisons.items()):
        if work == "nodes":
            equal_work = [(cpp, rust) for cpp, rust in pairs
                          if cpp["nodes"] == rust["nodes"] == cpp["limit"]]
            skipped = len(pairs) - len(equal_work)
            print(f"node-limited {phase}: excluded {skipped} early-completing pairs from equal-work ratios")
            pairs = equal_work
            if not pairs:
                continue
        ratios = [cpp["elapsed_us"] / rust["elapsed_us"] for cpp, rust in pairs]
        if work in SEARCH:
            agree = sum(cpp["move"] == rust["move"] for cpp, rust in pairs)
            check = f"same_move={agree}/{len(pairs)}"
        else:
            if any(cpp["checksum"] != rust["checksum"] for cpp, rust in pairs):
                raise ValueError(f"unequal arithmetic outputs for {work} in {phase} mode")
            check = f"matching_checksums={len(pairs)}"
        print(f"paired {work} {phase} entries=320 pairs={len(pairs)} "
              f"cpp_over_rust_us={median(ratios):.3f} "
              f"range={min(ratios):.3f}..{max(ratios):.3f} {check}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", nargs="+", type=Path)
    for path in parser.parse_args().captures:
        rows = read_capture(path)
        print(f"{path.name}  {len(rows)} validated rows")
        # Upstream returns its sole legal move immediately. Include both
        # decision times but keep this early exit out of tree-search rates.
        def trial_key(row):
            phase = row["arm"].rsplit("-", 1)[1]
            return row["case"], row["work"], row["limit"], row["tt"], phase

        forced = {trial_key(r) for r in rows if r["work"] in SEARCH and r["nodes"] == 0}
        searched = []
        groups = defaultdict(list)
        for row in rows:
            if trial_key(row) in forced:
                print(f"forced case={row['case']} arm={row['arm']} work={row['work']} "
                      f"move={row['move']} elapsed_us={row['elapsed_us']} nodes={row['nodes']}")
                continue
            searched.append(row)
            groups[row["arm"], row["work"], row["tt"]].append(row)
        for (arm, work, tt), group in sorted(groups.items()):
            show_arm(arm, work, tt, group)
        show_pairs(searched)


if __name__ == "__main__":
    main()
