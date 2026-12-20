"""Bind a short S3 capture to its exact host replay and validate tournament decisions."""
import argparse
import json
from pathlib import Path

from s3_work_budget import COMPLEX_CASES, CalibrationInvalid, S3WorkBudget, file_sha


def bind_replay(physical_path, replay_path, binary):
    physical = json.loads(Path(physical_path).read_text())
    replay = json.loads(Path(replay_path).read_text())
    mode = physical["mode"]
    if (mode not in ("hint5", "cpu9") or physical["schema"] != "litch.s3-short.v1" or
            replay["schema"] != "litch.short-horizon-replay.v1" or physical["verified"] is not True):
        raise ValueError("unsupported or incomplete short-horizon capture")
    target = 5000 if mode == "hint5" else 9000
    same = {"mode": mode, "firmware": physical["firmware"], "engine": physical["engine"],
            "image_sha256": physical["source_image"]["image_sha256"],
            "image_file_sha256": physical["source_image"]["sha256"],
            "instrumentation_sha256": physical["instrumentation_sha256"],
            "uci_sha256": file_sha(binary), "physical_capture_sha256": file_sha(physical_path),
            "physical_row_count": 6, "exact_observed": 6}
    if (any(replay.get(k) != v for k, v in same.items()) or
            physical["request_boundary_ms"] != target or physical["host_sha256"] != same["uci_sha256"] or
            physical["seed"] != (1 if mode == "hint5" else 5)):
        raise ValueError("capture, replay, target, seed or executable differs")
    observed = {r["case"]: r for r in physical["rows"]}
    positions = []
    for r in replay["rows"]:
        raw = observed[r["case"]]
        cutoff, final = raw["cutoff"], raw["final"]
        if raw["game_before"] != raw["game_after"] or cutoff["clock"] != r["clock"]:
            raise ValueError("physical fixture changed during sampling")
        if mode == "hint5":
            lo = cutoff["before_nodes"]
            hi = cutoff["after_nodes"] or (lo if final["stop"] == "exhausted" else 0)
            move = cutoff["consumed"]["move"]
            host = r["lower"]["played"]
            if (r["lower_nodes"] != lo or r["upper_nodes"] != hi or
                    not r["entire_work_bracket_matches"] or not r["lower_matches"] or
                    r["upper"]["played"] != host or replay["entire_bracket_exact"] != 6):
                raise ValueError("eligible Hint differs between physical and host brackets")
            selected = r["physical_consumed_stable_fixture"]
            timing = {"lower_ms": r["before_ms"], "upper_ms": r["after_ms"],
                      "consumed_ms": r["last_consumed_ms"], "completed_nodes": selected["nodes"]}
        else:
            lo = hi = final["final_nodes"]
            move = cutoff["played_move"]
            host = r["host"]["played"]
            selected = r["physical"]
            if (not final["final_nodes_valid"] or r["work"] != lo or
                    r["physical"] != r["host"] or r["differences"] or
                    final["final_compute_move"] != r["host"]["computed_move"]):
                raise ValueError("CPU search or actual post-selection differs")
            timing = {"final_ms": final["final_ms"], "stack_limited_nodes": selected["stack_limited_nodes"]}
        if len(move) not in (4, 5) or move != host or not 0 < lo <= hi:
            raise ValueError("unusable host move or physical work")
        positions.append(dict(case=r["case"], name=r["name"], clock=r["clock"],
                              lower_nodes=lo, upper_nodes=hi, physical_move=move, verified_host_move=host,
                              score=selected["score"], depth=selected["depth"], stop=final["stop"], **timing))
    if (len(physical["rows"]) != 6 or len(positions) != 6 or
            {r["case"] for r in positions} != set(range(1, 7)) or
            set(replay["work_floor_cases"]) != set(COMPLEX_CASES) or
            min(r["lower_nodes"] for r in positions if r["case"] in COMPLEX_CASES) != replay["work_floor_nodes"]):
        raise ValueError("missing calibration case or inconsistent work floor")
    return {"schema": "litch.timed-policy.v1", "kind": "hint-5s" if mode == "hint5" else "cpu-9s",
            "target_ms": target, "firmware": same["firmware"], "engine": same["engine"],
            "uci_sha256": same["uci_sha256"], "image_sha256": same["image_sha256"],
            "file_sha256": same["image_file_sha256"], "physical_sha256": same["physical_capture_sha256"],
            "replay_sha256": file_sha(replay_path), "instrumentation_sha256": same["instrumentation_sha256"],
            "search_policy": physical["search_policy"], "kernel": physical["kernel"],
            "seed": physical["seed"], "node_floor": replay["work_floor_nodes"],
            "work_floor_cases": sorted(COMPLEX_CASES), "positions": sorted(positions, key=lambda r: r["case"])}


class TimedPolicyBudget:
    def __init__(self, path, binary, options, cpu_reference=None):
        self.sha256 = file_sha(path)
        self.certificate = json.loads(Path(path).read_text())
        certificate = self.certificate
        self.kind = certificate.get("kind")
        if (certificate.get("schema") != "litch.timed-policy.v1" or
                certificate.get("uci_sha256") != file_sha(binary) or
                self.kind not in ("hint-5s", "cpu-9s") or
                certificate.get("target_ms") != (5000 if self.kind == "hint-5s" else 9000)):
            raise ValueError("timed policy, interval or executable differs from the physical certificate")
        for key, length in (("firmware", 40), ("engine", 40), ("image_sha256", 64),
                            ("physical_sha256", 64), ("replay_sha256", 64)):
            value = certificate.get(key)
            if not isinstance(value, str) or len(value) != length or any(c not in "0123456789abcdef" for c in value):
                raise ValueError(f"missing timed policy provenance: {key}")
        rows = certificate["positions"]
        if len(rows) != 6 or {r["case"] for r in rows} != set(range(1, 7)):
            raise ValueError("timed policy requires all six physical calibration positions")
        for row in rows:
            if (type(row["lower_nodes"]) is not int or type(row["upper_nodes"]) is not int or
                    not 0 < row["lower_nodes"] <= row["upper_nodes"] or
                    not row["physical_move"] or row["physical_move"] != row["verified_host_move"]):
                raise ValueError("physical work bracket or reproduced move differs")
        self.nodes = min(row["lower_nodes"] for row in rows if row["case"] in COMPLEX_CASES)
        if self.kind == "cpu-9s":
            if not cpu_reference or options.get("Difficulty") != 11 or options.get("LitchCpuPolicy") is not True:
                raise ValueError("nine-second CPU needs its original Level 11 profile and production selection")
            self.cpu = S3WorkBudget(cpu_reference, 11, binary)
            if self.cpu.model["candidate"] != certificate["firmware"] or self.nodes > self.cpu.nodes:
                raise ValueError("CPU snapshot does not fit its calibrated production executable")
        elif cpu_reference or options.get("Seed") != 1 or options.get("LitchCpuPolicy") is True:
            raise ValueError("five-second Hint needs its own cold Hint executable and fixed seed 1")

    def validate(self, info, board, played_move):
        if self.kind == "cpu-9s":
            evidence = self.cpu.validate(info, board, played_move, requested_nodes=self.nodes)
            return dict(evidence, calibration_sha256=self.sha256, model=self.kind)
        try:
            value = json.loads(info["string"])
        except (KeyError, ValueError, TypeError) as error:
            raise CalibrationInvalid("missing five-second Hint evidence") from error
        expected = {"hint_sample": True, "hint_policy": "cold-classic-hint-5s-v1", "sample_ms": 5000,
                    "min_calculation_ms": 500, "max_think_ms": 90000, "max_nodes": 0, "max_depth": 0,
                    "requested_nodes": self.nodes, "seed": 1, "cold": True, "continuous": True,
                    "evaluation_backend": "nnue", "search_policy": self.certificate["search_policy"],
                    "invalid_publication": False, "played_source": "search"}
        book_history = len(board.move_stack) <= 16 and not any(m.promotion for m in board.move_stack)
        expected.update(opening_history=book_history, opening_plies=len(board.move_stack) if book_history else 0)
        if any(type(value.get(k)) is not type(v) or value[k] != v for k, v in expected.items()):
            raise CalibrationInvalid("five-second Hint selection or effective profile differs", value)
        if (played_move is None or played_move not in board.legal_moves or
                value.get("displayable_move") != played_move.uci() or
                value.get("displayable_squares") != played_move.uci()[:4] or
                value.get("reversible_halfmoves") != board.halfmove_clock):
            raise CalibrationInvalid("five-second visible cue or reversible clock differs", value)
        nodes = value.get("nodes")
        if (type(nodes) is not int or not 0 <= nodes <= self.nodes or
                type(value.get("publications_through_cutoff")) is not int or value["publications_through_cutoff"] < 1):
            raise CalibrationInvalid("invalid work or no eligible publication at the Hint cutoff", value)
        return {"calibration_sha256": self.sha256, "model": self.kind, "requested_nodes": self.nodes,
                "observed_nodes": nodes, "displayable_move": value["displayable_move"]}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--physical", type=Path, required=True)
    parser.add_argument("--replay", type=Path, required=True)
    parser.add_argument("--uci", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = bind_replay(args.physical, args.replay, args.uci)
    args.output.write_text(json.dumps(result, indent=2) + "\n")
