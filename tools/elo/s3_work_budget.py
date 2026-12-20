"""Measured S3 work caps for host matches; this is a fixed-node model, not board Elo."""
import hashlib
import json
from pathlib import Path

NODE_CAPS = (0, 180000, 180000, 180000, 210000, 225000, 300000, 360000, 540000, 810000, 1200000, 1800000)
DEPTH_CAPS = (0, 3, 3, 4, 6, 7, 8, 9, 11, 12, 14, 16)
TIME_CAPS = (0, 900, 900, 900, 2000, 4000, 7000, 10000, 15000, 25000, 40000, 60000)
COMPLEX_CASES = (1, 2, 3, 6)
HISTORICAL_ROOTS = ("opening_Italian", "historical_1000_2_ply32", "historical_30000_2_ply32",
                    "check_escape", "promotion", "witness_later_queen_hint")
MAX_WORKSPACE_BYTES = 14 * 1024
STATIC_NOVICE_POLICY = "classic-static-novice-v2"
FAST_CLASSIC_POLICY = "classic-fast-deadlines-v3"
FAST_CLASSIC_30 = "classic-fast-deadlines-v3-30s"
QUICK_POLICIES = {"classic-quick-v2-30s": 29750, "classic-quick-v2-60s": 59750}
QUICK_NODE_CAPS = (0,) + (256,) * 2 + (4096,) * 8 + (1800000,)
QUICK_DEPTH_CAPS = (0,) + (1,) * 2 + (2,) * 8 + (16,)
PANEL_V2 = "litch.s3-panel.v2"
FAST_TIME_CAPS = tuple(t * 7 // 10 if 3 <= level <= 10 else t
                       for level, t in enumerate(TIME_CAPS))
COMPOSITE_RESULT = "PASS_COMPOSITE_WORK_CALIBRATION_GAME_PRESERVED"
NOVICE_NODE_CAPS = (0, 256, 4096) + NODE_CAPS[3:]
NOVICE_DEPTH_CAPS = (0, 1, 2) + DEPTH_CAPS[3:]

def profile_caps(receipt):
    policy = receipt.get("cpu_policy", "classic-v1")
    if policy in QUICK_POLICIES:
        return QUICK_NODE_CAPS, QUICK_DEPTH_CAPS
    if policy not in ("classic-v1", STATIC_NOVICE_POLICY, FAST_CLASSIC_POLICY, FAST_CLASSIC_30):
        raise ValueError("unknown CPU policy in S3 capture")
    return (NOVICE_NODE_CAPS, NOVICE_DEPTH_CAPS) if policy != "classic-v1" else (NODE_CAPS, DEPTH_CAPS)


def profile_times(receipt):
    profile_caps(receipt)  # Validate the CPU policy before selecting its time limits.
    policy = receipt.get("cpu_policy")
    if policy in QUICK_POLICIES:
        return (0,) + (100,) * 2 + (300,) * 8 + (QUICK_POLICIES[policy],)
    if policy == FAST_CLASSIC_30:
        return FAST_TIME_CAPS[:-1] + (29750,)
    return FAST_TIME_CAPS if policy == FAST_CLASSIC_POLICY else TIME_CAPS


# Production opening ramp, checked against actual UCI diagnostics on every move.
OPENING_PROFILES = ((0, 0, 0), (1, 1, 1), (2, 2, 2), (3, 3, 3),
                    (3, 3, 4), (3, 4, 5), (3, 4, 6), (3, 5, 7),
                    (3, 5, 8), (3, 6, 9), (3, 6, 10), (3, 7, 11))


class CalibrationInvalid(RuntimeError):
    def __init__(self, reason, evidence=None):
        super().__init__(reason)
        self.evidence = {"reason": reason, "diagnostic": evidence}


def file_sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_capture(path, panel=None):
    raw = Path(path).read_bytes()
    document = json.loads(raw)
    if panel is None:
        return document, hashlib.sha256(raw).hexdigest()
    if document.get("schema") != "litch.classic-strength.1.1.v1":
        raise ValueError("a named panel requires the 1.1 strength receipt")
    packed = document["physical"][panel]
    digest = hashlib.sha256(json.dumps(packed, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    metadata = dict(packed["capture"])
    profiles = {p["level"]: p for p in packed["requested_profiles"]}
    runs = []
    for values in packed["samples"]:
        if len(values) != len(packed["fields"]):
            raise ValueError("malformed position row in strength receipt")
        row = dict(zip(packed["fields"], values))
        case, level = row.pop("case"), row.pop("level")
        row.update(packed["accepted_final"], profiles={"requested": profiles[level]})
        runs.append(dict(packed["accepted_run"], case=case, level=level, final=row))
    metadata["runs"] = runs
    return metadata, digest


def measured_caps(receipt, level11_deadline_only=False):
    if not isinstance(receipt, dict) or receipt.get("result") not in ("PASS_FINITE_COMPUTE_CAPTURE_GAME_PRESERVED", COMPOSITE_RESULT):
        raise ValueError("S3 capture did not complete successfully")
    if receipt.get("result") == COMPOSITE_RESULT and receipt.get("cpu_policy") != STATIC_NOVICE_POLICY:
        raise ValueError("composite S3 calibration requires an explicit current CPU policy")
    node_caps, depth_caps = profile_caps(receipt)
    time_caps = profile_times(receipt)
    policy = receipt.get("cpu_policy")
    versioned = receipt.get("calibration_schema") == PANEL_V2
    scope = receipt.get("scope", "full")
    if scope not in ("full", "level11") or (not versioned and (
            scope != "full" or policy in QUICK_POLICIES or policy == FAST_CLASSIC_30)):
        raise ValueError("a scoped or quick-policy capture needs the versioned panel receipt")
    if versioned:
        digest = receipt.get("uci_sha256", "")
        if not (isinstance(digest, str) and len(digest) == 64 and all(c in "0123456789abcdef" for c in digest)
                and receipt.get("evaluation_backend") in ("handcrafted", "nnue") and receipt.get("search_policy")):
            raise ValueError("missing executable or engine configuration in S3 capture")
    levels = (11,) if scope == "level11" else range(1, 12)
    runs = receipt.get("runs", [])
    if len(runs) != 6 * len(levels) or {(j["case"], j["level"]) for j in runs} != {
            (c, l) for c in range(1, 7) for l in levels}:
        raise ValueError("S3 calibration requires all six positions at every declared level")
    for job in runs:
        level, final = job["level"], job["final"]
        if "name" in final and final["name"] != HISTORICAL_ROOTS[job["case"] - 1]:
            raise ValueError("S3 calibration uses a different benchmark position")
        profile = final["profiles"]["requested"]
        if job["result"] != "DONE" or not job.get("boot_continuity") or final["cancel"]:
            raise ValueError("S3 sample is incomplete or canceled")
        if (profile["level"], profile["node_ceiling"], profile["depth_ceiling"], profile["time_ceiling_ms"]) != (level, node_caps[level], depth_caps[level], time_caps[level]):
            raise ValueError("S3 sample uses another production profile")
        nodes = final["final_nodes"]
        if type(nodes) is not int or not 0 < nodes <= node_caps[level] or not final["final_nodes_valid"]:
            raise ValueError("S3 sample has no valid work count")
    if level11_deadline_only:
        timed = [job["final"]["final_nodes"] for job in runs if job["level"] == 11
                 and job["case"] in COMPLEX_CASES and job["final"].get("stop") == "deadline"]
        if not timed:
            raise ValueError("no complex Level 11 position reached the production deadline")
        return {"11": min(timed)}
    caps = {}
    for level in levels:
        panel = [j["final"] for j in runs if j["level"] == level and j["case"] in COMPLEX_CASES]
        static = level <= 10 if policy in QUICK_POLICIES else (
            policy in (STATIC_NOVICE_POLICY, FAST_CLASSIC_POLICY, FAST_CLASSIC_30) and level <= 2)
        if static:
            # A completed shallow horizon is not a throughput ceiling. Retain
            # its explicit production cap, reduced by any measured deadline.
            caps[str(level)] = min([node_caps[level]] +
                [f["final_nodes"] for f in panel if f.get("stop") == "deadline"])
        else:
            caps[str(level)] = min(f["final_nodes"] for f in panel)
    return caps


def write_model(receipt_path, binary, output, panel=None, level11_deadline_only=False):
    receipt, digest = read_capture(receipt_path, panel)
    if receipt.get("calibration_schema") == PANEL_V2 and receipt.get("uci_sha256") != file_sha(binary):
        raise ValueError("UCI executable differs from the independent board capture")
    model = {"schema": "litch.s3-fixed-work.v1", "receipt": str(Path(receipt_path).resolve()),
             "receipt_sha256": digest, "uci_sha256": file_sha(binary),
             "target": receipt["target"], "image": receipt["expected_image"],
             "cpu_policy": receipt.get("cpu_policy", "classic-v1"),
             "candidate": receipt["candidate"], "node_caps": measured_caps(receipt, level11_deadline_only),
             "method": "Full search uses the minimum observed nodes across cases 1,2,3,6. Static horizons retain their explicit caps, reduced by any complex-panel deadline observations. Work is assigned only to captured levels.",
             "limits": "Fixed-node host model. Position-dependent S3 cost varies; no universal board deadline or actual-board Elo claim."}
    if panel is not None:
        model["receipt_panel"] = panel
    if level11_deadline_only:
        model["level11_deadline_only"] = True
        model["method"] = "Sensitivity trial: minimum observed Level 11 work among cases 1,2,3,6 that stopped on their deadline."
    with Path(output).open("x") as stream:
        json.dump(model, stream, indent=2); stream.write("\n")
    return model


class S3WorkBudget:
    def __init__(self, path, level, binary):
        self.sha256 = file_sha(path)
        self.model = json.loads(Path(path).read_text())
        if not isinstance(self.model, dict) or self.model.get("schema") != "litch.s3-fixed-work.v1" or type(level) is not int or level not in range(1, 12):
            raise ValueError("invalid S3 work model or selected difficulty")
        receipt_path = self.model["receipt"]
        receipt, digest = read_capture(receipt_path, self.model.get("receipt_panel"))
        if digest != self.model["receipt_sha256"] or file_sha(binary) != self.model["uci_sha256"]:
            raise ValueError("S3 capture or UCI binary differs from the calibration")
        self.level11_deadline_only = self.model.get("level11_deadline_only", False)
        if type(self.level11_deadline_only) is not bool:
            raise ValueError("invalid Level 11 deadline-only selection")
        expected = measured_caps(receipt, self.level11_deadline_only)
        self.versioned = receipt.get("calibration_schema") == PANEL_V2
        self.evaluator = receipt.get("evaluation_backend")
        self.search_policy = receipt.get("search_policy")
        if self.versioned and receipt["uci_sha256"] != self.model["uci_sha256"]:
            raise ValueError("UCI executable differs from the independent board capture")
        if str(level) not in expected:
            raise ValueError("selected level has no physical calibration in this capture")
        if any(self.model.get(key) != receipt.get(source) for key, source in
               (("target", "target"), ("image", "expected_image"), ("candidate", "candidate"))):
            raise ValueError("S3 model provenance differs from its pinned capture")
        if self.model["node_caps"] != expected:
            raise ValueError("S3 node caps differ from the measured fixed-panel rule")
        self.node_caps, self.depth_caps = profile_caps(receipt)
        self.time_caps = profile_times(receipt)
        self.policy = receipt.get("cpu_policy", "classic-v1")
        if self.model.get("cpu_policy", self.policy) != self.policy:
            raise ValueError("S3 model CPU policy differs from its pinned capture")
        self.quick = self.policy in QUICK_POLICIES
        self.static_novice = self.policy in (STATIC_NOVICE_POLICY, FAST_CLASSIC_POLICY, FAST_CLASSIC_30)
        self.level, self.nodes = level, expected[str(level)]

    def validate(self, info, board=None, played_move=None, *, requested_nodes=None):
        if requested_nodes is None:
            requested_nodes = self.nodes
        if type(requested_nodes) is not int or not 0 < requested_nodes <= self.nodes:
            raise CalibrationInvalid("requested work exceeds the validated CPU profile")
        raw = info.get("string")
        try:
            sample = json.loads(raw)
        except (TypeError, ValueError):
            raise CalibrationInvalid("missing or malformed Litch CPU work diagnostic", raw)
        if not isinstance(sample, dict):
            raise CalibrationInvalid("malformed Litch CPU work diagnostic", raw)
        if self.versioned:
            # The frozen 1.0 executable predates these two diagnostic fields.
            if (sample.get("evaluation_backend", "handcrafted") != self.evaluator
                    or sample.get("search_policy", "classic-original") != self.search_policy):
                raise CalibrationInvalid("host evaluator/search differs from the captured configuration", sample)
        elif "evaluation_backend" in sample:
            raise CalibrationInvalid("this executable requires a matching versioned S3 capture", sample)
        for key in ("seed", "completed_root_depth"):
            if type(sample.get(key)) is not int or sample[key] < 0:
                raise CalibrationInvalid("missing or invalid CPU selector/search diagnostic", sample)
        if sample["seed"] > 0xffffffff or any(type(sample.get(k)) is not bool for k in
                                             ("novice_substitution", "preliminary_only")):
            raise CalibrationInvalid("missing or invalid CPU selector/search diagnostic", sample)
        if not isinstance(sample.get("searched_move"), str):
            raise CalibrationInvalid("missing searched CPU move", sample)
        source, root = sample.get("decision_source"), sample.get("root_kind")
        provenance_valid = (source, root) == (2, 5) if sample["completed_root_depth"] == 0 else (
            source == 0 and root in (2, 3) and sample["preliminary_only"] == (root == 2))
        if type(source) is not int or type(root) is not int or not provenance_valid:
            raise CalibrationInvalid("CPU decision provenance does not match its completed depth", sample)
        workspace = sample.get("workspace_bytes")
        if type(workspace) is not int or not 0 < workspace <= MAX_WORKSPACE_BYTES:
            raise CalibrationInvalid("CPU workspace exceeds the no-PSRAM search budget", sample)
        if board is not None:
            import chess
            try:
                searched_move = chess.Move.from_uci(sample["searched_move"])
            except ValueError:
                raise CalibrationInvalid("malformed searched CPU move", sample)
            if searched_move not in board.legal_moves:
                raise CalibrationInvalid("searched CPU move is illegal at the requested position", sample)
            canonical_history = board.root().fen() == chess.STARTING_FEN
            clock = 0 if canonical_history else 65535
            replay = board.root()
            for move in board.move_stack:
                if replay.is_capture(move) or replay.piece_type_at(move.from_square) == chess.PAWN:
                    clock = 0
                elif clock != 65535:
                    clock += 1
                replay.push(move)
            book_history = canonical_history and len(board.move_stack) <= 16 and not any(
                move.promotion for move in board.move_stack)
            history = {"reversible_halfmoves": clock, "opening_history": book_history,
                       "opening_plies": len(board.move_stack) if book_history else 0}
            if any(type(sample.get(k)) is not type(v) or sample.get(k) != v for k, v in history.items()):
                raise CalibrationInvalid("CPU game knowledge differs from retained production history", sample)
        profile = sample.get("profile_level")
        if type(profile) is not int or profile not in range(1, self.level + 1):
            raise CalibrationInvalid("invalid effective CPU profile", sample)
        if board is not None:
            import chess
            opening_turn = min(len(board.move_stack) // 2, 2) if board.root().fen() == chess.STARTING_FEN else 2
            if profile != (self.level if self.quick else OPENING_PROFILES[self.level][opening_turn]):
                raise CalibrationInvalid("opening ramp differs from the production CPU policy", sample)
        if self.static_novice or self.quick:
            static_leaf = profile <= (10 if self.quick else 2)
            if not (self.quick and static_leaf) and sample["novice_substitution"]:
                raise CalibrationInvalid("current CPU policy deliberately substituted a move", sample)
            if sample.get("static_leaf_only") is not static_leaf or (
                    static_leaf and sample["completed_root_depth"] != 0 and
                    (root != 2 or sample["completed_root_depth"] != self.depth_caps[profile])):
                raise CalibrationInvalid("CPU static novice horizon differs from the measured policy", sample)
        if self.quick and played_move is not None:
            substituted = played_move.uci() != sample["searched_move"]
            expected_source = "novice" if substituted else {0: "search", 1: "book", 2: "seed"}[source]
            if (sample["novice_substitution"] != substituted or sample.get("played_source") != expected_source
                    or (substituted and sample.get("best_score_valid") is not False)):
                raise CalibrationInvalid("played CPU move/score provenance differs from search evidence", sample)
        cap = min(requested_nodes, self.node_caps[profile])
        expected = {"cpu_sample": True, "cpu_policy": True, "selected_level": self.level,
                    "max_nodes": cap, "max_depth": self.depth_caps[profile], "first_root_node_reserve": min(16384, cap),
                    "max_think_ms": self.time_caps[self.level], "policy_rejected": False}
        if self.quick or self.policy in (FAST_CLASSIC_POLICY, FAST_CLASSIC_30):
            expected["cpu_policy_id"] = self.policy
        if any(type(sample.get(k)) is not type(v) or sample.get(k) != v for k, v in expected.items()):
            raise CalibrationInvalid("CPU policy or effective limits differ from the calibrated request", sample)
        nodes = sample.get("nodes")
        if type(nodes) is not int or not 0 <= nodes <= cap:
            raise CalibrationInvalid("search exceeded the measured S3 work cap", sample)
        return {"calibration_sha256": self.sha256, "selected_level": self.level,
                "requested_nodes": requested_nodes, "effective_node_cap": cap, "observed_nodes": nodes,
                "model": "S3-calibrated fixed-node host model"}


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", required=True)
    parser.add_argument("--panel", help="Named physical panel in classic_strength_1_1.json")
    parser.add_argument("--level11-deadline-only", action="store_true",
                        help="Sensitivity comparison using only deadline-stopped complex Level 11 positions")
    parser.add_argument("--uci", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(write_model(args.receipt, args.uci, args.output, args.panel, args.level11_deadline_only)))
    except (KeyError, ValueError, OSError) as error:
        parser.error(str(error))
