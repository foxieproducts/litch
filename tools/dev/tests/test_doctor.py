from __future__ import annotations

import tempfile
import unittest
from io import StringIO
from pathlib import Path
from unittest import mock

from tools.dev import doctor
from tools.dev.doctor import collect_checks, render_checks, Check
from tools.dev.runner import Runner


class DoctorTests(unittest.TestCase):
    def test_firmware_and_default_scopes_check_launcher_serial_once(self) -> None:
        for scope in ("firmware", "all", "hardware"):
            with self.subTest(scope=scope), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                runner = mock.Mock()
                runner.run.return_value.stdout = "passed"
                with (
                    mock.patch.object(doctor, "_compiler_check", return_value=Check("compiler", True, "15.2.0")),
                    mock.patch.object(doctor, "_esptool_check", return_value=Check("esptool", True, "4.9")),
                    mock.patch.object(doctor, "_flutter_check", return_value=Check("flutter", True, "stable")),
                    mock.patch.object(
                        doctor.importlib.util,
                        "find_spec",
                        side_effect=lambda name: None if name == "serial" else mock.sentinel.module,
                    ),
                ):
                    checks = collect_checks(root, scope, runner)

                serial_checks = [check for check in checks if check.name == "serial"]
                self.assertEqual(len(serial_checks), 1)
                self.assertFalse(serial_checks[0].ok)
                self.assertIn("./litch bootstrap firmware", serial_checks[0].remediation)
                self.assertIn(doctor.sys.executable, serial_checks[0].remediation)
                self.assertEqual("bleak" in {check.name for check in checks}, scope == "hardware")

    def test_missing_esptool_has_copy_pasteable_install_remediation(self) -> None:
        with mock.patch.object(doctor, "resolve_esptool_argv", return_value=None):
            check = doctor._esptool_check(Path("/repo"), mock.Mock())

        self.assertFalse(check.ok)
        self.assertIn("./litch bootstrap firmware", check.remediation)
        self.assertIn("python3 -m pip install 'esptool>=5,<6'", check.remediation)

    def test_firmware_scope_checks_esptool(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            runner = mock.Mock()
            runner.run.return_value.stdout = "Active USB configuration verification passed\n"
            runner.run.return_value.stderr = ""
            with (
                mock.patch.object(
                    doctor,
                    "_compiler_check",
                    return_value=Check("compiler", True, "15.2.0"),
                ),
                mock.patch.object(
                    doctor,
                    "_esptool_check",
                    return_value=Check("esptool", True, "5.3.1"),
                ) as esptool_check,
            ):
                checks = collect_checks(root, "firmware", runner)

        esptool_check.assert_called_once_with(root, runner)
        self.assertIn("esptool", {check.name for check in checks})

    def test_firmware_doctor_rejects_the_previous_compiler(self):
        runner = mock.Mock()
        with mock.patch.object(doctor.shutil, "which", return_value="/tools/xtensa-esp32s3-elf-gcc"):
            for banner, ok in (("xtensa-esp32s3-elf-gcc (crosstool-NG esp-15.2.0_20251204) 15.2.0", True),
                               ("xtensa-esp32s3-elf-gcc (crosstool-NG esp-2021r2-patch5) 8.4.0", False)):
                runner.run.return_value.stdout = banner
                self.assertEqual(doctor._compiler_check(Path("/repo"), runner).ok, ok)


    def test_firmware_doctor_reports_pinned_engine_failure_and_cache(self):
        with tempfile.TemporaryDirectory() as directory:
            workspace = mock.Mock(root=Path(directory))
            runner = mock.Mock()
            def invoke(argv, **kwargs):
                if str(argv[1]).endswith("verify_litch_max.py"):
                    raise doctor.DevError("wrong gitlink")
                return mock.Mock(stdout="passed", stderr="")
            runner.run.side_effect = invoke
            output = StringIO()
            with mock.patch("sys.stdout", output), self.assertRaisesRegex(doctor.DevError, "litch-max"):
                doctor.run_doctor(workspace, "firmware", runner)
            self.assertIn(str(doctor._cache(workspace.root)), output.getvalue())
            self.assertIn("wrong gitlink", output.getvalue())

    def test_render_includes_remediation_for_failure(self) -> None:
        rendered = render_checks((Check("thing", False, "missing", "install it"),))
        self.assertIn("FAIL thing", rendered)
        self.assertIn("remedy: install it", rendered)

    def test_host_contract_rejects_native_windows_and_wsl(self) -> None:
        for platform_name in ("win32", "cygwin", "msys"):
            with (
                self.subTest(platform=platform_name),
                mock.patch.object(doctor.sys, "platform", platform_name),
                mock.patch.object(
                    doctor.platform,
                    "release",
                    return_value="Windows-11",
                ),
            ):
                windows_host = doctor._host_check()
            self.assertFalse(windows_host.ok)
            self.assertIn("Windows", windows_host.remediation)

        with (
            mock.patch.object(doctor.sys, "platform", "linux"),
            mock.patch.object(
                doctor.platform,
                "release",
                return_value="6.6.0-microsoft-standard-WSL2",
            ),
        ):
            wsl = doctor._host_check()
        self.assertFalse(wsl.ok)
        self.assertIn("WSL", wsl.remediation)


if __name__ == "__main__":
    unittest.main()
