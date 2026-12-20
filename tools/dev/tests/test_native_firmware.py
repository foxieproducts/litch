"""Exercise local native build promotion without launching compilers or hardware."""

from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock

from tools.dev import native_firmware
from tools.dev.runner import DevError


class NativeFirmwareTests(unittest.TestCase):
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
