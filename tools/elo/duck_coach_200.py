#!/usr/bin/env python3
"""Reproducible 200-turn Duck Coach panels with strict game and identity checks."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import inspect
import json
import os
from pathlib import Path
import random
import statistics
import sys

import chess

from duck_coach_match import BASE2_SHA, ABORT, play, require, sha
from duck_coach_audit import audit, cycle_period
from duck_coach_roster import DuckBoard

SEED = 20261216
BASE_ROSTER_SHA = "cc53fb58e49ad6a1cda5819fd4abc91788b0f164e695c72790a36510bd811e07"
ROSTER_SHA = "a5a2ea6cf666df56cf49598e78aff0d35138419329e7f7da03993532ad2dcee1"
BASELINE_SHA = "717deddae6bf76c64f1d66b18ac240e4e38a4cf393afc5c9b5a1fc3f308afe41"
BOOTSTRAP_SEED = 20261216
BOOTSTRAP_DRAWS = 10_000


def _base_rows():
    """Regenerate the prior frozen roots, rather than copying their JSON rows."""
    from duck_coach_roster import make as make_prior_roster

    prior = make_prior_roster()
    source = Path(__file__).with_name("duck_coach_roster.json")
    require(sha(source) == BASE_ROSTER_SHA, "prior roster source pin mismatch")
    rows = [row for row in prior if row["split"] == "heldout"]
    require(len(rows) == 24, "prior heldout roster is not 24 roots")
    return rows


def _new_rook_position(rng, seen, advantaged, mover, blocked):
    for _ in range(1_000_000):
        wk, bk, rk, dk = rng.sample(list(chess.SQUARES), 4)
        if chess.square_distance(wk, bk) < 3:
            continue
        board = DuckBoard(None)
        board.set_piece_at(wk, chess.Piece(chess.KING, chess.WHITE))
        board.set_piece_at(bk, chess.Piece(chess.KING, chess.BLACK))
        board.set_piece_at(rk, chess.Piece(chess.ROOK, advantaged))
        board.turn = mover
        board.castling_rights = 0
        board.ep_square = None
        board.halfmove_clock = 0
        board.fullmove_number = 1
        legal = board.moves_with_duck(dk)
        if not legal or any(board.piece_type_at(move.to_square) == chess.KING for move in legal):
            continue
        board.turn = not mover
        opposing = board.moves_with_duck(dk)
        if not opposing or any(board.piece_type_at(move.to_square) == chess.KING for move in opposing):
            continue
        board.turn = advantaged
        actual_block = bool(set(board.generate_pseudo_legal_moves()) - set(board.moves_with_duck(dk)))
        board.turn = mover
        if actual_block != blocked:
            continue
        key = (tuple(board.fen(en_passant="fen").split()[:4]), chess.square_name(dk))
        if key in seen:
            continue
        seen.add(key)
        return dict(material="R", advantaged="white" if advantaged else "black",
                    mover="white" if mover else "black", duck=chess.square_name(dk),
                    fen=board.fen(en_passant="fen"),
                    duck_blocks_advantaged_pseudo_move=blocked)
    raise RuntimeError("rook-root sampling exhausted")


def make_roster():
    """Rebuild A from the prior generator, then sample fixed balanced B and C."""
    prior_rows = _base_rows()
    seen = {(tuple(row["fen"].split()[:4]), row["duck"]) for row in prior_rows}
    rows = []
    for index, row in enumerate(prior_rows, 1):
        copy = dict(row)
        copy["split"] = "A"
        copy["source_roster_sha256"] = BASE_ROSTER_SHA
        copy["id"] = f"A-{index:02d}"
        rows.append(copy)

    rng = random.Random(SEED)
    for split, repeats in (("B", 1), ("C", 3)):
        for advantaged in (chess.WHITE, chess.BLACK):
            for mover in (chess.WHITE, chess.BLACK):
                for blocked in (False, True):
                    for _ in range(repeats):
                        row = _new_rook_position(rng, seen, advantaged, mover, blocked)
                        row["split"] = split
                        row["id"] = f"{split}-{sum(r['split'] == split for r in rows) + 1:02d}"
                        rows.append(row)
    return dict(schema=1, seed=SEED,
                provenance="A exact prior heldout rows; B/C rejection-sampled uniform K+R vs K squares",
                rows=rows)


def roster_bytes():
    data = (json.dumps(make_roster(), sort_keys=True, indent=2) + "\n").encode()
    require(hashlib.sha256(data).hexdigest() == ROSTER_SHA,
            "regenerated roster differs from frozen 56-root digest")
    return data


def _flags_for_arm(arm):
    require(arm in ("prior", "new"), "arm must be prior or new")
    # Both generations use exact-key history; only the candidate gets the
    # additional progress fallback.
    return True, arm == "new"


def run_panel(args):
    roster = json.loads(roster_bytes())
    rows = [row for row in roster["rows"] if row["split"] == args.split]
    require(len(rows) == {"A": 24, "B": 8, "C": 24}[args.split], "unexpected split size")
    require(1 <= args.jobs <= 8, "jobs must be 1..8")
    require(args.limit in (48, 200), "limit must be historical 48 or long 200")
    require(args.label.isalnum(), "label must be alphanumeric")

    prior_path, prior_digest = args.prior, args.prior_sha
    new_path, new_digest = args.new, args.new_sha
    require(sha(prior_path) == prior_digest and os.access(prior_path, os.X_OK),
            "prior executable digest mismatch")
    require(sha(new_path) == new_digest and os.access(new_path, os.X_OK),
            "new executable SHA mismatch")
    white_history, white_progress = _flags_for_arm(args.white_arm)
    black_history, black_progress = _flags_for_arm(args.black_arm)
    if args.white_arm == "new" or args.black_arm == "new":
        require(new_digest != prior_digest, "new arm must have a distinct executable identity")

    params = inspect.signature(play).parameters
    require("white_progress" in params and "black_progress" in params,
            "duck_coach_match.play lacks the reviewed progress API")
    args.output.mkdir(parents=True, exist_ok=False)
    white_path = new_path if args.white_arm == "new" else prior_path
    black_path = new_path if args.black_arm == "new" else prior_path
    white_sha = new_digest if args.white_arm == "new" else prior_digest
    black_sha = new_digest if args.black_arm == "new" else prior_digest
    results = []
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(play, row, white_path, black_path, 750, args.limit,
                               args.output, args.label, white_sha, black_sha,
                               white_history, black_history,
                               white_progress=white_progress, black_progress=black_progress)
                   for row in rows]
        try:
            for future in as_completed(futures):
                results.append(future.result())
                print(f"completed {len(results)}/{len(rows)}", flush=True)
        except BaseException:
            ABORT.set()
            for future in futures:
                future.cancel()
            raise

    result_ids = {result["id"] for result in results}
    require(result_ids == {row["id"] for row in rows}, "missing or extra game result")
    summary = dict(schema=1, roster_sha256=ROSTER_SHA, split=args.split,
                   prior_sha256=prior_digest, new_sha256=new_digest,
                   white_arm=args.white_arm, black_arm=args.black_arm,
                   white_sha256=white_sha, black_sha256=black_sha,
                   white_history=white_history, black_history=black_history,
                   white_progress=white_progress, black_progress=black_progress,
                   ms=750, limit=args.limit, label=args.label, jobs=args.jobs,
                   count=len(results))
    (args.output / "summary.json").write_text(json.dumps(summary, sort_keys=True, indent=2) + "\n")
    print(json.dumps(summary, sort_keys=True))


def _outcome(row, record):
    winner = record["winner"]
    return dict(conversion=int(winner == row["advantaged"]),
                loss=int(winner is not None and winner != row["advantaged"]),
                cap=int(winner is None),
                exact_ever=int(record["exact_cycle_period"] is not None),
                piece_ever=int(record["piece_cycle_period"] is not None),
                win_by_48=int(winner == row["advantaged"] and len(record["turns"]) <= 48),
                win_by_200=int(winner == row["advantaged"]),
                turns=len(record["turns"]),
                elapsed_ms=round(sum(turn.get("wall_ms", 0) for turn in record["turns"]), 3))


def _cycle_suffixes(row, record):
    board = DuckBoard(row["fen"])
    duck = chess.parse_square(row["duck"])

    def key(piece_only=False):
        ep = board.ep_square if any(board.is_en_passant(move)
                                    for move in board.moves_with_duck(duck)) else None
        full = (board.board_fen(), board.turn, board.clean_castling_rights(), ep, duck)
        return full[:-1] if piece_only else full

    states, piece_states, actions, piece_actions = [key()], [key(True)], [], []
    for turn in record["turns"]:
        move = chess.Move.from_uci(turn["move"])
        board.push(move)
        if turn["duck"] == "-":
            break
        duck = chess.parse_square(turn["duck"])
        actions.append((move.uci(), chess.square_name(duck)))
        piece_actions.append(move.uci())
        states.append(key())
        piece_states.append(key(True))
    return cycle_period(states, actions), cycle_period(piece_states, piece_actions)


def _bootstrap(values):
    require(bool(values), "empty root bootstrap")
    rng = random.Random(BOOTSTRAP_SEED)
    size = len(values)
    samples = sorted(sum(values[rng.randrange(size)] for _ in range(size)) / size
                     for _ in range(BOOTSTRAP_DRAWS))
    return [samples[int(0.025 * BOOTSTRAP_DRAWS)], samples[int(0.975 * BOOTSTRAP_DRAWS) - 1]]


def _record_set(directory, rows, label, expected_summary, inferred_new_sha=None,
                secondary_dirs=(), complete_receipt=None):
    directory = Path(directory)
    secondary_dirs = tuple(Path(path) for path in secondary_dirs)
    summary_path = directory / "summary.json"
    if summary_path.exists():
        summary = json.loads(summary_path.read_text())
    else:
        receipt_path = Path(complete_receipt) if complete_receipt else directory / "receipt.json"
        require(receipt_path.is_file(), f"{directory}: no summary or preserved receipt")
        receipt = json.loads(receipt_path.read_text())
        if complete_receipt:
            require(receipt.get("complete_identity_and_timing_binding") is True
                    and receipt.get("complete_root_count") == len(rows)
                    and receipt.get("independently_replayed_count") == len(rows)
                    and receipt.get("valid_scored_records") == len(rows),
                    "completed receipt does not cover the full preserved baseline")
            receipt_roster = receipt.get("roster_sha256")
            receipt_split = receipt.get("panel")
            receipt_driver = receipt.get("driver_sha256")
        else:
            receipt_roster = receipt.get("roster_sha256")
            receipt_split = receipt.get("split")
            receipt_driver = receipt.get("driver_sha256")
        summary = dict(schema=1, roster_sha256=receipt.get("roster_sha256"),
                       split=receipt_split,
                       count=len(rows) if complete_receipt else receipt.get("games_audited"),
                       prior_sha256=receipt_driver,
                       new_sha256=inferred_new_sha, white_sha256=receipt.get("driver_sha256"),
                       black_sha256=receipt_driver, ms=750, limit=200,
                       white_history=True, black_history=True,
                       white_progress=False, black_progress=False, label=label)
        summary["roster_sha256"] = receipt_roster
    for key, value in expected_summary.items():
        require(summary.get(key) == value, f"{directory}: summary binding mismatch: {key}")
    require(summary.get("count") == len(rows) and summary.get("label") == label,
            f"{directory}: wrong roster size or label")
    records = {}
    for row in rows:
        sources = [(directory / f"{row['id']}-{label}.json", label)]
        sources.extend((secondary / f"{row['id']}-{label}-recovery.json", label + "-recovery")
                       for secondary in secondary_dirs)
        found = [(path, actual_label) for path, actual_label in sources if path.is_file()]
        require(len(found) == 1, f"{directory}: missing or duplicate preserved record {row['id']}")
        path, actual_label = found[0]
        record = json.loads(path.read_text())
        require(record.get("id") == row["id"] and record.get("label") == actual_label,
                "record root/label mismatch")
        for key in ("ms", "limit", "white_sha256", "black_sha256", "white_history", "black_history",
                    "white_progress", "black_progress"):
            require(record.get(key, False if key.endswith(("history", "progress")) else None)
                    == summary.get(key), f"record binding mismatch: {key}")
        audit(row, record)
        records[row["id"]] = record
    return summary, records


def compare(args):
    roster = json.loads(roster_bytes())
    rows = [row for row in roster["rows"] if row["split"] == args.split]
    require(bool(rows), "empty split")
    mode = args.split
    baseline_config = dict(roster_sha256=ROSTER_SHA, split=mode, ms=750,
                           white_sha256=args.prior_sha, black_sha256=args.prior_sha,
                           white_history=True, black_history=True,
                           white_progress=False, black_progress=False)
    base_summary, baseline = _record_set(args.prior, rows, args.prior_label, baseline_config,
                                         inferred_new_sha=args.new_sha,
                                         secondary_dirs=(args.prior_recovery,) if args.prior_recovery else (),
                                         complete_receipt=args.prior_receipt)
    require(base_summary["prior_sha256"] == args.prior_sha, "prior arm SHA mismatch")
    candidate_config = dict(roster_sha256=ROSTER_SHA, split=mode, ms=750,
                            white_history=True, black_history=True,
                            white_progress=True, black_progress=True)
    new_summary, new_records = _record_set(args.new, rows, args.new_label,
                                            dict(candidate_config, white_sha256=args.new_sha,
                                                 black_sha256=args.new_sha),
                                            inferred_new_sha=args.new_sha)
    require(base_summary["limit"] == new_summary["limit"], "panel limit mismatch")
    require(base_summary["limit"] == 200, "200-turn comparison requires limit=200")
    require(base_summary["white_sha256"] == args.prior_sha
            and base_summary["black_sha256"] == args.prior_sha,
            "prior self-play must bind the same prior binary in both seats")
    require(new_summary["white_sha256"] == args.new_sha
            and new_summary["black_sha256"] == args.new_sha,
            "new self-play must bind the same candidate binary in both seats")
    require(new_summary["prior_sha256"] == args.prior_sha
            and args.new_sha == new_summary["new_sha256"] != args.prior_sha,
            "candidate binary identity mismatch")
    # Mixed panels are optional for analysis of self-play. If supplied, require both colors.
    mixed = []
    if args.new_white or args.new_black:
        require(args.new_white and args.new_black, "both mixed-color panels are required together")
        mixed_configs = (
            (args.new_white, args.new_white_label, dict(white_sha256=new_summary["new_sha256"],
             black_sha256=args.prior_sha, white_history=True, black_history=True,
             white_progress=True, black_progress=False)),
            (args.new_black, args.new_black_label, dict(white_sha256=args.prior_sha,
             black_sha256=new_summary["new_sha256"], white_history=True, black_history=True,
             white_progress=False, black_progress=True)))
        for path, label, fields in mixed_configs:
            summary, records = _record_set(path, rows, label,
                dict(roster_sha256=ROSTER_SHA, split=mode, ms=750, limit=base_summary["limit"], **fields))
            mixed.append(records)

    root_deltas = []
    metric_deltas = defaultdict(list)
    by_material = defaultdict(lambda: {"prior": Counter(), "new": Counter(), "paired_delta": defaultdict(list)})
    per_record = []
    for row in rows:
        old_record = baseline[row["id"]]
        new_record = new_records[row["id"]]
        old = _outcome(row, old_record)
        candidate = _outcome(row, new_record)
        old_exact_active, old_piece_active = _cycle_suffixes(row, old_record)
        new_exact_active, new_piece_active = _cycle_suffixes(row, new_record)
        old.update(exact_active=int(old["cap"] and old_exact_active is not None),
                   piece_active=int(old["cap"] and old_piece_active is not None),
                   turns=len(old_record["turns"]),
                   elapsed_ms=round(sum(turn.get("wall_ms", 0) for turn in old_record["turns"]), 3))
        candidate.update(exact_active=int(candidate["cap"] and new_exact_active is not None),
                         piece_active=int(candidate["cap"] and new_piece_active is not None),
                         turns=len(new_record["turns"]),
                         elapsed_ms=round(sum(turn.get("wall_ms", 0) for turn in new_record["turns"]), 3))
        score_old = 0.5 if old["cap"] else float(old["conversion"])
        score_new = 0.5 if candidate["cap"] else float(candidate["conversion"])
        root_deltas.append(score_new - score_old)
        for key, value in old.items():
            by_material[row["material"]]["prior"][key] += value
            by_material[row["material"]]["new"][key] += candidate[key]
            metric_deltas[key].append(candidate[key] - value)
            by_material[row["material"]]["paired_delta"][key].append(candidate[key] - value)
        per_record.append(dict(id=row["id"], material=row["material"], prior=old, new=candidate,
                               paired_score_change=score_new-score_old))
    # Per-role mixed points measure the candidate seat, with unresolved as a sensitivity half point.
    mixed_result = None
    if mixed:
        white_records, black_records = mixed
        scores = []
        role_records = {"advantaged": [], "lone": []}
        role_root_scores = {"advantaged": [], "lone": []}
        for row in rows:
            w = white_records[row["id"]]["winner"]
            b = black_records[row["id"]]["winner"]
            scores.append(((0.5 if w is None else float(w == "white")) +
                           (0.5 if b is None else float(b == "black"))) / 2)
            per_root_role = {"advantaged": None, "lone": None}
            for color, record in (("white", white_records[row["id"]]),
                                  ("black", black_records[row["id"]])):
                role = "advantaged" if color == row["advantaged"] else "lone"
                winner = record["winner"]
                won = winner == color
                lost = winner is not None and winner != color
                capped = winner is None
                turns = len(record["turns"])
                point = 0.5 if capped else float(won)
                exact_suffix, piece_suffix = _cycle_suffixes(row, record)
                per_root_role[role] = point
                role_records[role].append(dict(win=int(won), loss=int(lost), cap=int(capped),
                    win_by_48=int(won and turns <= 48), win_by_200=int(won), turns=turns,
                    elapsed_ms=round(sum(t.get("wall_ms", 0) for t in record["turns"]), 3),
                    exact_ever=int(record["exact_cycle_period"] is not None),
                    piece_ever=int(record["piece_cycle_period"] is not None),
                    exact_active=int(capped and exact_suffix is not None),
                    piece_active=int(capped and piece_suffix is not None),
                    prior_win_by_48=int(role == "lone" and winner == row["advantaged"] and turns <= 48)))
            for role, point in per_root_role.items():
                role_root_scores[role].append(point)
        white_scores = [0.5 if white_records[row["id"]]["winner"] is None else
                        float(white_records[row["id"]]["winner"] == "white") for row in rows]
        black_scores = [0.5 if black_records[row["id"]]["winner"] is None else
                        float(black_records[row["id"]]["winner"] == "black") for row in rows]
        mixed_result = dict(candidate_score_mean=statistics.mean(scores),
                            paired_root_bootstrap_ci95=_bootstrap(scores),
                            new_white_score_mean=statistics.mean(white_scores),
                            new_white_root_ci95=_bootstrap(white_scores),
                            new_black_score_mean=statistics.mean(black_scores),
                            new_black_root_ci95=_bootstrap(black_scores),
                            white_new_wins=sum(white_records[r["id"]]["winner"] == "white" for r in rows),
                            black_new_wins=sum(black_records[r["id"]]["winner"] == "black" for r in rows),
                            white_unresolved=sum(white_records[r["id"]]["winner"] is None for r in rows),
                            black_unresolved=sum(black_records[r["id"]]["winner"] is None for r in rows),
                            by_candidate_role={role:dict(games=len(values),
                                wins=sum(v["win"] for v in values), losses=sum(v["loss"] for v in values),
                                caps=sum(v["cap"] for v in values), wins_by_48=sum(v["win_by_48"] for v in values),
                                wins_by_200=sum(v["win_by_200"] for v in values),
                                prior_attacker_wins_by_48=sum(v["prior_win_by_48"] for v in values),
                                mean_observed_turns=statistics.mean(v["turns"] for v in values),
                                mean_observed_ms=statistics.mean(v["elapsed_ms"] for v in values),
                                exact_cycles_ever=sum(v["exact_ever"] for v in values),
                                piece_cycles_ever=sum(v["piece_ever"] for v in values),
                                exact_cycles_active_at_cap=sum(v["exact_active"] for v in values),
                                piece_cycles_active_at_cap=sum(v["piece_active"] for v in values),
                                paired_root_score_mean=statistics.mean(role_root_scores[role]),
                                paired_root_score_ci95=_bootstrap(role_root_scores[role]))
                                for role, values in role_records.items()})
    role_counts = {"advantaged": Counter(), "lone": Counter()}
    for row in rows:
        winner = new_records[row["id"]]["winner"]
        if winner is None:
            role_counts["advantaged"]["cap"] += 1
            role_counts["lone"]["cap"] += 1
        elif winner == row["advantaged"]:
            role_counts["advantaged"]["win"] += 1
            role_counts["lone"]["loss"] += 1
        else:
            role_counts["advantaged"]["loss"] += 1
            role_counts["lone"]["win"] += 1
    result = dict(schema=1, roster_sha256=ROSTER_SHA, split=mode, roots=len(rows),
                  bootstrap=dict(unit="root", draws=BOOTSTRAP_DRAWS, seed=BOOTSTRAP_SEED),
                  prior_sha256=args.prior_sha, new_sha256=new_summary["new_sha256"],
                  limit=base_summary["limit"], paired_candidate_point_delta_mean=statistics.mean(root_deltas),
                  paired_candidate_point_delta_ci95=_bootstrap(root_deltas),
                  paired_metrics={key:dict(mean=statistics.mean(values), ci95=_bootstrap(values))
                                  for key, values in metric_deltas.items()},
                  new_selfplay_role_outcomes={role:dict(values) for role, values in role_counts.items()},
                  by_material={material:{"prior":dict(v["prior"]), "new":dict(v["new"]),
                      "paired_delta_mean":{k:statistics.mean(vals) for k, vals in v["paired_delta"].items()},
                      "paired_delta_ci95":{k:_bootstrap(vals) for k, vals in v["paired_delta"].items()}}
                      for material,v in by_material.items()},
                  mixed_candidate_seat=mixed_result, roots_detail=per_record)
    print(json.dumps(result, sort_keys=True, indent=2))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    gen = sub.add_parser("roster", help="regenerate the frozen A/B/C roster")
    gen.add_argument("--output", type=Path)
    run = sub.add_parser("run", help="run one 200-turn arm assignment")
    run.add_argument("--split", choices=("A", "B", "C"), required=True)
    run.add_argument("--prior", type=Path, required=True)
    run.add_argument("--prior-sha", required=True)
    run.add_argument("--new", type=Path, required=True)
    run.add_argument("--new-sha", required=True)
    run.add_argument("--white-arm", choices=("prior", "new"), required=True)
    run.add_argument("--black-arm", choices=("prior", "new"), required=True)
    run.add_argument("--label", required=True)
    run.add_argument("--output", type=Path, required=True)
    run.add_argument("--jobs", type=int, default=8)
    run.add_argument("--limit", type=int, choices=(48, 200), default=200)
    cmp = sub.add_parser("compare", help="audit and compare paired prior/new panels")
    cmp.add_argument("--split", choices=("A", "B", "C"), required=True)
    cmp.add_argument("--prior", type=Path, required=True)
    cmp.add_argument("--prior-recovery", type=Path)
    cmp.add_argument("--prior-receipt", type=Path)
    cmp.add_argument("--prior-sha", default=BASELINE_SHA)
    cmp.add_argument("--prior-label", default="prior")
    cmp.add_argument("--new", type=Path, required=True)
    cmp.add_argument("--new-sha", required=True)
    cmp.add_argument("--new-label", default="new")
    cmp.add_argument("--new-white", type=Path)
    cmp.add_argument("--new-white-label", default="newwhite")
    cmp.add_argument("--new-black", type=Path)
    cmp.add_argument("--new-black-label", default="newblack")
    args = parser.parse_args(argv)
    if args.command == "roster":
        data = roster_bytes()
        if args.output:
            args.output.write_bytes(data)
        else:
            sys.stdout.buffer.write(data)
    elif args.command == "run":
        run_panel(args)
    else:
        compare(args)


if __name__ == "__main__":
    main()
