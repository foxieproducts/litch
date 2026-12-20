#!/usr/bin/env python3
"""Capture the six firmware benchmark positions on one identified S3 USB board."""
import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.dev.devices import ESPRESSIF_VID, LITCH_APP_PID, normalize_usb_serial
from tools.dev.rom_flash import inspect_firmware_image
from tools.elo.s3_work_budget import HISTORICAL_ROOTS, PANEL_V2, file_sha, measured_caps


TIMESTAMPS = ("preflight", "start", "poll", "first_publication", "full", "full3", "final", "quiescent")
INTEGERS = {"case", "level", "request", "request_ms", "final_nodes", "depth", "score",
            "completed_depth", "full_depth", "preliminary_depth", "worker_stack_free", "stack_limited_nodes"}
FLAGS = {"cancel", "active", "final_valid", "final_nodes_valid", "score_valid", "worker_stack_valid"}
POLICY_KEYS = ("cpu_policy", "evaluation_backend", "search_policy")
PASS = "PASS_FINITE_COMPUTE_CAPTURE_GAME_PRESERVED"


@contextmanager
def open_console(port, usb_serial):
    import serial
    from serial.tools import list_ports

    matches = [p for p in list_ports.comports()
               if p.device == port and (p.vid, p.pid) == (ESPRESSIF_VID, LITCH_APP_PID)
               and p.serial_number and normalize_usb_serial(p.serial_number) == usb_serial]
    if len(matches) != 1:
        raise ValueError("the application port and USB identity must identify the same single board")
    link = serial.Serial(None, 115200, timeout=0.1, write_timeout=2, exclusive=True)
    link.dtr = link.rts = False
    link.port = port
    link.open()
    try:
        link.dtr = True
        time.sleep(0.25)
        yield link
    finally:
        try:
            link.dtr = False
        finally:
            link.close()


def query(link, command):
    link.reset_input_buffer()
    request = (command + "\n").encode()
    if link.write(request) != len(request):
        raise OSError("incomplete USB command")
    payload = bytearray()
    deadline = time.monotonic() + 6
    last_byte = None
    while time.monotonic() < deadline:
        chunk = link.read(max(1, link.in_waiting))
        if chunk:
            payload.extend(chunk)
            last_byte = time.monotonic()
        elif last_byte is not None and time.monotonic() - last_byte > 0.18:
            break
    if not payload:
        raise TimeoutError(f"no reply to {command}")
    raw = re.sub(r"\x1b\[[0-9;?]*[a-zA-Z]", "", payload.decode(errors="replace"))
    lines = [line.lstrip("> \t") for line in re.split(r"[\r\n]+", raw)]
    return lines[lines.index(command) + 1:] if command in lines else lines


def identity(link):
    fields = dict(line.split(": ", 1) for line in query(link, "version") if ": " in line)
    if (fields.get("ota_accepted") != "1" or not re.fullmatch(r"[0-9a-f]{16}", fields.get("boot_nonce", ""))
            or not re.fullmatch(r"[0-9a-f]{64}", fields.get("image_sha256", ""))):
        raise ValueError("missing accepted, identified runtime")
    return fields["image_sha256"], fields["boot_nonce"], fields["firmware"]


def game_fingerprint(link):
    # The zero-argument form enumerates visible settings. It never writes a key.
    entries = {}
    for line in query(link, "set"):
        key = re.fullmatch(r"([A-Z][A-Z_0-9]+)=(.*)", line)
        if key and key[1] not in ("SETTINGS_SAVE_TOTAL", "SUPPORT_RUNTIME_STATS"):
            entries[key[1]] = json.loads(key[2])
    if not {"GAME_FEN", "GAME_HISTORY_V1", "GAME_UNDO_HISTORY", "GAME_CLOCK_V1"} <= entries.keys():
        raise ValueError("incomplete saved game or settings")
    return hashlib.sha256(json.dumps(entries, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def read_bench(lines):
    values = {}
    profiles = {}
    for row in lines:
        if not row.startswith("bench: "):
            continue
        content = row[7:]
        fields = dict(re.findall(r"(\w+)=([^\s]+)", content))
        label = content.partition(" ")[0]
        if label in ("requested", "effective"):
            profiles[label] = {k: int(v) for k, v in fields.items()}
        else:
            values.update(fields)
    if values.get("compute_only") != "1" or "requested" not in profiles:
        raise ValueError("no coherent compute-only worker status")
    for key in INTEGERS & values.keys():
        values[key] = int(values[key])
    for key in FLAGS & values.keys():
        if values[key] not in ("0", "1"):
            raise ValueError(f"invalid worker status flag {key}")
        values[key] = values[key] == "1"
    for key in TIMESTAMPS:
        valid, stamp = values[key].split("/")
        if valid not in ("0", "1"):
            raise ValueError(f"invalid timestamp {key}")
        values[key + "_ms"] = ((int(stamp) - values["request_ms"]) & 0xffffffff) if valid == "1" else None
    values["profiles"] = profiles
    return values


def run_sample(link, case, level, expected, metadata, idle_timeout):
    deadline = time.monotonic() + idle_timeout
    while time.monotonic() < deadline:
        before = identity(link)
        if before != expected:
            raise ValueError("board image or boot changed")
        fingerprint = game_fingerprint(link)
        reply = query(link, f"game bench start {case} {level}")
        if "bench: started compute-only" not in reply:
            if not any(line.startswith("bench: rejected") for line in reply):
                raise ValueError("unrecognized benchmark start reply")
            time.sleep(2)
            continue
        request = None
        work_deadline = time.monotonic() + 75
        while time.monotonic() < work_deadline:
            final = read_bench(query(link, "game bench status"))
            if final.get("name") != HISTORICAL_ROOTS[case - 1]:
                raise ValueError("installed firmware uses a different benchmark position")
            if ((final["case"], final["level"]) != (case, level) or
                    (request is not None and request != final["request"])):
                raise ValueError("another request took ownership")
            request = final["request"]
            for field in POLICY_KEYS:
                if field in final and metadata[field] != final[field]:
                    raise ValueError(f"running firmware reports a different {field}")
            if not final["active"] and final["quiescent_ms"] is not None:
                # The worker marks itself quiescent before the coordinator
                # copies its result and marks the compute-only move valid.
                if final["state"] in ("canceled", "error") or (final["state"] == "done" and final["final_valid"]):
                    break
            if level >= 10:
                time.sleep(2)
            elif level >= 5:
                time.sleep(0.4)
            else:
                time.sleep(0.06)
        else:
            raise TimeoutError("bounded benchmark did not release the worker")
        if identity(link) != before:
            raise ValueError("board rebooted during the measurement")
        same_game = game_fingerprint(link) == fingerprint
        if final["cancel"] or final["state"] == "canceled":
            print(f"input interrupted case {case} level {level}, waiting for idle", flush=True)
            continue
        if not same_game:
            raise ValueError("game or settings changed across an uninterrupted calculation")
        if (final["state"] != "done" or not final["final_valid"] or not final["final_nodes_valid"]
                or final["final_ms"] is None or final["final_compute_move"] == "unavailable"
                or "effective" not in final["profiles"]):
            raise ValueError("incomplete benchmark result")
        kernel = metadata.get("hardware_kernel")
        if kernel == "s3-pie" and final.get("pie_core0") != "ready":
            raise ValueError("the CPU worker did not qualify the requested S3 PIE kernel")
        if kernel == "scalar" and "pie_core0" in final:
            raise ValueError("the running app contains PIE dispatch but this capture declares scalar")
        return {"case": case, "level": level, "result": "DONE", "boot_continuity": True,
                "boot_nonce": before[1], "game_sha256": fingerprint, "final": final}
    raise TimeoutError("board did not remain idle long enough to finish the sample")


def record_checkpoints(args, receipt):
    path = args.output
    if args.resume:
        saved = json.loads(path.read_text())
        for key in receipt.keys() - {"runs", "result"}:
            if saved.get(key) != receipt[key]:
                raise ValueError(f"cannot resume a receipt with a different {key}")
        if saved.get("result") == PASS:
            measured_caps(saved)
            print("capture already complete")
            return
        if saved.get("result") != "IN_PROGRESS" or not isinstance(saved.get("runs"), list):
            raise ValueError("cannot resume an unrecognized checkpoint")
        receipt = saved
    else:
        with path.open("x") as stream:
            json.dump(receipt, stream)

    def save():
        with tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False) as stream:
            pending = Path(stream.name)
            try:
                json.dump(receipt, stream, separators=(",", ":"))
                stream.write("\n")
                stream.flush()
                pending.replace(path)
            finally:
                pending.unlink(missing_ok=True)

    with open_console(args.port, receipt["usb_serial"]) as link:
        board = identity(link)
        if board[0] != receipt["expected_image"]:
            raise ValueError("running digest differs from supplied firmware image")
        receipt["firmware_version"] = board[2]
        levels = (11,) if args.scope == "level11" else (11, *range(1, 11))
        captured = set()
        for sample in receipt["runs"]:
            pair = (sample["case"], sample["level"])
            if (pair in captured or pair[0] not in range(1, 7) or pair[1] not in levels or
                    sample.get("boot_nonce") != board[1] or sample.get("result") != "DONE"):
                raise ValueError("checkpoint has duplicate, foreign or incomplete samples")
            captured.add(pair)
        for level in levels:
            for case in (1, 2, 3, 6, 4, 5):
                if (case, level) in captured:
                    continue
                sample = run_sample(link, case, level, board, receipt, args.idle_timeout)
                receipt["runs"].append(sample)
                save()
                end = sample["final"]
                print(f"case {case} level {level}: {end['final_nodes']} nodes in {end['final_ms']} ms", flush=True)
    receipt["result"] = PASS
    measured_caps(receipt)
    save()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="exact USB application CDC port")
    parser.add_argument("--device", required=True, help="USB serial number of this board")
    parser.add_argument("--firmware", type=Path, required=True, help="exact app binary installed")
    parser.add_argument("--candidate", required=True, help="firmware source commit")
    parser.add_argument("--uci", type=Path, required=True, help="host executable built from matching search and policy")
    parser.add_argument("--cpu-policy", required=True)
    parser.add_argument("--evaluation-backend", choices=("handcrafted", "nnue"), required=True)
    parser.add_argument("--search-policy", required=True)
    parser.add_argument("--engine-source", help="exact engine commit consumed by the firmware gitlink")
    parser.add_argument("--hardware-kernel", choices=("scalar", "s3-pie"),
                        help="physical worker kernel, checked against its completed status")
    parser.add_argument("--instrumentation-sha256", help="digest of the diagnostic build's source changes")
    parser.add_argument("--scope", choices=("full", "level11"), default="full")
    parser.add_argument("--idle-timeout", type=float, default=300, help="seconds to wait per sample for a quiet board")
    parser.add_argument("--output", type=Path, required=True, help="fresh path for the JSON receipt")
    parser.add_argument("--resume", action="store_true", help="continue this exact capture on the same boot")
    args = parser.parse_args()
    image = inspect_firmware_image(args.firmware)
    if image.chip_id != 9 or not re.fullmatch(r"[a-f0-9]{40}", args.candidate) or args.idle_timeout <= 0:
        parser.error("use an S3 application, a complete source commit and a positive idle timeout")
    if args.engine_source and not re.fullmatch(r"[a-f0-9]{40}", args.engine_source):
        parser.error("engine source must be a full lowercase commit ID")
    if args.instrumentation_sha256 and not re.fullmatch(r"[a-f0-9]{64}", args.instrumentation_sha256):
        parser.error("instrumentation SHA-256 must be a full lowercase digest")
    usb_serial = normalize_usb_serial(args.device)
    receipt = {"calibration_schema": PANEL_V2, "target": "ESP32-S3 " + usb_serial, "usb_serial": usb_serial,
               "expected_image": image.image_sha256, "artifact_sha256": image.sha256, "candidate": args.candidate,
               "uci_sha256": file_sha(args.uci), "cpu_policy": args.cpu_policy,
               "evaluation_backend": args.evaluation_backend, "search_policy": args.search_policy,
               "scope": args.scope, "result": "IN_PROGRESS", "runs": []}
    for field in ("engine_source", "hardware_kernel", "instrumentation_sha256"):
        if value := getattr(args, field):
            receipt[field] = value
    record_checkpoints(args, receipt)


if __name__ == "__main__":
    main()
