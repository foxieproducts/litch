"""Compare a cold S3 Hint at five seconds or finite L11 CPU at nine seconds to a frozen UCI."""

import argparse
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.dev.rom_flash import inspect_firmware_image
from tools.elo.replay_s3_panel import CLOCK_WITNESSES
from tools.elo.s3_work_budget import HISTORICAL_ROOTS, file_sha

CLOCKS = (4, 0, 1, 0, 0, 1)
ROOT_KIND = ("Unavailable", "Book", "ClassicPreliminary", "ClassicFull", "DuckCompound", "Seed")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def query_uci(uci, position, seed, work):
    commands = ["uci", "ucinewgame", "setoption name Difficulty value 11",
                "setoption name LitchCpuPolicy value true", f"setoption name Seed value {seed}",
                position, f"go nodes {work}", "quit"]
    result = subprocess.run([str(uci)], input="\n".join(commands) + "\n", capture_output=True,
                            text=True, timeout=90, check=True)
    samples = [json.loads(s.removeprefix("info string ")) for s in result.stdout.splitlines()
               if s.startswith("info string {")]
    moves = [s.split()[1] for s in result.stdout.splitlines() if s.startswith("bestmove ")]
    require(len(samples) == len(moves) == 1, "missing or duplicate UCI result")
    return samples[0], moves[0]


def play(uci, case, work, hint):
    fen, moves, seed = CLOCK_WITNESSES[case - 1]
    data, played = query_uci(uci, f"position fen {fen} moves {moves}", 1 if hint else seed, work)
    require(data["evaluation_backend"] == "nnue" and data["search_policy"] == "esp32-rust-search-mate-threat-v1"
            and data["seed"] == (1 if hint else 5) and data["reversible_halfmoves"] == CLOCKS[case - 1]
            and not data["opening_history"] and data["opening_plies"] == 0
            and data["search_started"], f"wrong UCI root, history or policy for case {case}")
    return data, played


def hardware_root(value):
    return {"move": value["move"], "kind": value["kind"], "source": value["source"], "depth": value["depth"],
            "score": value["score"], "score_valid": bool(value["score_valid"]), "nodes": value["completed_nodes"]}


def host_root(data, name):
    return {"move": data[name + "_move"], "kind": ROOT_KIND[data[name + "_root_kind"]],
            "source": "Search", "depth": data[name + "_depth"], "score": data[name + "_score"],
            "score_valid": data[name + "_score_valid"], "nodes": data[name + "_root_nodes"]}


def compare(observed, replayed):
    return {k: {"physical": observed[k], "host": replayed[k]} for k in observed if observed[k] != replayed[k]}


def replay_hint(uci, entry):
    case, cutoff, final = entry["case"], entry["cutoff"], entry["final"]
    before, after = cutoff["before_nodes"], cutoff["after_nodes"]
    early = cutoff["after_ms"] == 0
    require(0 < cutoff["before_ms"] <= 5000 and before > 0 and cutoff["legal"] > 0
            and final["profiles"]["requested"]["node_ceiling"] == 0, f"missing live Hint work {case}")
    if early:
        require(final["state"] == "done" and final["final_ms"] <= 5000 and final["final_nodes"] == before,
                f"unproven early Hint completion {case}")
        after = before
    else:
        require(cutoff["after_ms"] > 5000 and 0 <= after - before <= 64 and final["final_ms"] >= 5200,
                f"invalid five-second work bracket {case}")
    marks = {k: hardware_root(cutoff[k]) for k in ("first", "published", "consumed", "completed")}
    for name, mark in marks.items():
        require(mark["score_valid"] and mark["source"] == "Search" and mark["depth"] >= 1
                and not cutoff[name]["replay"] and cutoff[name]["age_ms"] <= 5000 and mark["nodes"] <= before,
                f"invalid as-of {name} mark for case {case}")
    require(500 <= cutoff["first"]["age_ms"], f"publication escaped the release hold on {case}")

    def endpoint(cap):
        data, best = play(uci, case, cap, True)
        require(data["hint_sample"] and data["hint_policy"] == "cold-classic-hint-5s-v1" and data["cold"]
                and data["continuous"] and data["sample_ms"] == 5000 and data["max_think_ms"] == 90000
                and data["min_calculation_ms"] == 500 and data["max_nodes"] == data["max_depth"] == 0
                and data["requested_nodes"] == data["nodes"] == cap and data["preflight"]
                and not data["invalid_publication"] and data["final_nodes"] >= cap
                and data["final_nodes"] - cap <= 64 and data["played_source"] == "search"
                and data["best_score_valid"] and data["displayable_move"] == best
                and data["displayable_squares"] == best[:4], f"wrong snapshot replay on {case} at work {cap}")
        side = {"w": "white", "b": "black"}[final["perspective"]]
        require(data["published_perspective"] == data["completed_perspective"] == side,
                f"score perspective differs for case {case}")
        published = host_root(data, "published")
        completed = host_root(data, "completed")
        return {"work": cap, "host_final_including_unwind": data["final_nodes"],
                "host_stack_limited_including_unwind": data["stack_limited_nodes"], "played": best,
                "displayable_squares": data["displayable_squares"], "published": published, "completed": completed,
                "published_differences": compare(marks["published"], published),
                "scored_differences": compare(marks["completed"], completed),
                "stable_sink_differences": compare(marks["consumed"], published),
                "stable_squares_match": marks["consumed"]["move"][:4] == data["displayable_squares"]}

    low = endpoint(before)
    high = low if after == before else endpoint(after)
    exact = lambda r: (r["stable_squares_match"] and not any(r[k] for k in
                       ("published_differences", "scored_differences", "stable_sink_differences")))
    return {"case": case, "name": final["name"], "clock": cutoff["clock"], "preflight_ms": final["preflight_ms"],
            "poll_ms": final["poll_ms"], "first_publication_ms": cutoff["first"]["age_ms"],
            "last_consumed_ms": cutoff["consumed"]["age_ms"], "last_scored_ms": cutoff["completed"]["age_ms"],
            "before_ms": cutoff["before_ms"], "after_ms": cutoff["after_ms"] or None, "lower_nodes": before,
            "upper_nodes": after, "exhausted_before_clock": early, "worker_final_ms": final["final_ms"],
            "worker_final_nodes": final["final_nodes"], "s3_stack_limited_including_unwind": int(final["stack_limited_nodes"]),
            "first_physical_publication": marks["first"], "physical_eligible_publication": marks["published"],
            "physical_consumed_stable_fixture": marks["consumed"], "physical_latest_scored": marks["completed"],
            "lower": low, "upper": high, "lower_matches": exact(low), "entire_work_bracket_matches": exact(low) and exact(high)}


def replay_cpu(uci, entry):
    case, cutoff, final = entry["case"], entry["cutoff"], entry["final"]
    cap = final["final_nodes"]
    data, best = play(uci, case, cap, False)
    require(data["cpu_sample"] and data["cpu_policy"] and data["cpu_policy_id"] == "classic-quick-v2-60s"
            and data["selected_level"] == data["profile_level"] == 11 and data["max_nodes"] == data["nodes"] == cap
            and not data["policy_rejected"], f"wrong finite CPU profile {case}")
    require(final["latest_move"] == final["completed_move"] and data["played_source"] == "search"
            and not data["novice_substitution"], f"CPU9 failed to retain the scored top move for case {case}")
    physical = {"computed_move": final["final_compute_move"], "completed_move": final["completed_move"],
                "played": cutoff["played_move"], "kind": final["root"], "score": final["score"],
                "score_valid": final["score_valid"], "depth": final["completed_depth"],
                "stack_limited_nodes": int(final["stack_limited_nodes"]), "work": cap}
    host = {"computed_move": data["searched_move"], "completed_move": data["searched_move"], "played": best,
            "kind": ROOT_KIND[data["root_kind"]], "score": data["best_score"], "score_valid": data["best_score_valid"],
            "depth": data["completed_root_depth"], "stack_limited_nodes": data["stack_limited_nodes"], "work": data["nodes"]}
    return {"case": case, "name": final["name"], "clock": cutoff["clock"], "preflight_ms": final["preflight_ms"],
            "poll_ms": final["poll_ms"], "request_ms": final["request_ms"], "worker_final_ms": final["final_ms"],
            "quiescent_ms": final["quiescent_ms"], "stop": final["stop"], "work": cap, "physical": physical,
            "host": host, "differences": compare(physical, host)}


def qualify(capture, uci, image_path):
    doc = json.loads(capture.read_text())
    mode = doc["mode"]
    hint = mode == "hint5"
    limit = 5000 if hint else 9000
    image = inspect_firmware_image(image_path)
    require(doc["schema"] == "litch.s3-short.v1" and doc["verified"] and mode in ("hint5", "cpu9")
            and doc["seed"] == (1 if hint else 5) and doc["cold"] and doc["book_prefix"] == "absent"
            and doc["request_boundary_ms"] == limit and doc["kernel"] == "s3-pie"
            and doc["search_policy"] == "esp32-rust-search-mate-threat-v1" and not doc["real_game_input"],
            "capture is incomplete or from a different search contract")
    require(doc["host_sha256"] == file_sha(uci) and image.chip_id == 9
            and doc["source_image"]["image_sha256"] == image.image_sha256
            and doc["source_image"]["sha256"] == image.sha256,
            "capture, supplied image and supplied tournament player are not bound to each other")
    entries = sorted(doc["rows"], key=lambda r: r["case"])
    require([r["case"] for r in entries] == list(range(1, 7)), "need one physical row per historical root")
    rows = []
    for entry in entries:
        case, final, cutoff = entry["case"], entry["final"], entry["cutoff"]
        require(cutoff["clock"] == CLOCKS[case - 1] and final["name"] == HISTORICAL_ROOTS[case - 1]
                and case == final["case"] == cutoff["case"] and final["level"] == 11
                and final["request"] == cutoff["request"] and final["request_ms"] == cutoff["started"]
                and cutoff["mode"] == (2 if hint else 3) and not final["cancel"]
                and final["pie_core0"] == "ready" and final["final_nodes_valid"]
                and final["profiles"]["requested"]["time_ceiling_ms"] == (90000 if hint else 9000)
                and entry["game_before"] == entry["game_after"], f"invalid physical row {case}")
        rows.append((replay_hint if hint else replay_cpu)(uci, entry))
    comparable = [r for r in rows if r["case"] in (1, 2, 3, 6)]
    exact = sum(r["lower_matches"] if hint else not r["differences"] for r in rows)
    return {"schema": "litch.short-horizon-replay.v1", "mode": mode, "physical_capture_sha256": file_sha(capture),
            "image_sha256": image.image_sha256, "image_file_sha256": image.sha256, "uci_sha256": file_sha(uci),
            "instrumentation_sha256": doc["instrumentation_sha256"], "hardware": doc["hardware"],
            "firmware": doc["firmware"], "engine": doc["engine"], "physical_row_count": len(rows),
            "exact_observed": exact, "entire_bracket_exact": sum(r["entire_work_bracket_matches"] for r in rows) if hint else None,
            "work_floor_cases": [r["case"] for r in comparable],
            "work_floor_nodes": min(r["lower_nodes"] if hint else r["work"] for r in comparable),
            "hardware_display_scope": "isolated stable-idle fixture mailbox" if hint else "isolated legal CPU selection",
            "rows": rows}



def replay_real_hint(uci, image_digest, live_path, saved_path, gatt_path):
    live = json.loads(live_path.read_text())
    saved = json.loads(saved_path.read_text())
    cutoff = live["cutoff"]
    require(live["boot"][0] == image_digest and cutoff["mode"] == 1 and cutoff["case"] == 0
            and cutoff["before_ms"] <= 5000 < cutoff["after_ms"], "live window or image differs")
    raw_moves = bytes.fromhex(saved["GAME_UNDO_HISTORY"])
    require(len(raw_moves) % 7 == 0 and saved["GAME_HISTORY_V1"][3] == len(raw_moves) // 7
            and saved["GAME_UNDO_BASE_FEN"] ==
            "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", "incomplete saved history")

    def square(n):
        require(0 <= n < 64, "invalid saved or displayed square")
        return chr(ord("a") + n % 8) + str(8 - n // 8)

    moves = []
    for i in range(0, len(raw_moves), 7):
        promotion, source, target = raw_moves[i + 4:i + 7]
        suffix = chr(promotion).lower() if promotion else ""
        require(suffix in ("", "n", "b", "r", "q"), "invalid saved promotion")
        moves.append(square(source) + square(target) + suffix)
    position = "position startpos moves " + " ".join(moves)
    consumed = hardware_root(cutoff["consumed"])
    rows = []
    for cap in (cutoff["before_nodes"], cutoff["after_nodes"]):
        data, played = query_uci(uci, position, 1, cap)
        require(data["hint_sample"] and data["cold"] and data["continuous"] and data["seed"] == 1
                and data["requested_nodes"] == data["nodes"] == cap
                and data["reversible_halfmoves"] == cutoff["clock"] and not data["opening_history"],
                "saved history did not reproduce the observed live clock and opening knowledge")
        published, completed = host_root(data, "published"), host_root(data, "completed")
        require(published == hardware_root(cutoff["published"]) == consumed
                and completed == hardware_root(cutoff["completed"]) and played == consumed["move"]
                and data["displayable_squares"] == played[:4], "real Hint root or display parity failed")
        rows.append({"work": cap, "played": played, "published": published, "completed": completed})
    lines = gatt_path.read_text().splitlines()
    home = [json.loads(line[len("HOME "):]) for line in lines if line.startswith("HOME ")]
    require(any(line == "durable owner proof received" for line in lines), "missing real device admission")
    thinking = next(r for r in home if r["assistance"] == "thinking")
    cutoff_us = thinking["wall_us"] + 5000000
    eligible = [r for r in home if thinking["wall_us"] <= r["wall_us"] <= cutoff_us]
    require(any(r["wall_us"] > cutoff_us for r in home)
            and all(b["seq"] == a["seq"] + 1 for a, b in zip(home, home[1:])), "incomplete actual Home interval")
    shown = eligible[-1]
    show_squares = "".join(square(n) for n in shown["hint"])
    require(show_squares == consumed["move"][:4] and shown["coaching"] and shown["action"] == "idle"
            and shown["fen"].split()[:4] == saved["GAME_FEN"].split()[:4],
            "actual admitted Home did not display the consumed move's squares")
    return {"scope": "real saved game, actual coaching Home notification", "known_clock": cutoff["clock"],
            "retained_plies": len(moves), "first_publication_ms": cutoff["first"]["age_ms"],
            "last_consumed_ms": cutoff["consumed"]["age_ms"], "physical_consumed": consumed,
            "actual_home_squares": show_squares, "home_sequence_at_sample": shown["seq"],
            "before_ms": cutoff["before_ms"], "after_ms": cutoff["after_ms"], "endpoints": rows,
            "live_sha256": file_sha(live_path), "saved_sha256": file_sha(saved_path), "gatt_sha256": file_sha(gatt_path)}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture", type=Path, required=True)
    parser.add_argument("--uci", type=Path, required=True)
    parser.add_argument("--image", type=Path, required=True, help="instrumented app binary used for the physical rows")
    parser.add_argument("--output", type=Path, required=True, help="fresh temporary qualification result")
    parser.add_argument("--instrumentation", type=Path, help="verify the exact diagnostic source patch recorded in the capture")
    parser.add_argument("--live", type=Path, help="genuine manual five-second Hint capture on the same device image")
    parser.add_argument("--saved-game", type=Path, help="corresponding raw saved game with retained undo history")
    parser.add_argument("--home-gatt", type=Path, help="corresponding admitted Home notification trace")
    args = parser.parse_args()
    if any((args.live, args.saved_game, args.home_gatt)) and not all((args.live, args.saved_game, args.home_gatt)):
        parser.error("--live, --saved-game and --home-gatt must be supplied together")
    result = qualify(args.capture, args.uci.resolve(strict=True), args.image)
    if args.instrumentation:
        require(file_sha(args.instrumentation) == result["instrumentation_sha256"], "instrumentation source mismatch")
    if args.live:
        require(result["mode"] == "hint5", "a real Hint witness requires a Hint capture and UCI")
        result["real_saved_game"] = replay_real_hint(args.uci, result["image_sha256"], args.live,
                                                     args.saved_game, args.home_gatt)
    with args.output.open("x") as stream:
        json.dump(result, stream, indent=2)
        stream.write("\n")
    print(f"{result['mode']}: {result['exact_observed']}/6 physical observations reproduced; "
          f"four-root minimum work {result['work_floor_nodes']}; bracket exact {result['entire_bracket_exact']}")
    if result["exact_observed"] != 6:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
