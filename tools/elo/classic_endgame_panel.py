#!/usr/bin/env python3
"""Run auditable fixed-work Classic endgame or paired-engine panels.

The roster is JSON with a ``roots`` array. Each root has a unique ``id``, a
legal six-field ``fen``, and optionally a legal UCI ``moves`` array. Run mode
``self`` plays one game per root with the same engine in both seats. Run mode
``direct`` plays each root twice with colors reversed and reports paired
root-cluster score intervals from the selected candidate's perspective.
"""
from __future__ import annotations

import argparse
import base64
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
import hashlib
import json
import math
import os
from pathlib import Path
import random
import re
import statistics
import sys
import time

import chess
import chess.engine
import chess.pgn

from run_match import play_one_game, played_outcome


def file_sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def next_seed(seed: int, uci: str) -> int:
    """Mirror modules::NextVsCpuSeedAfterMove from vs_cpu_rng.cpp."""
    value = 2166136261
    for byte in uci.encode("ascii"):
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    seed ^= (value + 0x9E3779B9 + ((seed << 6) & 0xFFFFFFFF) + (seed >> 2)) & 0xFFFFFFFF
    seed &= 0xFFFFFFFF
    return seed or 1


def next_uci_clock(board: chess.Board, move: chess.Move, clock: int) -> int:
    """Mirror imported-FEN clock handling in tools/uci/uci_main.cpp."""
    if board.is_capture(move) or board.piece_type_at(move.from_square) == chess.PAWN:
        return 0
    return min(65535, clock + 1) if clock != 65535 else 65535


def load_roster(path: Path) -> tuple[dict, list[dict]]:
    text = path.read_text()
    if path.suffix == ".jsonl":
        roots = []
        for line_number, line in enumerate(text.splitlines(), 1):
            if not line.strip():
                raise ValueError(f"roster JSONL contains a blank line at {line_number}")
            try:
                row = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"roster JSONL has invalid JSON at line {line_number}") from exc
            if not isinstance(row, dict):
                raise ValueError(f"roster JSONL row {line_number} must be an object")
            roots.append(row)
        roster = {"roots": roots, "format": "jsonl"}
    else:
        roster = json.loads(text)
    roots = roster.get("roots")
    if not isinstance(roots, list) or not roots:
        raise ValueError("roster needs a nonempty roots array")
    ids = set()
    start_states = set()
    for row in roots:
        ident = row.get("id")
        if not isinstance(ident, str) or not re.fullmatch(r"[A-Za-z0-9_-]+", ident) or ident in ids:
            raise ValueError("root ids must be unique portable tokens")
        ids.add(ident)
        fen = row.get("fen")
        if not isinstance(fen, str) or len(fen.split()) != 6:
            raise ValueError(f"{ident}: expected six-field FEN")
        moves = row.get("moves", [])
        if not isinstance(moves, list) or any(not isinstance(token, str) for token in moves):
            raise ValueError(f"{ident}: moves must be a list of UCI strings")
        state = (fen, tuple(moves))
        if state in start_states:
            raise ValueError(f"{ident}: duplicate root and history")
        start_states.add(state)
        board = chess.Board(fen)
        if not board.is_valid() or board.is_game_over(claim_draw=False):
            raise ValueError(f"{ident}: invalid or already terminal root")
        for token in moves:
            move = chess.Move.from_uci(token)
            if move not in board.legal_moves:
                raise ValueError(f"{ident}: illegal roster history move {token}")
            board.push(move)
        if board.is_game_over(claim_draw=False):
            raise ValueError(f"{ident}: roster history ends at a terminal position")
    return roster, roots


def _decode_node_comment(comment: str) -> dict:
    fields = comment.split()
    if len(fields) != 2 or fields[0] != "litch_info_b64":
        raise ValueError("missing per-move UCI diagnostics")
    try:
        return json.loads(base64.urlsafe_b64decode(fields[1]).decode("utf-8"))
    except (ValueError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ValueError("malformed per-move UCI diagnostics") from exc


def _profile(sample: dict, expected: dict | None) -> dict:
    required = ("cpu_policy_id", "evaluation_backend", "search_policy", "major_piece_conversion")
    profile = {key: sample.get(key) for key in required}
    if any(profile[key] is None for key in required):
        raise ValueError("UCI diagnostic omitted engine profile identity")
    if expected:
        for key, value in expected.items():
            if sample.get(key) != value:
                raise ValueError(f"profile mismatch for {key}: {sample.get(key)!r} != {value!r}")
    return profile


def audit_game(row: dict, game, result: str, nodes: int, seed: int, max_plies: int,
               profile_a: dict | None, profile_b: dict | None, a_is_white: bool) -> dict:
    board = chess.Board(row["fen"])
    root_moves = row.get("moves", [])
    root_board = board.copy()
    for token in root_moves:
        root_board.push_uci(token)
    board = root_board.copy()
    initial_plies = board.ply()
    start_seed = seed
    for token in root_moves:
        start_seed = next_seed(start_seed, token)
    # Imported-FEN roots use unknown reversible history. startpos roots have a
    # known counter and are encoded by python-chess as their full move history.
    canonical_start = board.root().fen() == chess.STARTING_FEN
    prefix_active = canonical_start and not any(chess.Move.from_uci(token).promotion
                                                  for token in root_moves)
    position_plies = initial_plies
    uci_clock = 0 if canonical_start else 65535
    clock_board = chess.Board(row["fen"])
    for token in root_moves:
        move = chess.Move.from_uci(token)
        uci_clock = next_uci_clock(clock_board, move, uci_clock)
        clock_board.push(move)
    replay_seed = start_seed
    move_rows = []
    arm_profiles = {"a": None, "b": None}
    all_nodes = list(game.mainline())
    if len(all_nodes) < len(root_moves):
        raise ValueError(f"{row['id']}: PGN omits roster history")
    for token, node in zip(root_moves, all_nodes[:len(root_moves)]):
        if node.move.uci() != token or node.comment:
            raise ValueError(f"{row['id']}: PGN roster history differs from the input")
    for node in all_nodes[len(root_moves):]:
        move = node.move
        if move not in board.legal_moves:
            raise ValueError(f"{row['id']}: illegal move {move.uci()}")
        d = _decode_node_comment(node.comment)
        try:
            sample = json.loads(d["string"])
        except (KeyError, TypeError, json.JSONDecodeError) as exc:
            raise ValueError(f"{row['id']}: missing CPU diagnostic JSON") from exc
        expected_profile = profile_a if (board.turn == chess.WHITE) == a_is_white else profile_b
        profile = _profile(sample, expected_profile)
        arm = "a" if (board.turn == chess.WHITE) == a_is_white else "b"
        if arm_profiles[arm] is not None and arm_profiles[arm] != profile:
            raise ValueError(f"{row['id']}: profile drift within engine arm {arm}")
        arm_profiles[arm] = profile
        expected_prefix = prefix_active and position_plies <= 16
        checks = {
            "cpu_sample": True, "cpu_policy": True, "selected_level": 11,
            "profile_level": 11, "max_nodes": nodes, "seed": replay_seed,
            "reversible_halfmoves": uci_clock, "best_score_valid": True,
            "played_source": "search", "searched_move": move.uci(),
            "opening_history": expected_prefix,
        }
        for key, value in checks.items():
            if sample.get(key) != value:
                raise ValueError(f"{row['id']}: diagnostic {key}={sample.get(key)!r}, expected {value!r}")
        expected_opening_plies = position_plies if expected_prefix else 0
        if sample.get("opening_plies") != expected_opening_plies:
            raise ValueError(f"{row['id']}: opening prefix length mismatch")
        if type(sample.get("nodes")) is not int or not 0 < sample["nodes"] <= nodes:
            raise ValueError(f"{row['id']}: invalid node count")
        if type(sample.get("completed_root_depth")) is not int or sample["completed_root_depth"] < 1:
            raise ValueError(f"{row['id']}: no completed search depth")
        move_rows.append(dict(ply=board.ply() + 1, uci=move.uci(), nodes=sample["nodes"],
                              depth=sample["completed_root_depth"], score_cp=sample["best_score"],
                              seed=replay_seed, reversible_halfmoves=uci_clock,
                              engine=arm, engine_profile=profile,
                              host_elapsed_s=d.get("host_elapsed_s")))
        uci_clock = next_uci_clock(board, move, uci_clock)
        if move.promotion:
            prefix_active = False
        position_plies += 1
        board.push(move)
        replay_seed = next_seed(replay_seed, move.uci())
    moves = len(move_rows)
    if moves > max_plies:
        raise ValueError(f"{row['id']}: exceeded ply cap")
    outcome = played_outcome(board)
    expected_result = outcome.result() if outcome is not None else "*"
    termination = game.headers.get("Termination", "")
    if termination.startswith(("engine forfeit", "calibration invalid")):
        raise ValueError(f"{row['id']}: engine forfeit/calibration failure: {termination}")
    if result != expected_result:
        raise ValueError(f"{row['id']}: result differs from played-state adjudication")
    if expected_result == "*" and moves != max_plies:
        raise ValueError(f"{row['id']}: unfinished before configured cap")
    if expected_result != "*" and not outcome:
        raise ValueError(f"{row['id']}: claimed natural termination absent")
    return dict(result=result, adjudication=outcome.termination.name if outcome else "ply_cap",
                termination=termination, plies=moves, final_fen=board.fen(),
                threefold=board.is_repetition(3), fifty_move=board.is_fifty_moves(),
                profile_a=arm_profiles["a"], profile_b=arm_profiles["b"],
                moves=move_rows)


def _score(result: str, candidate_is_white: bool) -> float | None:
    if result == "*":
        return None
    if result == "1/2-1/2":
        return 0.5
    if result not in ("1-0", "0-1"):
        raise ValueError("unfinished game is not a score")
    return float((result == "1-0") == candidate_is_white)


def bootstrap_ci(values: list[float], seed: int, draws: int = 10000) -> list[float]:
    rng = random.Random(seed)
    size = len(values)
    means = sorted(sum(values[rng.randrange(size)] for _ in range(size)) / size for _ in range(draws))
    return [means[int(draws * 0.025)], means[int(draws * 0.975) - 1]]


def _game(engine_a: Path, engine_b: Path, row: dict, label: str, output: Path,
          options_a: dict, options_b: dict, nodes: int, seed: int, max_plies: int,
          a_is_white: bool, expected_a: dict | None, expected_b: dict | None) -> dict:
    from run_match import play_one_game

    pgn_path = output / f"{row['id']}-{label}.pgn"
    if pgn_path.exists():
        raise FileExistsError(f"refusing to overwrite {pgn_path}")
    with chess.engine.SimpleEngine.popen_uci(str(engine_a), timeout=120) as a, \
            chess.engine.SimpleEngine.popen_uci(str(engine_b), timeout=120) as b:
        if not all(name in a.options for name in options_a) or not all(name in b.options for name in options_b):
            raise ValueError("one engine lacks a requested UCI option")
        game_options_a = dict(options_a, Seed=seed)
        game_options_b = dict(options_b, Seed=seed)
        a.configure(game_options_a)
        b.configure(game_options_b)
        started = time.monotonic()
        result, game = play_one_game(a, b, chess.engine.Limit(nodes=nodes),
                                     chess.engine.Limit(nodes=nodes), row["fen"],
                                     row.get("moves", []), a_is_white, max_plies,
                                     retain_diagnostics=True, info=chess.engine.INFO_ALL)
        elapsed = time.monotonic() - started
        engine_name_a = a.id.get("name")
        engine_name_b = b.id.get("name")
        if not engine_name_a or not engine_name_b:
            raise ValueError("UCI engine omitted its identity name")
        game.headers.update(RootId=row["id"], PanelLabel=label,
                            LimitNodes=str(nodes), Seed=str(seed),
                            EngineASHA256=file_sha(engine_a), EngineBSHA256=file_sha(engine_b),
                            GameSeed=str(seed),
                            OptionsA=json.dumps(game_options_a, sort_keys=True),
                            OptionsB=json.dumps(game_options_b, sort_keys=True))
        # Save the exact played game before validation so failures retain context.
        with pgn_path.open("x", encoding="utf-8") as stream:
            print(game, file=stream, end="\n\n")
    audited = audit_game(row, game, result, nodes, seed, max_plies,
                         expected_a, expected_b, a_is_white)
    return dict(root_id=row["id"], label=label, a_is_white=a_is_white,
                engine_name_a=engine_name_a, engine_name_b=engine_name_b,
                seed=seed, elapsed_s=round(elapsed, 4),
                pgn=pgn_path.name, **audited)


def _expected(path: str | None) -> dict | None:
    if path is None:
        return None
    value = json.loads(Path(path).read_text())
    if not isinstance(value, dict):
        raise ValueError("expected profile must be a JSON object")
    return value


def run_panel(args):
    roster, roots = load_roster(args.roster)
    if (not 1 <= args.jobs <= 8 or not 0 < args.nodes <= 0xFFFFFFFF
            or not 0 < args.seed <= 2147483647 or args.max_plies <= 0):
        raise ValueError("jobs, node budget, or ply cap is invalid")
    if args.mode == "self" and args.engine_a.resolve() != args.engine_b.resolve():
        raise ValueError("self mode requires the same executable in both seats")
    if args.mode == "direct" and args.candidate not in ("a", "b"):
        raise ValueError("direct mode requires candidate side a or b")
    for path, expected_sha in ((args.engine_a, args.sha_a), (args.engine_b, args.sha_b)):
        if not path.is_file() or not os.access(path, os.X_OK) or file_sha(path) != expected_sha:
            raise ValueError(f"engine executable or SHA mismatch: {path}")
    output = args.output
    output.mkdir(parents=True, exist_ok=False)
    options_a = {"Difficulty": 11, "LitchCpuPolicy": True, "Seed": args.seed}
    options_b = dict(options_a)
    expected_a, expected_b = _expected(args.expected_a), _expected(args.expected_b)
    tasks = []
    for row in roots:
        root_seed = row.get("seed", args.seed)
        if type(root_seed) is not int or not 0 < root_seed <= 2147483647:
            raise ValueError(f"{row['id']}: invalid deterministic seed")
        if args.mode == "self":
            tasks.append((row, row["id"], bool(int(hashlib.sha256(row["id"].encode()).hexdigest()[:2], 16) & 1), root_seed))
        else:
            tasks.append((row, row["id"] + "-a-white", True, root_seed))
            tasks.append((row, row["id"] + "-a-black", False, root_seed))
    records = []
    pending = {}
    next_task = 0
    def submit(pool, item):
        row, label, a_is_white, game_seed = item
        return pool.submit(_game, args.engine_a, args.engine_b, row, label, output,
                           options_a, options_b, args.nodes, game_seed, args.max_plies,
                           a_is_white, expected_a, expected_b)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        while next_task < min(args.jobs, len(tasks)):
            future = submit(pool, tasks[next_task]); pending[future] = next_task; next_task += 1
        try:
            while pending:
                done, _ = wait(pending, return_when=FIRST_COMPLETED)
                for future in done:
                    pending.pop(future)
                    record = future.result()
                    if args.mode == "direct":
                        record["candidate_score"] = _score(record["result"],
                            (record["a_is_white"] if args.candidate == "a" else not record["a_is_white"]))
                    records.append(record)
                    records.sort(key=lambda value: (value["root_id"], value["label"]))
                    (output / "progress.json").write_text(json.dumps(records, sort_keys=True, indent=2) + "\n")
                    print(f"completed {len(records)}/{len(tasks)} {record['label']}", flush=True)
                while next_task < len(tasks) and len(pending) < args.jobs:
                    future = submit(pool, tasks[next_task]); pending[future] = next_task; next_task += 1
        except BaseException:
            for future in pending:
                future.cancel()
            raise
    if args.mode == "direct":
        by_root = {}
        for record in records:
            by_root.setdefault(record["root_id"], []).append(record["candidate_score"])
        if set(by_root) != {row["id"] for row in roots} or any(len(scores) != 2 for scores in by_root.values()):
            raise ValueError("direct panel lacks a two-color pair for each root")
        paired = [statistics.mean(scores) for row in roots
                  if (scores := by_root[row["id"]]) and all(score is not None for score in scores)]
        mean_score = statistics.mean(paired) if paired else None
        radius = math.sqrt(math.log(40) / (2 * len(paired))) if paired else 1.0
        for record in records:
            record["candidate_score"] = _score(record["result"],
                (record["a_is_white"] if args.candidate == "a" else not record["a_is_white"]))
        direct_summary = dict(candidate_score_mean=mean_score,
                              paired_root_bootstrap_ci95=bootstrap_ci(paired, args.seed) if paired else None,
                              unresolved_game_count=sum(record["result"] == "*" for record in records),
                              natural_draw_count=sum(record["result"] == "1/2-1/2" for record in records),
                              complete_pair_count=len(paired),
                              incomplete_pair_count=len(by_root) - len(paired),
                              bootstrap_degenerate=(len(set(paired)) == 1) if paired else None,
                              conservative_hoeffding95=[max(0.0, mean_score - radius),
                                                       min(1.0, mean_score + radius)] if paired else [0.0, 1.0])
    else:
        direct_summary = None
    def stable_profile(key):
        profiles = {json.dumps(record[key], sort_keys=True) for record in records if record[key] is not None}
        if len(profiles) != 1:
            raise ValueError(f"engine {key[-1]} profile was missing or drifted across games")
        return json.loads(next(iter(profiles)))
    actual_profile_a = stable_profile("profile_a")
    actual_profile_b = stable_profile("profile_b")
    names_a = {record["engine_name_a"] for record in records}
    names_b = {record["engine_name_b"] for record in records}
    if len(names_a) != 1 or len(names_b) != 1:
        raise ValueError("UCI engine name changed within an arm")
    if args.mode == "self" and actual_profile_a != actual_profile_b:
        raise ValueError("self-play engine profile differs by seat")
    receipt = dict(schema=1, mode=args.mode, roster_sha256=file_sha(args.roster),
                   engine_a_sha256=args.sha_a, engine_b_sha256=args.sha_b,
                   engine_a=str(args.engine_a.resolve()), engine_b=str(args.engine_b.resolve()),
                   options_a=options_a, options_b=options_b, nodes=args.nodes, seed=args.seed,
                   max_plies=args.max_plies, jobs=args.jobs, candidate=args.candidate,
                   expected_profile_a=expected_a, expected_profile_b=expected_b,
                   profile_a=actual_profile_a, profile_b=actual_profile_b,
                   engine_name_a=next(iter(names_a)), engine_name_b=next(iter(names_b)),
                   score_summary=direct_summary, completed=len(records), records=records)
    (output / "receipt.json").write_text(json.dumps(receipt, sort_keys=True, indent=2) + "\n")
    print(json.dumps({key: value for key, value in receipt.items() if key != "records"}, sort_keys=True))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("self", "direct"), required=True)
    parser.add_argument("--roster", type=Path, required=True)
    parser.add_argument("--engine-a", type=Path, required=True)
    parser.add_argument("--sha-a", required=True)
    parser.add_argument("--engine-b", type=Path, required=True)
    parser.add_argument("--sha-b", required=True)
    parser.add_argument("--candidate", choices=("a", "b"))
    parser.add_argument("--expected-a")
    parser.add_argument("--expected-b")
    parser.add_argument("--nodes", type=int, default=367432)
    parser.add_argument("--seed", type=int, default=20261216)
    parser.add_argument("--max-plies", type=int, default=100)
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        run_panel(args)
    except (OSError, ValueError, chess.engine.EngineError) as exc:
        print(f"STOP: {exc}", file=sys.stderr, flush=True)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
