"""Exercise development session invalidation without an SDK or device."""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

from tools.dev import firmware_iteration as iteration
from tools.dev.runner import DevError


class FirmwareIterationTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.cache = self.root / "downloads"
        self.toolchain = self.root / "compiler"
        for directory in ("src", "include", "include/firmware", "tools/idf6", "variants",
                          "tools/partitions", "lib/cortex", "lib/PCA95x5", "downloads",
                          "lib/SparkFun_Ambient_Light_Sensor_Arduino_Library",
                          "compiler/bin", "compiler/lib/gcc/xtensa-esp-elf"):
            (self.root / directory).mkdir(parents=True, exist_ok=True)
        self.source = self.root / "src/main.cpp"
        self.source.write_text("first")
        self.header = self.root / "include/shared.hpp"
        self.header.write_text("first")
        self.compiler = self.toolchain / "bin/xtensa-esp32s3-elf-gcc"
        self.compiler.write_text("compiler")
        self.archive = self.cache / "sdk.zip"
        self.archive.write_bytes(b"pinned")
        pins = {"archives": [{"name": "esp-idf", "version": "6.1.1", "directory": "sdk",
                              "archive": "sdk.zip", "sha256": hashlib.sha256(b"pinned").hexdigest()}]}
        (self.root / "tools/idf6/dependencies.json").write_text(json.dumps(pins))
        self.git_stub = mock.patch.object(iteration.subprocess, "check_output", return_value="baseline")
        for stub in (mock.patch.object(iteration, "_tool", return_value=self.compiler), self.git_stub):
            stub.start()
            self.addCleanup(stub.stop)

    def snapshot(self):
        return iteration._inputs(self.root, self.cache)

    def test_changed_existing_source_and_shared_header_incremental_unless_backdated(self):
        first = self.snapshot()
        for path in (self.source, self.header):
            with self.subTest(path=path):
                path.write_text("new content")
                current = self.snapshot()
                timestamp = path.stat().st_mtime_ns
                self.assertTrue(iteration._reusable(first, current, timestamp - 1))
                self.assertFalse(iteration._reusable(first, current, timestamp))
                first = current

    def test_graph_configuration_dependencies_and_tools_force_clean_builds(self):
        for name in ("src/new.cpp", "include/new_header.h", iteration.VERSION_HEADER,
                     "tools/idf6/sdkconfig.defaults", "tools/idf6/main.cmake",
                     "variants/board.h", "lib/cortex/common.hpp", "tools/partitions/profile.csv",
                     "compiler/lib/gcc/xtensa-esp-elf/cc1plus"):
            with self.subTest(name=name):
                first = self.snapshot()
                (self.root / name).write_text("changed")
                current = self.snapshot()
                self.assertFalse(iteration._reusable(first, current, 0))
                self.assertFalse(iteration._reusable(current, first, 0))
        baseline = self.snapshot()
        timestamp = self.compiler.stat().st_mtime_ns
        self.compiler.write_text("new tool")
        os.utime(self.compiler, ns=(timestamp, timestamp))
        self.assertFalse(iteration._reusable(baseline, self.snapshot(), 0))
        self.git_stub.stop()
        def git(*args):
            subprocess.run(["git", "-c", "user.email=tests@example.invalid", "-c",
                            "user.name=Dev Tests", *args], cwd=self.root, check=True, capture_output=True)
        git("init", "-q", "-b", "main")
        git("commit", "-q", "--allow-empty", "-m", "fixture")
        first = self.snapshot()
        git("switch", "-q", "-c", "other")
        second = self.snapshot()
        self.assertEqual(first[0]["head"], second[0]["head"])
        self.assertFalse(iteration._reusable(first, second, 0))
        git("commit", "-q", "--allow-empty", "-m", "updated fixture")
        self.assertFalse(iteration._reusable(second, self.snapshot(), 0))

    def test_bad_archive_and_symlinked_project_input_are_rejected(self):
        self.archive.write_bytes(b"corrupt")
        with self.assertRaisesRegex(DevError, "SHA-256"):
            self.snapshot()
        self.archive.write_bytes(b"pinned")
        (self.root / "src/swapped.h").symlink_to(self.header)
        with self.assertRaisesRegex(DevError, "source link"):
            self.snapshot()

    def test_malformed_state_and_environment_changes_invalidate(self):
        current = self.snapshot()
        for saved in (None, [], [None, {}], [{}, {"src/main.cpp": []}],
                      [current[0], {"src/main.cpp": None}]):
            self.assertFalse(iteration._reusable(saved, current, 0))
        self.assertFalse(iteration._reusable(current, current, None))
        with mock.patch.dict(os.environ, {"CXXFLAGS": "-DCHANGED"}):
            self.assertFalse(iteration._reusable(current, self.snapshot(), 0))

    def test_incremental_reports_missing_cache_and_expected_io_errors(self):
        self.archive.unlink()
        with mock.patch.object(iteration, "_private_session", return_value=self.root), \
             mock.patch.object(iteration, "_cache", return_value=self.cache):
            with self.assertRaisesRegex(DevError, "Missing pinned offline archive"):
                iteration.build_incremental(self.root, mock.Mock())
        for error in (OSError("unavailable"), ValueError("invalid JSON"), TypeError("invalid shape"),
                      StopIteration(), subprocess.CalledProcessError(1, ["git"])):
            with self.subTest(error=type(error).__name__), \
                 mock.patch.object(iteration, "_build_incremental", side_effect=error):
                with self.assertRaisesRegex(DevError, "Cannot build local S3 firmware"):
                    iteration.build_incremental(self.root, mock.Mock())

    def test_warm_pass_rechecks_engine_and_audits_and_generated_edits_start_fresh(self):
        builds = []
        commands = []
        def run(argv, **kwargs):
            commands.append(tuple(map(str, argv)))
            if str(argv[1]).endswith("/build.py"):
                work = argv[argv.index("--work") + 1]
                self.assertFalse(work.exists())
                builds.append(work)
                (work / "build/config").mkdir(parents=True)
                (work / "build/litch_esp32s3.bin").write_bytes(b"result")
                (work / "build/config/sdkconfig.h").write_text("generated")
        def prompts(_):
            if len(builds) == 2:
                return "q"
            if any("-C" in argv for argv in commands):
                (builds[0] / "build/config/sdkconfig.h").write_text("tampered")
            return ""
        runner = mock.Mock()
        runner.run.side_effect = run
        with mock.patch("builtins.input", side_effect=prompts), \
             mock.patch.object(iteration, "qualify_native_firmware") as audit, \
             contextlib.redirect_stdout(io.StringIO()):
            iteration.session(self.root, self.cache, 1, runner)
        self.assertEqual(len(builds), 2)
        self.assertNotEqual(builds[0], builds[1])
        self.assertEqual(audit.call_count, 3)
        self.assertEqual(len(commands), 7)
        for index in (1, 2, 4, 6):
            self.assertIn("verify_litch_max.py", commands[index][1])
        self.assertIn("-C", commands[3])
        self.assertFalse(any(work.exists() for work in builds))

    def test_failures_abort_without_reusing_or_publishing(self):
        runner = mock.Mock()
        runner.run.side_effect = DevError("compile failed")
        with mock.patch.object(iteration, "qualify_native_firmware") as audit, \
             self.assertRaisesRegex(DevError, "compile failed"):
            iteration.session(self.root, self.cache, 1, runner)
        audit.assert_not_called()

    def test_private_session_rejects_links_and_foreign_permissions(self):
        with mock.patch.object(iteration.tempfile, "gettempdir", return_value=str(self.root)):
            directory = iteration._private_session(self.root)
            work = directory / "work"
            work.mkdir()
            work.chmod(0o775)  # A permissive umask is safe inside the private parent.
            self.assertEqual(iteration._private_session(self.root), directory)
            work.rmdir()
            (directory / "work").symlink_to(self.root, target_is_directory=True)
            with self.assertRaisesRegex(DevError, "Unsafe"):
                iteration._private_session(self.root)
            (directory / "work").unlink()
            directory.chmod(0o755)
            with self.assertRaisesRegex(DevError, "Unsafe"):
                iteration._private_session(self.root)

    def test_incremental_reuses_only_sealed_success_and_invalidates_on_failure(self):
        directory = self.root / "private"
        directory.mkdir()
        work = directory / "work"
        state = directory / "state.json"
        runner = mock.Mock()
        cold_builds = []
        def cold(argv, **kwargs):
            if not str(argv[1]).endswith("build.py"):
                return
            cold_builds.append(argv)
            work.mkdir()
            (work / "build").mkdir()
        runner.run.side_effect = cold
        with mock.patch.object(iteration, "_private_session", return_value=directory), \
             mock.patch.object(iteration, "_cache", return_value=self.cache), \
             mock.patch.object(iteration, "_inputs", return_value=({"tools": [("a", "b")]}, {})), \
             mock.patch.object(iteration, "_tree", return_value="seal"), \
             mock.patch.object(iteration, "qualify_native_firmware") as audit, \
             mock.patch.object(iteration, "_publish") as publish, \
             mock.patch.object(iteration, "_rebuild") as rebuild:
            iteration.build_incremental(self.root, runner)
            self.assertTrue(state.exists())
            iteration.build_incremental(self.root, runner)
            rebuild.assert_called_once()
            self.assertEqual(audit.call_count, 2)
            self.assertEqual(publish.call_count, 2)
            rebuild.side_effect = DevError("interrupted")
            with self.assertRaisesRegex(DevError, "interrupted"):
                iteration.build_incremental(self.root, runner)
            self.assertFalse(state.exists())
            self.assertEqual(publish.call_count, 2)
            iteration.build_incremental(self.root, runner)
            self.assertTrue(state.exists())
            self.assertEqual(len(cold_builds), 2)


if __name__ == "__main__":
    unittest.main()
