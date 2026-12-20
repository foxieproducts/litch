#!/usr/bin/env python3
"""Certify the 500 shared historical games on a separately measured Classic time profile."""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import time

import chess
import chess.engine
import chess.pgn

from historical_protocol import measurement_identity
from paired_panel import RECEIPT, completed_pair_scores, distribution
from run_match import played_outcome
from s3_work_budget import QUICK_POLICIES, S3WorkBudget, file_sha


def verify_game(path, expected, opening, color, source, target, target_engine):
    if file_sha(path) != expected["pgn_sha256"]:
        raise ValueError(f"PGN differs from the played game: {path}")
    with path.open(encoding="utf-8") as stream:
        game = chess.pgn.read_game(stream)
        if game is None or game.errors or chess.pgn.read_game(stream) is not None:
            raise ValueError(f"expected one complete PGN: {path}")
    seed = 20261119 + 97 * opening["id"]
    headers = {"White": "A" if color else "B", "Black": "B" if color else "A",
               "Result": expected["result"], "Termination": expected["termination"],
               "OpeningId": str(opening["id"]), "Seed": str(seed)}
    if any(game.headers.get(k) != v for k, v in headers.items()):
        raise ValueError(f"opening, colors, seed or terminal result disagree: {path}")
    line = [move.uci() for move in game.mainline_moves()]
    prefix = opening["uci_moves"].split()
    if (line[:len(prefix)] != prefix or game.board().fen() != chess.STARTING_FEN or
            hashlib.sha256(" ".join(line).encode()).hexdigest() != expected["moves_sha256"]):
        raise ValueError(f"played line differs from the original assignment: {path}")
    board = chess.Board()
    token = object()
    trace = hashlib.sha256()
    elapsed, nodes, depths = [], [], []
    with chess.engine.SimpleEngine.popen_uci(str(target_engine), timeout=120) as engine:
        engine.configure({"Difficulty": target.level, "LitchCpuPolicy": True, "Seed": seed, "MeasureLatency": True})
        for ply, node in enumerate(game.mainline()):
            if ply >= len(prefix) and board.turn == color:
                marker = "litch_info_b64 "
                if not node.comment.startswith(marker):
                    raise ValueError(f"missing source decision: {path} ply {ply}")
                info = json.loads(base64.urlsafe_b64decode(node.comment[len(marker):]))
                source.validate(info, board, node.move)
                control = json.loads(info["string"])
                start = time.monotonic_ns()
                reply = engine.play(board, chess.engine.Limit(nodes=target.nodes), game=token,
                                    info=chess.engine.INFO_BASIC)
                elapsed.append((time.monotonic_ns() - start) / 1e6)
                target.validate(reply.info, board, reply.move)
                candidate = json.loads(reply.info["string"])
                # All search values, seeds, provenance and policy limits must
                # agree. Each model already validated its own CPU identifier.
                for sample in (control, candidate):
                    for key in ("cpu_policy_id", "host_latency_us", "host_search_us"):
                        sample.pop(key, None)
                if reply.move != node.move or not candidate["static_leaf_only"] or control != candidate:
                    raise ValueError(f"alternate profile changed a decision: {path} ply {ply}")
                record = [board.fen(), node.move.uci(), candidate]
                trace.update(json.dumps(record, sort_keys=True, separators=(",", ":")).encode() + b"\n")
                nodes.append(candidate["nodes"])
                depths.append(candidate["completed_root_depth"])
            board.push(node.move)
    outcome = played_outcome(board)
    if not elapsed or game.headers["Termination"] != "normal" or not outcome or outcome.result() != expected["result"]:
        raise ValueError(f"final board does not certify a terminal game: {path}")
    return {"decisions": len(elapsed), "decision_trace_sha256": trace.hexdigest()}, elapsed, nodes, depths


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("source", "source-engine", "source-model", "engine", "model", "pgn-dir", "output"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if args.output.exists() or args.jobs < 1:
        parser.error("use a fresh output and a positive worker count")
    played = json.loads(args.source.read_text())
    config = played["configuration"]
    if config["engine_sha256"] != file_sha(args.source_engine) or config["schedule_sha256"] != file_sha(RECEIPT):
        parser.error("different source binary or original assignment schedule")
    source_engine = args.source_engine.resolve(strict=True)
    target_engine = args.engine.resolve(strict=True)
    if file_sha(source_engine) == file_sha(target_engine):
        parser.error("the two final executables must be distinct")
    openings = {o["id"]: o for o in json.loads(RECEIPT.read_text())["openings"]}
    expected = {(o["id"], level, sf) for o in openings.values() for level, sf, _, _ in o["pairs"] if level <= 10}
    actual = {(p["id"], p["level"], p["opponent_rating"]) for p in played["matches"]}
    if played["games"] != 500 or len(played["matches"]) != 250 or actual != expected:
        parser.error("only the 250 complete original lower-level opening pairs may be mirrored")
    source, target = {}, {}
    measurements = {}
    for level in range(1, 11):
        a = source[level] = S3WorkBudget(args.source_model, level, source_engine)
        b = target[level] = S3WorkBudget(args.model, level, target_engine)
        if (measurement_identity(a) != played["measurements"][str(level)] or
                {a.policy, b.policy} != set(QUICK_POLICIES) or a.nodes != b.nodes or
                a.evaluator != b.evaluator or a.search_policy != b.search_policy or
                a.model["candidate"] != b.model["candidate"]):
            parser.error(f"the independent captures do not certify the same static horizon at level {level}")
        measurements[str(level)] = measurement_identity(b)

    def verify(pair):
        level, ident = pair["level"], pair["id"]
        if completed_pair_scores(pair) is None or pair["seed"] != 20261119 + 97 * ident:
            raise ValueError(f"malformed original pair at level {level}, opening {ident}")
        elapsed, nodes, depths, checks = [], [], [], []
        for i, color in enumerate(("white", "black")):
            path = args.pgn_dir / f"level-{level}" / f"opening-{ident}-a-{color}.pgn"
            check, ms, work, depth = verify_game(path, pair["games"][i], openings[ident], i == 0,
                                                  source[level], target[level], target_engine)
            elapsed.extend(ms)
            nodes.extend(work)
            depths.extend(depth)
            checks.append(check)
        host = {"moves": len(elapsed), "host_round_trip_ms": distribution(elapsed),
                "nodes": distribution(nodes), "completed_depth": distribution(depths),
                "aggregate_nodes_per_host_second": 1000 * sum(nodes) / sum(elapsed)}
        return dict(pair, host=host, mirrored_games=checks)

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        matches = list(pool.map(verify, played["matches"]))
    result = dict(played, configuration=dict(config, engine_sha256=file_sha(target_engine)),
                  measurements=measurements, matches=matches)
    result["mirror"] = {"source_sha256": file_sha(args.source), "source_engine_sha256": file_sha(source_engine),
                        "source_model_sha256": file_sha(args.source_model), "model_sha256": file_sha(args.model),
                        "played_stockfish_games": 500, "additional_stockfish_games": 0,
                        "verified_decisions": sum(g["decisions"] for p in matches for g in p["mirrored_games"])}
    with args.output.open("x") as stream:
        json.dump(result, stream, indent=2, allow_nan=False)
        stream.write("\n")
    print(result["mirror"])


if __name__ == "__main__":
    main()
