#!/usr/bin/env python3
"""Replay recorded Duck Coach turns independently of driver execution."""
import argparse
from collections import Counter
import json
from pathlib import Path

import chess
from duck_coach_roster import DuckBoard
from duck_coach_match import ROSTER_SHA, sha, require


def cycle_period(states, actions):
    for p in range(1, len(actions) // 3 + 1):
        if (len(set(states[-1-k*p] for k in range(4))) == 1
                and actions[-p:] == actions[-2*p:-p] == actions[-3*p:-2*p]):
            return p
    return None


def audit_timing(t, ms):
    for field in ("score", "depth", "nodes", "first_ms", "elapsed_ms", "elapsed_us",
                  "published_us", "overshoot_us", "first_firmware_ms", "published_firmware_ms"):
        require(type(t.get(field)) is int, f"invalid {field}")
    require(t["depth"] > 0 and t["nodes"] > 0 and t["first_ms"] >= 499
            and t["first_firmware_ms"] >= 500 and 500 <= t["published_firmware_ms"] <= ms
            and 499000 <= t["published_us"] <= ms * 1000
            and t["published_us"] <= t["elapsed_us"] <= ms * 1000 + 25000
            and t["overshoot_us"] == max(0, t["elapsed_us"] - ms * 1000)
            and t["elapsed_ms"] == t["elapsed_us"] // 1000
            and type(t.get("wall_ms")) in (int, float) and 0 <= t["wall_ms"] <= ms + 250,
            "invalid search timing")


def _audit_state(board, side):
    return tuple((sq, p.symbol()) for sq, p in board.piece_map().items()
                 if p.color == side)


def _audit_progress(board, side):
    enemy = [(sq, p) for sq, p in board.piece_map().items() if p.color != side]
    own = [(sq, p) for sq, p in board.piece_map().items() if p.color == side]
    if (len(enemy) != 1 or enemy[0][1].piece_type != chess.KING or not own
            or any(p.piece_type not in (chess.KING, chess.QUEEN, chess.ROOK, chess.BISHOP)
                   for _, p in own)
            or not any(p.piece_type != chess.KING for _, p in own)):
        return None
    defender = enemy[0][0]
    king = board.king(side)
    if defender is None or king is None:
        return None
    f, r = chess.square_file(defender), chess.square_rank(defender)
    edge = min(f, 7-f, r, 7-r)
    corner = min(max(abs(f-cf), abs(r-cr)) for cf, cr in
                 ((0, 0), (7, 0), (0, 7), (7, 7)))
    king_dist = max(abs(chess.square_file(king)-f), abs(chess.square_rank(king)-r))
    major_dist = min((max(abs(chess.square_file(sq)-f), abs(chess.square_rank(sq)-r))
                      for sq, p in own if p.piece_type in
                      (chess.QUEEN, chess.ROOK, chess.BISHOP)), default=8)
    return edge, corner, king_dist, major_dist


def _audit_selector(history, board, duck, side, progress):
    key = (board.board_fen(), board.turn, board.clean_castling_rights(), board.ep_square)
    for item in reversed(history[-16:]):
        if item[0] == key:
            return item[1], "exact" if item[1] is not None else "none"
    if not progress:
        return None, "none"
    formation = _audit_state(board, side)
    now = _audit_progress(board, side)
    if now is None or board.turn != side:
        return None, "none"
    retained = history[-16:]
    current = (formation, side, board.clean_castling_rights(), board.ep_square)
    for plies, period in ((8, 2), (12, 3)):
        if len(retained) < plies:
            continue
        segment = retained[-plies:]
        root = segment[0]
        if (len(root) < 9 or root[4] != side
                or (root[5], root[4], root[6], root[7]) != current
                or root[8] is None or any(len(h) < 9 or h[1] is None for h in segment)):
            continue
        moves = [h[1] for h in segment if h[4] == side]
        if len(moves) != 2 * period or moves[:period] != moves[period:]:
            continue
        try:
            cycle = moves[period:]
            parsed = [chess.Move.from_uci(m) for m in cycle]
        except ValueError:
            continue
        if (any(a.to_square != b.from_square for a, b in zip(parsed, parsed[1:]))
                or parsed[-1].to_square != parsed[0].from_square
                or cycle[0] not in {m.uci() for m in board.moves_with_duck(duck)}
                or any(a < b for a, b in zip(now, root[8]))):
            continue
        return cycle[0], "progress"
    return None, "none"


def audit(row, record):
    b = DuckBoard(row["fen"])
    d = chess.parse_square(row["duck"])
    def key():
        ep = b.ep_square if any(b.is_en_passant(m) for m in b.moves_with_duck(d)) else None
        return b.board_fen(), b.turn, b.clean_castling_rights(), ep, d
    states = [key()]
    pieces = [states[0][:-1]]
    actions, piece_actions, history = [], [], []
    exact = piece = None
    winner = None
    reason = "cap"
    for i, t in enumerate(record["turns"]):
        require(winner is None and i == t["ply"], "extra or unordered turn")
        side = "white" if b.turn else "black"
        require(t["side"] == side, "wrong side")
        legal = b.moves_with_duck(d)
        m = chess.Move.from_uci(t["move"])
        require(m in legal, "illegal recorded move")
        audit_timing(t, record["ms"])
        history_enabled = record.get("white_history", False) if b.turn else record.get("black_history", False)
        progress_enabled = record.get("white_progress", False) if b.turn else record.get("black_progress", False)
        previous, selector = _audit_selector(history, b, d, b.turn,
                                             progress_enabled)
        if history_enabled:
            require("requested_previous" in t and "repeated_move" in t
                    and t["requested_previous"] == previous and t["repeated_move"] == previous,
                    "previous move mismatch")
            if progress_enabled or "previous_selector" in t:
                require(t.get("previous_selector") == selector,
                        "previous selector mismatch")
        else:
            require("requested_previous" not in t and "previous_selector" not in t,
                    "unexpected history request")
        prior_key = (b.board_fen(), b.turn, b.clean_castling_rights(), b.ep_square)
        prior_metrics = _audit_progress(b, b.turn)
        prior_formation = _audit_state(b, b.turn)
        quiet = (m.uci() if b.piece_type_at(m.from_square) != chess.PAWN and not m.promotion
                 and not b.is_capture(m) and not b.is_castling(m) else None)
        history.append((prior_key, quiet, None, None, b.turn, prior_formation,
                        b.clean_castling_rights(), b.ep_square, prior_metrics))
        if len(history) > 128:
            del history[0]
        captured = b.piece_type_at(m.to_square) == chess.KING
        require(t["captured_king"] is captured, "invalid capture flag")
        b.push(m)
        if captured:
            require(t["duck"] == "-", "duck after king capture")
            winner, reason = side, "king_capture"
            continue
        new = chess.parse_square(t["duck"])
        require(new != d and not b.piece_at(new), "illegal recorded duck")
        d = new
        actions.append((m.uci(), chess.square_name(d)))
        piece_actions.append(m.uci())
        states.append(key())
        pieces.append(states[-1][:-1])
        exact = exact or cycle_period(states, actions)
        piece = piece or cycle_period(pieces, piece_actions)
    if winner is None and not b.moves_with_duck(d):
        winner, reason = ("white" if b.turn else "black"), "fowled"
    require(winner is not None or len(record["turns"]) == record["limit"], "incomplete game")
    require((winner, reason, exact, piece) == (record["winner"], record["termination"],
            record["exact_cycle_period"], record["piece_cycle_period"]), "result mismatch")
    return len(record["turns"])


def main():
    p = argparse.ArgumentParser()
    p.add_argument("directory", type=Path)
    p.add_argument("--roster", type=Path, default=Path(__file__).with_name("duck_coach_roster.json"))
    a = p.parse_args()
    require(sha(a.roster) == ROSTER_SHA, "roster mismatch")
    summary = json.loads((a.directory / "summary.json").read_text())
    rows = json.loads(a.roster.read_text())["rows"]
    if summary["split"] == "slow-dev":
        ids = ("dev-Q-1", "dev-RR-2", "dev-RRB-3")
        lookup = {r["id"]: r for r in rows}
        rows = [lookup[i] for i in ids]
    else:
        rows = [r for r in rows if r["split"] == summary["split"]]
    turns = 0
    timing = []
    for row in rows:
        record = json.loads((a.directory / (row["id"] + "-" + summary["label"] + ".json")).read_text())
        require(record["id"] == row["id"] and record["label"] == summary["label"]
                and record["ms"] == summary["ms"] and record["limit"] == summary["limit"]
                and record["white_sha256"] == summary["white_sha256"]
                and record["black_sha256"] == summary["black_sha256"]
                and record.get("white_history", False) == summary.get("white_history", False)
                and record.get("black_history", False) == summary.get("black_history", False), "wrong position or identity")
        require(record.get("white_progress", False) == summary.get("white_progress", False)
                and record.get("black_progress", False) == summary.get("black_progress", False),
                "wrong progress flags")
        turns += audit(row, record)
        timing.extend(record["turns"])
    require(len(rows) == summary["count"], "wrong game count")
    def quantiles(values):
        values = sorted(values)
        return {str(q): values[round((len(values)-1)*q)] for q in (0.5, 0.9, 0.95, 0.99, 1.0)} if values else {}
    print(json.dumps(dict(games=len(rows), turns=turns, independent_replay=True,
        publication_us=quantiles([t["published_us"] for t in timing]),
        search_overshoot_us=quantiles([t["overshoot_us"] for t in timing]),
        delivery_ms=quantiles([t["wall_ms"] for t in timing]),
        overshoot_count=sum(t["overshoot_us"] > 0 for t in timing)), sort_keys=True))


if __name__ == "__main__":
    main()
