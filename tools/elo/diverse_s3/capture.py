"""Compare an installed diagnostic S3 image with the same fixed-work native worker."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.dev.devices import normalize_usb_serial
from tools.dev.rom_flash import inspect_firmware_image
from tools.elo.capture_s3_panel import game_fingerprint, identity, open_console, query, read_bench
from tools.elo.s3_work_budget import file_sha

PANEL = "2026-11-28-v1"
FEN_SHA = "e120a4187e2e19bb471df180e686f00d170b6deb57c2b47958743aace8e6ea9c"
COMPARE = {"move": "final_compute_move", "score": "score", "depth": "completed_depth",
           "nodes": "final_nodes", "stack_limited_nodes": "stack_limited_nodes"}


def native_reference(binary):
    host = json.loads(subprocess.check_output([binary, "host"], timeout=90))
    roots = host["cases"]
    fens = "".join(row["fen"] + "\n" for row in roots).encode()
    if (host["schema"] != "litch.diverse-s3.host.v1" or host["panel"] != PANEL
            or host["fixed_nodes"] != 65536 or [r["case"] for r in roots] != list(range(1, 7))
            or hashlib.sha256(fens).hexdigest() != FEN_SHA
            or host["cancellation"]["state"] != "canceled"):
        raise ValueError("unexpected diagnostic host panel")
    return host


def run_sample(link, expected, host, cancel=False, minimum_stack_free_bytes=None):
    case = expected["case"]
    if "bench: started compute-only fixed-work" not in query(link, f"game bench fixed {case}"):
        raise ValueError(f"case {case} was not admitted")
    stop_at = None
    request = None
    low_water = None
    deadline = time.monotonic() + 75
    while time.monotonic() < deadline:
        row = read_bench(query(link, "game bench status"))
        if ((row["case"], row["name"], row["level"]) != (case, expected["name"], 11)
                or row["profiles"]["requested"]["node_ceiling"] != host["fixed_nodes"]
                or any(row[key] != host[key] for key in ("cpu_policy", "evaluation_backend", "search_policy"))
                or request is not None and request != row["request"]):
            raise ValueError("diagnostic root, policy, work cap or request identity changed")
        request = row["request"]
        if (minimum_stack_free_bytes is not None and row.get("worker_stack_valid")
                and row["worker_stack_free"] < minimum_stack_free_bytes and low_water is None):
            low_water = row["worker_stack_free"]
            if row["active"]:
                reply = query(link, "game bench stop")
                if not any("cancellation requested" in line or "no active benchmark" in line for line in reply):
                    raise ValueError("development stack check could not stop its active request")
        if low_water is not None:
            if not row["active"] and row["quiescent_ms"] is not None:
                raise ValueError(f"case {case} retired after stack headroom {low_water} B fell below "
                                 f"the requested {minimum_stack_free_bytes} B")
            time.sleep(0.08)
            continue
        if cancel and stop_at is None:
            if not row["active"]:
                raise ValueError("case completed before cancellation could be measured")
            stop_at = time.monotonic()
            if not any("cancellation requested" in line for line in query(link, "game bench stop")):
                raise ValueError("board did not accept cancellation")
        elif not row["active"] and row["quiescent_ms"] is not None:
            if cancel:
                if not (row["cancel"] and row["state"] == "canceled" and row["stop"] == "canceled"
                        and not row["final_valid"]):
                    raise ValueError("canceled search did not retire cleanly")
                return {"case": case, "state": row["state"], "quiescent_ms": row["quiescent_ms"],
                        "observed_stop_to_quiescent_upper_ms": round(1000 * (time.monotonic() - stop_at))}
            if row["state"] != "done" or row["cancel"]:
                raise ValueError(f"case {case} was interrupted")
            if row["final_valid"]:
                if not (row["final_nodes_valid"] and 0 < row["final_nodes"] <= host["fixed_nodes"]
                        and row["score_valid"] and row["perspective"] == expected["side"]
                        and row["root"] == "ClassicFull" and row["units"] == "ClassicPawn100"
                        and row["completed_depth"] == row["depth"] and row["final_ms"] is not None
                        and row["latest_move"] == row["completed_move"] == row["final_compute_move"]
                        and row["worker_stack_valid"] and row["worker_stack_free"] > 0):
                    raise ValueError(f"case {case} lacks complete root, timing or stack evidence")
                actual = {key: row[field] for key, field in COMPARE.items()}
                return {"case": case, "name": expected["name"], **actual, "stop": row["stop"],
                        "final_ms": row["final_ms"], "quiescent_ms": row["quiescent_ms"],
                        "worker_stack_free": row["worker_stack_free"],
                        "differences": {key: {"host": expected[key], "board": value}
                                        for key, value in actual.items() if value != expected[key]}}
        time.sleep(0.08)
    raise TimeoutError(f"case {case} failed to retire within 75 seconds")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--device", required=True, help="development board's USB serial")
    parser.add_argument("--firmware", type=Path, required=True, help="installed diagnostic application .bin")
    parser.add_argument("--firmware-source", required=True, help="firmware commit before generating the overlay")
    parser.add_argument("--host", type=Path, required=True, help="matching diverse_s3_panel executable")
    parser.add_argument("--output", type=Path, required=True, help="fresh temporary JSON path")
    parser.add_argument("--minimum-stack-free-bytes", type=int,
                        help="optional development-run stop threshold for the worker's lifetime low-water mark")
    args = parser.parse_args()
    if args.output.exists() or not re.fullmatch(r"[a-f0-9]{40}", args.firmware_source):
        parser.error("use a fresh temporary output path and full firmware commit")
    if args.minimum_stack_free_bytes is not None and args.minimum_stack_free_bytes <= 0:
        parser.error("the optional stack threshold must be positive")
    image = inspect_firmware_image(args.firmware)
    if image.chip_id != 9:
        parser.error("an ESP32-S3 application image is required")
    binary = args.host.resolve(strict=True)
    host = native_reference(binary)
    overlay = subprocess.check_output([binary, "emit"], timeout=5)
    serial = normalize_usb_serial(args.device)
    with open_console(args.port, serial) as link:
        board = identity(link)
        if board[0] != image.image_sha256:
            raise ValueError("the board is running another image")
        game = game_fingerprint(link)
        cases = [run_sample(link, row, host, minimum_stack_free_bytes=args.minimum_stack_free_bytes)
                 for row in host["cases"]]
        canceled = run_sample(link, host["cases"][1], host, cancel=True,
                              minimum_stack_free_bytes=args.minimum_stack_free_bytes)
        if identity(link) != board or game_fingerprint(link) != game:
            raise ValueError("board boot, image or saved game changed during the diagnostic")
    receipt = {"schema": "litch.diverse-s3.comparison.v1", "panel": PANEL, "firmware_source": args.firmware_source,
               "artifact_sha256": image.sha256, "image_sha256": board[0], "boot_nonce": board[1],
               "firmware_version": board[2], "usb_serial": serial, "game_sha256": game, "fen_sha256": FEN_SHA,
               "overlay_sha256": hashlib.sha256(overlay).hexdigest(), "host_binary_sha256": file_sha(binary),
               "host": host, "board": cases, "cancellation": canceled,
               "requested_minimum_stack_free_bytes": args.minimum_stack_free_bytes,
               "max_board_final_ms": max(r["final_ms"] for r in cases),
               "min_worker_stack_free": min(r["worker_stack_free"] for r in cases)}
    with args.output.open("x") as out:
        json.dump(receipt, out, indent=2)
        out.write("\n")
    if any(row["differences"] for row in cases):
        raise SystemExit("fixed-work values differed; see per-case data in the receipt")


if __name__ == "__main__":
    main()
