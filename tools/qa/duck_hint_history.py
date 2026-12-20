#!/usr/bin/env python3
"""Feed private Duck histories to the opt-in production physical Hint probe.

The files stay at caller-selected temporary paths. This adapter neither copies
them nor writes reports. Build test_duck_hint_history_manual separately, then:
  python3 tools/qa/duck_hint_history.py --program /tmp/build/bin/test_duck_hint_history_manual /tmp/game.json

The native harness deliberately uses the existing bounded Hint fixture. It
tests state transitions and displayed destinations, not board search latency.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


def square(value: object, context: str) -> int:
    if type(value) is not int or not 0 <= value < 64:
        raise ValueError(f"{context}: expected a8=0 square in 0..63")
    return value


def fen(value: object, context: str) -> str:
    if not isinstance(value, str) or len(value.split(" ")) != 6 or not value.isascii() or any(c in value for c in "\r\n"):
        raise ValueError(f"{context}: expected a six-field ASCII FEN")
    if value.split(" ")[1] not in ("w", "b"):
        raise ValueError(f"{context}: invalid FEN turn")
    return value


def encode(paths: list[Path]) -> tuple[str, set[tuple[int, int, str]], str]:
    lines: list[str] = []
    expected: set[tuple[int, int, str]] = set()
    digest = hashlib.sha256()
    for game, path in enumerate(paths):
        raw = path.read_bytes()
        digest.update(len(raw).to_bytes(8, "big"))
        digest.update(raw)
        data = json.loads(raw)
        positions, transitions = data["positions"], data["transitions"]
        if not isinstance(positions, list) or not isinstance(transitions, list) or not transitions or len(positions) != len(transitions) + 1:
            raise ValueError(f"game {game}: need one position before each transition plus its final position")
        for ply, position in enumerate(positions):
            if position.get("ply") != ply:
                raise ValueError(f"game {game}: position ply sequence is not contiguous")
            fen(position["fen"], f"game {game} ply {ply}")
            square(position["duckSquare"], f"game {game} ply {ply}")
        initial = positions[0]
        lines.append(f"G {game} {len(transitions)} {initial['duckSquare']} {initial['fen']}\n")
        for ply, transition in enumerate(transitions):
            before, after = positions[ply:ply + 2]
            values = [square(transition[key], f"game {game} ply {ply} {key}") for key in ("from", "to", "duckFrom", "duckTo")]
            if values[2] != before["duckSquare"] or values[3] != after["duckSquare"] or values[0] == values[1]:
                raise ValueError(f"game {game} ply {ply}: transition position identity disagrees")
            side = "white" if before["fen"].split(" ")[1] == "w" else "black"
            if transition["side"] != side:
                raise ValueError(f"game {game} ply {ply}: transition side disagrees")
            promotion = transition.get("promotion") or "-"
            if not isinstance(promotion, str) or promotion.lower() not in ("-", "q", "r", "b", "n"):
                raise ValueError(f"game {game} ply {ply}: unsupported promotion encoding")
            lines.append(f"T {' '.join(map(str, values))} {promotion.lower()} {after['fen']}\n")
            expected.update((game, ply, path_name) for path_name in ("hot", "cold"))
    return "".join(lines), expected, digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("histories", type=Path, nargs="+")
    parser.add_argument("--program", type=Path, required=True)
    parser.add_argument("--presentation", choices=("manual", "coaching", "both"), default="both")
    parser.add_argument("--prime", choices=("prior", "none"), default="none", help="show a prior chess Hint before each actual chess move; default requests manual Hint only in Duck placement")
    parser.add_argument("--timeout", type=float, default=600.0)
    args = parser.parse_args()
    payload, expected, digest = encode(args.histories)
    modes = (False, True) if args.presentation == "both" else (args.presentation == "coaching",)
    total, failures, recoveries, terminals = 0, 0, 0, 0
    for coaching in modes:
        command = [str(args.program.resolve(strict=True))]
        if coaching:
            command.append("--coaching")
        if args.prime == "none":
            command.append("--no-prime")
        completed = subprocess.run(command, input=payload, text=True, capture_output=True, timeout=args.timeout)
        # Output is caller-owned temporary tool output; no evidence files are written.
        sys.stdout.write(completed.stdout)
        sys.stderr.write(completed.stderr)
        seen: set[tuple[int, int, str]] = set()
        configs, summaries = 0, []
        for line in completed.stdout.splitlines():
            prefix, _, body = line.partition(" ")
            if prefix not in {"DUCK_HINT_CONFIG", "DUCK_HINT_RESULT", "DUCK_HINT_TERMINAL", "DUCK_HINT_RECOVERY", "DUCK_HINT_SUMMARY"}:
                continue
            row = json.loads(body)
            if prefix == "DUCK_HINT_CONFIG":
                configs += 1
                if row.get("version") != 1 or row.get("timingEvidence") is not False:
                    raise ValueError("unknown harness configuration")
            elif prefix == "DUCK_HINT_SUMMARY":
                summaries.append(row)
            elif prefix == "DUCK_HINT_RECOVERY":
                recoveries += bool(row["ready"])
            else:
                key = row["game"], row["ply"], row["path"]
                if key in seen or key not in expected or row["coaching"] != coaching or row["prime"] != (args.prime == "prior"):
                    raise ValueError("duplicate, foreign, or mismatched result identity")
                seen.add(key)
                total += 1
                if prefix == "DUCK_HINT_TERMINAL":
                    terminals += 1
                else:
                    failures += not row["ready"]
        if completed.returncode not in (0, 1) or seen != expected or configs != 1 or len(summaries) != 1:
            raise ValueError(f"incomplete probe: exit={completed.returncode} results={len(seen)}/{len(expected)}")
        mode_failures = sum(not json.loads(line.partition(" ")[2])["ready"] for line in completed.stdout.splitlines() if line.startswith("DUCK_HINT_RESULT "))
        if summaries[0] != {"executed": len(expected), "failures": mode_failures} or completed.returncode != (1 if mode_failures else 0):
            raise ValueError("native summary or exit does not match per-position results")
    print("DUCK_HINT_ADAPTER " + json.dumps({"input_sha256": digest, "games": len(args.histories),
        "turns": len(expected) // 2, "position_visits": total, "placement_checks": total - terminals,
        "king_capture_exemptions": terminals, "failures": failures, "recovered_after_undo": recoveries,
        "timing_evidence": False}, sort_keys=True))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, KeyError, OSError, subprocess.TimeoutExpired) as error:
        print(f"duck_hint_history: {error}", file=sys.stderr)
        raise SystemExit(2)
