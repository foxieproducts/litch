"""Regression checks for focused native configuration and cache guardrails."""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run as native


class NativeConfigureTest(unittest.TestCase):
    def test_selected_targets_and_pch_are_explicit_and_verification_runs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ("test_all_native", "test_alpha", "test_beta"):
                main = root / "test" / name / "test_main.cpp"
                main.parent.mkdir(parents=True)
                main.touch()
            for setting, expected in ((None, "ON"), ("0", "OFF"), ("1", "ON")):
                environment = {} if setting is None else {"LITCH_NATIVE_PCH": setting}
                with self.subTest(setting=setting), mock.patch.dict(os.environ, environment, clear=True), \
                     mock.patch.object(native, "ROOT", root), \
                     mock.patch.object(sys, "argv", ["run.py", "-f", "test_alph*", "-f", "test_beta", "--build-only"]), \
                     mock.patch.object(native.shutil, "which", return_value=None), \
                     mock.patch.object(native.subprocess, "run") as execute:
                    self.assertEqual(native.main(), 0)
                    calls = [call.args[0] for call in execute.call_args_list]
                    self.assertEqual(calls[0], [sys.executable, root / "tools/idf6/verify_litch_max.py", root])
                    self.assertIn("-DLITCH_NATIVE_TARGETS=test_alpha;test_beta", calls[1])
                    self.assertIn(f"-DLITCH_NATIVE_PCH={expected}", calls[1])
                    self.assertEqual(calls[2][-3:], ["--target", "test_alpha", "test_beta"])

    def test_fast_flags_and_escape_hatches(self):
        cases = (
            ({}, "-O1", "ON"),
            ({"LITCH_DEV_FAST": "0"}, "", "OFF"),
            ({"CI": "1", "LITCH_DEV_FAST": "1"}, "", "OFF"),
            ({"CXXFLAGS": "-O3 -Wall"}, "-O3 -Wall", "ON"),
            ({"CXXFLAGS": "-Os"}, "-Os", "ON"),
            ({"CXXFLAGS": "-fsanitize=address"}, "-fsanitize=address", "OFF"),
            ({"CFLAGS": "--coverage"}, "", "OFF"),
            ({"LDFLAGS": "-fprofile-instr-generate"}, "", "OFF"),
            ({"LITCH_NATIVE_PCH": "0"}, "-O1", "OFF"),
            ({"LITCH_DEV_FAST": "0", "LITCH_NATIVE_PCH": "1"}, "", "ON"),
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "test/test_all_native").mkdir(parents=True)
            (root / "test/test_all_native/test_main.cpp").touch()
            for env, flags, pch in cases:
                with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True), \
                     mock.patch.object(native, "ROOT", root), \
                     mock.patch.object(sys, "argv", ["run.py", "--all", "--build-only"]), \
                     mock.patch.object(native.shutil, "which", return_value=None), \
                     mock.patch.object(native.subprocess, "run") as execute:
                    self.assertEqual(native.main(), 0)
                    configure = execute.call_args_list[1].args[0]
                    self.assertIn("-DCMAKE_BUILD_TYPE=Debug", configure)
                    self.assertIn(f"-DCMAKE_CXX_FLAGS={flags}", configure)
                    self.assertIn(f"-DLITCH_NATIVE_PCH={pch}", configure)

    def test_invalid_fast_and_pch_rejected(self):
        for env in ({"LITCH_DEV_FAST": "yes"}, {"LITCH_NATIVE_PCH": "yes"}):
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True), \
                 mock.patch.object(sys, "argv", ["run.py", "--all"]), \
                 mock.patch.object(native.subprocess, "run") as execute:
                if "LITCH_DEV_FAST" in env:
                    with self.assertRaises(SystemExit):
                        native.main()
                else:
                    self.assertEqual(native.main(), 1)
                execute.assert_not_called()

    def test_compiler_and_toolchain_changes_reject_existing_cache(self):
        with tempfile.TemporaryDirectory() as directory, mock.patch.dict(os.environ, {}, clear=True):
            root = Path(directory)
            toolchain = root / "toolchain.cmake"
            toolchain.write_text("first")
            os.environ["CMAKE_TOOLCHAIN_FILE"] = str(toolchain)
            initial = native.compiler_environment(root)
            (root / "CMakeCache.txt").write_text(f"LITCH_NATIVE_COMPILER_ENV:STRING={initial}\n")
            native.check_compiler_environment(root, initial)
            toolchain.write_text("second")
            with self.assertRaisesRegex(ValueError, "fresh --build-dir"):
                native.check_compiler_environment(root, native.compiler_environment(root))
            toolchain.write_text("first")
            os.environ["CXX"] = "different-compiler"
            with self.assertRaisesRegex(ValueError, "fresh --build-dir"):
                native.check_compiler_environment(root, native.compiler_environment(root))

    def test_unidentified_cache_with_explicit_compiler_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory, mock.patch.dict(os.environ, {"CC": "cc"}, clear=True):
            root = Path(directory)
            (root / "CMakeCache.txt").write_text("CMAKE_C_COMPILER:FILEPATH=/usr/bin/cc\n")
            with self.assertRaisesRegex(ValueError, "no compiler fingerprint"):
                native.check_compiler_environment(root, native.compiler_environment(root))


if __name__ == "__main__":
    unittest.main()
