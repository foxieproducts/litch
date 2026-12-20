"""Factory and deployed installations must use distinct S3 write regions."""

from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from tools.dev import rom_flash
from tools.dev.tests.test_rom_flash import DirectRunner


class S3InstallationTests(unittest.TestCase):
    def test_deployed_update_does_not_rewrite_factory_metadata(self):
        with TemporaryDirectory() as temporary:
            build = Path(temporary)
            for name in ("firmware.bin", "bootloader.bin"):
                (build / name).write_bytes(b"example")
            runner = DirectRunner()
            rom_flash.flash_s3_direct(runner, ("esptool",), rom_flash.EsptoolDialect(5, (5, 3, 1)),
                                      port="/dev/selected", build_dir=build, factory=False)
        commands = [tuple(str(arg) for arg in argv) for argv in runner.calls]
        self.assertFalse(any("erase-flash" in argv for argv in commands))
        write = next(argv for argv in commands if "write-flash" in argv)
        self.assertIn("0x10000", write)
        self.assertNotIn("0x0", write)
        self.assertNotIn("0x8000", write)
