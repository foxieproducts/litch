# SPDX-License-Identifier: MPL-2.0
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cortex_source as cortex


class CortexSourceTests(unittest.TestCase):
    def test_offline_pin_matches_the_consumed_headers_and_notices(self):
        commit = cortex.check(cortex.ROOT)
        cortex.check_app(cortex.APP, cortex.PRODUCT / "test/fixtures/connection_session_v4.csv", commit)

    def test_only_reviewed_blobs_from_the_selected_commit_are_imported(self):
        with tempfile.TemporaryDirectory() as temp:
            repo, dest = Path(temp) / "upstream", Path(temp) / "consumer"
            repo.mkdir()

            def git(*args):
                return subprocess.check_output(["git", "-C", str(repo), *args], text=True).strip()

            git("init", "--quiet")
            for name in cortex.compliance.CORTEX_FILES | cortex.APP_FILES | {"unrelated.txt"}:
                path = repo / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(name)
            git("add", ".", ":(exclude)" + cortex.OTA_DIAGNOSTICS)
            git("-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                "-c", "commit.gpgsign=false", "commit", "-qm", "prior companion")
            prior = git("rev-parse", "HEAD")
            git("add", cortex.OTA_DIAGNOSTICS)
            git("-c", "user.name=Fixture", "-c", "user.email=test@example.invalid",
                "-c", "commit.gpgsign=false", "commit", "-qm", "fixture")
            commit = git("rev-parse", "HEAD")
            (repo / "LICENSE").write_text("uncommitted")
            with self.assertRaises(ValueError):
                cortex.snapshot(repo, "HEAD")
            fixture = Path(temp) / "protocol.csv"
            app = Path(temp) / "app"
            fixture.write_text("changed protocol")
            with self.assertRaisesRegex(ValueError, "vectors changed"):
                cortex.update(repo, commit, dest, app, fixture)
            self.assertFalse(dest.exists())
            fixture.write_text(cortex.FIXTURE)
            cortex.update(repo, commit, dest, app, fixture)
            cortex.check_app(app, fixture, commit, repo)
            dest, app = Path(temp) / "prior-consumer", Path(temp) / "prior-app"
            # A Dart-only addition has no corresponding new firmware header.
            # Reproduce the preceding pin using the actual previous Git tree.
            for base, files in (
                (dest, cortex.snapshot(repo, prior)),
                (app, cortex.snapshot(repo, prior, cortex.APP_FILES - {cortex.OTA_DIAGNOSTICS})),
            ):
                for name, data in files.items():
                    if name == cortex.FIXTURE:
                        continue
                    path = base / (Path(name).name if base == app else name)
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(data)
            cortex.update(repo, commit, dest, app, fixture)
            self.assertEqual(cortex.check(dest, repo), commit)
            cortex.check_app(app, fixture, commit, repo)
            with self.assertRaisesRegex(ValueError, "revision"):
                cortex.check_app(app, fixture, "0" * 40)
            companions = cortex.OTA | cortex.OBJECTS | cortex.BLUETOOTH | cortex.DIAGNOSTICS | cortex.STORAGE
            for added in (cortex.SESSION, cortex.SYNC, *sorted(companions)):
                path = app / Path(added).name
                self.assertEqual(path.read_text(), added)
                path.unlink()
                with self.assertRaisesRegex(ValueError, "file set"):
                    cortex.update(repo, commit, dest, app, fixture)
                path.write_text(added)
            # Recreate prior generations with precisely their companion
            # file sets. Missing current files above must never imply migration.
            for generation in ("diagnostics", "bluetooth", "objects", "ota", "sync", "virtual"):
                removed = {"include/fxc/storage.hpp", "include/fxc/file_access.hpp"}
                companions = set(cortex.STORAGE)
                if generation != "diagnostics":
                    removed.update({"include/fxc/console_input_buffer.hpp", "include/fxc/crash_record.hpp",
                                    "include/fxc/support_history.hpp", "include/fxc/support_snapshot.hpp",
                                    "include/fxc/support_transfer.hpp"})
                    companions.update(cortex.DIAGNOSTICS)
                if generation not in ("diagnostics", "bluetooth"):
                    removed.update({"include/fxc/connection_epoch.hpp", "include/fxc/owner_pairing.hpp",
                                    "include/fxc/detail/owner_pairing_impl.hpp", "include/fxc/pairing_wire.hpp"})
                    companions.update(cortex.BLUETOOTH)
                if generation in ("ota", "sync", "virtual"):
                    removed.update({"include/fxc/object_framing.hpp", "include/fxc/object_transfer.hpp"})
                    companions.update(cortex.OBJECTS)
                if generation in ("sync", "virtual"):
                    removed.add("include/fxc/ota_transaction.hpp")
                    companions.update(cortex.OTA)
                if generation == "virtual":
                    removed.update({"include/fxc/state_sync.hpp", "include/fxc/retained_state.hpp"})
                    companions.update({cortex.SESSION, cortex.SYNC})
                for name in removed:
                    (dest / name).unlink()
                old = cortex.compliance.CORTEX_FILES - removed
                (dest / "SOURCE.json").write_bytes(cortex.snapshot(repo, commit, old)["SOURCE.json"])
                for name in companions:
                    (app / Path(name).name).unlink()
                old_app = cortex.APP_FILES - companions
                (app / "SOURCE.json").write_bytes(cortex.snapshot(repo, commit, old_app)["SOURCE.json"])
                cortex.update(repo, commit, dest, app, fixture)
                self.assertEqual(cortex.check(dest, repo), commit)
                cortex.check_app(app, fixture, commit, repo)
            original = (app / "LICENSE").read_bytes()
            (app / "LICENSE").unlink()
            with self.assertRaisesRegex(ValueError, "file set"):
                cortex.update(repo, commit, dest, app, fixture)
            (app / "LICENSE").write_bytes(original)
            fixture.write_text("new wire contract")
            with self.assertRaisesRegex(ValueError, "vectors"):
                cortex.check_app(app, fixture, commit)
            fixture.write_text(cortex.FIXTURE)
            (app / Path(cortex.DART).name).write_text("local edit")
            with self.assertRaisesRegex(ValueError, "companion"):
                cortex.update(repo, commit, dest, app, fixture)
            self.assertEqual((app / Path(cortex.DART).name).read_text(), "local edit")
            files = cortex.snapshot(repo, commit)
            self.assertNotIn("unrelated.txt", files)
            self.assertEqual(files["LICENSE"], b"LICENSE")
            for name, data in files.items():
                path = dest / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            self.assertEqual(cortex.check(dest, repo), commit)
            (dest / "LICENSE").write_text("local change")
            with self.assertRaisesRegex(ValueError, "differs"):
                cortex.check(dest)
            pin = json.loads(files["SOURCE.json"])
            pin["files"]["LICENSE"] = cortex.compliance.digest(b"local change")
            (dest / "SOURCE.json").write_bytes(cortex.compliance.canonical_json(pin))
            with self.assertRaisesRegex(ValueError, "upstream"):
                cortex.check(dest, repo)
