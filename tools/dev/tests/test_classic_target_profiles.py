"""Keep the shipping S3 engine and pairing configuration tied to the native build."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[3]


class ClassicTargetProfiles(unittest.TestCase):
    def test_native_build_selects_the_qualified_scalar_engine(self):
        cmake = (ROOT / "tools/idf6/main/CMakeLists.txt").read_text()
        for flag in ("NNUE", "SEARCH_1_1", "REVERSE_FUTILITY", "QUICK_LEVELS",
                     "RUST_SEARCH", "MATE_THREAT"):
            self.assertIn(f"-DLITCH_CLASSIC_{flag}=1", cmake)
        self.assertNotIn("-DLITCH_MAX_ENABLE_S3_PIE", cmake)
        self.assertNotIn("-DLITCH_CLASSIC_LEVEL11_MS", cmake)

    def test_native_sdk_retains_shipping_partition_and_pairing_limits(self):
        defaults = (ROOT / "tools/idf6/sdkconfig.defaults").read_text().splitlines()
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="../../tools/partitions/partitions-8MB-ota-spiffs.csv"', defaults)
        self.assertIn("CONFIG_BT_NIMBLE_MAX_BONDS=3", defaults)
        self.assertIn("CONFIG_BT_NIMBLE_MAX_CCCDS=18", defaults)
