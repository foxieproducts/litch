from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS / "tests")]

import firmware_artifact as artifact
import github_promotion as promotion
import release_identity as identity
from firmware_publication import PublicationError
from test_firmware_artifact import make_esp32s3_image


VERSION = "1.0.6"


def catalog(channel: str, marker: str, version: str = VERSION) -> bytes:
    firmware = artifact.inspect_firmware_bytes(make_esp32s3_image(marker.encode()))
    notes_raw = f"Version: {version}\n\nApproved unchanged customer notes.\n".encode()
    notes = artifact.ReleaseNotesArtifact(len(notes_raw), hashlib.sha256(notes_raw).hexdigest())
    origin = promotion.candidate.PUBLIC_BASE_URL
    names = artifact.release_names(channel, version, firmware.sha256, notes.sha256)
    manifest_name = names["manifest"]
    manifest = artifact.build_manifest(
        artifact=firmware, channel=channel, version=version,
        manifest_url=f"{origin}/{manifest_name}",
        firmware_url=f"{origin}/{names['firmware_immutable']}",
        notes_url=f"{origin}/{names['notes_immutable']}", notes=notes,
    )
    return artifact.render_manifest_json(manifest).encode()


def release(tag: str, source: str, receipt: str, published_at: str) -> dict:
    return {
        "tag_name": tag, "target_commitish": source, "draft": False,
        "prerelease": identity.parse_release_tag(tag)[0] == "beta",
        "published_at": published_at, "id": len(tag) + int(published_at[8:10]),
        "body": "Approved immutable notes",
        "assets": [{"name": "build-candidate.json", "size": 8,
                    "digest": "sha256:" + receipt}],
    }


def archived_release(tag: str, source: str, run: str, marker: str,
                     published_at: str) -> tuple[dict, dict[str, bytes], str]:
    manifest_name = "manifest_beta.json" if identity.parse_release_tag(tag)[0] == "beta" else "manifest.json"
    manifest_bytes = catalog("beta" if manifest_name == "manifest_beta.json" else "stable", marker)
    manifest = json.loads(manifest_bytes)
    firmware = make_esp32s3_image(marker.encode())
    names = artifact.release_names("beta", VERSION, manifest["artifact"]["sha256"],
                                   manifest["notes"]["sha256"])
    build = {"repository": promotion.candidate.REPOSITORY, "source_sha": source,
             "target": "esp32s3", "channel": "beta", "version": VERSION,
             "notes_base_sha": source,
             "notes_status": "draft", "build_execution": {"run_id": run, "run_attempt": "1"},
             "files": {"assets/firmware_beta.bin": manifest["artifact"]["sha256"]}}
    build_raw = json.dumps(build, sort_keys=True).encode()
    build_sha = hashlib.sha256(build_raw).hexdigest()
    final = {"source_sha": source, "channel": identity.parse_release_tag(tag)[0],
             "version": VERSION, "notes_status": "reviewed", "build_receipt_sha256": build_sha,
             "files": {f"catalog/{manifest_name}": hashlib.sha256(manifest_bytes).hexdigest()}}
    final_raw = json.dumps(final, sort_keys=True).encode()
    assets = {"build-candidate.json": build_raw, manifest_name: manifest_bytes,
              names["firmware_immutable"]: firmware,
              "candidate.json": final_raw}
    rows = [{"name": name, "size": len(data), "digest": "sha256:" + hashlib.sha256(data).hexdigest()}
            for name, data in assets.items()]
    record = {"tag_name": tag, "target_commitish": source, "draft": False,
              "prerelease": identity.parse_release_tag(tag)[0] == "beta",
              "published_at": published_at, "id": int(run), "body": "Approved immutable notes",
              "assets": rows}
    return record, assets, build_sha


class RepeatWorkflowTests(unittest.TestCase):
    def test_published_repeat_then_stable_catch_up_preserves_archive_and_ignores_stale_draft(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo = root / "source"
            repo.mkdir()
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            subprocess.run(["git", "-C", str(repo), "config", "user.name", "Repeat Fixture"], check=True)
            subprocess.run(["git", "-C", str(repo), "config", "user.email", "repeat@example.invalid"], check=True)

            def commit(label: str) -> str:
                (repo / "fixture.txt").write_text(label)
                subprocess.run(["git", "-C", str(repo), "add", "fixture.txt"], check=True)
                subprocess.run(["git", "-C", str(repo), "commit", "-q", "-m", label], check=True)
                return subprocess.run(["git", "-C", str(repo), "rev-parse", "HEAD"],
                                      check=True, capture_output=True, text=True).stdout.strip()

            source_a, source_b, source_c = commit("A"), commit("B"), commit("C")
            git_patch = patch.object(
                promotion.candidate, "git",
                side_effect=lambda _root, *args: subprocess.run(
                    ["git", "-C", str(repo), *args], check=True, capture_output=True,
                    timeout=15).stdout,
            )

            # A is the legacy published Beta. All records remain immutable as B and C append.
            release_a, assets_a, receipt_a = archived_release(
                "fw-beta-1.0.6", source_a, "1", "A", "2026-01-01T00:00:00Z")
            archived_assets = {release_a["tag_name"]: assets_a}
            records = [release_a]
            archive_a = (release_a["tag_name"], release_a["target_commitish"],
                         release_a["assets"][0]["digest"])
            restore = promotion.Promotion.__new__(promotion.Promotion)
            restore.root, restore.source, restore.digest, restore.channel = root / "restore", source_a, receipt_a, "beta"
            restore.root.mkdir()
            restore.original = restore.root / "firmware-candidate"
            restore.build = {"version": VERSION}
            restore.cutover_proof = None

            def archived_download(_release, name, destination):
                destination.mkdir(parents=True, exist_ok=True)
                path = destination / name
                path.write_bytes(assets_a[name])
                return path

            with (patch.object(restore, "releases", return_value=[release_a]),
                  patch.object(restore, "download", side_effect=archived_download)):
                archived, raw, restored_build = restore.archived_build_receipt()
            self.assertIs(archived, release_a)
            self.assertEqual(raw, assets_a["build-candidate.json"])
            self.assertEqual(restored_build["source_sha"], source_a)
            with (patch.object(restore, "releases", return_value=[release_a]),
                  patch.object(restore, "download", side_effect=archived_download),
                  patch.object(promotion.candidate, "draft_notes", return_value=b"Recovered notes.")):
                restore.restore_archived_build()
            restored = restore.original
            self.assertEqual((restored / "candidate.json").read_bytes(), assets_a["build-candidate.json"])
            self.assertTrue(any((restored / "assets").glob("firmware_beta_*.bin")))
            live = {"beta": catalog("beta", "A"),
                    "stable": catalog("stable", "prior-1.0.5", "1.0.5")}

            def begin(run: str, channel: str, source: str, receipt: str,
                      history: list[dict], marker: str) -> tuple[promotion.Promotion, dict]:
                job = promotion.Promotion.__new__(promotion.Promotion)
                job.root = root / f"job-{channel}-{run}"
                job.root.mkdir()
                job.original = job.root / "original"
                job.final = job.root / "final"
                job.final.mkdir()
                job.source, job.digest, job.channel = source, receipt, channel
                job.run_id, job.run_attempt, job.branch = run, "1", "main"
                job.cutover_root = job.cutover_proof = None
                job.build = {"version": VERSION, "channel": "beta", "files": {},
                             "input_sha256": {},
                             "build_execution": {"run_id": run, "run_attempt": "1"}}
                job.draft_tag = f"candidate-{channel}-{run}-1"
                job.final_tag = identity.release_tag(channel, VERSION)
                job.notes = job.root / "reviewed-notes.md"
                job.context = job.root / "notes-context.json"
                (job.final / "catalog").mkdir()
                (job.final / "catalog" / ("manifest_beta.json" if channel == "beta" else "manifest.json"))\
                    .write_bytes(catalog(channel, marker))
                body = "Approved unchanged notes for A-stable."
                draft = {"tag_name": job.draft_tag, "target_commitish": source, "draft": True,
                         "prerelease": channel == "beta", "id": int(run), "body": body,
                         "html_url": "https://example.invalid/review",
                         "name": f"Review firmware {VERSION} for {channel}",
                         "assets": [{"name": "notes-context.json", "size": 128,
                                     "digest": "sha256:" + receipt}]}
                job._fixture_body = body

                def write_notes(_root, _original, _source, _digest, _channel, _base, output):
                    output.mkdir(parents=True)
                    (output / "notes.md").write_text(body)

                def gh_read(*args):
                    if args[:2] == ("release", "download"):
                        tag = args[2]
                        name = args[args.index("--pattern") + 1]
                        destination = Path(args[args.index("--dir") + 1])
                        (destination / name).write_bytes(archived_assets[tag][name])
                    return ""

                # prepare also calls git show-ref directly. Resolve tags in the
                # fixture so a real checkout's published tags cannot leak in.
                with (patch.dict(os.environ, {"GIT_DIR": str(repo / ".git"),
                                              "GIT_WORK_TREE": str(repo)}),
                      patch.object(job, "releases", return_value=history),
                      patch.object(job, "read_after_write", return_value=draft),
                      patch.object(job, "compare_assets"),
                      patch.object(promotion, "preflight"),
                      patch.object(promotion, "gh", side_effect=gh_read),
                      patch.object(promotion, "public_read", side_effect=lambda name, _limit: (
                          live["beta"] if name == "manifest_beta.json" else live["stable"])),
                      patch.object(promotion, "require_tag_source", side_effect=lambda tag, target:
                                   self.assertEqual(next(r["target_commitish"] for r in history
                                                         if r["tag_name"] == tag), target)),
                      patch.object(promotion, "summary"),
                      patch.object(promotion.candidate, "require_compliance"),
                      patch.object(promotion.candidate, "resolve_notes_base", return_value="f" * 40),
                      patch.object(promotion.candidate, "prepare_notes", side_effect=write_notes),
                      git_patch):
                    job.prepare("prepare-notes")
                # Model the owner-approved freeze boundary before `ready`.
                job.notes.write_text(body)
                self.assertEqual(job.notes.read_text(), body)
                return job, draft

            def ready(job: promotion.Promotion, history: list[dict], previous: bytes, other: bytes):
                (job.root / "promotion-state.json").write_text(json.dumps({"receipt_sha256": "f" * 64}))
                channel_manifest = "manifest_beta.json" if job.channel == "beta" else "manifest.json"
                archive = job.final / "catalog" / channel_manifest
                with (patch.object(job, "releases", return_value=history),
                      patch.object(job, "compare_assets"), patch.object(promotion, "preflight"),
                      patch.object(promotion, "public_read", side_effect=lambda name, _limit: (
                          previous if name == channel_manifest else other)),
                      patch.object(promotion, "gh", side_effect=lambda *args: (
                          (Path(args[args.index("--dir") + 1]) / args[args.index("--pattern") + 1]).write_bytes(
                              archived_assets[args[2]][args[args.index("--pattern") + 1]])
                          if args[:2] == ("release", "download") else "")),
                      patch.object(promotion, "require_tag_source", side_effect=lambda tag, target:
                                   self.assertEqual(next(r["target_commitish"] for r in history
                                                         if r["tag_name"] == tag), target)),
                      patch.object(promotion.candidate, "require_compliance"),
                      patch.object(promotion.candidate, "verify", return_value={}),
                      patch.dict(os.environ, {"PREVIOUS_MANIFEST_SHA": hashlib.sha256(previous).hexdigest(),
                                              "GITHUB_ENV": str(job.root / "github-env")}),
                      git_patch):
                    job.ready()
                self.assertTrue((job.root / "github-env").read_text().startswith("LITCH_PUBLICATION_BINDING="))
                self.assertNotEqual(previous, archive.read_bytes())

            def reject_stale_stable(history: list[dict], previous: bytes, other: bytes):
                stale_job = promotion.Promotion.__new__(promotion.Promotion)
                stale_job.root = root / "stale-stable-A"
                stale_job.root.mkdir()
                stale_job.final = stale_job.root / "final"
                (stale_job.final / "catalog").mkdir(parents=True)
                (stale_job.final / "catalog/manifest.json").write_bytes(catalog("stable", "A"))
                stale_job.original = stale_job.root / "original"
                stale_job.source, stale_job.digest, stale_job.channel = source_a, receipt_a, "stable"
                stale_job.run_id, stale_job.run_attempt, stale_job.branch = "1", "1", "main"
                stale_job.cutover_root = stale_job.cutover_proof = None
                stale_job.build = {"version": VERSION, "channel": "beta", "files": {}, "input_sha256": {}}
                stale_job.draft_tag, stale_job.final_tag = "candidate-stable-1-1", "fw-stable-1.0.6"
                stale_job.notes = stale_job.root / "reviewed-notes.md"
                stale_job.notes.write_text("Approved unchanged notes for A-stable.")
                (stale_job.root / "promotion-state.json").write_text(json.dumps({"receipt_sha256": "f" * 64}))
                with (patch.object(stale_job, "releases", return_value=history),
                      patch.object(stale_job, "compare_assets"), patch.object(promotion, "preflight"),
                      patch.object(promotion, "public_read", side_effect=lambda name, _limit: (
                          previous if name == "manifest.json" else other)),
                      patch.object(promotion, "gh", side_effect=lambda *args: (
                          (Path(args[args.index("--dir") + 1]) / args[args.index("--pattern") + 1]).write_bytes(
                              archived_assets[args[2]][args[args.index("--pattern") + 1]])
                          if args[:2] == ("release", "download") else "")),
                      patch.object(promotion, "require_tag_source", side_effect=lambda tag, target:
                                   self.assertEqual(next(r["target_commitish"] for r in history
                                                         if r["tag_name"] == tag), target)),
                      patch.object(promotion.candidate, "require_compliance"),
                      patch.object(promotion.candidate, "verify", return_value={}),
                      patch.dict(os.environ, {"PREVIOUS_MANIFEST_SHA": hashlib.sha256(previous).hexdigest(),
                                              "GITHUB_ENV": str(stale_job.root / "github-env")}),
                      git_patch):
                    with self.assertRaisesRegex(PublicationError, "source differs from the reviewed candidate"):
                        stale_job.ready()

            # Same-version Beta B uses a new source and run identity, then becomes the latest Beta.
            beta_b, assets_b, receipt_b = archived_release(
                identity.release_tag("beta", VERSION, "2", "1"), source_b, "2", "B",
                "2026-01-02T00:00:00Z")
            archived_assets[beta_b["tag_name"]] = assets_b
            job_beta_b, draft_beta_b = begin("2", "beta", source_b, receipt_b, records, "B")
            self.assertEqual(job_beta_b.final_tag, "fw-beta-1.0.6-r2-1")
            ready(job_beta_b, [*records, draft_beta_b], live["beta"], live["stable"])
            records.append(beta_b)
            live["beta"] = catalog("beta", "B")

            # An old Stable draft for A has unchanged text but cannot satisfy B's run/source identity.
            stale = {"tag_name": "candidate-stable-1-1", "target_commitish": source_a,
                     "draft": True, "prerelease": False, "id": 1,
                     "body": "Approved unchanged notes for A-stable.", "name": f"Review firmware {VERSION} for stable",
                     "assets": [{"name": "notes-context.json", "size": 128,
                                 "digest": "sha256:" + "1" * 64}]}
            reject_stale_stable([*records, stale], live["stable"], live["beta"])
            stable_b, draft_stable_b = begin("2", "stable", source_b, receipt_b,
                                             [*records, stale], "B-stable")
            self.assertEqual(stable_b.final_tag, "fw-stable-1.0.6")
            self.assertNotEqual(stable_b.draft_tag, stale["tag_name"])
            self.assertEqual(draft_stable_b["body"], stale["body"])
            ready(stable_b, [*records, stale, draft_stable_b], live["stable"], live["beta"])
            stable_b_release, stable_assets_b, stable_receipt_b = archived_release(
                identity.release_tag("stable", VERSION), source_b, "2", "B",
                "2026-01-03T00:00:00Z")
            self.assertEqual(stable_receipt_b, receipt_b)
            stable_artifact = json.loads(stable_assets_b["manifest.json"])["artifact"]
            beta_artifact = json.loads(assets_b["manifest_beta.json"])["artifact"]
            self.assertEqual(tuple(stable_artifact[key] for key in ("sha256", "image_sha256", "size_bytes")),
                             tuple(beta_artifact[key] for key in ("sha256", "image_sha256", "size_bytes")))
            archived_assets[stable_b_release["tag_name"]] = stable_assets_b
            records.append(stable_b_release)
            live["stable"] = catalog("stable", "B")

            # C repeats Beta, then the matching Stable candidate catches up to that exact Beta build.
            beta_c, assets_c, receipt_c = archived_release(
                identity.release_tag("beta", VERSION, "4", "1"), source_c, "4", "C",
                "2026-01-04T00:00:00Z")
            archived_assets[beta_c["tag_name"]] = assets_c
            beta_c_job, draft_beta_c = begin("4", "beta", source_c, receipt_c, records, "C")
            self.assertEqual(beta_c_job.final_tag, "fw-beta-1.0.6-r4-1")
            ready(beta_c_job, [*records, draft_beta_c], live["beta"], live["stable"])
            records.append(beta_c)
            live["beta"] = catalog("beta", "C")

            stable_c, draft_stable_c = begin("4", "stable", source_c, receipt_c, records, "C")
            self.assertEqual(stable_c.final_tag, "fw-stable-1.0.6-r4-1")
            ready(stable_c, [*records, draft_stable_c], live["stable"], live["beta"])
            stable_c_release, stable_assets_c, stable_receipt_c = archived_release(
                identity.release_tag("stable", VERSION, "4", "1"), source_c, "4", "C",
                "2026-01-05T00:00:00Z")
            self.assertEqual(stable_receipt_c, receipt_c)
            stable_artifact = json.loads(stable_assets_c["manifest.json"])["artifact"]
            beta_artifact = json.loads(assets_c["manifest_beta.json"])["artifact"]
            self.assertEqual(tuple(stable_artifact[key] for key in ("sha256", "image_sha256", "size_bytes")),
                             tuple(beta_artifact[key] for key in ("sha256", "image_sha256", "size_bytes")))
            records.append(stable_c_release)
            tags = [record["tag_name"] for record in records]
            self.assertEqual(tags[:3], ["fw-beta-1.0.6", "fw-beta-1.0.6-r2-1", "fw-stable-1.0.6"])
            self.assertEqual((release_a["tag_name"], release_a["target_commitish"],
                              release_a["assets"][0]["digest"]), archive_a)
            self.assertEqual(identity.latest_release(records, "beta")["tag_name"], "fw-beta-1.0.6-r4-1")
            self.assertEqual(identity.latest_release(records, "stable")["tag_name"],
                             "fw-stable-1.0.6-r4-1")


if __name__ == "__main__":
    unittest.main()
