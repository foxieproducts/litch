from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import native_firmware
import relink_firmware
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "idf6"))
import capture_relink


class NativeFirmwareCliTests(unittest.TestCase):
    def test_relink_passes_idf_virtualenv_entrypoint_without_dereferencing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle = root / "bundle"
            project = bundle / "source/project"
            (project / "tools/idf6").mkdir(parents=True)
            (project / "tools/idf6/build.py").write_text("# fixture\n")
            (project / "tools/idf6/audit_firmware.py").write_text("# fixture\n")
            (bundle / "native_source.json").write_text(json.dumps({
                "source_sha": "a" * 40, "engine_commit": "b" * 40,
                "source_date_epoch": 1, "files": {},
            }))
            base_python = root / "python3"
            base_python.write_text("#!/bin/sh\n")
            venv_bin = root / "venv/bin"
            venv_bin.mkdir(parents=True)
            venv_python = venv_bin / "python"
            venv_python.symlink_to(base_python)
            work = root / "work"
            build_native_args = {
                "source_root": None, "component_source": None, "modified": False,
                "online": False, "jobs": 2, "idf_python": venv_python,
                "xtensa_bin": root / "xtensa", "ninja": root / "ninja",
            }
            def fake_run(_argv, **_kwargs):
                (work / "work/build").mkdir(parents=True, exist_ok=True)

            with mock.patch.object(native_firmware.subprocess, "run", side_effect=fake_run) as run:
                native_firmware.build_native(bundle, work, root / "cache", **build_native_args)
            invoked = run.call_args_list[0].args[0]
            index = invoked.index("--idf-python")
            self.assertEqual(invoked[index + 1], str(venv_python))
            self.assertNotEqual(invoked[index + 1], str(venv_python.resolve()))
            self.assertEqual(run.call_args_list[0].kwargs["env"]["PYTHONDONTWRITEBYTECODE"], "1")
            audit = run.call_args_list[1].args[0]
            self.assertEqual(audit[-2:], ["--nm", str(build_native_args["xtensa_bin"].resolve() /
                                                         "xtensa-esp32s3-elf-nm")])

    def test_capture_distinguishes_activated_from_pinned_container(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = "espressif/idf:v6.1.1@sha256:" + "a" * 64
            path = root / "tools/idf6/container-image.txt"
            path.parent.mkdir(parents=True)
            path.write_text(image + "\n")
            self.assertEqual(capture_relink.selected_build_environment(root, {}), {
                "build_environment": "activated", "builder_image": None,
                "reproduction_image": image,
            })
            self.assertEqual(capture_relink.selected_build_environment(root, {
                "LITCH_RELEASE_DOCKER_IMAGE": image,
            }), {"build_environment": "docker", "builder_image": image,
                "reproduction_image": image})
            with self.assertRaisesRegex(ValueError, "differs"):
                capture_relink.selected_build_environment(root, {
                    "LITCH_RELEASE_DOCKER_IMAGE": "espressif/idf:wrong",
                })

    def test_native_capture_audit_schema_matches_idf_audit_producer(self):
        artifacts = {"firmware.bin": {"sha256": "a" * 64},
                     "partition-table.bin": {"sha256": "b" * 64}}
        audit = {"artifact": {"sha256": "a" * 64}, "partition_table_sha256": "b" * 64}
        self.assertTrue(native_firmware.audit_matches_artifacts(audit, artifacts))
        mismatched = {**audit, "partition_sha256": audit["partition_table_sha256"]}
        del mismatched["partition_table_sha256"]
        self.assertFalse(native_firmware.audit_matches_artifacts(mismatched, artifacts))

    def test_modified_arduino_rebuild_writes_image_and_overlay_receipt(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle, work, output = root / "bundle", root / "work", root / "output"
            bundle.mkdir()
            (bundle / "native_relink.json").write_text(json.dumps({
                "source_sha": "a" * 40, "engine_sha": "b" * 40,
                "firmware_sha256": "c" * 64,
            }))
            elf = b"rebuilt elf"
            image = bytearray(0xd0)
            image[0xb0:0xd0] = bytes.fromhex(native_firmware.sha256(elf))
            image = bytes(image)

            def fake_build(_bundle, work_dir, _cache, **_kwargs):
                overlay = work_dir / "work/arduino-source-overlay.json"
                overlay.parent.mkdir(parents=True)
                overlay.write_text('{"changed_files":[{"path":"src/example.c"}]}')
                result = work_dir / "work/build/litch_esp32s3.bin"
                result.parent.mkdir(parents=True)
                result.write_bytes(image)
                result.with_suffix(".elf").write_bytes(elf)
                return result

            argv = ["native_firmware.py", "--bundle", str(bundle), "--output", str(output),
                    "--work", str(work), "--cache", str(root / "cache"), "--modified",
                    "--component-source", str(root / "arduino")]
            with mock.patch.object(sys, "argv", argv), \
                    mock.patch.object(native_firmware, "build_native", side_effect=fake_build):
                self.assertEqual(native_firmware.main(), 0)

            self.assertEqual((output / "firmware.bin").read_bytes(), image)
            receipt = json.loads((output / "rebuild.json").read_text())
            self.assertEqual(receipt["firmware_sha256"], native_firmware.sha256(image))
            self.assertTrue(receipt["modified"])
            self.assertEqual(receipt["arduino_source_overlay"]["changed_files"][0]["path"],
                             "src/example.c")

    def test_pristine_rebuild_normalizes_only_admitted_elf_digest(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle, work, output = root / "bundle", root / "work", root / "output"
            bundle.mkdir()
            (bundle / "native_relink.json").write_text(json.dumps({
                "source_sha": "a" * 40, "engine_sha": "b" * 40,
                "firmware_sha256": "c" * 64, "original_elf_sha256": "d" * 64,
            }))
            raw = b"raw rebuilt image"
            normalized = b"admitted normalized image"

            def fake_build(_bundle, work_dir, _cache, **_kwargs):
                result = work_dir / "work/build/litch_esp32s3.bin"
                result.parent.mkdir(parents=True)
                result.write_bytes(raw)
                result.with_suffix(".elf").write_bytes(b"fresh elf")
                return result

            argv = ["native_firmware.py", "--bundle", str(bundle), "--output", str(output),
                    "--work", str(work), "--cache", str(root / "cache")]
            with mock.patch.object(sys, "argv", argv), \
                    mock.patch.object(native_firmware, "build_native", side_effect=fake_build), \
                    mock.patch.object(relink_firmware, "verify_original_image", return_value=normalized) as verify:
                self.assertEqual(native_firmware.main(), 0)

            verify.assert_called_once_with(raw, native_firmware.sha256(b"fresh elf"),
                                           "d" * 64, "c" * 64)
            self.assertEqual((output / "firmware.bin").read_bytes(), normalized)
            receipt = json.loads((output / "rebuild.json").read_text())
            self.assertEqual(receipt["firmware_sha256"], native_firmware.sha256(normalized))
            self.assertFalse(receipt["modified"])

    def test_public_dispatcher_accepts_component_only_modified_source(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle = root / "bundle"
            bundle.mkdir()
            (bundle / "bundle.json").write_text('{"build_system":"idf6"}')
            real_python = root / "real-python"
            real_python.write_text("#!/bin/sh\n")
            venv_python = root / "venv/bin/python"
            venv_python.parent.mkdir(parents=True)
            venv_python.symlink_to(real_python)
            argv = ["relink_firmware.py", "--bundle", str(bundle), "--output", str(root / "out"),
                    "--work", str(root / "work"), "--cache", str(root / "cache"),
                    "--idf-python", str(venv_python), "--modified", "--component-source", str(root / "arduino")]
            with mock.patch.object(sys, "argv", argv), \
                    mock.patch.object(relink_firmware.subprocess, "run") as run:
                self.assertEqual(relink_firmware.main(), 0)
            command = run.call_args.args[0]
            self.assertIn("--component-source", command)
            self.assertNotIn("--source", command)
            self.assertEqual(command[command.index("--idf-python") + 1], str(venv_python))


if __name__ == "__main__":
    unittest.main()
