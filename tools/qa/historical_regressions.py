#!/usr/bin/env python3
"""Source-bound historical qualification using the existing rules and native seams.

Output is a JSON receipt on stdout. Builds and raw child output are temporary.
Historical allegations, derived scenarios, and executed observations stay separate.
"""
from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import importlib.metadata
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "docs/testing/historical"
FRAGMENTS = ("chessup.json", "boards.json", "libraries.json", "rules.json")
STATUSES = {"passed", "failed", "skipped", "unsupported", "unverified"}


def digest_files(paths, root):
    digest = hashlib.sha256()
    for path in sorted(paths):
        digest.update(str(path.relative_to(root)).encode() + b"\0")
        digest.update(path.read_bytes())
        digest.update(b"\0")
    return digest.hexdigest()


def corpus_digest(directory=CORPUS):
    # Results and coverage document the inputs; they are not executable inputs.
    return digest_files((directory / name for name in (*FRAGMENTS, "catalog.json")), directory)


def source_identity(root):
    def git(*args):
        return subprocess.check_output(["git", "-C", str(root), *args])
    paths = git("ls-files", "-z", "--cached", "--others", "--exclude-standard").split(b"\0")
    files = [root / os.fsdecode(p) for p in paths if p]
    # gitlinks are directories; bind their own source identity independently.
    if any(p.is_symlink() for p in files):
        raise ValueError("source-bound qualification does not accept source symlinks")
    files = [p for p in files if p.is_file()]
    return {"revision": git("rev-parse", "HEAD").decode().strip(),
            "dirty": bool(git("status", "--porcelain")),
            "content_sha256": digest_files(files, root)}


def load_corpus(directory=CORPUS):
    sources, issues, searches = {}, {}, []
    for name in FRAGMENTS:
        fragment = json.loads((directory / name).read_text())
        for source in fragment["sources"]:
            if source["id"] in sources or not source["url"].startswith("https://"):
                raise ValueError(f"duplicate source ID or invalid URL: {source['id']}")
            sources[source["id"]] = source
        for issue in fragment["issues"]:
            if issue["id"] in issues:
                raise ValueError(f"duplicate issue: {issue['id']}")
            if issue["classification"] not in {"exact", "reconstructed", "generalized", "hypothetical", "incomplete"}:
                raise ValueError(f"invalid reproduction classification: {issue['id']}")
            issues[issue["id"]] = issue
        searches.extend(fragment.get("search_log", []))
    for issue in issues.values():
        if not issue["source_ids"] or any(s not in sources for s in issue["source_ids"]):
            raise ValueError(f"missing provenance: {issue['id']}")
        if issue.get("duplicate_of") and issue["duplicate_of"] not in issues:
            raise ValueError(f"unknown canonical issue: {issue['id']}")
    catalog = json.loads((directory / "catalog.json").read_text())
    case_ids = set()
    for case in catalog["cases"]:
        if case["id"] in case_ids or not case.get("issue_ids"):
            raise ValueError(f"duplicate or unlinked case: {case['id']}")
        if any(i not in issues for i in case["issue_ids"]):
            raise ValueError(f"unknown issue in {case['id']}")
        if case["kind"] not in {"classic", "duck", "native", "engine", "unsupported"}:
            raise ValueError(f"unknown executor in {case['id']}")
        if case.get("reproduction") not in {"exact", "reconstructed", "generalized", "hypothetical", "incomplete"}:
            raise ValueError(f"missing or invalid input provenance: {case['id']}")
        required = {"classic": ("fen",), "duck": ("fen", "duck"), "native": ("suite",),
                    "engine": ("reason",), "unsupported": ("reason",)}[case["kind"]]
        if any(not isinstance(case.get(key), str) or not case[key] for key in required):
            raise ValueError(f"missing executor input: {case['id']}")
        if "moves" in case and (not isinstance(case["moves"], list) or
                                any(not isinstance(m, str) or not m for m in case["moves"])):
            raise ValueError(f"invalid history: {case['id']}")
        if case.get("expected_admission", "accept") not in {"accept", "reject", "reject_or_safe"}:
            raise ValueError(f"invalid admission policy: {case['id']}")
        if case.get("reference_terminal") not in {None, "checkmate"}:
            raise ValueError(f"unsupported reference terminal: {case['id']}")
        if case.get("notation", "uci") not in {"uci", "san"}:
            raise ValueError(f"unsupported notation: {case['id']}")
        for key in ("color_reverse", "allow_invalid", "successors", "reference_repetition"):
            if key in case and type(case[key]) is not bool:
                raise ValueError(f"invalid boolean {key}: {case['id']}")
        if "required_case_ids" in case and (not isinstance(case["required_case_ids"], list) or
                not case["required_case_ids"] or len(set(case["required_case_ids"])) != len(case["required_case_ids"])):
            raise ValueError(f"invalid execution requirements: {case['id']}")
        case_ids.add(case["id"])
    return sources, issues, searches, catalog


def native_result(stdout, suite, returncode):
    """Exit zero alone cannot prove a filtered suite actually ran."""
    began = re.findall(r"^\[ALL_NATIVE\] begin (\S+)$", stdout, re.M)
    finished = re.findall(r"^\[ALL_NATIVE\] suite (\S+) elapsed_ms=\d+ rc=(-?\d+)$", stdout, re.M)
    return (returncode == 0 and began == [suite] and finished == [(suite, "0")]
            and "[ALL_NATIVE] ok" in stdout and "[ALL_NATIVE] FAIL:" not in stdout)


def run_native(case, runner, work):
    if runner is None:
        return {"status": "unverified", "reason": "supply --native-runner built from this source"}
    env = dict(os.environ, LITCH_NATIVE_TEST_FILTER=case["suite"])
    completed = subprocess.run([str(runner)], cwd=ROOT, env=env, text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    passed = native_result(completed.stdout, case["suite"], completed.returncode)
    output = {"status": "passed" if passed else "failed", "suite": case["suite"],
              "returncode": completed.returncode,
              "output_sha256": hashlib.sha256(completed.stdout.encode()).hexdigest()}
    if case.get("required_case_ids"):
        records = []
        for line in completed.stdout.splitlines():
            try:
                record = json.loads(line.removeprefix("[HISTORICAL_CASE] "))
                if isinstance(record, dict) and "id" in record and "status" in record:
                    records.append(record)
            except json.JSONDecodeError:
                pass
        output["cases"] = records
        for required in case["required_case_ids"]:
            matched = [r for r in records if r["id"] == required]
            if len(matched) != 1 or matched[0]["status"] != "passed":
                output["status"] = "failed"
    if output["status"] == "failed":
        output["diagnostic_tail"] = completed.stdout[-6000:]
    return output


def classic_case(case, oracle, mirror=False):
    import chess
    board = chess.Board(case["fen"])
    if not case.get("allow_invalid") and not board.is_valid():
        raise ValueError(f"invalid fixture: {board.status()}")
    moves = []
    staging = board.copy()
    for token in case.get("moves", []):
        move = staging.parse_san(token) if case.get("notation") == "san" else chess.Move.from_uci(token)
        if move not in staging.legal_moves:
            raise ValueError(f"illegal recorded move {token} at {staging.fen()}")
        moves.append(move)
        staging.push(move)
    if mirror:
        board = board.mirror()
        moves = [chess.Move(m.from_square ^ 56, m.to_square ^ 56, promotion=m.promotion) for m in moves]
    admitted = oracle.lib.oracle_reset(board.fen(en_passant="fen").encode())
    if case.get("expected_admission") == "reject":
        if admitted:
            raise ValueError("strict setup admission unexpectedly accepted inconsistent metadata")
        return {"rejected_invalid_inputs": 1}
    if not admitted and case.get("expected_admission") == "reject_or_safe":
        return {"rejected_invalid_inputs": 1}
    if not admitted:
        raise ValueError("ClassicGame rejected the starting position")
    counts = Counter()
    def compare():
        legal = oracle.compare(board, True)
        counts["positions"] += 1
        counts["legal_moves_compared"] += len(legal)
        return legal
    compare()
    for move in moves:
        if not oracle.lib.oracle_play(move.uci().encode()):
            raise ValueError(f"ClassicGame rejected {move.uci()}")
        board.push(move)
        compare()
    def transformed(token):
        move = chess.Move.from_uci(token)
        return chess.Move(move.from_square ^ 56, move.to_square ^ 56, promotion=move.promotion) if mirror else move
    for token in case.get("must_include", []):
        if transformed(token) not in board.legal_moves:
            raise ValueError(f"independent oracle rejects expected legal move {token}")
    for token in case.get("must_reject", []):
        if transformed(token) in board.legal_moves:
            raise ValueError(f"independent oracle accepts expected illegal move {token}")
        if not oracle.lib.oracle_fen(oracle.fen, len(oracle.fen)):
            raise ValueError("failed to export pre-rejection state")
        before = oracle.fen.value
        if oracle.lib.oracle_play(transformed(token).uci().encode()):
            raise ValueError(f"ClassicGame applied forbidden move {token}")
        compare()
        if oracle.fen.value != before:
            raise ValueError(f"rejected move mutated exported state: {token}")
    if case.get("reference_terminal") == "checkmate" and not board.is_checkmate():
        raise ValueError("reference does not confirm reported checkmate")
    # Every one-ply continuation gets its own fresh load, so one corrupt child
    # cannot contaminate its siblings. Make/unmake is checked inside the bridge.
    final = board.copy()
    if case.get("successors", True):
        for move in list(final.legal_moves):
            board = final.copy()
            if not oracle.lib.oracle_reset(board.fen(en_passant="fen").encode()):
                raise ValueError("failed to reload parent")
            if not oracle.lib.oracle_play(move.uci().encode()):
                raise ValueError(f"rejected legal successor {move.uci()}")
            board.push(move)
            compare()
    # Repetition/draw checks here adjudicate the reference history, not firmware.
    if "reference_repetition" in case and final.is_repetition(3) != case["reference_repetition"]:
        raise ValueError("historical repetition expectation disagrees with pinned reference")
    return dict(counts)


def duck_case(case, oracle, mirror=False):
    import chess
    from duck_move_oracle import DuckBoard
    board = DuckBoard(case["fen"])
    duck = chess.parse_square(case["duck"])
    if mirror:
        board = board.mirror()
        duck ^= 56
    moves = board.moves_with_duck(duck)
    oracle.check(board, duck, moves, None)
    for move in moves:
        oracle.check(board, duck, moves, move)
    return {"positions": 1, "legal_moves_compared": len(moves), "successor_transitions": len(moves)}


def build_oracles(kinds, work, build_bridge, oracle_types, receipt):
    """Link separate oracles against one incremental Release/PIC engine build."""
    oracles = {}
    kinds = sorted(set(kinds) & {"classic", "duck"})
    if not kinds:
        return oracles
    target = work / "oracles"
    target.mkdir()
    for kind in kinds:
        source = ROOT / "tools/qa" / (kind + "_move_oracle.cpp")
        # The bridge builder uses target/build for the shared engine and writes
        # a distinct source-stem library for each independently linked oracle.
        saved_stdout = os.dup(1)
        try:
            os.dup2(2, 1)
            library = build_bridge(ROOT / "lib/litch-max", target, source)
        finally:
            os.dup2(saved_stdout, 1)
            os.close(saved_stdout)
        oracles[kind] = oracle_types[kind](library)
        receipt[kind + "_bridge_sha256"] = hashlib.sha256(library.read_bytes()).hexdigest()
    return oracles


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--validate", action="store_true")
    parser.add_argument("--case", action="append", default=[])
    parser.add_argument("--native-runner", type=Path)
    parser.add_argument("--build-native", action="store_true",
                        help="build the native aggregate with CMake in disposable storage and bind it to source")
    parser.add_argument("--require-complete", action="store_true")
    args = parser.parse_args()
    if args.build_native and args.native_runner:
        parser.error("select --build-native or --native-runner")
    sources, issues, searches, catalog = load_corpus()
    selected = [c for c in catalog["cases"] if not args.case or c["id"] in args.case]
    if not selected or set(args.case) - {c["id"] for c in selected}:
        parser.error("no cases or unknown case selected")
    historical = [i for i in issues.values() if i.get("record_kind") == "historical_issue"]
    receipt = {"schema": 1, "corpus_version": catalog["version"],
               "corpus_sha256": corpus_digest(),
               "research": {"original_source_urls": len({s["url"] for s in sources.values()}),
                            "issue_records": len(issues), "classifications": dict(Counter(i["classification"] for i in issues.values())),
                            "record_kinds": dict(Counter(i.get("record_kind", "unclassified") for i in issues.values())),
                            "unique_historical_issue_records": len(historical),
                            "historical_reproduction_classes": dict(Counter(i["classification"] for i in historical)),
                            "searches_recorded": len(searches)}, "results": []}
    if args.validate:
        receipt["validation"] = "passed"
        print(json.dumps(receipt, sort_keys=True))
        return 0
    receipt["started_utc"] = datetime.now(timezone.utc).isoformat()
    receipt["litch"] = source_identity(ROOT)
    receipt["litch_max"] = source_identity(ROOT / "lib/litch-max")
    import chess
    if chess.__version__ != "1.11.2" or importlib.metadata.version("python-chess") != "1.999":
        parser.error("qualification requires python-chess==1.999 and chess==1.11.2")
    receipt["reference"] = {"python_chess": "1.999", "chess": chess.__version__,
                            "module_sha256": hashlib.sha256(Path(chess.__file__).read_bytes()).hexdigest()}
    receipt["host_build"] = {"cmake": subprocess.check_output(["cmake", "--version"], text=True).splitlines()[0],
        "cxx": subprocess.check_output([os.environ.get("CXX", "c++"), "--version"], text=True).splitlines()[0],
        "environment": {key: os.environ.get(key) for key in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS")},
        "configuration": "Release; C++17; existing classic_move_oracle.build_bridge"}
    if args.native_runner:
        args.native_runner = args.native_runner.resolve(strict=True)
        receipt["native_binary_sha256"] = hashlib.sha256(args.native_runner.read_bytes()).hexdigest()
        receipt["native_source_binding"] = "operator-supplied; source linkage not independently verified"
    from classic_move_oracle import Oracle, build_bridge
    from duck_move_oracle import DuckOracle
    with tempfile.TemporaryDirectory(prefix="litch-history-") as directory:
        work = Path(directory)
        if args.build_native:
            build = work / "native"
            command = [sys.executable, "tools/native/run.py", "--all", "--build-only",
                       "--build-dir", str(build), "--jobs", "2"]
            completed = subprocess.run(command, cwd=ROOT, stdout=sys.stderr,
                                       stderr=sys.stderr, timeout=1200)
            if completed.returncode:
                raise RuntimeError("native aggregate build failed")
            args.native_runner = build / "bin/test_all_native"
            receipt["native_binary_sha256"] = hashlib.sha256(args.native_runner.read_bytes()).hexdigest()
            receipt["native_source_binding"] = "built during this invocation"
            receipt["native_build"] = {"command": command,
                "cmake": receipt["host_build"]["cmake"], "cxx": receipt["host_build"]["cxx"],
                "configuration": "Debug; C++17; tools/native/CMakeLists.txt"}
        oracles = build_oracles((c["kind"] for c in selected), work, build_bridge,
                                {"classic": Oracle, "duck": DuckOracle}, receipt)
        for case in selected:
            transforms = (False, True) if case.get("color_reverse") else (False,)
            for mirrored in transforms:
                result = {"id": case["id"] + ("/color-reversed" if mirrored else ""),
                          "issue_ids": case["issue_ids"], "kind": case["kind"],
                          "input_provenance": case["reproduction"],
                          "verification_scope": case.get("verification_scope", {
                              "classic": "legal_move_set_check_mate_stalemate_state_parity; reference repetition only",
                              "duck": "legal_destination_masks_mobility_capture_and_six_field_FEN_transitions",
                              "native": "named production assertions; inspect suite and individual case receipts",
                          }.get(case["kind"], "unverified")),
                          "notes": case.get("notes", "")}
                try:
                    if case["kind"] in oracles:
                        function = classic_case if case["kind"] == "classic" else duck_case
                        result.update(status="passed", counts=function(case, oracles[case["kind"]], mirrored))
                    elif case["kind"] == "native":
                        result.update(run_native(case, args.native_runner, work))
                    else:
                        result.update(status="unsupported" if case["kind"] == "unsupported" else "unverified",
                                      reason=case.get("reason", "separate engine CTest qualification"))
                except (ValueError, OSError, subprocess.SubprocessError) as error:
                    result.update(status="failed", reason=str(error))
                receipt["results"].append(result)
    receipt["finished_utc"] = datetime.now(timezone.utc).isoformat()
    receipt["counts"] = dict(Counter(r["status"] for r in receipt["results"]))
    receipt["issue_coverage"] = [{"id": issue["id"], "record_kind": issue.get("record_kind"),
        "checks": [{key: result[key] for key in ("id", "status", "input_provenance", "verification_scope")}
                   for result in receipt["results"] if issue["id"] in result["issue_ids"]],
        "whole_product_verification": "not_inferred_from_linked_checks",
        "note": "Checks establish only their stated scope. Exact input provenance is not whole-product historical reproduction."}
        for issue in issues.values()]
    receipt["source_unchanged"] = (receipt["litch"]["content_sha256"] == source_identity(ROOT)["content_sha256"]
                                   and receipt["litch_max"]["content_sha256"] == source_identity(ROOT / "lib/litch-max")["content_sha256"])
    print(json.dumps(receipt, indent=2, sort_keys=True))
    return int(not receipt["source_unchanged"] or
               (args.require_complete and args.native_runner and not args.build_native) or
               any(r["status"] == "failed" or
               (args.require_complete and r["status"] != "passed") for r in receipt["results"]))


if __name__ == "__main__":
    sys.exit(main())
