"""Pinned SDK C bodies with explicit native seams; physical BLE remains required."""

import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
REPO = Path(os.environ.get("LITCH_ATT_TEST_REPO", str(HERE.parents[2])))
WITNESS = Path(os.environ.get("LITCH_ATT_TEST_WITNESS", str(REPO)))
MIDDLEWARE = Path(os.environ.get("LITCH_ATT_TEST_MIDDLEWARE",
                                 str(REPO / "tools/idf6/harden_nimble_repeat_pairing.py")))
FIXTURE = HERE / "fixtures/nimble_237/att_host"
MODULE = runpy.run_path(str(MIDDLEWARE))


class SdkAttWitnessTests(unittest.TestCase):
    def test_actual_sdk_original_and_observed_seams(self):
        with tempfile.TemporaryDirectory(prefix="litch_sdk_att_proof_") as temporary:
            env = dict(os.environ)
            env.update(LITCH_PROOF_REPO=str(REPO), LITCH_PROOF_WITNESS=str(WITNESS),
                       LITCH_PROOF_MIDDLEWARE=str(MIDDLEWARE), LITCH_PROOF_SDK=str(FIXTURE),
                       LITCH_PROOF_HARNESS=str(HERE / "fixtures/nimble_237/att_corpus.c"),
                       LITCH_PROOF_OUTPUT=temporary)
            result = subprocess.run([sys.executable, str(HERE / "sdk_att_corpus.py")],
                                    env=env, text=True, capture_output=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("PASS 9 scenarios", result.stdout)

    def test_drift_fails_closed(self):
        for name in ("ble_att.c", "ble_att_svr.c"):
            original = (FIXTURE / "src" / name).read_bytes()
            for source in (b"", original + b"\n"):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    MODULE["ObserveAttSource"](name, source)

    def test_copy_preserves_sdk_and_incremental_timestamp(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            package = root / "NimBLE-Arduino"
            shutil.copytree(FIXTURE, package / "src/nimble/nimble/host")
            (package / "library.properties").write_text("name=NimBLE-Arduino\nversion=2.3.7\n")
            for name in ("ble_att.c", "ble_att_svr.c"):
                source = package / "src/nimble/nimble/host/src" / name
                original = source.read_bytes()
                destination = MODULE["WriteObservedAttSource"](package, root / "build", name)
                timestamp = destination.stat().st_mtime_ns
                self.assertEqual(destination.read_bytes(), MODULE["ObserveAttSource"](name, original))
                MODULE["WriteObservedAttSource"](package, root / "build", name)
                self.assertEqual(destination.stat().st_mtime_ns, timestamp)
                self.assertEqual(source.read_bytes(), original)
            (package / "library.properties").write_text("name=NimBLE-Arduino\nversion=2.3.8\n")
            with self.assertRaises(ValueError):
                MODULE["WriteObservedAttSource"](package, root / "unsupported", "ble_att.c")
            self.assertFalse((root / "unsupported").exists())


if __name__ == "__main__":
    unittest.main()
