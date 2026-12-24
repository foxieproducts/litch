from __future__ import annotations

import hashlib
import json
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import release_identity as identity
import official_candidate


def release(tag: str, published_at: str = "2026-12-01T00:00:00Z", *, draft: bool = False) -> dict:
    return {"tag_name": tag, "draft": draft, "published_at": None if draft else published_at}


def manifest_record(tag: str, manifest: dict, published_at: str = "2026-12-01T00:00:00Z") -> dict:
    raw = identity.artifact.render_manifest_json(manifest).encode("utf-8")
    return {"tag_name": tag, "draft": False, "published_at": published_at,
            "assets": [{"name": "manifest_beta.json", "size": len(raw),
                        "digest": "sha256:" + hashlib.sha256(raw).hexdigest()}]}


class RepeatReleaseIdentityTests(unittest.TestCase):
    def test_legacy_and_repeat_tag_round_trip_and_reject_malformed_values(self):
        self.assertEqual(identity.parse_release_tag("fw-beta-1.0.7"), ("beta", "1.0.7", None, None))
        self.assertEqual(identity.parse_release_tag("fw-stable-1.0.7-r123-2"),
                         ("stable", "1.0.7", "123", "2"))
        self.assertEqual(identity.parse_release_tag("fw-beta-0.8"), ("beta", "0.8", None, None))
        for tag in ("fw-beta-1.0.7-r0-1", "fw-beta-1.0.7-r1-0", "fw-beta-1.0.7-r01-1",
                    "fw-beta-1.0.7-r1", "fw-beta-1.0.7-r1-1-extra"):
            with self.subTest(tag=tag):
                self.assertIsNone(identity.parse_release_tag(tag))
        self.assertEqual(identity.release_tag("beta", "1.0.7"), "fw-beta-1.0.7")
        self.assertEqual(identity.release_tag("stable", "1.0.7", "123", "2"),
                         "fw-stable-1.0.7-r123-2")
        for args in (("beta", "1.0.7", "1", None), ("other", "1.0.7", None, None),
                     ("beta", "1.0.7", "01", "1")):
            with self.subTest(args=args), self.assertRaises(ValueError):
                identity.release_tag(*args)

    def test_latest_release_ignores_drafts_and_selects_repeats_and_version(self):
        old = release("fw-beta-1.0.6", "2026-11-20T00:00:00Z")
        original = release("fw-beta-1.0.7", "2026-11-21T00:00:00Z")
        repeat = release("fw-beta-1.0.7-r900-1", "2026-11-22T00:00:00Z")
        draft = release("fw-beta-1.0.7-r901-1", draft=True)
        history = [old, original, repeat, draft]
        self.assertIs(identity.latest_release(history, "beta"), repeat)
        self.assertIs(identity.latest_release(history, "beta", "1.0.7"), repeat)
        self.assertIs(identity.latest_release(history, "beta", "1.0.6"), old)
        self.assertIsNone(identity.latest_release(history, "stable"))

    def test_latest_release_refuses_malformed_duplicates_and_timestamp_ties(self):
        with self.assertRaisesRegex(ValueError, "malformed"):
            identity.latest_release([release("fw-beta-1.0.7-r0-1")], "beta")
        with self.assertRaisesRegex(ValueError, "duplicate"):
            identity.latest_release([release("fw-beta-1.0.7"), release("fw-beta-1.0.7")], "beta")
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            identity.latest_release([release("fw-beta-1.0.7"), release("fw-beta-1.0.8")], "beta")

    def test_repeat_does_not_consume_next_version_or_weaken_default_allocation(self):
        history = [release("fw-beta-1.0.6"), release("fw-beta-1.0.7", "2026-12-02T00:00:00Z"),
                   release("fw-beta-1.0.7-r901-1", "2026-12-03T00:00:00Z")]
        self.assertEqual(identity.next_beta_version(history), "1.0.8")
        self.assertEqual(identity.next_beta_version(history, series="1.0.7"), "1.0.7-1")
        identity.check_next_beta("1.0.7-1", history)
        with self.assertRaisesRegex(ValueError, "already published"):
            identity.check_next_beta("1.0.7", history)

    def test_same_version_preparation_requires_exact_live_beta_and_catalog(self):
        header = 'static constexpr const char* FIRMWARE_VERSION = "1.0.7";\n'
        live = {"schema_version": 1, "channel": "beta", "target": "esp32s3", "version": "1.0.7"}
        history = [release("fw-beta-1.0.6", "2026-11-20T00:00:00Z"),
                   release("fw-beta-1.0.7", "2026-11-21T00:00:00Z"),
                   manifest_record("fw-beta-1.0.7-r901-1", live, "2026-11-22T00:00:00Z")]
        updated = identity.firmware_update(header, "1.0.7", history, live, None, None)
        self.assertEqual(updated, header)
        for records, manifest in (
            (history[:-2], live),
            (history, {**live, "version": "1.0.6"}),
            (history, {**live, "channel": "stable"}),
        ):
            with self.subTest(records=records[-1]["tag_name"], version=manifest.get("version")):
                with self.assertRaises(ValueError):
                    identity.firmware_update(header, "1.0.7", records, manifest, None, None)

    def test_same_version_repeat_rejects_wrong_or_non_unique_manifest_asset_proof(self):
        header = 'static constexpr const char* FIRMWARE_VERSION = "1.0.7";\n'
        live = {"schema_version": 1, "channel": "beta", "target": "esp32s3", "version": "1.0.7"}
        exact = manifest_record("fw-beta-1.0.7-r901-1", live)
        for assets in ([], [exact["assets"][0], exact["assets"][0]],
                       [{**exact["assets"][0], "digest": "sha256:" + "0" * 64}]):
            with self.subTest(assets=assets), self.assertRaises(ValueError):
                identity.firmware_update(header, "1.0.7", [{**exact, "assets": assets}], live, None, None)

    def test_notes_baseline_resolves_the_latest_run_keyed_tag(self):
        releases = [release("fw-beta-1.0.6", "2026-11-01T00:00:00Z"),
                    release("fw-beta-1.0.7", "2026-11-02T00:00:00Z"),
                    release("fw-beta-1.0.7-r901-1", "2026-11-03T00:00:00Z")]
        with patch.object(official_candidate, "git", return_value=b"a" * 40) as git:
            result = official_candidate.resolve_notes_base(Path("."), releases, "beta", "")
        self.assertEqual(result, "a" * 40)
        self.assertEqual(git.call_args.args[-1], "fw-beta-1.0.7-r901-1^{commit}")


if __name__ == "__main__":
    unittest.main()
