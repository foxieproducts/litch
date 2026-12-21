#!/usr/bin/env python3
"""Build, review, publish and promote official Beta firmware without local uploads."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time

import firmware_workflow as workflow
from firmware_publication import PublicationError, check_previous, public_read


ROOT = workflow.ROOT
CANDIDATE_SCHEMA = 1
PROMOTION_SCHEMA = 1
HANDOFF_LIMIT = 16_384
WORKFLOW_PATH = ".github/workflows/firmware_candidate.yml"
MANIFESTS = {"beta": "manifest_beta.json", "stable": "manifest.json"}
LOCAL_VALIDATION_REF = re.compile(r"local-checks:([0-9a-f]{40})\Z")
PUBLIC_VALIDATION_REF = re.compile(
    r"https://github\.com/foxieproducts/litch/(?:actions/runs|pull|issues)/[1-9][0-9]*\Z")


def _unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise PublicationError("Handoff JSON contains a duplicate field.")
        result[key] = value
    return result


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _read_json(path: Path) -> dict:
    if path.is_symlink() or not path.is_file() or path.stat().st_size > HANDOFF_LIMIT:
        raise PublicationError("Handoff must be a regular file no larger than 16 KiB.")
    try:
        value = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_object)
    except (UnicodeError, json.JSONDecodeError) as error:
        raise PublicationError("Handoff must be valid UTF-8 JSON.") from error
    if not isinstance(value, dict):
        raise PublicationError("Handoff must contain one JSON object.")
    return value


def _temp_output(path: Path) -> Path:
    parent = path.parent.expanduser().resolve(strict=True)
    resolved = parent / path.name
    allowed_roots = {Path(tempfile.gettempdir()).resolve(), Path("/private/tmp").resolve()}
    if not any(resolved.is_relative_to(root) for root in allowed_roots):
        raise PublicationError("Choose a new handoff path inside the system temporary directory.")
    if path.is_symlink() or path.exists():
        raise PublicationError("Handoff output already exists; choose a new temporary path.")
    if not path.name or path.name in (".", ".."):
        raise PublicationError("Handoff output needs a filename.")
    return resolved


def _write_handoff(path: Path, data: dict) -> None:
    destination = _temp_output(path)
    encoded = (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8")
    if len(encoded) > HANDOFF_LIMIT:
        raise PublicationError("Generated handoff exceeds its size limit.")
    descriptor = os.open(destination, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as output:
        output.write(encoded)


def _candidate_record(value: dict) -> dict:
    expected = {"schema_version", "state", "repository", "version", "source_sha",
                "candidate_run_id", "candidate_run_attempt", "receipt_sha256"}
    if set(value) != expected or value.get("schema_version") != CANDIDATE_SCHEMA or value.get("state") != "candidate":
        raise PublicationError("Invalid candidate handoff fields.")
    if value["repository"] != workflow.REPO:
        raise PublicationError("Candidate handoff names a different repository.")
    candidate = workflow.candidate
    if (not candidate.release_identity.VERSION.fullmatch(value["version"])
            or not candidate.SOURCE_PATTERN.fullmatch(value["source_sha"])
            or not workflow.NUMBER.fullmatch(value["candidate_run_id"])
            or not workflow.NUMBER.fullmatch(value["candidate_run_attempt"])
            or not candidate.artifact.SHA256_PATTERN.fullmatch(value["receipt_sha256"])):
        raise PublicationError("Candidate handoff has an invalid source, run, version or receipt.")
    return value


def _promotion_record(value: dict, channel: str | None = None) -> dict:
    expected = {"schema_version", "state", "repository", "version", "operation", "channel",
                "source_sha", "candidate_run_id", "candidate_run_attempt", "receipt_sha256",
                "notes_sha256", "previous_manifest_sha256"}
    if set(value) != expected or value.get("schema_version") != PROMOTION_SCHEMA or value.get("state") != "promotion":
        raise PublicationError("Invalid promotion handoff fields.")
    if value["repository"] != workflow.REPO or value["operation"] != "promote":
        raise PublicationError("Promotion handoff has the wrong repository or operation.")
    if value["channel"] not in ("beta", "stable") or (channel and value["channel"] != channel):
        raise PublicationError("Promotion handoff channel does not match the selected command.")
    candidate = workflow.candidate
    if (not candidate.release_identity.VERSION.fullmatch(value["version"])
            or not candidate.SOURCE_PATTERN.fullmatch(value["source_sha"])
            or not workflow.NUMBER.fullmatch(value["candidate_run_id"])
            or not workflow.NUMBER.fullmatch(value["candidate_run_attempt"])
            or any(not candidate.artifact.SHA256_PATTERN.fullmatch(value[key])
                   for key in ("receipt_sha256", "notes_sha256", "previous_manifest_sha256"))):
        raise PublicationError("Promotion handoff has an invalid source, run or digest.")
    return value


def _candidate_from_promotion(value: dict) -> dict:
    return _candidate_record({
        "schema_version": CANDIDATE_SCHEMA, "state": "candidate", "repository": value["repository"],
        "version": value["version"], "source_sha": value["source_sha"],
        "candidate_run_id": value["candidate_run_id"],
        "candidate_run_attempt": value["candidate_run_attempt"],
        "receipt_sha256": value["receipt_sha256"],
    })


def _current_source() -> tuple[str, str]:
    source = workflow.candidate.git(ROOT, "rev-parse", "HEAD").decode().strip()
    workflow.candidate.check_source(ROOT, source)
    version = workflow.candidate.source_firmware_version(ROOT, source)
    return source, version


def _validate_validation_ref(ref: str, source: str) -> None:
    local = LOCAL_VALIDATION_REF.fullmatch(ref)
    if not (local and local.group(1) == source) and not PUBLIC_VALIDATION_REF.fullmatch(ref):
        raise PublicationError("Use local-checks:<full-source-sha> or a public Litch GitHub Actions, pull-request or issue URL.")
    workflow.candidate.validate_evidence_ref(ref)


def _read_run(run_id: str, attempt: str | None = None) -> dict:
    if (not workflow.NUMBER.fullmatch(run_id)
            or (attempt is not None and not workflow.NUMBER.fullmatch(attempt))):
        raise PublicationError("Use the positive run ID printed by the original build command.")
    endpoint = f"actions/runs/{run_id}"
    if attempt:
        endpoint += f"/attempts/{attempt}"
    try:
        run = json.loads(workflow.gh("api", f"repos/{workflow.REPO}/{endpoint}"))
    except Exception as error:
        raise PublicationError("Could not read the original GitHub build run. No new run was started.") from error
    if not isinstance(run, dict):
        raise PublicationError("GitHub returned an invalid build run record.")
    return run


def _jobs(run_id: str, attempt: str, source: str) -> None:
    try:
        response = json.loads(workflow.gh(
            "api", f"repos/{workflow.REPO}/actions/runs/{run_id}/attempts/{attempt}/jobs?per_page=100"))
    except Exception as error:
        raise PublicationError("Could not confirm the candidate job from its original run.") from error
    jobs = response.get("jobs", []) if isinstance(response, dict) else []
    candidates = [job for job in jobs if isinstance(job, dict) and job.get("name") == "candidate"]
    if (len(candidates) != 1 or candidates[0].get("status") != "completed"
            or candidates[0].get("conclusion") != "success"
            or candidates[0].get("head_sha") != source
            or candidates[0].get("run_id") != int(run_id)):
        raise PublicationError("The original run has no successful candidate build job.")


def _dispatch(inputs: dict, description: str) -> str:
    try:
        return workflow.dispatch(inputs)
    except Exception as error:
        raise PublicationError(
            f"The {description} dispatch was not confirmed. Inspect Actions before retrying; no second dispatch was sent."
        ) from error


def _admit_run_identity(run: dict, run_id: str, source: str, attempt: str | None = None) -> str:
    actual_attempt = run.get("run_attempt")
    if type(actual_attempt) is not int or actual_attempt < 1:
        raise PublicationError("The original build run has no valid attempt number.")
    attempt_text = str(actual_attempt)
    expected = {"id": int(run_id), "event": "workflow_dispatch", "head_sha": source,
                "head_branch": "main", "run_attempt": actual_attempt}
    if attempt and attempt_text != attempt:
        raise PublicationError("Run attempt changed; recover from the successful attempt shown in Actions.")
    if (any(run.get(key) != val for key, val in expected.items())
            or run.get("path", "").split("@", 1)[0] != WORKFLOW_PATH
            or run.get("repository", {}).get("full_name") != workflow.REPO
            or run.get("head_repository", {}).get("full_name") != workflow.REPO):
        raise PublicationError("Run is not the successful main-branch firmware candidate for this source.")
    return attempt_text


def _admit_run(run: dict, run_id: str, source: str, attempt: str | None = None) -> str:
    actual_attempt = _admit_run_identity(run, run_id, source, attempt)
    if run.get("status") != "completed" or run.get("conclusion") != "success":
        raise PublicationError("The selected candidate run attempt did not succeed.")
    return actual_attempt


def _wait_for_attempt(run_id: str, attempt: str, source: str, timeout_seconds: int = 7200) -> dict:
    if not workflow.NUMBER.fullmatch(run_id) or not workflow.NUMBER.fullmatch(attempt):
        raise PublicationError("Run and attempt must be positive integers.")
    print(workflow.RUN_URL + run_id, flush=True)
    deadline = time.monotonic() + timeout_seconds
    prior = None
    while time.monotonic() < deadline:
        run = _read_run(run_id, attempt)
        _admit_run_identity(run, run_id, source, attempt)
        state = run.get("status")
        if state != prior:
            print(f"Firmware run {run_id} attempt {attempt}: {state}", flush=True)
            prior = state
        if state == "completed":
            _admit_run(run, run_id, source, attempt)
            return run
        time.sleep(8)
    raise PublicationError(f"Run {run_id} attempt {attempt} is not confirmed complete. Inspect it before resuming.")


def _download_candidate(run_id: str, attempt: str, source: str) -> dict:
    artifact_name = f"firmware-candidate-{run_id}-{attempt}"
    try:
        with tempfile.TemporaryDirectory(prefix="litch-firmware-candidate-") as temporary:
            subprocess.run(["gh", "run", "download", run_id, "--repo", workflow.REPO,
                            "--name", artifact_name, "--dir", temporary],
                           check=True, capture_output=True, text=True, timeout=300)
            matches = list(Path(temporary).rglob("candidate.json"))
            if len(matches) != 1 or matches[0].is_symlink():
                raise PublicationError("The retained build artifact has no unique candidate receipt.")
            directory = matches[0].parent
            receipt_sha = _sha(matches[0].read_bytes())
            receipt = workflow.candidate.verify(directory, source, receipt_sha)
            if (receipt.get("channel") != "beta" or receipt.get("version") is None
                    or receipt.get("build_execution") != {"run_id": run_id, "run_attempt": attempt}):
                raise PublicationError("Retained candidate receipt does not match this successful Beta run.")
            return {"schema_version": CANDIDATE_SCHEMA, "state": "candidate",
                    "repository": workflow.REPO, "version": receipt["version"],
                    "source_sha": source, "candidate_run_id": run_id,
                    "candidate_run_attempt": attempt, "receipt_sha256": receipt_sha}
    except PublicationError:
        raise
    except Exception as error:
        raise PublicationError("Could not verify the retained candidate artifact. Inspect the original run; do not rebuild automatically.") from error


def build_beta(validation_ref: str, output: Path, expected_source: str) -> dict:
    _temp_output(output)
    source, version = _current_source()
    if source != expected_source:
        raise PublicationError("Clean source changed after preview; create a new preview before building.")
    _validate_validation_ref(validation_ref, source)
    workflow.candidate.check_source(ROOT, source)
    subprocess.run([sys.executable, str(ROOT / "litch"), "release", "check", "--firmware"],
                   cwd=ROOT, check=True)
    workflow.candidate.check_source(ROOT, source)
    try:
        main = json.loads(workflow.gh("api", f"repos/{workflow.REPO}/branches/main"))
    except Exception as error:
        raise PublicationError("Could not confirm GitHub main. No candidate build was dispatched.") from error
    if main.get("commit", {}).get("sha") != source:
        raise PublicationError("Local clean source must match GitHub main before the candidate build.")
    run_id = _dispatch(dict(operation="build", channel="beta", source_sha=source,
                            local_validation_ref=validation_ref), "candidate build")
    try:
        workflow.wait_for_run(run_id, timeout_seconds=7200)
        run = _read_run(run_id)
        attempt = _admit_run(run, run_id, source)
        _jobs(run_id, attempt, source)
        record = _download_candidate(run_id, attempt, source)
        _write_handoff(output, record)
        return record
    except KeyboardInterrupt:
        raise
    except Exception as error:
        raise PublicationError(f"Candidate run {run_id} was not captured. Use capture-build {run_id} to recover its existing result; do not dispatch another build.") from error


def capture_build(run_id: str, output: Path, attempt: str | None = None) -> dict:
    _temp_output(output)
    run = _read_run(run_id, attempt)
    source = run.get("head_sha")
    if not isinstance(source, str) or not workflow.candidate.SOURCE_PATTERN.fullmatch(source):
        raise PublicationError("Existing run does not have a full source identity.")
    selected_attempt = attempt or _admit_run_identity(run, run_id, source)
    _wait_for_attempt(run_id, selected_attempt, source)
    run = _read_run(run_id, selected_attempt)
    _admit_run(run, run_id, source, selected_attempt)
    _jobs(run_id, selected_attempt, source)
    record = _download_candidate(run_id, selected_attempt, source)
    _write_handoff(output, record)
    return record


def _verify_repeat_parent(release: dict, source: str, version: str, channel: str,
                          receipt_sha: str | None = None) -> None:
    """Require a new descendant candidate; the locked publisher verifies archive bytes."""
    identity = workflow.candidate.release_identity
    parsed = identity.parse_release_tag(release.get("tag_name"))
    previous_source = release.get("target_commitish")
    if (parsed is None or parsed[0] != channel
            or identity.canonical_version(parsed[1]) != identity.canonical_version(version)
            or not workflow.candidate.SOURCE_PATTERN.fullmatch(previous_source or "")):
        raise PublicationError("Prior same-version release has no exact source and tag identity")
    if previous_source == source:
        raise PublicationError("Same-version repeat requires a newer source commit")
    try:
        subprocess.run(["git", "merge-base", "--is-ancestor", previous_source, source],
                       cwd=ROOT, check=True, capture_output=True, timeout=15)
    except Exception as error:
        raise PublicationError("Same-version repeat source is not a verified newer descendant")
    assets = release.get("assets", [])
    if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
        raise PublicationError("Prior same-version release has invalid asset metadata")
    receipts = [asset for asset in assets if asset.get("name") == "build-candidate.json"]
    if (len(receipts) != 1 or not isinstance(receipts[0].get("digest"), str)
            or not re.fullmatch(r"sha256:[0-9a-f]{64}", receipts[0]["digest"])):
        raise PublicationError("Prior same-version release has no verifiable archived build receipt")
    if receipt_sha and receipts[0]["digest"] == "sha256:" + receipt_sha:
        raise PublicationError("This exact build receipt is already published; recover its existing release")


def _release(tag: str, source: str, version: str, channel: str,
             receipt_sha: str | None = None) -> dict:
    try:
        pages = json.loads(workflow.gh(
            "api", "--paginate", "--slurp", "-H", "Cache-Control: no-cache",
            f"repos/{workflow.REPO}/releases?per_page=100"))
        records = workflow.candidate.release_identity.release_records(pages)
    except Exception as error:
        raise PublicationError("The GitHub release list could not be read. No draft or promotion was dispatched.") from error
    matches = [release for release in records if release.get("tag_name") == tag]
    if len(matches) != 1:
        raise PublicationError("Expected exactly one channel draft. Reconcile duplicate or missing release records.")
    release = matches[0]
    candidate_match = re.fullmatch(r"candidate-(beta|stable)-([1-9][0-9]*)-([1-9][0-9]*)", tag)
    if candidate_match is None or candidate_match[1] != channel:
        raise PublicationError("Channel draft tag does not bind the exact run and attempt.")
    _, run_id, attempt = candidate_match.groups()
    identity = workflow.candidate.release_identity
    same_version = []
    for record in records:
        parsed = identity.parse_release_tag(record.get("tag_name"))
        if (parsed and parsed[0] == channel
                and identity.canonical_version(parsed[1]) == identity.canonical_version(version)):
            same_version.append(record)
    if same_version:
        try:
            prior = identity.latest_release(records, channel, version)
        except ValueError as error:
            raise PublicationError("Prior same-version release history is invalid or ambiguous") from error
        if prior is None:
            raise PublicationError("Prior same-version release is ambiguous")
        if receipt_sha is not None:
            prior_receipts = [asset for asset in prior.get("assets", [])
                              if asset.get("name") == "build-candidate.json"]
            if len(prior_receipts) == 1 and prior_receipts[0].get("digest") == "sha256:" + receipt_sha:
                raise PublicationError("This exact build receipt is already published; recover its existing release")
        _verify_repeat_parent(prior, source, version, channel, receipt_sha)
    final_tag = identity.release_tag(channel, version,
                                     run_id if same_version else None,
                                     attempt if same_version else None)
    if any(record.get("tag_name") == final_tag for record in records):
        raise PublicationError("Both draft and final channel records exist for this version; reconcile without rewriting either.")
    assets = release.get("assets", [])
    if not isinstance(assets, list) or any(not isinstance(asset, dict) for asset in assets):
        raise PublicationError("GitHub draft has invalid asset metadata.")
    contexts = [asset for asset in assets if asset.get("name") == "notes-context.json"]
    if (release.get("tag_name") != tag
            or release.get("draft") is not True or release.get("target_commitish") != source
            or len(contexts) != 1 or not isinstance(release.get("body"), str)
            or not release["body"].strip()
            or len(release["body"].encode("utf-8")) > workflow.candidate.artifact.MAX_NOTES_SIZE
            or release.get("name") != f"Review firmware {version} for {channel}"):
        raise PublicationError("GitHub draft does not match the selected source, version and channel.")
    context = contexts[0]
    if (type(context.get("size")) is not int or not 0 < context["size"] <= 4096
            or not isinstance(context.get("digest"), str)
            or not re.fullmatch(r"sha256:[0-9a-f]{64}", context["digest"])):
        raise PublicationError("The draft notes context has invalid asset metadata.")
    return release


def _validate_draft_context(release: dict, candidate: dict, channel: str) -> None:
    tag = release["tag_name"]
    with tempfile.TemporaryDirectory(prefix="litch-notes-context-") as temporary:
        try:
            subprocess.run(["gh", "release", "download", tag, "--repo", workflow.REPO,
                            "--pattern", "notes-context.json", "--dir", temporary],
                           check=True, capture_output=True, text=True, timeout=120)
            context_path = Path(temporary) / "notes-context.json"
            if context_path.is_symlink() or not context_path.is_file() or context_path.stat().st_size > 4096:
                raise PublicationError("Draft notes context is missing or oversized.")
            asset = next(asset for asset in release["assets"] if asset.get("name") == "notes-context.json")
            raw = context_path.read_bytes()
            if len(raw) != asset["size"] or "sha256:" + _sha(raw) != asset["digest"]:
                raise PublicationError("Draft notes context does not match GitHub asset metadata.")
            context = json.loads(raw)
        except PublicationError:
            raise
        except Exception as error:
            raise PublicationError("Draft notes context could not be read safely.") from error
    expected = {"schema_version": 1, "source_sha": candidate["source_sha"],
                "build_receipt_sha256": candidate["receipt_sha256"], "channel": channel,
                "version": candidate["version"]}
    if (not isinstance(context, dict) or context.get("schema_version") != 1
            or any(context.get(key) != value for key, value in expected.items())
            or not workflow.candidate.SOURCE_PATTERN.fullmatch(context.get("notes_base_sha", ""))
            or set(context) != {"schema_version", "source_sha", "build_receipt_sha256",
                                "channel", "version", "notes_base_sha"}):
        raise PublicationError("Draft notes context does not match the exact channel candidate.")


def _catalog(channel: str) -> tuple[bytes, dict]:
    raw = public_read(MANIFESTS[channel], 32_768)
    try:
        catalog = json.loads(raw)
    except (UnicodeError, json.JSONDecodeError) as error:
        raise PublicationError(f"The public {channel} catalog is invalid.") from error
    try:
        if not isinstance(catalog, dict):
            raise ValueError
        artifact = catalog["artifact"]
        notes = catalog["notes"]
        if not isinstance(artifact, dict) or not isinstance(notes, dict):
            raise ValueError
        candidate = workflow.candidate.artifact
        expected = candidate.build_manifest(
            artifact=candidate.FirmwareArtifact(
                size_bytes=artifact["size_bytes"], sha256=artifact["sha256"],
                image_sha256=artifact["image_sha256"], chip_id=catalog["chip_id"], segment_count=1),
            channel=channel, version=catalog["version"],
            manifest_url=f"{workflow.candidate.PUBLIC_BASE_URL}/{MANIFESTS[channel]}",
            firmware_url=artifact["url"], notes_url=notes["url"],
            notes=candidate.ReleaseNotesArtifact(size_bytes=notes["size_bytes"], sha256=notes["sha256"]))
        if catalog.get("schema_version") != 1 or catalog.get("target") != "esp32s3":
            raise ValueError
        source = catalog.get("source")
        if source is not None:
            if (not isinstance(source, dict) or set(source) != {"url", "size_bytes", "sha256"}
                    or type(source.get("size_bytes")) is not int or not 0 < source["size_bytes"] <=
                    workflow.candidate.firmware_compliance.MAX_BUNDLE_SIZE
                    or not candidate.SHA256_PATTERN.fullmatch(source.get("sha256", ""))
                    or source.get("url") != f"{workflow.candidate.PUBLIC_BASE_URL}/firmware_notices_{source['sha256']}.md"):
                raise ValueError
            expected["source"] = source
        if workflow.candidate.artifact.render_manifest_json(catalog) != \
                workflow.candidate.artifact.render_manifest_json(expected):
            raise ValueError
    except (KeyError, TypeError, ValueError, workflow.candidate.artifact.ArtifactValidationError) as error:
        raise PublicationError(f"The public {channel} catalog does not match the supported schema.") from error
    return raw, catalog


def _promotion_data(candidate: dict, channel: str, release: dict, catalog_raw: bytes) -> dict:
    return {"schema_version": PROMOTION_SCHEMA, "state": "promotion", "repository": workflow.REPO,
            "version": candidate["version"], "operation": "promote", "channel": channel,
            "source_sha": candidate["source_sha"], "candidate_run_id": candidate["candidate_run_id"],
            "candidate_run_attempt": candidate["candidate_run_attempt"],
            "receipt_sha256": candidate["receipt_sha256"],
            "notes_sha256": _sha(release["body"].encode("utf-8")),
            "previous_manifest_sha256": _sha(catalog_raw)}


def prepare_notes(channel: str, candidate: dict, output: Path) -> dict:
    _temp_output(output)
    candidate = _candidate_record(candidate)
    if channel == "stable":
        _verify_beta_candidate(candidate)
    dispatch_inputs = {key: candidate[key] for key in
                       ("source_sha", "candidate_run_id", "candidate_run_attempt", "receipt_sha256")}
    dispatch_inputs.update(operation="prepare-notes", channel=channel)
    run_id = _dispatch(dispatch_inputs, f"{channel} notes preparation")
    try:
        workflow.wait_for_run(run_id)
    except KeyboardInterrupt:
        raise
    except Exception as error:
        raise PublicationError(f"Notes preparation run {run_id} needs readback. Use capture-draft; do not dispatch it again.") from error
    return capture_draft_record(candidate, channel, output)


def capture_draft_record(candidate: dict, channel: str, output: Path) -> dict:
    _temp_output(output)
    tag = f"candidate-{channel}-{candidate['candidate_run_id']}-{candidate['candidate_run_attempt']}"
    release = _release(tag, candidate["source_sha"], candidate["version"], channel,
                       candidate["receipt_sha256"])
    _validate_draft_context(release, candidate, channel)
    catalog_raw, catalog = _catalog(channel)
    if channel == "stable" and workflow.candidate.history_version_key(catalog["version"]) > \
            workflow.candidate.history_version_key(candidate["version"]):
        raise PublicationError("Release catalog is newer than this candidate; refusing an older promotion.")
    data = _promotion_data(candidate, channel, release, catalog_raw)
    workflow.validate({key: value for key, value in data.items()
                       if key in {"operation", "channel", "source_sha", "candidate_run_id",
                                  "candidate_run_attempt", "receipt_sha256", "notes_sha256",
                                  "previous_manifest_sha256"}})
    _write_handoff(output, data)
    return data


def capture_draft(channel: str, handoff: Path, output: Path) -> dict:
    _temp_output(output)
    state = _read_json(handoff)
    candidate = (_candidate_record(state) if state.get("state") == "candidate"
                 else _candidate_from_promotion(_promotion_record(state, "beta")))
    return capture_draft_record(candidate, channel, output)


def _check_live_draft(data: dict) -> None:
    tag = f"candidate-{data['channel']}-{data['candidate_run_id']}-{data['candidate_run_attempt']}"
    release = _release(tag, data["source_sha"], data["version"], data["channel"],
                       data["receipt_sha256"])
    _validate_draft_context(release, _candidate_from_promotion(data), data["channel"])
    check_previous(release["body"].encode("utf-8"), data["notes_sha256"])
    raw, _ = _catalog(data["channel"])
    check_previous(raw, data["previous_manifest_sha256"])


def _verify_beta_candidate(data: dict) -> None:
    beta = dict(operation="promote", channel="beta", source_sha=data["source_sha"],
                candidate_run_id=data["candidate_run_id"],
                candidate_run_attempt=data["candidate_run_attempt"],
                receipt_sha256=data["receipt_sha256"], notes_sha256="0" * 64,
                previous_manifest_sha256="0" * 64)
    try:
        workflow.verify(beta)
    except KeyboardInterrupt:
        raise
    except Exception as error:
        raise PublicationError("Could not verify the exact published Beta build. Inspect its verify run; Release was not dispatched.") from error


def publish(channel: str, data: dict) -> dict:
    data = _promotion_record(data, channel)
    _check_live_draft(data)
    if channel == "stable":
        _verify_beta_candidate(data)
    try:
        workflow.promote({key: data[key] for key in (
            "operation", "channel", "source_sha", "candidate_run_id", "candidate_run_attempt",
            "receipt_sha256", "notes_sha256", "previous_manifest_sha256")})
    except KeyboardInterrupt:
        raise
    except Exception as error:
        if "window cleanup" in str(error).lower() or "firmware_promotion_owner" in str(error).lower():
            raise PublicationError(
                "Publishing window cleanup could not be confirmed. Inspect FIRMWARE_PROMOTION_OWNER and "
                "FIRMWARE_PUBLISH_ENABLED in firmware-publishing before any retry.") from error
        raise PublicationError("The existing promotion workflow did not confirm completion. Inspect its Actions run and channel before retrying.") from error
    return data


def _expected_confirmation(action: str, data: dict, validation_ref: str | None = None) -> str:
    bound = {"action": action, "record": data}
    if validation_ref is not None:
        bound["validation_ref"] = validation_ref
    fingerprint = _sha(json.dumps(bound, sort_keys=True, separators=(",", ":")).encode())
    label = {"build-beta": "BUILD BETA", "prepare-beta": "PREPARE BETA",
             "prepare-release": "PREPARE RELEASE"}.get(action)
    if label is None:
        label = "PUBLISH BETA" if data["channel"] == "beta" else "PROMOTE RELEASE"
    return f"{label} {fingerprint}"


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="action", required=True)
    build = commands.add_parser("build-beta", allow_abbrev=False,
                                help="build one official Beta candidate and capture its receipt")
    build.add_argument("--validation-ref", required=True)
    build.add_argument("--handoff", required=True, type=Path)
    build.add_argument("--execute", action="store_true")
    build.add_argument("--confirm")
    capture = commands.add_parser("capture-build", allow_abbrev=False,
                                  help="recover the receipt from an existing successful run without dispatch")
    capture.add_argument("run_id")
    capture.add_argument("--attempt")
    capture.add_argument("--handoff", required=True, type=Path)
    prepare = commands.add_parser("prepare", allow_abbrev=False,
                                  help="create one channel's reviewed notes draft from the same Beta build")
    prepare.add_argument("channel", choices=("beta", "stable"))
    prepare.add_argument("candidate", type=Path)
    prepare.add_argument("--handoff", required=True, type=Path)
    prepare.add_argument("--execute", action="store_true")
    prepare.add_argument("--confirm")
    capture_draft = commands.add_parser("capture-draft", allow_abbrev=False,
                                        help="read current draft and catalog into a new scratch handoff")
    capture_draft.add_argument("channel", choices=("beta", "stable"))
    capture_draft.add_argument("candidate", type=Path)
    capture_draft.add_argument("--handoff", required=True, type=Path)
    publish_parser = commands.add_parser("publish", allow_abbrev=False,
                                         help="publish Beta or promote the exact Beta candidate to Release")
    publish_parser.add_argument("channel", choices=("beta", "stable"))
    publish_parser.add_argument("handoff", type=Path)
    publish_parser.add_argument("--execute", action="store_true")
    publish_parser.add_argument("--confirm")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = _parser()
    args = parser.parse_args(argv)
    try:
        if args.action == "capture-build":
            record = capture_build(args.run_id, args.handoff, args.attempt)
            print(f"Captured existing candidate {record['version']} from run {record['candidate_run_id']}.")
            return 0
        if args.action == "capture-draft":
            data = capture_draft(args.channel, args.candidate, args.handoff)
            print(f"Captured {args.channel} draft for {data['version']}.")
            print(f"Notes SHA-256: {data['notes_sha256']}")
            print(f"Previous catalog SHA-256: {data['previous_manifest_sha256']}")
            return 0

        if args.action == "build-beta":
            source, version = _current_source()
            _validate_validation_ref(args.validation_ref, source)
            _temp_output(args.handoff)
            preview = {"version": version, "source_sha": source}
            action = "build-beta"
        elif args.action == "prepare":
            state = _read_json(args.candidate)
            candidate = (_candidate_record(state) if state.get("state") == "candidate"
                         else _candidate_from_promotion(_promotion_record(state, "beta")))
            _temp_output(args.handoff)
            preview = candidate
            action = "prepare-beta" if args.channel == "beta" else "prepare-release"
        else:
            data = _promotion_record(_read_json(args.handoff), args.channel)
            preview = data
            action = "publish"

        confirmation = _expected_confirmation(action, preview,
                                              args.validation_ref if action == "build-beta" else None)
        print(f"{action}: {preview['version']} from {preview['source_sha']}.")
        if "candidate_run_id" in preview:
            print(f"Candidate run/attempt: {preview['candidate_run_id']}/"
                  f"{preview['candidate_run_attempt']}.")
            print(f"Build receipt SHA-256: {preview['receipt_sha256']}.")
        if action == "publish":
            print(f"Channel: {preview['channel']}.")
            print(f"Reviewed notes SHA-256: {preview['notes_sha256']}.")
            print(f"Previous catalog SHA-256: {preview['previous_manifest_sha256']}.")
        if not args.execute:
            print("DRY RUN: no GitHub or catalog reads, dispatches, or publication were made.")
            print(f"To proceed, add --execute --confirm '{confirmation}'.")
            return 0
        if args.confirm != confirmation:
            raise PublicationError("Confirmation must exactly match the version, source and reviewed notes shown above.")
        if args.action == "build-beta":
            result = build_beta(args.validation_ref, args.handoff, preview["source_sha"])
            print(f"Candidate receipt captured in {args.handoff}: run {result['candidate_run_id']}, "
                  f"attempt {result['candidate_run_attempt']}, receipt {result['receipt_sha256']}.")
        elif args.action == "prepare":
            result = prepare_notes(args.channel, preview, args.handoff)
            print("Draft prepared. Review it, then use capture-draft with a NEW handoff path to bind the approved notes.")
            print(f"Notes SHA-256: {result['notes_sha256']}.")
        else:
            result = publish(args.channel, preview)
            print(f"Existing official {args.channel} workflow completed for {result['version']}.")
        return 0
    except KeyboardInterrupt:
        print("Interrupted. Inspect the existing Actions run before resuming; no command is redispatched automatically.",
              file=sys.stderr)
        return 130
    except PublicationError as error:
        print(f"Channel operation stopped safely: {error}", file=sys.stderr)
        print("Inspect the existing run and channel state before retrying; no automatic retry was made.",
              file=sys.stderr)
        return 2
    except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError):
        print("Channel operation stopped because a local input or command failed. Review local output and Actions before retrying.",
              file=sys.stderr)
        print("No automatic retry was made.", file=sys.stderr)
        return 2
    except Exception:
        print("Channel operation stopped because an unexpected internal command failed. Inspect the existing run and channel before retrying.",
              file=sys.stderr)
        print("No automatic retry was made.", file=sys.stderr)
        return 2


if __name__ == "__main__":
    def interrupted(signum, frame):
        raise KeyboardInterrupt

    for sig in (signal.SIGHUP, signal.SIGTERM):
        signal.signal(sig, interrupted)
    raise SystemExit(main())
