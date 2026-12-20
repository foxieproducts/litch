#!/usr/bin/env python3
"""Equal-time Duck Coach study with independent move replay and strict deadlines."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
from pathlib import Path
import selectors
import subprocess
import tempfile
import threading
import time

import chess
from duck_coach_roster import DuckBoard

BASE2_SHA = "71436e0575ade41401af68a75b17ac57a73742e1fcd77e081f7f9f58b87314a7"
ROSTER_SHA = "cc53fb58e49ad6a1cda5819fd4abc91788b0f164e695c72790a36510bd811e07"
ABORT = threading.Event()
FAIL_LOCK = threading.Lock()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def exact_key(board, duck):
    ep = board.ep_square if any(board.is_en_passant(m) for m in board.moves_with_duck(duck)) else None
    return (board.board_fen(), board.turn, board.clean_castling_rights(), ep, duck)


def repeated(states, actions):
    # Three consecutive identical periods with the same boundary position.
    for period in range(1, len(actions) // 3 + 1):
        n = len(actions)
        if (states[n] == states[n-period] == states[n-2*period] == states[n-3*period]
                and actions[n-period:n] == actions[n-2*period:n-period] == actions[n-3*period:n-2*period]):
            return period
    return None


class Driver:
    def __init__(self, path):
        self.err = tempfile.TemporaryFile()
        self.proc = subprocess.Popen([str(path)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self.err, bufsize=0)
        self.selector = selectors.DefaultSelector()
        self.selector.register(self.proc.stdout, selectors.EVENT_READ)
        self.buffer = b""

    def close(self):
        self.selector.close()
        if self.proc.stdin:
            self.proc.stdin.close()
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        self.proc.stdout.close()
        self.err.close()

    def stderr_tail(self):
        self.err.seek(0, os.SEEK_END)
        self.err.seek(max(0, self.err.tell() - 4096))
        return self.err.read(4096).decode("utf-8", errors="replace")

    def search(self, ms, duck, fen, history=False, previous=None):
        require(not self.buffer, "unexpected buffered response")
        start = time.monotonic()
        suffix = f" prev={previous}" if history and previous is not None else ""
        self.proc.stdin.write(f"{ms} {chess.square_name(duck)} {fen}{suffix}\n".encode("ascii"))
        self.proc.stdin.flush()
        deadline = start + (ms + 250) / 1000
        while b"\n" not in self.buffer:
            require(not ABORT.is_set(), "campaign aborted")
            remain = deadline - time.monotonic()
            require(remain > 0, "host delivery deadline exceeded")
            if not self.selector.select(min(remain, 0.1)):
                continue
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            require(bool(chunk), "driver closed output before response")
            self.buffer += chunk
            require(len(self.buffer) <= 65536, "oversized driver response")
        line, self.buffer = self.buffer.split(b"\n", 1)
        wall_ms = (time.monotonic() - start) * 1000
        require(wall_ms <= ms + 250 and not self.buffer, "late or multiple driver responses")
        result = json.loads(line)
        require(type(result) is dict and "error" not in result, f"driver error {result!r}")
        for field in ("score", "depth", "nodes", "first_ms", "elapsed_ms", "elapsed_us", "published_us", "overshoot_us", "first_firmware_ms", "published_firmware_ms"):
            require(type(result.get(field)) is int, f"invalid {field}")
        valid_timing = (result["depth"] > 0 and result["nodes"] > 0
                        and result["first_ms"] >= 499 and result["first_firmware_ms"] >= 500
                        and 500 <= result["published_firmware_ms"] <= ms
                        and 499000 <= result["published_us"] <= ms * 1000
                        and result["published_us"] <= result["elapsed_us"] <= ms * 1000 + 25000
                        and result["overshoot_us"] == max(0, result["elapsed_us"] - ms * 1000)
                        and result["elapsed_ms"] == result["elapsed_us"] // 1000)
        require(valid_timing, "invalid scored-search timing: " + json.dumps({
            "requested_ms": ms, "previous": previous, "depth": result.get("depth"),
            "nodes": result.get("nodes"), "first_ms": result.get("first_ms"),
            "first_firmware_ms": result.get("first_firmware_ms"),
            "published_firmware_ms": result.get("published_firmware_ms"),
            "published_us": result.get("published_us"), "elapsed_us": result.get("elapsed_us"),
            "elapsed_ms": result.get("elapsed_ms"), "overshoot_us": result.get("overshoot_us"),
            "score": result.get("score")}, sort_keys=True))
        require(type(result.get("captured_king")) is bool and type(result.get("move")) is str
                and type(result.get("duck")) is str, "invalid action fields")
        if history:
            require("repeated_move" in result and result["repeated_move"] == previous,
                    "driver previous move echo mismatch")
        result["wall_ms"] = round(wall_ms, 3)
        return result


def piece_key(board):
    return (board.board_fen(), board.turn, board.clean_castling_rights(), board.ep_square)


def previous_move(history, board):
    key = piece_key(board)
    for entry in reversed(history[-16:]):
        old_key, quiet_move = entry[:2]
        if old_key == key:
            return quiet_move
    return None


def _exact_previous(history, board):
    key = piece_key(board)
    for entry in reversed(history[-16:]):
        if entry[0] == key:
            return True, entry[1]
    return False, None


def _own_formation(board, side):
    return tuple((sq, piece.symbol()) for sq, piece in board.piece_map().items()
                 if piece.color == side)


def _progress_metrics(board, attacker):
    enemy = [(sq, p) for sq, p in board.piece_map().items() if p.color != attacker]
    own = [(sq, p) for sq, p in board.piece_map().items() if p.color == attacker]
    if len(enemy) != 1 or enemy[0][1].piece_type != chess.KING:
        return None
    if not own or any(p.piece_type not in (chess.KING, chess.QUEEN, chess.ROOK, chess.BISHOP)
                      for _, p in own) or sum(p.piece_type != chess.KING for _, p in own) == 0:
        return None
    lone = enemy[0][0]
    own_king = board.king(attacker)
    if lone is None or own_king is None:
        return None
    edge = min(chess.square_file(lone), 7 - chess.square_file(lone),
               chess.square_rank(lone), 7 - chess.square_rank(lone))
    corner = min(max(abs(chess.square_file(lone) - f),
                     abs(chess.square_rank(lone) - r))
                 for f, r in ((0, 0), (7, 0), (0, 7), (7, 7)))
    king_distance = max(abs(chess.square_file(own_king) - chess.square_file(lone)),
                        abs(chess.square_rank(own_king) - chess.square_rank(lone)))
    major_distance = min((max(abs(chess.square_file(sq) - chess.square_file(lone)),
                              abs(chess.square_rank(sq) - chess.square_rank(lone)))
                          for sq, p in own if p.piece_type in
                          (chess.QUEEN, chess.ROOK, chess.BISHOP)), default=8)
    return edge, corner, king_distance, major_distance


def _progress_shuttle(history, board, attacker, duck):
    """Return a repeatable legal attacker cycle only when it made no mate progress."""
    current = (_own_formation(board, attacker), board.turn,
               board.clean_castling_rights(), board.ep_square)
    current_metrics = _progress_metrics(board, attacker)
    if current_metrics is None or board.turn != attacker:
        return None
    retained = history[-16:]
    for plies, period in ((8, 2), (12, 3)):
        if len(retained) < plies:
            continue
        start = len(retained) - plies
        segment = retained[start:]
        root = segment[0]
        if (len(root) < 9 or root[4] != attacker
                or (root[5], root[4], root[6], root[7]) != current
                or root[8] is None or any(len(e) < 9 or e[1] is None for e in segment)):
            continue
        moves = [e[1] for e in segment if e[4] == attacker]
        if len(moves) != 2 * period or moves[:period] != moves[period:]:
            continue
        try:
            cycle = moves[period:]
            parsed = [chess.Move.from_uci(m) for m in cycle]
        except ValueError:
            continue
        if (any(a.to_square != b.from_square for a, b in zip(parsed, parsed[1:]))
                or parsed[-1].to_square != parsed[0].from_square):
            continue
        # Reject stale or currently illegal hints, including Duck blockers.
        if cycle[0] not in {m.uci() for m in board.moves_with_duck(duck)}:
            continue
        if any(now < before for now, before in zip(current_metrics, root[8])):
            continue
        return cycle[0]
    return None


def select_previous(history, board, duck, attacker=None, progress=False):
    found, exact = _exact_previous(history, board)
    if found:
        return exact, "exact" if exact is not None else "none"
    if progress and attacker is not None:
        shuttle = _progress_shuttle(history, board, attacker, duck)
        if shuttle is not None:
            return shuttle, "progress"
    return None, "none"


def quiet_move(board, move):
    if (board.piece_type_at(move.from_square) == chess.PAWN or move.promotion
            or board.is_capture(move) or board.is_castling(move)):
        return None
    return move.uci()


def play(row, white, black, ms, limit, output, label, white_sha, black_sha,
         white_history=False, black_history=False, white_progress=False, black_progress=False):
    board = DuckBoard(row["fen"])
    duck = chess.parse_square(row["duck"])
    states = [exact_key(board, duck)]
    piece_states = [states[0][:-1]]
    actions, piece_actions, turns, history = [], [], [], []
    cycle = piece_cycle = None
    drivers = []
    context = {}
    try:
        for path in (white, black):
            drivers.append(Driver(path))
        winner = None
        reason = "cap"
        for ply in range(limit):
            require(not ABORT.is_set(), "campaign aborted")
            legal = board.moves_with_duck(duck)
            if not legal:
                winner, reason = board.turn, "fowled"
                break
            fen = board.fen(en_passant="fen")
            driver = drivers[0 if board.turn else 1]
            context = dict(id=row["id"], label=label, ply=ply,
                           side="white" if board.turn else "black", ms=ms,
                           duck=chess.square_name(duck), fen=fen,
                           driver_sha256=white_sha if board.turn else black_sha)
            use_history = white_history if board.turn else black_history
            use_progress = white_progress if board.turn else black_progress
            prev, selector = select_previous(history, board, duck, board.turn,
                                             use_progress) if use_history else (None, "none")
            prior_key = piece_key(board)
            prior_metrics = _progress_metrics(board, board.turn)
            prior_formation = _own_formation(board, board.turn)
            prior_rights, prior_ep = board.clean_castling_rights(), board.ep_square
            response = driver.search(ms, duck, fen, use_history, prev)
            if use_history:
                response["requested_previous"] = prev
                response["previous_selector"] = selector
            move = chess.Move.from_uci(response["move"])
            require(move in legal, f"illegal piece move at ply {ply}")
            captured = board.piece_type_at(move.to_square) == chess.KING
            require(response["captured_king"] is captured, f"king capture mismatch at ply {ply}")
            old_duck = duck
            prior_quiet = quiet_move(board, move)
            history.append((prior_key, prior_quiet, None, None, board.turn,
                            prior_formation, prior_rights, prior_ep, prior_metrics))
            if len(history) > 128:
                del history[0]
            board.push(move)
            if captured:
                require(response["duck"] == "-", "king capture must omit Duck")
                winner, reason = not board.turn, "king_capture"
            else:
                duck = chess.parse_square(response["duck"])
                require(duck != old_duck and not board.occupied & chess.BB_SQUARES[duck],
                        f"illegal Duck placement at ply {ply}")
            turns.append(dict(ply=ply, side="white" if not board.turn else "black", **response))
            actions.append((move.uci(), "-" if captured else chess.square_name(duck)))
            piece_actions.append(move.uci())
            if captured:
                break
            states.append(exact_key(board, duck))
            piece_states.append(states[-1][:-1])
            cycle = cycle or repeated(states, actions)
            piece_cycle = piece_cycle or repeated(piece_states, piece_actions)
        # A fowled side wins even if the preceding complete turn reached the cap.
        if winner is None and not board.moves_with_duck(duck):
            winner, reason = board.turn, "fowled"
        record = dict(id=row["id"], label=label, ms=ms, limit=limit, winner=(
            None if winner is None else "white" if winner else "black"),
            termination=reason, white_sha256=white_sha, black_sha256=black_sha,
            white_history=white_history, black_history=black_history,
            white_progress=white_progress, black_progress=black_progress,
            exact_cycle_period=cycle, piece_cycle_period=piece_cycle,
            turns=turns)
        path = output / (row["id"] + "-" + label + ".json")
        with path.open("x") as stream:
            json.dump(record, stream, separators=(",", ":"), allow_nan=False)
        return record
    except BaseException as exc:
        with FAIL_LOCK:
            if not ABORT.is_set():
                ABORT.set()
                failure = dict(context, error=repr(exc))
                if drivers and context:
                    failure["stderr_tail"] = driver.stderr_tail()
                with (output / "failure.json").open("x") as stream:
                    json.dump(failure, stream, sort_keys=True, indent=2)
                    stream.write("\n")
        raise
    finally:
        for driver in drivers:
            driver.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--roster", type=Path, default=Path(__file__).with_name("duck_coach_roster.json"))
    parser.add_argument("--white", required=True, type=Path)
    parser.add_argument("--black", required=True, type=Path)
    parser.add_argument("--white-sha", required=True)
    parser.add_argument("--black-sha", required=True)
    parser.add_argument("--split", choices=("dev", "heldout", "smoke", "slow-dev"), required=True)
    parser.add_argument("--label", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--white-history", action="store_true")
    parser.add_argument("--black-history", action="store_true")
    parser.add_argument("--white-progress", action="store_true")
    parser.add_argument("--black-progress", action="store_true")
    args = parser.parse_args()
    require(1 <= args.jobs <= 8 and args.label.isalnum(), "invalid jobs or label")
    require(sha(args.roster) == ROSTER_SHA, "roster digest mismatch")
    for path, digest in ((args.white, args.white_sha), (args.black, args.black_sha)):
        require(sha(path) == digest and os.access(path, os.X_OK), "driver identity mismatch")
    require(not args.white_history or args.white_sha != BASE2_SHA, "history requires a distinct candidate binary")
    require(not args.black_history or args.black_sha != BASE2_SHA, "history requires a distinct candidate binary")
    require(not args.white_progress or args.white_history, "white progress requires white history")
    require(not args.black_progress or args.black_history, "black progress requires black history")
    rows = json.loads(args.roster.read_text())["rows"]
    if args.split == "slow-dev":
        ids = ("dev-Q-1", "dev-RR-2", "dev-RRB-3")
        by_id = {r["id"]: r for r in rows}
        rows = [by_id[k] for k in ids]
    else:
        rows = [r for r in rows if r["split"] == args.split]
    ms, limit = (2000, 24) if args.split == "slow-dev" else (750, 48)
    args.output.mkdir(parents=True, exist_ok=False)
    results = []
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        tasks = [pool.submit(play, row, args.white, args.black, ms, limit, args.output, args.label,
                             args.white_sha, args.black_sha, args.white_history, args.black_history,
                             args.white_progress, args.black_progress) for row in rows]
        try:
            for task in as_completed(tasks):
                results.append(task.result())
                print(f"completed {len(results)}/{len(rows)}", flush=True)
        except BaseException:
            ABORT.set()
            for task in tasks:
                task.cancel()
            raise
    summary = dict(roster_sha256=ROSTER_SHA, white_sha256=args.white_sha, black_sha256=args.black_sha,
                   split=args.split, label=args.label, ms=ms, limit=limit, jobs=args.jobs,
                   white_history=args.white_history, black_history=args.black_history,
                   white_progress=args.white_progress, black_progress=args.black_progress,
                   count=len(results), terminations=Counter(r["termination"] for r in results),
                   exact_cycles=sum(r["exact_cycle_period"] is not None for r in results),
                   piece_cycles=sum(r["piece_cycle_period"] is not None for r in results),
                   winners=Counter(r["winner"] or "unresolved" for r in results),
                   stronger_wins=sum(r["winner"] == row["advantaged"] for row, r in
                       ((next(x for x in rows if x["id"] == result["id"]), result) for result in results)
                       if "advantaged" in row),
                   stronger_losses=sum(r["winner"] is not None and r["winner"] != row["advantaged"] for row, r in
                       ((next(x for x in rows if x["id"] == result["id"]), result) for result in results)
                       if "advantaged" in row),
                   unresolved_exact_cycles=sum(r["winner"] is None and r["exact_cycle_period"] is not None for r in results),
                   unresolved_no_exact_cycle=sum(r["winner"] is None and r["exact_cycle_period"] is None for r in results),
                   transient_exact_cycles=sum(r["winner"] is not None and r["exact_cycle_period"] is not None for r in results))
    (args.output / "summary.json").write_text(json.dumps(summary, sort_keys=True, indent=2) + "\n")


if __name__ == "__main__":
    main()
