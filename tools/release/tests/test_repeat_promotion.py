from __future__ import annotations

import hashlib
import json
import os
import sys
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(TOOLS / "tests"))

import firmware_channels as channels
import github_promotion as promotion
import release_identity as identity
from firmware_publication import PublicationError, publication_binding


def catalog_bytes(channel: str, version: str) -> bytes:
    artifact = channels.workflow.candidate.artifact
    firmware = artifact.inspect_firmware_bytes(__import__("test_firmware_artifact").make_esp32s3_image())
    notes_data = f"Version: {version}\n\nPublished notes.\n".encode()
    notes = artifact.ReleaseNotesArtifact(len(notes_data), hashlib.sha256(notes_data).hexdigest())
    base = channels.workflow.candidate.PUBLIC_BASE_URL
    names = artifact.release_names(channel, version, firmware.sha256, notes.sha256)
    manifest = artifact.build_manifest(
        artifact=firmware, channel=channel, version=version,
        manifest_url=f"{base}/{channels.MANIFESTS[channel]}",
        firmware_url=f"{base}/{names['firmware_immutable']}",
        notes_url=f"{base}/{names['notes_immutable']}", notes=notes)
    return artifact.render_manifest_json(manifest).encode()


class RepeatPromotionTests(unittest.TestCase):
    def test_release_tag_round_trip_keeps_legacy_and_repeat_names_distinct(self):
        self.assertEqual(identity.release_tag("beta", "1.0.6"), "fw-beta-1.0.6")
        self.assertEqual(identity.parse_release_tag("fw-beta-1.0.6"),
                         ("beta", "1.0.6", None, None))
        repeated = identity.release_tag("beta", "1.0.6", "12345", "2")
        self.assertEqual(repeated, "fw-beta-1.0.6-r12345-2")
        self.assertEqual(identity.parse_release_tag(repeated), ("beta", "1.0.6", "12345", "2"))
        for malformed in ("fw-beta-1.0.6-r12345", "fw-beta-1.0.6-r0-1",
                          "fw-beta-1.0.6-r12345-0", "fw-beta-1.0.6-r12345-02",
                          "fw-unknown-1.0.6-r12345-2", "fw-beta-1.0.6-extra"):
            with self.subTest(tag=malformed):
                self.assertIsNone(identity.parse_release_tag(malformed))
        with self.assertRaises(ValueError):
            identity.release_tag("beta", "1.0.6", "12345", None)

    def test_latest_release_ignores_drafts_and_rejects_missing_or_ambiguous_order(self):
        releases = [
            {"tag_name": "fw-beta-1.0.6", "draft": False, "published_at": "2026-01-01T00:00:00Z"},
            {"tag_name": "fw-beta-1.0.6-r12-1", "draft": False, "published_at": "2026-02-01T00:00:00Z"},
            {"tag_name": "fw-stable-1.0.6-r20-1", "draft": False, "published_at": "2026-03-01T00:00:00Z"},
            {"tag_name": "fw-beta-1.0.6-r99-1", "draft": True, "published_at": None},
        ]
        self.assertEqual(identity.latest_release(releases, "beta", "1.0.6"), releases[1])
        self.assertEqual(identity.latest_release(releases, "stable", "1.0.6"), releases[2])
        self.assertIsNone(identity.latest_release(releases, "stable", "1.0.5"))
        duplicate_time = [dict(releases[0], published_at="2026-02-01T00:00:00Z"), releases[1]]
        with self.assertRaises(ValueError):
            identity.latest_release(duplicate_time, "beta", "1.0.6")

    def test_publication_binding_is_deterministic_and_binds_both_channels_and_receipts(self):
        fields = ("a" * 40, "b" * 64, "c" * 64, "beta", "d" * 64, "e" * 64)
        digest = publication_binding(*fields)
        self.assertRegex(digest, r"^[0-9a-f]{64}$")
        self.assertEqual(publication_binding(*fields), digest)
        for index, value in ((0, "f" * 40), (1, "f" * 64), (2, "f" * 64),
                             (3, "stable"), (4, "f" * 64), (5, "f" * 64)):
            changed = list(fields); changed[index] = value
            with self.subTest(index=index):
                self.assertNotEqual(publication_binding(*changed), digest)

    def test_promotion_resolves_the_current_run_tag_without_replacing_legacy_release(self):
        job = promotion.Promotion.__new__(promotion.Promotion)
        job.source = "a" * 40
        job.channel = "beta"
        job.build = {"version": "1.0.6"}
        job.run_id = "123"
        job.run_attempt = "2"
        job.cutover_root = None
        job.cutover_proof = None
        job.final_tag = identity.release_tag("beta", "1.0.6", "123", "2")
        job.draft_tag = "candidate-beta-123-2"
        old = {"tag_name": "fw-beta-1.0.6", "target_commitish": "a" * 40,
               "draft": False, "prerelease": True, "id": 1}
        current = {"tag_name": job.final_tag, "target_commitish": "a" * 40,
                   "draft": False, "prerelease": True, "id": 2}
        with patch.object(promotion, "require_tag_source") as check:
            self.assertEqual(job.resolve([old, current]), current)
            check.assert_called_once_with(job.final_tag, job.source)
        with self.assertRaises(PublicationError):
            job.resolve([current, dict(current, id=3)])

    def test_first_publication_keeps_legacy_tag_and_retry_reuses_exact_original_archive(self):
        job = promotion.Promotion.__new__(promotion.Promotion)
        job.source = "a" * 40
        job.channel = "beta"
        job.build = {"version": "1.0.6"}
        job.run_id = "123"
        job.run_attempt = "2"
        job.digest = "b" * 64
        job.cutover_root = None
        job.cutover_proof = None
        job.final_tag = "fw-beta-1.0.6"
        job.draft_tag = "candidate-beta-123-2"
        self.assertIsNone(job.resolve([]))
        self.assertEqual(job.final_tag, "fw-beta-1.0.6")
        original = {"tag_name": "fw-beta-1.0.6", "target_commitish": "a" * 40,
                    "draft": False, "prerelease": True,
                    "assets": [{"name": "build-candidate.json", "digest": "sha256:" + "b" * 64}]}
        with patch.object(promotion, "require_tag_source") as check:
            self.assertEqual(job.resolve([original]), original)
        self.assertEqual(job.final_tag, "fw-beta-1.0.6")
        check.assert_called_once_with("fw-beta-1.0.6", job.source)

    def test_old_same_version_draft_is_not_reused_for_a_new_candidate_attempt(self):
        job = promotion.Promotion.__new__(promotion.Promotion)
        job.source = "a" * 40
        job.channel = "beta"
        job.build = {"version": "1.0.6"}
        job.run_id = "456"
        job.run_attempt = "1"
        job.digest = "b" * 64
        job.cutover_root = None
        job.cutover_proof = None
        job.final_tag = "fw-beta-1.0.6-r456-1"
        job.draft_tag = "candidate-beta-456-1"
        old_draft = {"tag_name": "candidate-beta-123-2", "target_commitish": "0" * 40,
                     "draft": True}
        old_final = {"tag_name": "fw-beta-1.0.6-r123-2", "target_commitish": "0" * 40,
                     "draft": False, "prerelease": True, "assets": []}
        self.assertIsNone(job.resolve([old_draft, old_final]))
        self.assertEqual(job.final_tag, "fw-beta-1.0.6-r456-1")

    def test_repeat_archive_restore_binds_tag_to_archived_build_execution(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = "a" * 40
            build = {"repository": channels.workflow.REPO, "source_sha": source,
                     "target": "esp32s3", "channel": "beta", "version": "1.0.6",
                     "notes_status": "draft", "build_execution": {"run_id": "123", "run_attempt": "2"}}
            raw = json.dumps(build).encode()
            digest = hashlib.sha256(raw).hexdigest()
            release = {"tag_name": "fw-stable-1.0.6-r123-2", "target_commitish": source,
                       "draft": False, "assets": [{"name": "build-candidate.json",
                       "digest": "sha256:" + digest}]}
            job = promotion.Promotion.__new__(promotion.Promotion)
            job.root = root
            job.source = source
            job.digest = digest
            job.channel = "stable"
            job.cutover_proof = None
            job.build = {"version": "1.0.6"}
            job.releases = lambda: [release]

            def download(_release, name, destination):
                destination.mkdir(parents=True, exist_ok=True)
                path = destination / name
                path.write_bytes(raw)
                return path

            job.download = download
            selected, saved, loaded = job.archived_build_receipt()
            self.assertIs(selected, release)
            self.assertEqual(saved, raw)
            self.assertEqual(loaded, build)

            release["tag_name"] = "fw-stable-1.0.6-r123-1"
            with self.assertRaisesRegex(PublicationError, "run"):
                job.archived_build_receipt()

    def test_channel_draft_lookup_allows_earlier_same_version_release_but_rejects_exact_collision(self):
        draft = {"tag_name": "candidate-beta-123-2", "draft": True,
                 "target_commitish": "a" * 40, "name": "Review firmware 1.0.6 for beta",
                 "body": "Reviewed notes", "assets": [{"name": "notes-context.json",
                 "size": 124, "digest": "sha256:" + "b" * 64}]}
        previous = {"tag_name": "fw-beta-1.0.6", "draft": False,
                    "target_commitish": "0" * 40, "published_at": "2026-01-01T00:00:00Z"}
        with (patch.object(channels.workflow, "gh", return_value=__import__("json").dumps([[previous, draft]])),
              patch.object(channels, "_verify_repeat_parent")):
            self.assertEqual(channels._release("candidate-beta-123-2", "a" * 40, "1.0.6", "beta"), draft)
        exact = dict(previous, tag_name="fw-beta-1.0.6-r123-2")
        with patch.object(channels.workflow, "gh", return_value=__import__("json").dumps([[exact, draft]])):
            with self.assertRaises(PublicationError):
                channels._release("candidate-beta-123-2", "a" * 40, "1.0.6", "beta")

    def test_repeat_parent_requires_newer_descendant_and_archived_build_receipt(self):
        prior = {"tag_name": "fw-beta-1.0.6", "target_commitish": "b" * 40,
                 "draft": False, "assets": [{"name": "build-candidate.json",
                 "digest": "sha256:" + "c" * 64}]}
        with patch.object(channels.subprocess, "run") as ancestry:
            channels._verify_repeat_parent(prior, "a" * 40, "1.0.6", "beta", "d" * 64)
        ancestry.assert_called_once()
        self.assertEqual(ancestry.call_args.args[0], ["git", "merge-base", "--is-ancestor", "b" * 40, "a" * 40])
        with patch.object(channels.subprocess, "run") as ancestry:
            with self.assertRaisesRegex(PublicationError, "newer source"):
                channels._verify_repeat_parent(prior, "b" * 40, "1.0.6", "beta", "d" * 64)
        ancestry.assert_not_called()
        same_build = {**prior, "assets": [{"name": "build-candidate.json",
                    "digest": "sha256:" + "d" * 64}]}
        with patch.object(channels.subprocess, "run"):
            with self.assertRaisesRegex(PublicationError, "exact build receipt"):
                channels._verify_repeat_parent(same_build, "a" * 40, "1.0.6", "beta", "d" * 64)

    def test_ready_writes_catalog_binding_only_after_exact_approval_and_archive_checks(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            final = root / "final"
            (final / "catalog").mkdir(parents=True)
            (final / "catalog/manifest_beta.json").write_bytes(b"new candidate catalog")
            state_path = root / "promotion-state.json"
            state_path.write_text(json.dumps({"receipt_sha256": "f" * 64}))
            env_path = root / "github-env"
            env_path.write_text("")
            old_beta = catalog_bytes("beta", "1.0.5")
            other_stable = catalog_bytes("stable", "1.0.4")
            release = {"tag_name": "candidate-beta-123-2", "draft": True}

            job = promotion.Promotion.__new__(promotion.Promotion)
            job.root = root
            job.final = final
            job.source = "a" * 40
            job.digest = "b" * 64
            job.build = {"version": "1.0.6"}
            job.channel = "beta"
            job.branch = "main"
            with (patch.object(promotion.candidate, "require_compliance"),
                  patch.object(promotion.candidate, "verify", return_value={}),
                  patch.object(promotion, "public_read", side_effect=[old_beta, other_stable]),
                  patch.object(job, "releases", return_value=[]),
                  patch.object(job, "resolve", return_value=release),
                  patch.object(job, "require_body"),
                  patch.object(job, "compare_assets"),
                  patch.object(promotion, "preflight"),
                  patch.dict(os.environ, {"PREVIOUS_MANIFEST_SHA": hashlib.sha256(old_beta).hexdigest(),
                                          "GITHUB_ENV": str(env_path)})):
                job.ready()
            expected = publication_binding(
                job.source, "f" * 64, job.digest, "beta",
                hashlib.sha256(old_beta).hexdigest(), hashlib.sha256(other_stable).hexdigest())
            self.assertEqual(env_path.read_text(), f"LITCH_PUBLICATION_BINDING={expected}\n")

            env_path.write_text("")
            with (patch.object(promotion.candidate, "require_compliance"),
                  patch.object(promotion.candidate, "verify", return_value={}),
                  patch.object(promotion, "public_read", side_effect=[old_beta, other_stable]),
                  patch.object(job, "releases", return_value=[]),
                  patch.object(job, "resolve", return_value=release),
                  patch.object(job, "require_body"),
                  patch.object(job, "compare_assets"),
                  patch.object(promotion, "preflight"),
                  patch.dict(os.environ, {"PREVIOUS_MANIFEST_SHA": "0" * 64,
                                          "GITHUB_ENV": str(env_path)})):
                with self.assertRaises(PublicationError):
                    job.ready()
            self.assertEqual(env_path.read_text(), "")

    def test_live_beta_archive_receipt_binds_both_beta_and_stable_catalogs(self):
        for channel in ("beta", "stable"):
            with self.subTest(channel=channel), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                job = promotion.Promotion.__new__(promotion.Promotion)
                job.root = root
                source = "a" * 40
                beta_catalog = catalog_bytes("beta", "1.0.6")
                stable_catalog = catalog_bytes("stable", "1.0.6")
                raw_catalog = beta_catalog if channel == "beta" else stable_catalog
                image_sha = json.loads(raw_catalog)["artifact"]["sha256"]
                build = {"repository": channels.workflow.REPO, "source_sha": source,
                         "channel": "beta", "version": "1.0.6", "notes_status": "draft",
                         "build_execution": {"run_id": "123", "run_attempt": "2"},
                         "files": {"assets/firmware_beta.bin": image_sha}}
                build_raw = json.dumps(build, sort_keys=True).encode()
                build_sha = hashlib.sha256(build_raw).hexdigest()
                manifest_name = "manifest_beta.json" if channel == "beta" else "manifest.json"
                final = {"source_sha": source, "channel": channel, "version": "1.0.6",
                         "notes_status": "reviewed", "build_receipt_sha256": build_sha,
                         "files": {f"catalog/{manifest_name}": hashlib.sha256(raw_catalog).hexdigest()}}
                contents = {"build-candidate.json": build_raw, manifest_name: raw_catalog,
                            "candidate.json": json.dumps(final, sort_keys=True).encode()}
                release = {"id": 9, "tag_name": identity.release_tag(channel, "1.0.6", "123", "2"),
                           "target_commitish": source, "draft": False,
                           "assets": [{"name": name, "size": len(raw),
                                       "digest": "sha256:" + hashlib.sha256(raw).hexdigest()}
                                      for name, raw in contents.items()]}

                def download(_release, name, destination):
                    destination.mkdir(parents=True, exist_ok=True)
                    path = destination / name
                    path.write_bytes(contents[name])
                    return path

                with (patch.object(job, "download", side_effect=download),
                      patch.object(promotion, "require_tag_source"),
                      patch.object(promotion, "public_read", return_value=raw_catalog)):
                    result = job.verified_live_release(
                        release, channel, "1.0.6", expected_source=source,
                        expected_build_sha=build_sha)
                self.assertEqual(result, build)
                with (patch.object(job, "download", side_effect=download),
                      patch.object(promotion, "require_tag_source"),
                      patch.object(promotion, "public_read", return_value=raw_catalog)):
                    with self.assertRaises(PublicationError):
                        job.verified_live_release(
                            release, channel, "1.0.6", expected_source=source,
                            expected_build_sha="0" * 64)


if __name__ == "__main__":
    unittest.main()
