"""Replay every physical S3 row at that row's charged nodes in the firmware worker and tournament UCI."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.elo.s3_work_budget import HISTORICAL_ROOTS, file_sha, measured_caps, read_capture

POLICY = ("cpu_policy", "search_policy", "evaluation_backend")
ROOT_FIELDS = ("final_compute_move", "latest_move", "completed_move", "root", "score_valid",
               "depth", "completed_depth", "full_depth", "preliminary_depth", "perspective", "final_nodes")
# Legal replay witnesses for the benchmark's known halfmove clocks. The first
# move resets the clock; later quiet moves establish the exact value. Seed
# evolution along each retained sequence finishes at the benchmark's seed 5.
# A FEN prefix keeps opening book/history disabled in the unmodified match UCI.
CLOCK_WITNESSES = (
    ("r1bqk2r/pppp1ppp/2n1p3/2b4n/4P3/1BN2N2/PPPP1PPP/R1BQK2R b KQkq - 0 1",
     "e6e5 c3b1 c5f8 b3c4 h5f6", 871424989),
    ("r4rk1/pp1b1ppp/2pp1N2/4p1Nn/4P3/3P3P/1PqBQPP1/R4RK1 b - - 0 16", "h5f6", 1261752959),
    ("r4rk1/1ppb1pp1/p1n4p/8/2qNQ3/8/P1P2PPP/RR1nB1K1 w - - 0 16", "b1d1 d7e6", 43212164),
    ("k7/8/2K5/8/8/8/8/n1R5 w - - 0 1", "c1a1", 582376385),
    ("7N/P5k1/8/8/8/8/8/7K b - - 0 1", "g7h8", 845388289),
    ("r1Qqk2r/p2bp1p1/1p6/2p5/2P3n1/7N/PP1N2P1/R3KB1R b KQkq - 0 16", "e7e6 c8b7", 1346576531),
)


def load_rows(path, panel, uci):
    receipt, digest = read_capture(path, panel)
    if receipt.get("valid") is True and "samples" in receipt:
        rows = [sample["final"] for sample in receipt["samples"]]
        if not rows or any(row["level"] != 11 or row["profiles"]["requested"]["node_ceiling"] != 65536
                           for row in rows):
            raise ValueError("fixed-work evidence requires recorded 65,536-node Level 11 requests")
        image = receipt["image"]
        policy = {key: rows[0][key] for key in POLICY}
    else:
        measured_caps(receipt)  # Require the accepted historical profile, board scope and six roots.
        if receipt.get("uci_sha256") != file_sha(uci):
            raise ValueError("tournament UCI does not match this calibration receipt")
        image = receipt["expected_image"]
        policy = {key: receipt[key] for key in POLICY}
        rows = []
        for run in receipt["runs"]:
            row = run["final"]
            if panel is not None:
                # The compact receipt stores the historical case ID beside the
                # level and common policy once in its enclosing capture.
                row = {**policy, "case": run["case"], "level": run["level"],
                       "name": HISTORICAL_ROOTS[run["case"] - 1], **row}
            rows.append(row)
    for row in rows:
        if (row["name"] != HISTORICAL_ROOTS[row["case"] - 1] or not row["final_valid"]
                or not row["final_nodes_valid"] or not 0 < row["final_nodes"] <= row["profiles"]["requested"]["node_ceiling"]
                or row["state"] != "done" or row["cancel"] or row["history"] != "imported" or row["book"] != "none"
                or int(row["seed"]) != 5 or any(row[key] != policy[key] for key in POLICY)):
            raise ValueError("physical sample is incomplete or inconsistent")
    return rows, digest, image, policy


def native_runs(binary, board, policy):
    inputs = "".join(f"{r['case']} {r['level']} {r['final_nodes']}\n" for r in board)
    output = subprocess.check_output([binary], input=inputs, text=True, timeout=75 * len(board))
    header, *rows = (json.loads(line) for line in output.splitlines())
    if header != policy or len(rows) != len(board):
        raise ValueError("native benchmark policy or sample count differs")
    return rows


def tournament_runs(uci, native, policy, known_clock):
    commands = ["uci", "setoption name LitchCpuPolicy value true"]
    for row in native:
        position = row["fen"]
        seed = 5
        if known_clock:
            fen, moves, seed = CLOCK_WITNESSES[row["case"] - 1]
            position = f"{fen} moves {moves}"
        commands.extend(["ucinewgame", f"setoption name Difficulty value {row['level']}", f"setoption name Seed value {seed}",
                         f"position fen {position}", f"go nodes {row['cap']}"])
    commands.append("quit")
    output = subprocess.check_output([uci], input="\n".join(commands) + "\n", text=True, timeout=75 * len(native))
    diagnostics = [json.loads(line[len("info string "):]) for line in output.splitlines() if line.startswith("info string {")]
    moves = [line.split()[1] for line in output.splitlines() if line.startswith("bestmove ")]
    if len(diagnostics) != len(native) or len(moves) != len(native):
        raise ValueError("missing UCI diagnostic or selected move")
    for row, data in zip(native, diagnostics):
        if (data["cpu_policy_id"] != policy["cpu_policy"] or data["search_policy"] != policy["search_policy"]
                or data["evaluation_backend"] != policy["evaluation_backend"] or not data["cpu_policy"]
                or data["seed"] != 5 or data["opening_history"]
                or data["reversible_halfmoves"] != (row["clock"] if known_clock else 65535)
                or data["profile_level"] != row["level"] or data["max_nodes"] != row["cap"]
                or data["policy_rejected"]):
            raise ValueError("tournament UCI received a different policy, history or work ceiling")
    return list(zip(diagnostics, moves))


def compare(board, native, known, naked):
    if (board["case"], board["level"], board["name"], board["final_nodes"]) != (
            native["case"], native["level"], native["name"], native["cap"]):
        raise ValueError("native run used another root, level or charged-node ceiling")
    fields = list(ROOT_FIELDS)
    if board["score_valid"]:
        fields.append("score")
    if "stack_limited_nodes" in board:
        fields.append("stack_limited_nodes")
    physical = {f: int(board[f]) if f == "stack_limited_nodes" else board[f] for f in fields}
    worker_diff = {f: [physical[f], native[f]] for f in fields if physical[f] != native[f]}
    def uci_result(pair):
        uci, played = pair
        search = {"final_compute_move": uci["searched_move"], "depth": uci["completed_root_depth"], "final_nodes": uci["nodes"]}
        search["root"] = {2: "ClassicPreliminary", 3: "ClassicFull", 5: "Seed"}.get(uci["root_kind"], "unavailable")
        if "stack_limited_nodes" in physical:
            search["stack_limited_nodes"] = uci["stack_limited_nodes"]
        if board["score_valid"] and uci["best_score_valid"]:
            search["score"] = uci["best_score"]
        return {"differences": {f: [physical[f], value] for f, value in search.items() if value != physical[f]},
                "clock": uci["reversible_halfmoves"], "score_comparable": "score" in search,
                "played_move": played, "novice_substitution": uci["novice_substitution"]}
    return {"case": native["case"], "level": native["level"], "name": native["name"], "clock": native["clock"],
            "board_stop": board["stop"], "board_ms": board.get("final_ms"), "host_ms": native["host_ms"],
            "board": physical, "worker_differences": worker_diff, "host_completed_root_nodes": native["completed_root_nodes"],
            "uci": uci_result(known), "naked_fen_control": uci_result(naked)}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--receipt", type=Path, required=True)
    ap.add_argument("--panel", help="named panel inside a compact strength receipt")
    ap.add_argument("--replay", type=Path, required=True, help="matching historical_s3_replay executable")
    ap.add_argument("--uci", type=Path, required=True, help="exact tournament executable")
    ap.add_argument("--output", type=Path, required=True, help="fresh temporary comparison")
    args = ap.parse_args()
    if args.output.exists():
        ap.error("the comparison output already exists")
    board, digest, image, policy = load_rows(args.receipt, args.panel, args.uci)
    native = native_runs(args.replay.resolve(strict=True), board, policy)
    uci = args.uci.resolve(strict=True)
    known = tournament_runs(uci, native, policy, known_clock=True)
    naked = tournament_runs(uci, native, policy, known_clock=False)
    rows = [compare(*row) for row in zip(board, native, known, naked)]
    result = {"schema": "litch.s3-per-row-replay.v1", "receipt_sha256": digest, "image_sha256": image,
              "replay_sha256": file_sha(args.replay), "uci_sha256": file_sha(args.uci), **policy, "cases": rows,
              "rows": len(rows), "worker_exact": sum(not r["worker_differences"] for r in rows),
              "uci_search_exact_on_comparable_fields": sum(not r["uci"]["differences"] for r in rows),
              "uci_score_comparisons": sum(r["uci"]["score_comparable"] for r in rows),
              "uci_novice_substitutions": sum(r["uci"]["novice_substitution"] for r in rows),
              "naked_fen_control_exact": sum(not r["naked_fen_control"]["differences"] for r in rows)}
    with args.output.open("x") as out:
        json.dump(result, out, separators=(",", ":"))
        out.write("\n")
    print(f"{result['worker_exact']}/{len(rows)} worker rows exact; "
          f"{result['uci_search_exact_on_comparable_fields']}/{len(rows)} UCI rows exact on comparable fields")
    if result["worker_exact"] != len(rows) or result["uci_search_exact_on_comparable_fields"] != len(rows):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
