"""Exercise local native build promotion without launching compilers or hardware."""

import hashlib
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch

from tools.dev import native_firmware
from tools.dev.runner import DevError


class NativeFirmwareTests(unittest.TestCase):
    def test_incremental_is_explicit_and_never_used_for_prepare(self):
        root = Path("/unused")
        runner = Mock()
        with patch("tools.dev.firmware_iteration.build_incremental") as incremental:
            native_firmware.run_native_firmware(root, runner, incremental=True)
            incremental.assert_called_once_with(root, runner)
        runner.run.assert_not_called()
        with patch("tools.dev.firmware_iteration.build_incremental") as incremental, \
             patch.object(native_firmware, "_cache", return_value=Path("/unused-cache")):
            native_firmware.run_native_firmware(root, runner, prepare_only=True, incremental=True)
            incremental.assert_not_called()
            self.assertIn("--prepare-only", runner.run.call_args.args[0])

    def test_archive_cache_follows_pins_and_preserves_local_overrides(self):
        with TemporaryDirectory() as directory, patch.dict(os.environ, {}, clear=True):
            home = Path(directory).resolve()
            os.environ["XDG_CACHE_HOME"] = str(home)
            a, b = home / "one", home / "two"
            for root in (a, b):
                (root / "tools/idf6").mkdir(parents=True)
                (root / "tools/idf6/dependencies.json").write_text("same pins")
            shared = native_firmware._cache(a)
            self.assertEqual(shared, native_firmware._cache(b))
            self.assertFalse(shared.exists())
            (b / "tools/idf6/dependencies.json").write_text("different pins")
            self.assertNotEqual(shared, native_firmware._cache(b))
            legacy = shared.parent / hashlib.sha256(os.fsencode(a)).hexdigest()[:16]
            legacy.mkdir(parents=True)
            self.assertEqual(native_firmware._cache(a), legacy)
            os.environ["LITCH_RELEASE_CACHE"] = str(home / "explicit")
            self.assertEqual(native_firmware._cache(a), home / "explicit")
            self.assertEqual(native_firmware._cache(b), home / "explicit")

    def test_native_audit_precedes_publication_and_stale_tools_cannot_supply_images(self):
        with TemporaryDirectory() as checkout:
            root = Path(checkout)
            destination = native_firmware.firmware_build_directory(root)
            calls = []
            payload = b"first"
            reject = False

            def run(argv, **kwargs):
                calls.append(argv)
                if str(argv[1]).endswith("tools/idf6/build.py"):
                    self.assertNotIn("--online", argv)
                    work = argv[argv.index("--work") + 1]
                    self.assertFalse(work.exists())
                    self.assertFalse(work.is_relative_to(root))
                    for source in native_firmware._IMAGES:
                        path = work / "build" / source
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(payload)
                if str(argv[1]).endswith("tools/idf6/audit_firmware.py"):
                    self.assertIn("--release", argv)
                    if reject:
                        raise DevError("candidate rejected")
                return Mock(stdout='{"total_size": 128}')

            runner = Mock()
            runner.run.side_effect = run
            native_firmware.run_native_firmware(root, runner)
            self.assertEqual((destination / "firmware.bin").read_bytes(), b"first")
            self.assertEqual((destination / "bootloader.bin").read_bytes(), b"first")
            first = destination.resolve()

            payload = b"second"
            reject = True
            with self.assertRaisesRegex(DevError, "candidate rejected"):
                native_firmware.run_native_firmware(root, runner)
            self.assertEqual(destination.resolve(), first)
            reject = False
            native_firmware.run_native_firmware(root, runner)
            self.assertFalse(first.exists())
            self.assertEqual((destination / "partitions.bin").read_bytes(), b"second")
            self.assertEqual((destination / "firmware.bin").read_bytes(), b"second")
            self.assertTrue(any(str(argv[1]).endswith("verify_usb_configuration.py") for argv in calls))
