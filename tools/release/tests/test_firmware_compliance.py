from __future__ import annotations

from pathlib import Path
import gzip
import io
import json
import os
import struct
import shutil
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import firmware_compliance as compliance
import relink_firmware
import native_firmware
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "idf6"))
from verify_litch_max import verify_native_source_manifest
import build as native_build
from test_firmware_artifact import make_esp32s3_image

FIXTURE_LICENSE = b"Synthetic admission fixture; not a license grant.\n"


def make_engine_fixture(root: Path) -> None:
    """Use a real local gitlink with a synthetic grant; never fetch remotely."""
    source = Path(__file__).resolve().parents[3]
    engine = root / "lib/litch-max"
    if engine.exists():
        shutil.rmtree(engine)
    engine.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["git", "clone", "--quiet", "--shared", str(source / "lib/litch-max"),
                    str(engine)], check=True, capture_output=True)
    (engine / "LICENSE").write_bytes(FIXTURE_LICENSE)
    subprocess.run(["git", "-C", str(engine), "add", "LICENSE"], check=True)
    subprocess.run(["git", "-C", str(engine), "-c", "user.name=Fixture",
                    "-c", "user.email=fixture@example.invalid", "-c", "commit.gpgsign=false",
                    "-c", "core.hooksPath=/dev/null", "commit", "--quiet", "-m", "Synthetic grant"],
                   check=True)
    (root / ".gitmodules").write_text('[submodule "lib/litch-max"]\n'
        '    path = lib/litch-max\n    url = https://github.com/foxieproducts/litch-max.git\n')


def make_bundle_fixture(directory: Path, firmware_sha256: str, source_sha: str,
                        license_text: bytes | None = FIXTURE_LICENSE,
                        litch_max_license_text: bytes | None = FIXTURE_LICENSE,
                        source_root: Path | None = None) -> Path:
    """Small synthetic content for asset-integrity tests, never a legal clearance."""
    files = {name: f"fixture {name}\n".encode() for name in compliance.REQUIRED_FILES}
    files["source/arduino/cores/esp32/main.cpp"] = b"void fixture() {}\n"
    files["source/libraries/NeoPixelBus/src/NeoPixelBus.h"] = b"// synthetic header\n"
    policy = json.loads(compliance.SOURCE_POLICY_PATH.read_text())
    source_root = source_root or Path(__file__).resolve().parents[3]
    revision = subprocess.check_output(["git", "-C", str(source_root), "rev-parse", "HEAD"], text=True).strip()
    snapshot = json.loads(compliance.source_snapshot(source_root, revision))
    # Only the synthetic Arduino 2.x fixture needs these retired paths. The
    # frozen opening-book baseline retains the exact original header bytes.
    legacy_headers = {}
    for header in ("fixed_string.hpp", "format.hpp"):
        old = f"third_party/foxie_embedded/include/foxie_embedded/{header}"
        frozen = f"tools/engine_knowledge/historical/baseline/lib/foxie_embedded/include/foxie_embedded/{header}"
        legacy_headers["lib/litch-max/" + old] = "lib/litch-max/" + frozen
        snapshot["files"][old] = snapshot["files"][frozen]
    files["notices/litch-max.snapshot.json"] = compliance.canonical_json(snapshot)
    for name in policy["first_party_files"] + policy["vendor_files"]:
        path = source_root / legacy_headers.get(name, name)
        files["source/project/" + name] = (path.read_bytes()
            if name.startswith("lib/litch-max/") else b"// synthetic source\n")
    for name in policy["opening_book_baseline"]["files"]:
        baseline_root = source_root / policy["opening_book_baseline"]["local_root"]
        files["source/opening_book_baseline/" + name] = (baseline_root / name).read_bytes()
    files["notices/opening_book_baseline.json"] = compliance.canonical_json({
        "head": policy["opening_book_baseline"]["source_sha"],
        "files": {name: compliance.digest(files["source/opening_book_baseline/" + name])
                  for name in policy["opening_book_baseline"]["files"]}})
    files["installation/otadata.bin"] = compliance.installation_selector()
    files["objects/application.o"] = b"synthetic object fixture\n"
    for relative, row in compliance.litch_max_legal_records().items():
        if relative == "lib/litch-max/LICENSE":
            continue
        legal_root = source_root if relative.startswith("lib/litch-max/") else Path(__file__).resolve().parents[3]
        content = (legal_root / relative).read_bytes()
        files["notices/" + row["sha256"] + ".txt"] = content
        if relative.endswith("mcu_max_provenance.md"):
            files["notices/mcu_max_provenance.md"] = content
    if license_text is None:
        files.pop("notices/LITCH-LICENSE.txt", None)
    else:
        files["notices/LITCH-LICENSE.txt"] = license_text
    if litch_max_license_text is None:
        files.pop("notices/LITCH-MAX-LICENSE.txt", None)
    else:
        files["notices/LITCH-MAX-LICENSE.txt"] = litch_max_license_text
        files["notices/" + compliance.digest(litch_max_license_text) + ".txt"] = litch_max_license_text
    return compliance.write_bundle(files, source_sha, firmware_sha256, "e" * 64, directory)


def native_bundle_files(source_sha: str, firmware_sha: str) -> dict[str, bytes]:
    source_records = {
        "src/main.cpp": {"mode": "100644", "sha256": compliance.digest(b"main\n")},
        "lib/litch-max/CMakeLists.txt": {"mode": "100644", "sha256": compliance.digest(b"project(fixture)\n")},
        "lib/litch-max/LICENSE": {"mode": "100644", "sha256": compliance.digest(b"engine license\n")},
    }
    arduino_dependency = next(item for item in native_build.DEPENDENCIES
                              if item[0] == "arduino-component-4.0.0.zip")
    component_records = {"src/esp32-hal-misc.c": {
        "mode": "100644", "sha256": compliance.digest(b"void setup() {}\n")}}
    dependencies = [{"name": name, "url": url, "sha256": archive_sha}
                    for name, url, archive_sha, _ in native_build.DEPENDENCIES]
    dependency_licenses = []
    upstream_license = b"upstream license\n"
    for name, url, archive_sha, _ in native_build.DEPENDENCIES:
        is_arduino = name == "arduino-component-4.0.0.zip"
        dependency_licenses.append({"archive": name, "archive_sha256": archive_sha,
            "upstream_url": url,
            "license_status": "captured" if is_arduino else
                "No standalone LICENSE/COPYING/NOTICE file was present in the pinned archive.",
            "licenses": ([{"path": "notices/upstream/arduino-component-4.0.0.zip/LICENSE.txt",
                "sha256": compliance.digest(upstream_license),
                "size_bytes": len(upstream_license)}] if is_arduino else [])})
    files = {
        "native_source.json": compliance.canonical_json({
            "schema_version": 1, "source_sha": source_sha, "engine_commit": "c" * 40,
            "source_date_epoch": 1, "files": source_records}),
        "native_relink.json": compliance.canonical_json({
            "build_system": "idf6", "source_sha": source_sha,
            "engine_sha": "c" * 40, "firmware_sha256": firmware_sha,
            "idf_version": "6.1.1",
            "toolchain": "xtensa-esp-elf-gcc 15.2.0 esp-15.2.0_20251204",
            "build_environment": "docker",
            "builder_image": compliance.NATIVE_BUILDER_IMAGE,
            "reproduction_image": compliance.NATIVE_BUILDER_IMAGE,
            "dependency_licenses": dependency_licenses,
            "dependencies": dependencies,
            "component_source_sha256": compliance.digest(compliance.canonical_json({
                "schema_version": 1, "component": "ARDUINO_COMPONENT",
                "archive": "arduino-component-4.0.0.zip", "archive_sha256": arduino_dependency[2],
                "files": component_records}))}),
        "component_source.json": compliance.canonical_json({
            "schema_version": 1, "component": "ARDUINO_COMPONENT",
            "archive": "arduino-component-4.0.0.zip", "archive_sha256": arduino_dependency[2],
            "files": component_records}),
        "source/project/src/main.cpp": b"main\n",
        "source/project/lib/litch-max/CMakeLists.txt": b"project(fixture)\n",
        "source/project/lib/litch-max/LICENSE": b"engine license\n",
        "source/components/arduino/src/esp32-hal-misc.c": b"void setup() {}\n",
        "README.md": b"fixture\n", "INSTALL.md": b"fixture\n",
        "relink_firmware.py": b"fixture\n", "native_firmware.py": b"fixture\n",
        "firmware_artifact.py": b"fixture\n",
        "notices/NOTICE.md": b"fixture\n",
        "notices/sparkfun_veml6030.md": b"fixture attribution\n",
        "notices/LITCH-LICENSE.txt": b"first-party\n",
        "notices/LITCH-MAX-LICENSE.txt": b"engine\n",
    }
    cortex = Path(__file__).resolve().parents[3] / "lib/cortex"
    for name in sorted(compliance.CORTEX_FILES | {"SOURCE.json"}):
        data = (cortex / name).read_bytes()
        files["source/project/lib/cortex/" + name] = data
        source_records["lib/cortex/" + name] = {"mode": "100644", "sha256": compliance.digest(data)}
    source = json.loads(files["native_source.json"])
    source["files"] = source_records
    files["native_source.json"] = compliance.canonical_json(source)
    files["notices/upstream/arduino-component-4.0.0.zip/LICENSE.txt"] = upstream_license
    supplemental = {}
    evidence = Path(__file__).resolve().parents[1] / "license_evidence/idf6"
    for relative, checksum in native_firmware.source_policy()["supplemental_notices"].items():
        member = "notices/native/" + relative
        files[member] = (evidence / relative).read_bytes()
        supplemental[member] = checksum
    recipe = json.loads(files["native_relink.json"])
    recipe["supplemental_notices"] = supplemental
    files["native_relink.json"] = compliance.canonical_json(recipe)
    return files


class FirmwareComplianceTests(unittest.TestCase):
    def test_cortex_bytes_and_license_are_required_even_after_rehashing_the_bundle(self):
        policy = compliance.digest(compliance.NATIVE_POLICY_PATH.read_bytes())
        source_sha, firmware_sha = "a" * 40, "b" * 64
        for name in ("LICENSE", "SOURCE.json", "PROVENANCE.md", "include/fxc/span.hpp"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp:
                files = native_bundle_files(source_sha, firmware_sha)
                source = json.loads(files["native_source.json"])
                relative = "lib/cortex/" + name
                if name.endswith(".hpp"):
                    files["source/project/" + relative] = b"changed"
                    source["files"][relative]["sha256"] = compliance.digest(b"changed")
                else:
                    del files["source/project/" + relative]
                    del source["files"][relative]
                files["native_source.json"] = compliance.canonical_json(source)
                with self.assertRaisesRegex(ValueError, "Cortex"):
                    compliance.write_bundle(files, source_sha, firmware_sha, "d" * 64, Path(tmp),
                        build_system="idf6", native_source_policy_sha256=policy)

    def test_pre_cortex_native_receipts_keep_their_original_source_selection(self):
        policy = compliance.native_inspection_policy(compliance.PRE_CORTEX_NATIVE_POLICY)
        self.assertNotIn("lib/cortex/", policy["project_prefixes"])
        self.assertIn("lib/cortex/", native_firmware.source_policy()["project_prefixes"])

    def test_native_source_policy_includes_partition_csv_used_by_cmake(self):
        policy = json.loads((Path(__file__).resolve().parents[1] /
                             "firmware_native_sources.json").read_text())
        self.assertIn("tools/partitions/partitions-8MB-ota-spiffs.csv", policy["project_files"])

    def test_native_portable_source_manifest_binds_file_set_bytes_modes_and_engine(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            files = {
                "src/main.cpp": ("100644", b"int main() { return 0; }\n"),
                "lib/litch-max/CMakeLists.txt": ("100644", b"project(fixture)\n"),
                "lib/litch-max/LICENSE": ("100644", b"fixture engine terms\n"),
            }
            for name, (mode, content) in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
                path.chmod(0o755 if mode == "100755" else 0o644)
            manifest = {"schema_version": 1, "source_sha": "a" * 40,
                        "engine_commit": "b" * 40, "source_date_epoch": 1,
                        "files": {name: {"mode": mode, "sha256": compliance.digest(content)}
                                  for name, (mode, content) in files.items()}}
            manifest_path = root.parent / (root.name + ".native-source.json")
            manifest_path.write_bytes(compliance.canonical_json(manifest))
            try:
                verified = verify_native_source_manifest(root, manifest_path, "a" * 40)
                self.assertEqual(verified["commit"], "b" * 40)
                (root / "src/main.cpp").write_bytes(b"tampered\n")
                with self.assertRaisesRegex(ValueError, "bytes differ"):
                    verify_native_source_manifest(root, manifest_path, "a" * 40)
            finally:
                manifest_path.unlink(missing_ok=True)

    def test_native_modified_source_accepts_only_content_edits_under_lib(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary) / "project"
            (root / "lib/example").mkdir(parents=True)
            (root / "src").mkdir()
            (root / "lib/example/library.cpp").write_text("original\n")
            (root / "src/main.cpp").write_text("main\n")
            base = {"source_sha": "a" * 40, "engine_commit": "b" * 40,
                    "source_date_epoch": 1, "files": {
                        "lib/example/library.cpp": {"mode": "100644", "sha256": compliance.digest(b"original\n")},
                        "src/main.cpp": {"mode": "100644", "sha256": compliance.digest(b"main\n")},
                    }}
            (root / "lib/example/library.cpp").write_text("modified library\n")
            modified = native_firmware.manifest_from_tree(root, base)
            self.assertNotEqual(modified["files"]["lib/example/library.cpp"]["sha256"],
                                base["files"]["lib/example/library.cpp"]["sha256"])
            (root / "src/main.cpp").write_text("modified app\n")
            with self.assertRaisesRegex(ValueError, "library sources"):
                native_firmware.manifest_from_tree(root, base)

    def test_pinned_arduino_overlay_changes_only_existing_component_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            prepared = root / "prepared"
            overlay = root / "overlay"
            prepared.mkdir()
            overlay.mkdir()
            original = b"void setup() {}\n"
            changed = b"void setup() { asm volatile(\"\"); }\n"
            (prepared / "src").mkdir()
            (overlay / "src").mkdir()
            (prepared / "src/esp32-hal-misc.c").write_bytes(original)
            (overlay / "src/esp32-hal-misc.c").write_bytes(changed)
            manifest = {"schema_version": 1, "component": "ARDUINO_COMPONENT",
                        "archive": "arduino-component-4.0.0.zip", "archive_sha256": "a" * 64,
                        "files": native_build.source_tree_records(prepared)}
            manifest_path = root / "component_source.json"
            manifest_path.write_bytes(compliance.canonical_json(manifest))
            receipt = native_build.apply_component_overlay(prepared, overlay, manifest_path)
            self.assertEqual(receipt["changed_files"][0]["path"], "src/esp32-hal-misc.c")
            self.assertEqual((prepared / "src/esp32-hal-misc.c").read_bytes(), changed)
            (prepared / "src/esp32-hal-misc.c").write_bytes(original)
            (overlay / "extra.c").write_text("new source\n")
            with self.assertRaisesRegex(ValueError, "file set"):
                native_build.apply_component_overlay(prepared, overlay, manifest_path)

    def test_exact_public_arduino_host_path_exceptions_are_hash_bound(self):
        with tempfile.TemporaryDirectory() as temporary:
            fixture = b"Example build path was /home/build\n"
            name = "source/components/arduino/example/README.md"
            with mock.patch.dict(compliance.NATIVE_PUBLIC_HOST_PATH_FIXTURES,
                                 {name: compliance.digest(fixture)}):
                compliance.reject_private_material(name, fixture)
                with self.assertRaisesRegex(ValueError, "host-path"):
                    compliance.reject_private_material(name, fixture + b"changed")
                with self.assertRaisesRegex(ValueError, "host-path"):
                    compliance.reject_private_material("source/components/arduino/other.md", fixture)
                with self.assertRaisesRegex(ValueError, "private key"):
                    # Construct the synthetic header without embedding a PEM marker in source.
                    label = b"PRIVATE KEY"
                    compliance.reject_private_material(name, b"-----BEGIN " + label + b"-----\nsecret")

    def test_native_compliance_descriptor_is_separate_and_policy_bound(self):
        source_sha = "a" * 40
        firmware_sha = "b" * 64
        policy_sha = compliance.digest(compliance.Path(__file__).resolve().parents[1].joinpath(
            "firmware_native_sources.json").read_bytes())
        files = native_bundle_files(source_sha, firmware_sha)
        with tempfile.TemporaryDirectory() as temporary:
            path = compliance.write_bundle(files, source_sha, firmware_sha, "d" * 64,
                Path(temporary), build_system="idf6", native_source_policy_sha256=policy_sha)
            result = compliance.inspect_bundle(path, firmware_sha, source_sha,
                expected_native_source_policy_sha256=policy_sha)
            self.assertEqual(result["build_system"], "idf6")
            with self.assertRaisesRegex(ValueError, "Cortex pin differs"):
                compliance.inspect_bundle(path, firmware_sha, source_sha,
                    expected_native_source_policy_sha256=policy_sha,
                    expected_cortex_pin_sha256="0" * 64)
            # The production workflow invokes official_candidate.py by filename,
            # so Python starts with tools/release on sys.path, not the checkout
            # root. Exercise the native dependency-pin import in that environment
            # without relying on PYTHONPATH inherited from a developer shell.
            child = textwrap.dedent("""
                import sys
                from pathlib import Path
                sys.path.insert(0, sys.argv[1])
                import firmware_compliance as compliance
                descriptor = compliance.inspect_bundle(
                    Path(sys.argv[2]), sys.argv[3], sys.argv[4],
                    expected_native_source_policy_sha256=sys.argv[5])
                assert descriptor["build_system"] == "idf6"
            """)
            child_env = os.environ.copy()
            child_env.pop("PYTHONPATH", None)
            child_result = subprocess.run(
                [sys.executable, "-c", child, str(Path(__file__).resolve().parents[1]), str(path),
                 firmware_sha, source_sha, policy_sha],
                cwd=temporary, env=child_env, capture_output=True, text=True)
            self.assertEqual(child_result.returncode, 0, child_result.stderr)
            relink = json.loads(files["native_relink.json"])
            relink.update({"build_environment": "activated", "builder_image": None})
            files["native_relink.json"] = compliance.canonical_json(relink)
            local_path = compliance.write_bundle(files, source_sha, firmware_sha, "d" * 64,
                Path(temporary), build_system="idf6", native_source_policy_sha256=policy_sha)
            local = compliance.inspect_bundle(local_path, firmware_sha, source_sha,
                expected_native_source_policy_sha256=policy_sha)
            self.assertEqual(local["build_system"], "idf6")
            relink["builder_image"] = compliance.NATIVE_BUILDER_IMAGE
            files["native_relink.json"] = compliance.canonical_json(relink)
            with self.assertRaisesRegex(ValueError, "relink recipe"):
                compliance.write_bundle(files, source_sha, firmware_sha, "d" * 64,
                    Path(temporary), build_system="idf6", native_source_policy_sha256=policy_sha)
            with self.assertRaisesRegex(ValueError, "source policy"):
                compliance.inspect_bundle(path, firmware_sha, source_sha,
                    expected_native_source_policy_sha256="e" * 64)

    def test_historical_source_policy_requires_the_authenticated_pre_nnue_snapshot(self):
        for digest in compliance.PRE_NNUE_RELINK_POLICIES:
            for other_snapshot in (None, "a" * 64):
                with self.assertRaisesRegex(ValueError, "relink policy"):
                    compliance.inspection_policy(digest, other_snapshot)
        with self.assertRaisesRegex(ValueError, "relink policy"):
            compliance.inspection_policy("a" * 64, compliance.PRE_NNUE_SNAPSHOT_SHA256)

    def test_legacy_bundle_supplies_original_sources_outside_lgpl_rebuild(self):
        # These actual linked sources were previously delivered only as objects.
        required = ("source/project/src/ble_ota_transaction.cpp",
                    "source/project/lib/foxie_embedded/src/settings_store_load.cpp",
                    "source/project/lib/litch-max/src/classic_game.cpp",
                    "source/project/lib/litch-max/third_party/foxie_embedded/include/foxie_embedded/format.hpp",
                    "source/project/lib/litch-max/vendor/mcu-max/src/mcu-max-position.c",
                    "source/project/lib/litch-max/tools/engine_knowledge/generate_kpk.cpp",
                    "source/project/lib/litch-max/tools/engine_knowledge/historical/generate_opening_book.py",
                    "source/opening_book_baseline/src/classic_chess_search.cpp")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            bundle = make_bundle_fixture(root / "complete", "a" * 64, "b" * 40)
            with tarfile.open(bundle, "r:gz") as archive:
                files = {item.name: archive.extractfile(item).read()
                         for item in archive if item.name != "bundle.json"}
            for index, member in enumerate(required):
                self.assertTrue(member in files, f"missing corresponding source: {member}")
                omitted = dict(files)
                omitted.pop(member)
                destination = root / f"omitted-{index}"
                with self.assertRaisesRegex(ValueError, "complete declared inventory|pinned snapshot"):
                    compliance.write_bundle(omitted, "b" * 40, "a" * 64, "e" * 64, destination)
                self.assertEqual(list(destination.iterdir()), [])
            for index, member in enumerate(("notices/mcu_max_provenance.md",
                    "notices/" + compliance.litch_max_legal_records()[
                        "lib/litch-max/vendor/mcu-max/LICENSE"]["sha256"] + ".txt")):
                omitted = dict(files)
                omitted.pop(member)
                with self.assertRaisesRegex(ValueError, "vendor notices"):
                    compliance.write_bundle(omitted, "b" * 40, "a" * 64, "e" * 64,
                                            root / f"omitted-notice-{index}")
            changed = dict(files)
            changed["source/project/lib/litch-max/src/classic_game.cpp"] += b"// changed\n"
            with self.assertRaisesRegex(ValueError, "pinned snapshot"):
                compliance.write_bundle(changed, "b" * 40, "a" * 64, "e" * 64, root / "changed-source")
            snapshot = json.loads(changed["notices/litch-max.snapshot.json"])
            snapshot["files"]["src/classic_game.cpp"]["sha256"] = compliance.digest(
                changed["source/project/lib/litch-max/src/classic_game.cpp"])
            changed["notices/litch-max.snapshot.json"] = compliance.canonical_json(snapshot)
            substituted = compliance.write_bundle(changed, "b" * 40, "a" * 64, "e" * 64,
                                                  root / "substituted-snapshot")
            with self.assertRaisesRegex(ValueError, "snapshot differs from the selected Git source"):
                compliance.inspect_bundle(substituted, "a" * 64, "b" * 40,
                    expected_litch_max_snapshot_sha256=compliance.digest(files["notices/litch-max.snapshot.json"]))
            files["notices/opening_book_baseline.json"] = b'{}\n'
            with self.assertRaisesRegex(ValueError, "complete declared inventory"):
                compliance.write_bundle(files, "b" * 40, "a" * 64, "e" * 64, root / "wrong-baseline")

    def test_licenses_are_bound_to_selected_sources(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            def git(*args):
                return subprocess.check_output(["git", "-c", "user.name=Fixture",
                    "-c", "user.email=fixture@example.invalid", "-c", "commit.gpgsign=false",
                    "-c", "core.hooksPath=/dev/null", *args], cwd=root)
            git("init", "--quiet")
            # Commits exist only in this disposable fixture repository.
            git("commit", "--quiet", "--allow-empty", "-m", "license fixture")
            source = git("rev-parse", "HEAD").decode().strip()
            with self.assertRaisesRegex(ValueError, "root LICENSE"):
                compliance.source_license(root, source)
            (root / "LICENSE").write_text("Synthetic license fixture; not a grant.\n")
            with self.assertRaisesRegex(ValueError, "root LICENSE"):
                compliance.source_license(root, source)
            git("add", "LICENSE")
            git("commit", "--quiet", "-m", "bind fixture license")
            source = git("rev-parse", "HEAD").decode().strip()
            expected = (root / "LICENSE").read_bytes()
            self.assertEqual(compliance.source_license(root, source), expected)
            with self.assertRaisesRegex(ValueError, "Litch-Max LICENSE"):
                compliance.source_license(root, source, "lib/litch-max/LICENSE")
            make_engine_fixture(root)
            git("add", "lib/litch-max", ".gitmodules")
            git("commit", "--quiet", "-m", "bind library fixture license")
            source = git("rev-parse", "HEAD").decode().strip()
            library_license = root / "lib/litch-max/LICENSE"
            self.assertEqual(compliance.source_license(root, source, "lib/litch-max/LICENSE"),
                             FIXTURE_LICENSE)
            library_license.write_bytes(FIXTURE_LICENSE + b"Uncommitted grant\n")
            with self.assertRaisesRegex(ValueError, "Litch-Max LICENSE"):
                compliance.source_license(root, source, "lib/litch-max/LICENSE")
            library_license.write_bytes(FIXTURE_LICENSE)
            (root / "LICENSE").write_bytes(expected + b"Uncommitted change\n")
            with self.assertRaisesRegex(ValueError, "root LICENSE"):
                compliance.source_license(root, source)

    def test_archive_requires_bounded_utf8_firstparty_license(self):
        with tempfile.TemporaryDirectory() as temporary:
            for index, invalid in enumerate((None, b"", b" \n\t", b"\xff", b"x" * (256 * 1024 + 1))):
                with self.subTest(case=index), self.assertRaises(ValueError):
                    make_bundle_fixture(Path(temporary) / str(index), "a" * 64, "b" * 40, invalid)
                with self.subTest(library_case=index), self.assertRaises(ValueError):
                    make_bundle_fixture(Path(temporary) / f"library-{index}", "a" * 64, "b" * 40,
                                        litch_max_license_text=invalid)
            expected = "Synthetic UTF-8 fixture — not a grant.\n".encode()
            bundle = make_bundle_fixture(Path(temporary) / "valid", "a" * 64, "b" * 40, expected)
            compliance.inspect_bundle(bundle, "a" * 64, "b" * 40)
            compliance.inspect_bundle(bundle, "a" * 64, "b" * 40,
                                      expected_license_sha256=compliance.digest(expected),
                                      expected_litch_max_license_sha256=compliance.digest(FIXTURE_LICENSE))
            with self.assertRaisesRegex(ValueError, "LICENSE differs"):
                compliance.inspect_bundle(bundle, "a" * 64, "b" * 40,
                                          expected_license_sha256="f" * 64)
            with self.assertRaisesRegex(ValueError, "Litch-Max LICENSE differs"):
                compliance.inspect_bundle(bundle, "a" * 64, "b" * 40,
                                          expected_litch_max_license_sha256="f" * 64)
            with tarfile.open(bundle, "r:gz") as archive:
                self.assertEqual(archive.extractfile("notices/LITCH-LICENSE.txt").read(), expected)

    def test_exact_descriptor_and_wrong_candidate_rejection(self):
        with tempfile.TemporaryDirectory() as temporary:
            bundle = make_bundle_fixture(Path(temporary), "a" * 64, "b" * 40)
            result = compliance.inspect_bundle(bundle, "a" * 64, "b" * 40)
            self.assertEqual(result["filename"], bundle.name)
            self.assertEqual(result["size_bytes"], bundle.stat().st_size)
            with self.assertRaises(ValueError):
                compliance.inspect_bundle(bundle, "c" * 64, "b" * 40)
            with self.assertRaises(ValueError):
                compliance.inspect_bundle(bundle, "a" * 64, "c" * 40)

    def test_deterministic_bundle_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            first = make_bundle_fixture(root / "first", "a" * 64, "b" * 40)
            second = make_bundle_fixture(root / "second", "a" * 64, "b" * 40)
            self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_member_paths(self):
        for name in ("../escape", "/absolute", "a/../b", "a//b", "a/.git/config", "a\\b",
                     "private/app_source.cpp", "signing-key.pem", "objects/key.pem"):
            self.assertFalse(compliance.safe_member(name), name)

    def test_failed_admission_leaves_no_final_archive(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with self.assertRaises(ValueError):
                compliance.write_bundle({"README.md": b"incomplete\n"},
                                        "b" * 40, "a" * 64, "e" * 64, root)
            self.assertEqual(list(root.iterdir()), [])

    def test_hidden_archive_content_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            original = make_bundle_fixture(root, "a" * 64, "b" * 40).read_bytes()
            expanded = gzip.decompress(original)
            cases = [original + gzip.compress(b"hidden", mtime=0)]
            for payload in (expanded + b"hidden" + bytes(506), expanded[:-512] + b"x" + bytes(511)):
                stream = io.BytesIO()
                with gzip.GzipFile(fileobj=stream, mode="wb", filename="", mtime=0) as compressed:
                    compressed.write(payload)
                cases.append(stream.getvalue())
            for data in cases:
                path = root / f"firmware_compliance_{compliance.digest(data)}.tar.gz"
                path.write_bytes(data)
                with self.assertRaises(ValueError):
                    compliance.inspect_bundle(path, "a" * 64, "b" * 40)
            with mock.patch.object(compliance, "MAX_TAR_SIZE", 512):
                path = root / f"firmware_compliance_{compliance.digest(original)}.tar.gz"
                with self.assertRaises(ValueError):
                    compliance.inspect_bundle(path, "a" * 64, "b" * 40)

    def test_original_image_verification_only_admits_descriptor_digest(self):
        segment = bytearray(256)
        struct.pack_into("<I", segment, 0, 0xabcd5432)
        segment[0x90:0xb0] = bytes.fromhex("a" * 64)
        original = make_esp32s3_image(segment)
        segment[0x90:0xb0] = bytes.fromhex("b" * 64)
        rebuilt = make_esp32s3_image(segment)
        self.assertEqual(relink_firmware.verify_original_image(
            rebuilt, "b" * 64, "a" * 64, compliance.digest(original)), original)
        segment[0xe0] ^= 1  # Integrity remains valid; actual loadable content differs.
        modified = make_esp32s3_image(segment)
        with self.assertRaisesRegex(ValueError, "differs beyond"):
            relink_firmware.verify_original_image(
                modified, "b" * 64, "a" * 64, compliance.digest(original))

    def test_unknown_private_key_is_rejected_even_in_vendor_archive(self):
        for label in (b"RSA PRIVATE KEY", b"ENCRYPTED PRIVATE KEY"):
            data = b"-----BEGIN " + label + b"-----\n" + b"A" * 100 + b"\n-----END " + label + b"-----"
            with self.assertRaisesRegex(ValueError, "unknown private key"):
                compliance.reject_private_material("objects/sdk/lib/libmbedx509.a", data)
            with self.assertRaises(ValueError):
                compliance.reject_private_material("objects/application.o", data)


if __name__ == "__main__":
    unittest.main()
