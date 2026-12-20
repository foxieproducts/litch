"""Actual NimBLE 2.3.7 ATT TX body: preserve ownership and recover busy state."""

import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tarfile
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
FIXTURE = HERE / "fixtures/nimble_237/att_tx_error.c"
MIDDLEWARE = HERE.parent / "harden_nimble_repeat_pairing.py"
MODULE = runpy.run_path(str(MIDDLEWARE))
PINNED_MEMBER = "NimBLE-Arduino-2.3.7/src/nimble/nimble/host/src/ble_att_cmd.c"
PINNED_STATUS_MEMBER = "NimBLE-Arduino-2.3.7/src/nimble/nimble/host/include/host/ble_hs.h"
PINNED_HCI_MEMBER = "NimBLE-Arduino-2.3.7/src/nimble/esp_port/esp-hci/src/esp_nimble_hci.c"


def pinned_function_body(source: bytes) -> bytes:
    begin = b"/* PINNED_SOURCE_BEGIN */\n"
    end = b"\n/* PINNED_SOURCE_END */"
    start = source.index(begin) + len(begin)
    finish = source.index(end, start)
    return source[start:finish]


class NimbleAttTxErrorTests(unittest.TestCase):
    def test_pinned_function_transform_and_error_recovery(self):
        fixture = FIXTURE.read_bytes()
        original = pinned_function_body(fixture)
        transformed = MODULE["ObserveAttTxErrorBody"](original)
        self.assertIn(b"if (rc != 0 && litch_set_client_att_busy)", transformed)
        self.assertNotIn(b"assert(rc == 0)", transformed)
        self.assertEqual(original.count(b"ble_l2cap_tx(conn, chan, txom)"), 1)

        compile_fixture = fixture.replace(original, transformed, 1)
        compiler = shutil.which("clang++") or shutil.which("c++")
        self.assertIsNotNone(compiler, "a C++ compiler is required for this native SDK harness")
        with tempfile.TemporaryDirectory(prefix="litch_nimble_att_tx_") as temporary:
            root = Path(temporary)
            source = root / "att_tx_error.cpp"
            binary = root / "att_tx_error"
            source.write_bytes(compile_fixture)
            compile_result = subprocess.run(
                [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", str(source), "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(compile_result.returncode, 0,
                             compile_result.stdout + compile_result.stderr)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
        self.assertIn("direct hard error rolls back its new request busy flag", result.stdout)
        self.assertIn("successful request retains busy flag", result.stdout)
        self.assertIn("request while busy remains queued", result.stdout)
        self.assertIn("response hard error preserves unrelated in-flight request state", result.stdout)
        self.assertIn("queued HCI timeout consumes only failed item", result.stdout)
        self.assertIn("later response-driven wake sends next item", result.stdout)

    def test_function_drift_fails_closed(self):
        original = pinned_function_body(FIXTURE.read_bytes())
        with self.assertRaisesRegex(ValueError, "Unsupported ATT TX function body"):
            MODULE["ObserveAttTxErrorBody"](original + b"\n")

    @unittest.skipUnless(os.environ.get("LITCH_NIMBLE_237_ARCHIVE"),
                         "set LITCH_NIMBLE_237_ARCHIVE to validate the complete pinned SDK file")
    def test_full_pinned_sdk_file_transform_and_source_copy(self):
        archive = Path(os.environ["LITCH_NIMBLE_237_ARCHIVE"])
        with tarfile.open(archive, "r:gz") as tar:
            original = tar.extractfile(PINNED_MEMBER).read()
            status_header = tar.extractfile(PINNED_STATUS_MEMBER).read()
            hci_transport = tar.extractfile(PINNED_HCI_MEMBER).read()
        self.assertIn(b"#define BLE_HS_ETIMEOUT_HCI         19", status_header)
        self.assertIn(b"xSemaphoreTake(vhci_send_sem, NIMBLE_VHCI_TIMEOUT_MS / portTICK_PERIOD_MS)",
                      hci_transport)
        self.assertIn(b"rc = BLE_HS_ETIMEOUT_HCI", hci_transport)
        observed = MODULE["ObserveAttSource"]("ble_att_cmd.c", original)
        self.assertNotEqual(observed, original)
        self.assertIn(b"if (rc != 0 && litch_set_client_att_busy)", observed)
        with self.assertRaisesRegex(ValueError, "Unsupported ATT source"):
            MODULE["ObserveAttSource"]("ble_att_cmd.c", original + b"\n")

        with tempfile.TemporaryDirectory(prefix="litch_nimble_att_copy_") as temporary:
            root = Path(temporary)
            package = root / "NimBLE-Arduino"
            target = package / "src/nimble/nimble/host/src/ble_att_cmd.c"
            target.parent.mkdir(parents=True)
            target.write_bytes(original)
            (package / "library.properties").write_text(
                "name=NimBLE-Arduino\nversion=2.3.7\n")
            destination = MODULE["WriteObservedAttSource"](package, root / "build",
                                                             "ble_att_cmd.c")
            self.assertEqual(destination.read_bytes(), observed)
            self.assertEqual(target.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()
