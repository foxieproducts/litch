#!/usr/bin/env python3
"""Freeze and referee Classic tactical positions independently of search results.

The Win At Chess EPD file, per-position moves and referee cache stay outside the
repository. Use the pinned tinychess checkout's tools/suites/wacnew.epd.

Run select once, then play once for each UCI binary using that manifest. For
matched board-work comparisons, pass each binary's own --s3-model to play.
For a known reversible clock, run clocks with the same manifest, then repeat
play with --clocks and the same binary's naked-FEN --imported-control output.
The witness replays legal moves through the original UCI binary and checks
the resulting clock, seed and played move against its search diagnostics.
Run grade with all choice files for the comparison, the same manifest, and a
temporary --cache path. Grade accepts an optional local --syzygy directory.
Repeat --reference-grades to carry every earlier root alternative into the
same referee comparison.
The resulting WDL loss is a difference in Stockfish expected game score.
Centipawn losses cover finite-versus-finite cases. Source solutions, confirmed
mate scores and complete tablebase outcome comparisons have separate counts.
"""

import argparse
import contextlib
import hashlib
import itertools
import json
import math
from pathlib import Path
import re
import sqlite3
import statistics
import sys

import chess
import chess.engine
import chess.syzygy
import numpy as np


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/uci"))
from hint_reliability import make_corpus
from s3_work_budget import S3WorkBudget
from tactical_clock import witness_records

WAC_COMMIT = "dfa7fc7f45f4741827cb5be51342f4140669ce63"
WAC_SHA = "9bfb7b42cf5bbc7f3d60ff767ca3be460e0ae4d9110ef9a71ddf0bd7071d4d46"
HINT_SHA = "0fdcf6bbda371815c1defc5ab29749f2462671325b5270076473b09b2e22e40c"
SALT = "Litch-C2-blind-tactics-20261128-v1"
CAPS = (65536, 225000)
LEGACY_CAPS = CAPS + (300000,)
GRADE_NODES = 120000
CONFIRM_NODES = 1000000


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, data):
    with path.open("x") as output:
        json.dump(data, output, indent=2, allow_nan=False)
        output.write("\n")


def rule_key(board):
    return " ".join(board.fen(en_passant="legal").split()[:4])


def rank(group, fen):
    return hashlib.sha256(f"{SALT} {group} {fen}".encode()).digest()


def legacy_positions():
    sources = (ROOT / "test/test_cpu_search_quality/test_main.cpp").read_text()
    pattern = (r'\{"([a-z_]+)", "([^"]+)", "([a-h][1-8][a-h][1-8])"'
               r'(?:, "([a-h][1-8][a-h][1-8])")?\}')
    cases = re.findall(pattern, sources)
    if len(cases) != 6:
        raise ValueError("expected six frozen firmware witnesses")
    return [dict(id=name, group="legacy", fen=fen, accepted=[mv for mv in (m1, m2) if mv])
            for name, fen, m1, m2 in cases]


def hint_rows(path):
    if path is None:
        rows, info = make_corpus(20261026, 5000)
        if info["sha256"] != HINT_SHA:
            raise ValueError("original Hint generator input changed")
        return rows
    fields = ("fen", "moves", "game", "ply", "category", "checked", "captures")
    with path.open() as source:
        rows = [{key: item[key] for key in fields} for line in source
                if (item := json.loads(line)).get("kind") == "position"]
    identity = "".join(json.dumps(row, separators=(",", ":")) + "\n" for row in rows)
    if len(rows) != 5000 or hashlib.sha256(identity.encode()).hexdigest() != HINT_SHA:
        raise ValueError("expected all original Hint inputs in generator order")
    return rows


def hint_categories(board, legal):
    captures = [mv for mv in legal if board.is_capture(mv)]
    categories = []
    if board.is_check() and len(legal) >= 2:
        categories.append("check_evasion" if captures else "quiet_evasion")
    if any(mv.promotion for mv in legal):
        categories.append("promotion")
    if len(board.piece_map()) <= 5:
        categories.append("sparse")
    if not board.is_check() and len(legal) >= 2:
        # A threatened non-king piece can retreat without capturing or giving
        # check onto a square its opponent cannot capture on the next ply.
        for mv in legal:
            if (board.piece_type_at(mv.from_square) == chess.KING or board.is_capture(mv)
                    or mv.promotion or not board.is_attacked_by(not board.turn, mv.from_square)
                    or board.gives_check(mv)):
                continue
            board.push(mv)
            safe = not board.is_attacked_by(board.turn, mv.to_square)
            board.pop()
            if safe:
                categories.append("quiet_defense_option")
                break
    return categories


def select(args):
    if sha(args.wac) != WAC_SHA:
        raise ValueError(f"expected tinychess {WAC_COMMIT}, tools/suites/wacnew.epd")
    legacy = legacy_positions()
    used = {rule_key(chess.Board(x["fen"])) for x in legacy}
    groups = {}
    for line in args.wac.read_text().splitlines():
        board, ops = chess.Board.from_epd(line)
        if not board.is_valid() or board.outcome(claim_draw=True):
            continue
        row = dict(id=ops["id"], group="wac", fen=board.fen(),
                   accepted=[move.uci() for move in ops.get("bm", ())])
        if not row["accepted"]:
            raise ValueError(f"no WAC best moves: {row['id']}")
        groups.setdefault("wac", []).append(row)
    for row in hint_rows(args.hint_jsonl):
        board = chess.Board(row["fen"])
        if not board.is_valid() or board.outcome(claim_draw=True):
            continue
        key = f"hint-{row['game']}-{row['ply']}"
        for group in hint_categories(board, list(board.legal_moves)):
            groups.setdefault(group, []).append(dict(id=key, group=group, fen=board.fen(),
                                                     game=row["game"], ply=row["ply"]))
    selected = []
    # Salted order inside fixed strata. Give different games priority within
    # each Hint stratum before filling from another position in that game.
    for group in ("wac", "quiet_evasion", "check_evasion", "promotion", "sparse", "quiet_defense_option"):
        target = 64 if group == "wac" else 16
        ranked = sorted(groups[group], key=lambda r: rank(group, rule_key(chess.Board(r["fen"]))))
        distinct_games = set()
        chosen = []
        for unique_games in (True, False):
            for row in ranked:
                if len(chosen) == target:
                    break
                key = rule_key(chess.Board(row["fen"]))
                if key in used or (unique_games and "game" in row and row["game"] in distinct_games):
                    continue
                used.add(key)
                if "game" in row:
                    distinct_games.add(row["game"])
                chosen.append(row)
        if len(chosen) != target:
            raise ValueError(f"insufficient {group}: {len(chosen)} of {target}")
        selected.extend(chosen)
    save(args.output, dict(salt=SALT, wac_commit=WAC_COMMIT, wac_sha256=WAC_SHA,
                           hint_sha256=HINT_SHA, python_chess=chess.__version__,
                           rows=selected + legacy))
    print(f"{len(selected)} blind + {len(legacy)} historical; manifest {sha(args.output)}")


def clocks(args):
    rows = json.loads(args.manifest.read_text())["rows"]
    result = witness_records(rows, hint_rows(args.hint_jsonl))
    save(args.output, dict(manifest_sha256=sha(args.manifest), witnesses=result))


def play(args):
    rows = json.loads(args.manifest.read_text())["rows"]
    positions = {}
    budget = S3WorkBudget(args.s3_model, 11, args.engine) if args.s3_model else None
    witnesses = None
    controls = None
    if args.clocks:
        clock_input = json.loads(args.clocks.read_text())
        controls = json.loads(args.imported_control.read_text()) if args.imported_control else {}
        if (clock_input["manifest_sha256"] != sha(args.manifest)
                or controls.get("manifest_sha256") != sha(args.manifest)
                or controls.get("executable_sha256") != sha(args.engine)
                or controls.get("clock_witnesses_sha256") is not None
                or (controls.get("measured_work") or {}).get("model_sha256") != (budget.sha256 if budget else None)):
            raise ValueError("a clock transfer requires matching witness and original imported-control receipts")
        witnesses = clock_input["witnesses"]
    seed_rechecks = 0
    with chess.engine.SimpleEngine.popen_uci(str(args.engine.resolve()), timeout=180) as engine:
        engine.configure({"Difficulty": 11, "LitchCpuPolicy": True, "Seed": 1})
        for row in rows:
            target = chess.Board(row["fen"])
            recipe = witnesses[row["id"]] if witnesses else None
            if recipe:
                board = chess.Board(recipe["parent"])
                for move in recipe["moves"]:
                    board.push_uci(move)
                if board.fen().split()[:5] != target.fen().split()[:5]:
                    raise ValueError(f"replay differs from target: {row['id']}")
            else:
                board = target
            counts = (budget.nodes,) if budget else (LEGACY_CAPS if row["group"] == "legacy" else CAPS)
            for cap in counts:
                key = "s3" if budget else cap
                ident = f"{row['id']}:{key}"
                if recipe and recipe["final_seed"] != 1:
                    engine.configure({"Seed": recipe["final_seed"]})
                    trial = engine.play(target, chess.engine.Limit(nodes=cap), game=object(), info=chess.engine.INFO_BASIC)
                    naked = json.loads(trial.info["string"])
                    if budget:
                        budget.validate(trial.info, target, trial.move)
                    old = controls["positions"][ident]
                    if (naked["seed"] != recipe["final_seed"] or naked["reversible_halfmoves"] != 65535
                            or (trial.move.uci(), naked["nodes"], naked["completed_root_depth"], naked["best_score"]) !=
                            (old["move"], old["nodes"], old["depth"], old["score"])):
                        raise ValueError(f"changing only the imported control seed changed its result: {ident}")
                    seed_rechecks += 1
                if recipe:
                    engine.configure({"Seed": recipe["initial_seed"]})
                result = engine.play(board, chess.engine.Limit(nodes=cap),
                                     game=object(), info=chess.engine.INFO_BASIC)
                info = json.loads(result.info["string"])
                if budget:
                    budget.validate(result.info, board, result.move)
                if result.move not in board.legal_moves or info["nodes"] > cap:
                    raise ValueError(f"invalid search result for {row['id']} at {cap}")
                if recipe and (not info["best_score_valid"] or info["reversible_halfmoves"] != target.halfmove_clock
                               or info["seed"] != recipe["final_seed"] or info["opening_history"]
                               or info["novice_substitution"] or info["searched_move"] != result.move.uci()):
                    raise ValueError(f"clock, seed, book or selected move differs: {ident}")
                positions[ident] = dict(move=result.move.uci(), nodes=info["nodes"],
                    depth=info["completed_root_depth"], score=info["best_score"],
                    policy=info.get("search_policy", "classic-original"))
    save(args.output, dict(name=args.name, executable_sha256=sha(args.engine),
                           clock_witnesses_sha256=sha(args.clocks) if args.clocks else None,
                           changed_seed_control_rechecks=seed_rechecks,
                           measured_work=dict(model_sha256=budget.sha256, nodes=budget.nodes,
                               receipt_sha256=budget.model["receipt_sha256"]) if budget else None,
                           manifest_sha256=sha(args.manifest), positions=positions))
    print(f"{args.name}: {len(positions)} moves, engine {sha(args.engine)}")


class Referee:
    def __init__(self, engine, binary, connection):
        self.engine = engine
        self.binary = binary
        self.db = connection
        self.db.execute("CREATE TABLE IF NOT EXISTS grades (key TEXT PRIMARY KEY, result TEXT)")

    def analyse(self, board, move, nodes):
        key = json.dumps([self.binary, "sf17.1-1t-16mb-no-tb", board.fen(), move, nodes])
        row = self.db.execute("SELECT result FROM grades WHERE key = ?", (key,)).fetchone()
        if row:
            return json.loads(row[0])
        # New game identity sends ucinewgame and clears Stockfish's TT/history.
        roots = [chess.Move.from_uci(move)] if move else None
        info = self.engine.analyse(board, chess.engine.Limit(nodes=nodes), root_moves=roots, game=object())
        score = info["score"].pov(board.turn)
        wdl = info["wdl"].pov(board.turn)
        result = dict(move=info["pv"][0].uci(), cp=score.score(), mate=score.mate(),
                      expectation=wdl.expectation(), nodes=info["nodes"], depth=info["depth"],
                      pv=[m.uci() for m in info["pv"]])
        with self.db:
            self.db.execute("INSERT INTO grades VALUES (?, ?)", (key, json.dumps(result)))
        return result


def mate_class(grade):
    mate = grade["mate"]
    return 0 if mate is None else (1 if mate > 0 else -1)


def grade_order(grade):
    return (mate_class(grade), grade["cp"] if grade["cp"] is not None else -grade["mate"])


def restricted_grades(referee, board, proposed, nodes):
    principal = referee.analyse(board, None, nodes)["move"]
    moves = sorted(set(proposed) | {principal})
    return {move: referee.analyse(board, move, nodes) for move in moves}


def table_outcomes(board, tables):
    if tables is None or board.castling_rights or len(board.piece_map()) > 6:
        return {}
    outcomes = {}
    for move in board.legal_moves:
        child = board.copy(stack=False)
        child.push(move)
        if child.is_checkmate():
            outcomes[move.uci()] = 1
            continue
        if child.is_stalemate() or child.is_insufficient_material():
            outcomes[move.uci()] = 0
            continue
        try:
            wdl = tables.probe_wdl(child)
            dtz = tables.probe_dtz(child)
        except KeyError:
            continue
        # Report decisive outcomes only when the current clock can reach the
        # next zeroing move or mate before a fifty-move claim. Otherwise leave
        # it unknown. Cursed wins and blessed losses are draws under that rule.
        if abs(wdl) < 2:
            outcomes[move.uci()] = 0
        elif child.halfmove_clock + abs(dtz) <= 100:
            outcomes[move.uci()] = -1 if wdl > 0 else 1
    return outcomes


def section_summary(rows):
    finite = [r["cp_loss"] for r in rows if r["cp_loss"] is not None]
    accepted = [r["accepted"] for r in rows if r["accepted"] is not None]
    exact = [r["exact_loss"] for r in rows if r["exact_loss"] is not None]
    return dict(n=len(rows), source_best=[sum(accepted), len(accepted)],
                mean_wdl_loss=round(statistics.mean(r["wdl_loss"] for r in rows), 5),
                finite_cp_n=len(finite),
                finite_cp_mean=round(statistics.mean(finite), 1) if finite else None,
                finite_cp_median=statistics.median(finite) if finite else None,
                finite_cp_p90=float(np.quantile(finite, .9)) if finite else None,
                finite_loss_at_least_100=sum(v >= 100 for v in finite),
                permits_referee_mate=sum(r["permits_mate"] for r in rows),
                misses_referee_mate=sum(r["misses_mate"] for r in rows),
                table_wdl_loss=[sum(x > 0 for x in exact), len(exact)])


def differences(records, names):
    # Resample WAC puzzles and entire Hint source games separately, retaining
    # correlations across sampled plies/strata of the same legal-play game.
    # Within each draw the published stratum weights stay fixed.
    groups = sorted({r["group"] for r in records if r["group"] != "legacy"})
    output = {}
    for a, b in itertools.combinations(names, 2):
        for cap in sorted({r["cap"] for r in records if r["group"] != "legacy"}):
            rows = [r for r in records if r["cap"] == cap and r["group"] != "legacy"]
            rng = np.random.default_rng(20261128)
            weights = {}
            for wac in (True, False):
                ids = sorted({r["cluster"] for r in rows if (r["group"] == "wac") == wac})
                counts = rng.multinomial(len(ids), np.ones(len(ids)) / len(ids), size=10000)
                weights.update({ident: counts[:, i] for i, ident in enumerate(ids)})
            means = np.zeros(10000)
            valid = np.ones(10000, dtype=bool)
            observed = []
            for group in groups:
                section = [r for r in rows if r["group"] == group]
                delta = np.asarray([r["engines"][a]["wdl_loss"] - r["engines"][b]["wdl_loss"]
                                    for r in section])
                observed.extend(delta)
                counts = np.column_stack([weights[r["cluster"]] for r in section])
                total = counts.sum(axis=1)
                valid &= total > 0
                means += (counts * delta).sum(axis=1) / np.maximum(total, 1) * len(delta) / len(rows)
            wac = [r["engines"] for r in rows if r["group"] == "wac"]
            gained = sum(r[b]["accepted"] and not r[a]["accepted"] for r in wac)
            lost = sum(r[a]["accepted"] and not r[b]["accepted"] for r in wac)
            discordant = gained + lost
            binomial = min(1.0, 2 * sum(math.comb(discordant, i) for i in range(min(gained, lost) + 1))
                           / 2**discordant)
            output[f"{b} vs {a} at {cap}"] = dict(
                expectation_gain=round(statistics.mean(observed), 5),
                paired_cluster_bootstrap_95=np.quantile(means[valid], [.025, .975]).round(5).tolist(),
                better=int(sum(x > 0 for x in observed)), equal=observed.count(0.0),
                worse=int(sum(x < 0 for x in observed)),
                wac_gained=gained, wac_lost=lost, wac_paired_exact_p=round(binomial, 5))
    return output


def grade(args):
    corpus = json.loads(args.manifest.read_text())
    choices = [json.loads(path.read_text()) for path in args.choices]
    if any(x["manifest_sha256"] != sha(args.manifest) for x in choices):
        raise ValueError("search results must use the same frozen manifest")
    names = [x["name"] for x in choices]
    if len(set(names)) != len(names):
        raise ValueError("duplicate player names")
    physical = [bool(x.get("measured_work")) for x in choices]
    clock_sources = {x.get("clock_witnesses_sha256") for x in choices}
    if len(clock_sources) != 1:
        raise ValueError("compare the two reversible-clock modes in separate receipts")
    if any(physical) and not all(physical):
        raise ValueError("compare matched physical work and equal-node samples in separate receipts")
    records = []
    binary = sha(args.stockfish)
    anchors = {}
    for prior_path in args.reference_grades:
        prior = json.loads(prior_path.read_text())
        if prior["manifest_sha256"] != sha(args.manifest) or prior["stockfish_sha256"] != binary:
            raise ValueError("prior references must use the identical panel and Stockfish binary")
        for row in prior["records"]:
            moves = anchors.setdefault(row["id"], set())
            moves.add(row["referee_best"])
            moves.update(row.get("reference_moves", ()))
            moves.update(value["move"] for value in row["engines"].values())
    with contextlib.ExitStack() as stack:
        sf = stack.enter_context(chess.engine.SimpleEngine.popen_uci(str(args.stockfish.resolve()), timeout=180))
        version = sf.id.get("name")
        if version != "Stockfish 17.1":
            raise ValueError(f"expected Stockfish 17.1: {version}")
        networks = {key: sf.options[key].default for key in ("EvalFile", "EvalFileSmall")}
        sf.configure({"Threads": 1, "Hash": 16, "Skill Level": 20, "UCI_LimitStrength": False,
                      "UCI_ShowWDL": True, "SyzygyProbeLimit": 0})
        db = stack.enter_context(contextlib.closing(sqlite3.connect(args.cache)))
        referee = Referee(sf, binary, db)
        tables = stack.enter_context(chess.syzygy.open_tablebase(str(args.syzygy))) if args.syzygy else None
        for pos in corpus["rows"]:
            board = chess.Board(pos["fen"])
            caps = ("s3",) if all(physical) else (LEGACY_CAPS if pos["group"] == "legacy" else CAPS)
            proposed = {x["positions"][f"{pos['id']}:{cap}"]["move"] for x in choices for cap in caps}
            proposed.update(pos.get("accepted", ()))
            proposed.update(anchors.get(pos["id"], ()))
            initial = restricted_grades(referee, board, proposed, GRADE_NODES)
            distinct_mates = len({mate_class(x) for x in initial.values()}) > 1
            cp = [x["cp"] for x in initial.values() if x["cp"] is not None]
            large_gap = cp and max(cp) - min(cp) >= 300
            confirm = bool(distinct_mates or large_gap or pos["group"] == "legacy")
            grades = restricted_grades(referee, board, initial, CONFIRM_NODES) if confirm else initial
            best = max(grades.values(), key=grade_order)
            # SF WDL is a separately reported expected-score metric. Use the
            # highest restricted WDL in the shared candidate/reference pool.
            expected = max(x["expectation"] for x in grades.values())
            exact = table_outcomes(board, tables)
            full_exact = len(exact) == board.legal_moves.count()
            for cap in caps:
                engines = {}
                for player in choices:
                    move = player["positions"][f"{pos['id']}:{cap}"]["move"]
                    outcome = grades[move]
                    engines[player["name"]] = dict(move=move, cp=outcome["cp"], mate=outcome["mate"],
                        accepted=move in pos["accepted"] if "accepted" in pos else None,
                        cp_loss=best["cp"] - outcome["cp"] if best["cp"] is not None and outcome["cp"] is not None else None,
                        wdl_loss=expected - outcome["expectation"], exact_wdl=exact.get(move),
                        exact_loss=max(exact.values()) - exact[move] if full_exact else None,
                        permits_mate=confirm and mate_class(best) >= 0 and mate_class(outcome) < 0,
                        misses_mate=confirm and mate_class(best) > 0 and mate_class(outcome) <= 0)
                records.append(dict(id=pos["id"], group=pos["group"],
                                    cluster=f"game-{pos['game']}" if "game" in pos else pos["id"],
                                    cap=cap, confirmed=confirm,
                                    reference_moves=sorted(grades),
                                    referee_best=best["move"], referee_cp=best["cp"],
                                    referee_mate=best["mate"], engines=engines))
    summaries = {}
    sections = ["blind", "wac", "hint", "legacy"] + sorted({
        row["group"] for row in corpus["rows"] if row["group"] not in ("wac", "legacy")})
    for name in names:
        for cap in sorted({r["cap"] for r in records}):
            for group in sections:
                selected = [r["engines"][name] for r in records if r["cap"] == cap and
                            (r["group"] == group or group == "blind" and r["group"] != "legacy" or
                             group == "hint" and r["group"] not in ("legacy", "wac"))]
                if selected:
                    summaries[f"{name}:{cap}:{group}"] = section_summary(selected)
    save(args.output, dict(manifest_sha256=sha(args.manifest), stockfish_sha256=binary,
        sf_version=version, sf_threads=1, sf_hash_mib=16,
        reference_grades_sha256=sha(args.reference_grades[0]) if args.reference_grades else None,
        all_reference_grade_hashes=[sha(path) for path in args.reference_grades],
        clock_witnesses_sha256=clock_sources.pop(),
        sf_evaluation_files=networks,
        ordinary_root_nodes=GRADE_NODES, confirmation_root_nodes=CONFIRM_NODES,
        engines={x["name"]: x["executable_sha256"] for x in choices},
        physical_models={x["name"]: x["measured_work"] for x in choices if x.get("measured_work")},
        summaries=summaries,
        differences=differences(records, names), records=records))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    choose = commands.add_parser("select")
    choose.add_argument("--wac", type=Path, required=True)
    choose.add_argument("--hint-jsonl", type=Path, help="existing complete Hint run, or regenerate")
    choose.add_argument("--output", type=Path, required=True)
    clock = commands.add_parser("clocks", help="construct legal UCI histories for known-clock replay")
    clock.add_argument("--manifest", type=Path, required=True)
    clock.add_argument("--hint-jsonl", type=Path)
    clock.add_argument("--output", type=Path, required=True)
    search = commands.add_parser("play")
    search.add_argument("--name", required=True)
    search.add_argument("--engine", type=Path, required=True)
    search.add_argument("--s3-model", type=Path, help="use validated physical level-11 work for this executable")
    search.add_argument("--clocks", type=Path, help="clock-witness input for the original, unmodified UCI binary")
    search.add_argument("--imported-control", type=Path, help="matching naked-FEN play output for seed validation")
    search.add_argument("--manifest", type=Path, required=True)
    search.add_argument("--output", type=Path, required=True)
    referee = commands.add_parser("grade")
    referee.add_argument("--stockfish", type=Path, required=True)
    referee.add_argument("--manifest", type=Path, required=True)
    referee.add_argument("--choices", type=Path, nargs="+", required=True)
    referee.add_argument("--reference-grades", type=Path, action="append", default=[],
                         help="retain the prior audit's known alternatives when grading new work limits")
    referee.add_argument("--cache", type=Path, required=True, help="temporary SQLite reference cache")
    referee.add_argument("--syzygy", type=Path, help="optional local standard WDL/DTZ tables")
    referee.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    {"select": select, "clocks": clocks, "play": play, "grade": grade}[args.command](args)


if __name__ == "__main__":
    main()
