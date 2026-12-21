from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import firmware_channels as channels
from firmware_publication import PublicationError


def candidate_record() -> dict:
    return {"schema_version": 1, "state": "candidate", "repository": channels.workflow.REPO,
            "version": "1.0.6", "source_sha": "a" * 40, "candidate_run_id": "12",
            "candidate_run_attempt": "1", "receipt_sha256": "b" * 64}


def promotion_record(channel: str = "beta") -> dict:
    return {"schema_version": 1, "state": "promotion", "repository": channels.workflow.REPO,
            "version": "1.0.6", "operation": "promote", "channel": channel,
            "source_sha": "a" * 40, "candidate_run_id": "12", "candidate_run_attempt": "1",
            "receipt_sha256": "b" * 64, "notes_sha256": "c" * 64,
            "previous_manifest_sha256": "d" * 64}


def valid_catalog(channel: str, version: str = "1.0.5") -> bytes:
    artifact_module = channels.workflow.candidate.artifact
    firmware = artifact_module.inspect_firmware_bytes(
        __import__("test_firmware_artifact").make_esp32s3_image())
    notes_bytes = f"Version: {version}\n\nPublished notes.\n".encode()
    notes = artifact_module.ReleaseNotesArtifact(len(notes_bytes), hashlib.sha256(notes_bytes).hexdigest())
    base = channels.workflow.candidate.PUBLIC_BASE_URL
    firmware_url = f"{base}/firmware_{version}_{firmware.sha256}.bin"
    notes_url = f"{base}/version_{version}_{notes.sha256}.md"
    manifest = artifact_module.build_manifest(
        artifact=firmware, channel=channel, version=version,
        manifest_url=f"{base}/{channels.MANIFESTS[channel]}",
        firmware_url=firmware_url, notes_url=notes_url, notes=notes)
    return artifact_module.render_manifest_json(manifest).encode()


class FirmwareChannelsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.candidate = self.root / "candidate.json"
        self.candidate.write_text(json.dumps(candidate_record()))
        self.beta = self.root / "beta.json"
        self.beta.write_text(json.dumps(promotion_record()))
        self.stable = self.root / "stable.json"
        self.stable.write_text(json.dumps(promotion_record("stable")))
        self.output = Path(tempfile.gettempdir()) / f"litch-test-handoff-{id(self)}.json"
        self.addCleanup(self.output.unlink, missing_ok=True)

    def invoke(self, *args: str) -> tuple[int, str, str]:
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            result = channels.main(list(args))
        return result, stdout.getvalue(), stderr.getvalue()

    def test_beta_publish_defaults_to_network_free_preview(self):
        with (patch.object(channels, "public_read") as read,
              patch.object(channels.workflow, "dispatch") as dispatch,
              patch.object(channels.workflow, "promote") as promote):
            result, out, _ = self.invoke("publish", "beta", str(self.beta))
        self.assertEqual(result, 0)
        self.assertIn("DRY RUN", out)
        self.assertRegex(out, r"PUBLISH BETA [0-9a-f]{64}")
        read.assert_not_called()
        dispatch.assert_not_called()
        promote.assert_not_called()

    def test_build_preview_checks_clean_source_but_never_contacts_github(self):
        with (patch.object(channels, "_current_source", return_value=("a" * 40, "1.0.6")),
              patch.object(channels.workflow, "gh") as gh):
            result, out, _ = self.invoke("build-beta", "--validation-ref", "local-checks:" + "a" * 40,
                                         "--handoff", str(self.output))
        self.assertEqual(result, 0)
        self.assertIn("a" * 40, out)
        self.assertRegex(out, r"BUILD BETA [0-9a-f]{64}")
        gh.assert_not_called()
        self.assertFalse(self.output.exists())

    def test_build_beta_reuses_one_dispatch_and_captures_matching_attempt(self):
        source, record = "a" * 40, candidate_record()
        run = {"id": 12, "run_attempt": 1, "event": "workflow_dispatch", "head_sha": source,
               "head_branch": "main", "status": "completed", "conclusion": "success",
               "path": channels.WORKFLOW_PATH, "repository": {"full_name": channels.workflow.REPO},
               "head_repository": {"full_name": channels.workflow.REPO}}
        with (patch.object(channels, "_current_source", return_value=(source, "1.0.6")),
              patch.object(channels, "_temp_output"),
              patch.object(channels.workflow.candidate, "check_source") as check_source,
              patch.object(channels.subprocess, "run") as local_check,
              patch.object(channels.workflow, "gh", return_value=json.dumps({"commit": {"sha": source}})),
              patch.object(channels.workflow, "dispatch", return_value="12") as dispatch,
              patch.object(channels.workflow, "wait_for_run") as wait,
              patch.object(channels, "_read_run", return_value=run),
              patch.object(channels, "_admit_run", return_value="1"),
              patch.object(channels, "_jobs") as jobs,
              patch.object(channels, "_download_candidate", return_value=record) as download,
              patch.object(channels, "_write_handoff") as write):
            result = channels.build_beta("local-checks:" + source, self.output, source)
        self.assertEqual(result, record)
        local_check.assert_called_once()
        check_source.assert_called()
        dispatch.assert_called_once_with({"operation": "build", "channel": "beta", "source_sha": source,
                                          "local_validation_ref": "local-checks:" + source})
        wait.assert_called_once_with("12", timeout_seconds=7200)
        jobs.assert_called_once_with("12", "1", source)
        download.assert_called_once_with("12", "1", source)
        write.assert_called_once_with(self.output, record)

    def test_validation_reference_rejects_paths_credentials_queries_and_wrong_source(self):
        for ref in ("/tmp/private.log", "local-checks:" + "c" * 40,
                    "https://user:token@github.com/foxieproducts/litch/pull/2",
                    "https://github.com/foxieproducts/litch/actions/runs/3?token=secret"):
            with self.subTest(ref=ref):
                with self.assertRaises(PublicationError) as error:
                    channels._validate_validation_ref(ref, "a" * 40)
                self.assertNotIn(ref, str(error.exception))

    def test_capture_build_waits_and_rechecks_the_same_attempt(self):
        def run(status, conclusion=None):
            return {"id": 12, "run_attempt": 2, "event": "workflow_dispatch", "head_sha": "a" * 40,
                    "head_branch": "main", "status": status, "conclusion": conclusion,
                    "path": channels.WORKFLOW_PATH, "repository": {"full_name": channels.workflow.REPO},
                    "head_repository": {"full_name": channels.workflow.REPO}}
        with (patch.object(channels, "_temp_output"),
              patch.object(channels, "_read_run", side_effect=[run("in_progress"), run("completed", "success")]) as read,
              patch.object(channels, "_wait_for_attempt") as wait,
              patch.object(channels, "_jobs") as jobs,
              patch.object(channels, "_download_candidate", return_value=candidate_record()) as download,
              patch.object(channels, "_write_handoff") as write,
              patch.object(channels.workflow, "dispatch") as dispatch):
            result = channels.capture_build("12", self.output)
        self.assertEqual(result, candidate_record())
        self.assertEqual(read.call_args_list, [call("12", None), call("12", "2")])
        wait.assert_called_once_with("12", "2", "a" * 40)
        jobs.assert_called_once_with("12", "2", "a" * 40)
        download.assert_called_once_with("12", "2", "a" * 40)
        write.assert_called_once_with(self.output, candidate_record())
        dispatch.assert_not_called()

    def test_uncertain_dispatch_is_not_retried(self):
        with patch.object(channels.workflow, "dispatch", side_effect=RuntimeError("service response")) as dispatch:
            with self.assertRaisesRegex(PublicationError, "no second dispatch was sent"):
                channels._dispatch({"operation": "build"}, "candidate build")
        dispatch.assert_called_once()

    def test_wrong_confirmation_prevents_even_read_only_preflight(self):
        with patch.object(channels.workflow, "promote") as promote:
            result, _, error = self.invoke("publish", "beta", str(self.beta), "--execute",
                                           "--confirm", "PUBLISH BETA 1.0.6")
        self.assertEqual(result, 2)
        self.assertIn("exactly match", error)
        promote.assert_not_called()

    def test_capture_draft_binds_live_body_and_channel_manifest_to_new_handoff(self):
        draft = {"tag_name": "candidate-beta-12-1", "draft": True, "target_commitish": "a" * 40,
                 "name": "Review firmware 1.0.6 for beta", "body": "Reviewed Beta notes",
                 "assets": [{"name": "notes-context.json"}]}
        catalog = b'{"version":"1.0.5"}'
        with (patch.object(channels, "_release", return_value=draft),
              patch.object(channels, "_validate_draft_context"),
              patch.object(channels, "_catalog", return_value=(catalog, {"version": "1.0.5"})),
              patch.object(channels, "_write_handoff") as write):
            result = channels.capture_draft("beta", self.candidate, self.output)
        self.assertEqual(result["notes_sha256"], hashlib.sha256(b"Reviewed Beta notes").hexdigest())
        self.assertEqual(result["previous_manifest_sha256"], hashlib.sha256(catalog).hexdigest())
        self.assertEqual(result["channel"], "beta")
        write.assert_called_once_with(self.output, result)

    def test_release_lookup_reads_all_pages_and_requires_one_exact_draft(self):
        draft = {"tag_name": "candidate-beta-12-1", "draft": True,
                 "target_commitish": "a" * 40, "name": "Review firmware 1.0.6 for beta",
                 "body": "Notes", "assets": [{"name": "notes-context.json", "size": 124,
                                                   "digest": "sha256:" + "e" * 64}]}
        with patch.object(channels.workflow, "gh", return_value=json.dumps([[{"tag_name": "older"}], [draft]])) as gh:
            result = channels._release("candidate-beta-12-1", "a" * 40, "1.0.6", "beta")
        self.assertEqual(result, draft)
        self.assertEqual(gh.call_args.args[:2], ("api", "--paginate"))

    def test_release_lookup_rejects_missing_duplicate_and_final_collision(self):
        draft = {"tag_name": "candidate-beta-12-1", "draft": True,
                 "target_commitish": "a" * 40, "name": "Review firmware 1.0.6 for beta",
                 "body": "Notes", "assets": [{"name": "notes-context.json", "size": 124,
                                                   "digest": "sha256:" + "e" * 64}]}
        first_collision = dict(draft, tag_name="fw-beta-1.0.6", draft=False)
        repeat_collision = dict(draft, tag_name="fw-beta-1.0.6-r12-1", draft=False)
        for rows in ([], [draft, draft], [draft, first_collision], [draft, repeat_collision]):
            with self.subTest(rows=rows), patch.object(channels.workflow, "gh", return_value=json.dumps([rows])):
                with self.assertRaises(PublicationError):
                    channels._release("candidate-beta-12-1", "a" * 40, "1.0.6", "beta")

    def test_draft_context_must_match_source_receipt_channel_and_version(self):
        context = {"schema_version": 1, "source_sha": "a" * 40,
                   "build_receipt_sha256": "b" * 64, "channel": "beta",
                   "version": "1.0.6", "notes_base_sha": "f" * 40}
        raw = json.dumps(context).encode()
        release = {"tag_name": "candidate-beta-12-1",
                   "assets": [{"name": "notes-context.json", "size": len(raw),
                               "digest": "sha256:" + hashlib.sha256(raw).hexdigest()}]}

        def download(argv, **kwargs):
            destination = Path(argv[-1]) / "notes-context.json"
            destination.write_bytes(raw)

        with patch.object(channels.subprocess, "run", side_effect=download) as run:
            channels._validate_draft_context(release, candidate_record(), "beta")
        self.assertIn("gh", run.call_args.args[0])
        context["channel"] = "stable"
        raw = json.dumps(context).encode()
        release["assets"][0] = {"name": "notes-context.json", "size": len(raw),
                                "digest": "sha256:" + hashlib.sha256(raw).hexdigest()}
        with patch.object(channels.subprocess, "run", side_effect=download):
            with self.assertRaisesRegex(PublicationError, "does not match"):
                channels._validate_draft_context(release, candidate_record(), "beta")

    def test_catalog_requires_real_channel_schema_and_hash_addressed_assets(self):
        raw = valid_catalog("beta")
        with patch.object(channels, "public_read", return_value=raw):
            loaded, value = channels._catalog("beta")
        self.assertEqual(loaded, raw)
        self.assertEqual(value["channel"], "beta")
        malformed = b'{"version":"1.0.5","artifact":{},"notes":{}}'
        with patch.object(channels, "public_read", return_value=malformed):
            with self.assertRaisesRegex(PublicationError, "supported schema"):
                channels._catalog("beta")

    def test_wait_for_attempt_resumes_same_attempt_until_success(self):
        def run(status, conclusion=None):
            return {"id": 12, "run_attempt": 2, "event": "workflow_dispatch", "head_sha": "a" * 40,
                    "head_branch": "main", "status": status, "conclusion": conclusion,
                    "path": channels.WORKFLOW_PATH, "repository": {"full_name": channels.workflow.REPO},
                    "head_repository": {"full_name": channels.workflow.REPO}}
        with (patch.object(channels, "_read_run", side_effect=[run("in_progress"), run("completed", "success")]) as read,
              patch.object(channels.time, "sleep") as sleep,
              patch.object(channels.time, "monotonic", side_effect=[0, 1, 3])):
            result = channels._wait_for_attempt("12", "2", "a" * 40, timeout_seconds=5)
        self.assertEqual(result["conclusion"], "success")
        self.assertEqual(read.call_args_list, [call("12", "2"), call("12", "2")])
        sleep.assert_called_once_with(8)

    def test_run_attempt_argument_is_validated_before_api_use(self):
        with patch.object(channels.workflow, "gh") as gh:
            with self.assertRaisesRegex(PublicationError, "positive run ID"):
                channels._read_run("12", "../../latest")
        gh.assert_not_called()

    def test_stable_preparation_verifies_beta_before_preparing_separate_notes(self):
        expected_beta = {"operation": "promote", "channel": "beta", "source_sha": "a" * 40,
                         "candidate_run_id": "12", "candidate_run_attempt": "1",
                         "receipt_sha256": "b" * 64, "notes_sha256": "0" * 64,
                         "previous_manifest_sha256": "0" * 64}
        with (patch.object(channels.workflow, "verify") as verify,
              patch.object(channels.workflow, "dispatch", return_value="77") as dispatch,
              patch.object(channels.workflow, "wait_for_run") as wait,
              patch.object(channels, "capture_draft_record", return_value=promotion_record("stable")) as capture):
            result = channels.prepare_notes("stable", candidate_record(), self.output)
        verify.assert_called_once_with(expected_beta)
        dispatch.assert_called_once_with({"source_sha": "a" * 40, "candidate_run_id": "12",
            "candidate_run_attempt": "1", "receipt_sha256": "b" * 64,
            "operation": "prepare-notes", "channel": "stable"})
        wait.assert_called_once_with("77")
        capture.assert_called_once()
        self.assertEqual(result["channel"], "stable")

    def test_stable_notes_are_not_compared_to_beta_notes(self):
        data = promotion_record("stable")
        with (patch.object(channels, "_check_live_draft") as check,
              patch.object(channels.workflow, "verify") as verify,
              patch.object(channels.workflow, "promote") as promote):
            channels.publish("stable", promotion_record("stable"))
        check.assert_called_once_with(data)
        verify.assert_called_once_with({"operation": "promote", "channel": "beta", "source_sha": "a" * 40,
            "candidate_run_id": "12", "candidate_run_attempt": "1", "receipt_sha256": "b" * 64,
            "notes_sha256": "0" * 64, "previous_manifest_sha256": "0" * 64})
        promote.assert_called_once_with({key: data[key] for key in (
            "operation", "channel", "source_sha", "candidate_run_id", "candidate_run_attempt",
            "receipt_sha256", "notes_sha256", "previous_manifest_sha256")})

    def test_beta_promotion_preflight_rejects_changed_notes_or_catalog(self):
        data = promotion_record()
        draft = {"tag_name": "candidate-beta-12-1", "draft": True, "target_commitish": "a" * 40,
                 "name": "Review firmware 1.0.6 for beta", "body": "changed notes",
                 "assets": [{"name": "notes-context.json"}]}
        with (patch.object(channels, "_release", return_value=draft),
              patch.object(channels, "_validate_draft_context"),
              patch.object(channels, "_catalog", return_value=(b'{"version":"1.0.5"}', {"version": "1.0.5"})),
              patch.object(channels.workflow, "promote") as promote):
            with self.assertRaisesRegex(PublicationError, "changed since approval"):
                channels._check_live_draft(data)
        promote.assert_not_called()

    def test_beta_promotion_preflight_rejects_changed_current_catalog(self):
        data = promotion_record()
        draft = {"tag_name": "candidate-beta-12-1", "draft": True, "target_commitish": "a" * 40,
                 "name": "Review firmware 1.0.6 for beta", "body": "Reviewed Beta notes",
                 "assets": [{"name": "notes-context.json"}]}
        catalog = valid_catalog("beta")
        data["notes_sha256"] = hashlib.sha256(b"Reviewed Beta notes").hexdigest()
        data["previous_manifest_sha256"] = hashlib.sha256(b"approved older catalog").hexdigest()
        with (patch.object(channels, "_release", return_value=draft),
              patch.object(channels, "_validate_draft_context"),
              patch.object(channels, "_catalog", return_value=(catalog, json.loads(catalog))),
              patch.object(channels.workflow, "promote") as promote):
            with self.assertRaisesRegex(PublicationError, "changed since approval"):
                channels._check_live_draft(data)
        promote.assert_not_called()

    def test_promotion_error_is_hidden_and_never_retried(self):
        data = promotion_record()
        with (patch.object(channels, "_check_live_draft"),
              patch.object(channels.workflow, "promote", side_effect=RuntimeError("secret service body")) as promote):
            with self.assertRaisesRegex(PublicationError, "did not confirm completion") as error:
                channels.publish("beta", promotion_record())
        promote.assert_called_once()
        self.assertNotIn("secret service body", str(error.exception))

    def test_unexpected_lower_level_error_is_sanitized(self):
        stderr = io.StringIO()
        with (patch.object(channels, "_current_source", side_effect=RuntimeError("private service response")),
              contextlib.redirect_stderr(stderr)):
            result = channels.main(["build-beta", "--validation-ref", "local-checks:" + "a" * 40,
                                    "--handoff", str(self.output)])
        self.assertEqual(result, 2)
        self.assertNotIn("private service response", stderr.getvalue())
        self.assertIn("No automatic retry was made.", stderr.getvalue())

    def test_beta_verify_failure_stops_release_before_promotion(self):
        with (patch.object(channels, "_check_live_draft"),
              patch.object(channels.workflow, "verify", side_effect=RuntimeError("private response")),
              patch.object(channels.workflow, "promote") as promote):
            with self.assertRaisesRegex(PublicationError, "exact published Beta") as error:
                channels.publish("stable", promotion_record("stable"))
        self.assertNotIn("private response", str(error.exception))
        promote.assert_not_called()

    def test_candidate_and_promotion_handoffs_reject_extra_duplicate_or_wrong_identity(self):
        bad = [(dict(candidate_record(), unreviewed="value"), "candidate"),
               (dict(promotion_record(), channel="stable"), "promotion"),
               (dict(promotion_record(), receipt_sha256="bad"), "promotion")]
        for value, kind in bad:
            with self.subTest(value=value):
                with self.assertRaises(PublicationError):
                    if kind == "candidate":
                        channels._candidate_record(value)
                    else:
                        channels._promotion_record(value, "beta")
        duplicate = self.root / "duplicate.json"
        duplicate.write_text('{"state":"candidate","state":"candidate"}')
        with self.assertRaisesRegex(PublicationError, "duplicate"):
            channels._read_json(duplicate)

    def test_output_must_be_new_and_in_temporary_directory(self):
        existing = self.root / "existing.json"
        existing.write_text("{}")
        with self.assertRaisesRegex(PublicationError, "already exists"):
            channels._temp_output(existing)
        # The checkout itself may be under the system temporary directory.
        # Validate a path outside it without creating anything there.
        outside = Path(self.root.resolve().anchor) / "not-a-retained-handoff.json"
        with patch.object(channels.tempfile, "gettempdir", return_value=str(self.root)):
            with self.assertRaisesRegex(PublicationError, "temporary directory"):
                channels._temp_output(outside)

    def test_signal_cancellation_is_reported_without_retry(self):
        with (patch.object(channels, "_check_live_draft"),
              patch.object(channels.workflow, "promote", side_effect=KeyboardInterrupt) as promote):
            with self.assertRaises(KeyboardInterrupt):
                channels.publish("beta", promotion_record())
        promote.assert_called_once()

    def test_cleanup_failure_points_to_publisher_lock_state(self):
        with (patch.object(channels, "_check_live_draft"),
              patch.object(channels.workflow, "promote",
                           side_effect=PublicationError("Could not confirm window cleanup"))):
            with self.assertRaisesRegex(PublicationError, "FIRMWARE_PROMOTION_OWNER.*FIRMWARE_PUBLISH_ENABLED"):
                channels.publish("beta", promotion_record())

    def test_cli_disables_option_abbreviation(self):
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaises(SystemExit) as error:
            channels.main(["publish", "beta", str(self.beta), "--exec", "--confirm", "x"])
        self.assertEqual(error.exception.code, 2)
        self.assertIn("unrecognized arguments", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
