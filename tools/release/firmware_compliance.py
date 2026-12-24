#!/usr/bin/env python3
"""Prepare and admit the bounded MPL/LGPL source/relink asset for one S3 image."""

from __future__ import annotations

import gzip
import argparse
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import tarfile
import tempfile
import zlib



MAX_BUNDLE_SIZE = 64 * 1024 * 1024
MAX_EXPANDED_SIZE = 256 * 1024 * 1024
MAX_MEMBERS = 12000
MAX_MANIFEST_SIZE = 4 * 1024 * 1024
MAX_LICENSE_SIZE = 256 * 1024
MAX_TAR_SIZE = MAX_EXPANDED_SIZE + MAX_MEMBERS * 1024 + 10240
NATIVE_BUILDER_IMAGE = "espressif/idf:v6.1.1@sha256:2b4f966c37eaedc19542b0637a5f850b2eff9478d8e858192aa0073d92c2dc91"
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
SOURCE_SHA = re.compile(r"[0-9a-f]{40}\Z")
PRIVATE_KEY = re.compile(rb"-----BEGIN (?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY-----\r?\n[A-Za-z0-9]")
PEM_BLOCK = re.compile(rb"-----BEGIN ((?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY)-----\r?\n.+?-----END \1-----", re.DOTALL)
# Exact public certs.c fixtures from Mbed TLS 2b8e772fc1cb0732cda3bae7d1e9d6f4cfaf63d9.
# Source SHA-256: a11c0dc43dea7addc8efa255bcfebedd2d5f33a78c83342a182598ab8b14f291.
PUBLIC_TEST_KEY_SHA256 = frozenset({
    "660d13287799f69599adf0aff1db46ee42b4c492b0f153f620f89a639dcb8f7d",
    "c14642ce0c12abd0f9d0b2cb92010abca23bd8f8ee674163750f3c5179c6bf6a",
    "74d956f51bb9765928ee0b0e72eca06b536edf1c8544e6c77d1d776a6aea286e",
    "a0b6fd2ac7e0b3946df9c6a24353cc4da5a8e9f40c8feea428773604231e6b7a",
    "145e105c1386fe6404119b0073f1fc9e5df78dbf0d10a447b710ed94b8cd99be",
    "f305b97578b0afe7afa39be4f2e9cec557a22d4fa28b70561f1f60086cd2a1d0",
})
# Exact files from the pinned Arduino-ESP32 4.0.0 archive. These two
# upstream example fixtures contain host-path strings but no private keys.
# They are retained byte-for-byte; the component archive and these hashes
# identify their public source provenance.
NATIVE_PUBLIC_HOST_PATH_FIXTURES = {
    "source/components/arduino/libraries/Insights/examples/MinimalDiagnostics/README.md":
        "18ed844f0eed882a66a4754fcb7883be9138b19ceed8c25feaebac212f69b761",
    "source/components/arduino/libraries/Update/examples/AWS_S3_OTA_Update/StartCounter.ino.bin":
        "2e233d709b5360df26388fb3031820e6b21afe3fda7941d55ea8ee1620622419",
}
# Review older source bundles against the build policy embedded in their receipts.
NATIVE_POLICY_PATH = Path(__file__).with_name("firmware_native_sources.json")
ARCHIVED_NATIVE_POLICY = "5670749a0a9512ed42d9b256e2829b2214a557fc07d5c18ee9f1c066f6fb6e06"
ARCHIVED_NATIVE_POLICY_BLOB = "477197e26ed0daabf5e0dc0bfc417486efdd4fcf"
PRE_CORTEX_NATIVE_POLICY = "fc33b3f9b2b0380ba3e4698188eca13e18dbcbefb8f26fb26930bbfb3f3f657d"
PRE_CORTEX_NATIVE_POLICY_BLOB = "d2d19996ec962dd477238bc303a0a5232c99ac74"
SOURCE_POLICY_PATH = Path(__file__).with_name("firmware_relink_sources.json")
LICENSE_POLICY_PATH = Path(__file__).with_name("firmware_license_manifest.json")
LITCH_MAX_LEGAL_PATHS = frozenset({
    "lib/litch-max/LICENSE", "lib/litch-max/vendor/mcu-max/LICENSE",
    "lib/litch-max/docs/mcu_max_provenance.md",
    "lib/litch-max/vendor/esp32-rust-chess/LICENSE",
    "lib/litch-max/vendor/esp32-rust-chess/LICENSE-tinychess",
    "lib/litch-max/vendor/esp32-rust-chess/README.md",
})
# These are input-file hashes from the two reviewed shipping S3 source policies
# and the pre-NNUE engine snapshot in their receipts. New production bundles
# always use the current policy. Historical inspection requires an exact match.
PRE_NNUE_SNAPSHOT_SHA256 = "47d19edd81f130c21636bf7e5cd07aee0351eb79db3963d62ecbae9ffd0f7e11"
PRE_NNUE_RELINK_POLICIES = {
    "70a27eef29ab2ff4f46ac81e46007f422912cd640fb52ef91944a07c7a99a42c": "2196938042eb3390474c46fb2ca7551c86ff558b",
    "262b214710bad4dd02df6ed5ac6b42390fdff3e2902169c43506792c4314dce3": "2d2ac6b79e09a5ee81693fd66bf7176d4941789b",
}
REQUIRED_FILES = frozenset({
    "README.md", "relink_firmware.py", "firmware_artifact.py", "relink.json",
    "notices/NOTICE.md", "notices/LGPL-2.1.txt", "notices/LGPL-3.0.txt", "notices/GPL-3.0.txt",
    "notices/LITCH-LICENSE.txt",
    "notices/LITCH-MAX-LICENSE.txt",
    "notices/mcu_max_provenance.md",
    "notices/litch-max.snapshot.json",
    "notices/opening_book_baseline.json",
    "INSTALL.md", "installation/otadata.bin",
})


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def reject_private_material(name: str, data: bytes) -> None:
    if name == "objects/sdk/lib/libmbedx509.a":
        for match in PEM_BLOCK.finditer(data):
            if digest(match[0].replace(b"\r\n", b"\n")) not in PUBLIC_TEST_KEY_SHA256:
                raise ValueError("unknown private key in SDK input")
        data = PEM_BLOCK.sub(b"", data)
    if name == "source/project/tools/idf6/audit_firmware.py":
        # The audited source contains these two byte-string sentinels solely to
        # reject such paths from produced firmware images; they are not paths.
        data = data.replace(b'b"/Users/"', b"").replace(b'b"/home/"', b"")
    if PRIVATE_KEY.search(data) or re.search(rb"AKIA[0-9A-Z]{16}", data):
        raise ValueError("private key or host-path material in compliance input")
    expected_fixture_sha = NATIVE_PUBLIC_HOST_PATH_FIXTURES.get(name)
    if ((b"/Users/" in data or b"/home/" in data)
            and digest(data) != expected_fixture_sha):
        raise ValueError("private key or host-path material in compliance input")


CORTEX_REPOSITORY = "https://github.com/foxieproducts/cortex"
CORTEX_FILES = frozenset({
    "LICENSE",
    "PROVENANCE.md",
    "include/fxc/bit_utils.hpp",
    "include/fxc/button.hpp",
    "include/fxc/byte_order.hpp",
    "include/fxc/checksum.hpp",
    "include/fxc/connection_epoch.hpp",
    "include/fxc/connection_session_codec.hpp",
    "include/fxc/console.hpp",
    "include/fxc/console_input_buffer.hpp",
    "include/fxc/console_transport.hpp",
    "include/fxc/console_transport_memory.hpp",
    "include/fxc/console_transport_stream.hpp",
    "include/fxc/core.hpp",
    "include/fxc/crash_record.hpp",
    "include/fxc/crash_report.hpp",
    "include/fxc/deadline_timer.hpp",
    "include/fxc/deadline_timer_manager.hpp",
    "include/fxc/detail/owner_pairing_impl.hpp",
    "include/fxc/elapsed_time.hpp",
    "include/fxc/file_access.hpp",
    "include/fxc/fixed_byte_buffer.hpp",
    "include/fxc/fixed_byte_span.hpp",
    "include/fxc/fixed_function.hpp",
    "include/fxc/fixed_ring_buffer.hpp",
    "include/fxc/fixed_string.hpp",
    "include/fxc/fixed_vector.hpp",
    "include/fxc/format.hpp",
    "include/fxc/frame_hash.hpp",
    "include/fxc/heap_stats.hpp",
    "include/fxc/hex_dump.hpp",
    "include/fxc/logger.hpp",
    "include/fxc/millis.hpp",
    "include/fxc/ordered_receive_window.hpp",
    "include/fxc/object_framing.hpp",
    "include/fxc/object_transfer.hpp",
    "include/fxc/ota_transaction.hpp",
    "include/fxc/owner_pairing.hpp",
    "include/fxc/pairing_wire.hpp",
    "include/fxc/performance_telemetry.hpp",
    "include/fxc/result.hpp",
    "include/fxc/retained_state.hpp",
    "include/fxc/rgb.hpp",
    "include/fxc/setting_descriptor.hpp",
    "include/fxc/settings_store.hpp",
    "include/fxc/span.hpp",
    "include/fxc/state_sync.hpp",
    "include/fxc/storage.hpp",
    "include/fxc/support_history.hpp",
    "include/fxc/support_snapshot.hpp",
    "include/fxc/support_transfer.hpp",
    "include/fxc/virtual_hardware.hpp",
    "include/fxc/test_support/console_test_helpers.hpp",
    "include/fxc/test_support/manual_millis_guard.hpp",
    "include/fxc/test_support/test_assert.hpp",
    "src/button.cpp",
    "src/checksum.cpp",
    "src/connection_session_codec.cpp",
    "src/console.cpp",
    "src/console_builtins_debug.cpp",
    "src/console_builtins_help.cpp",
    "src/console_builtins_helpers.hpp",
    "src/console_builtins_logs.cpp",
    "src/console_builtins_set.cpp",
    "src/console_builtins_settings.cpp",
    "src/console_builtins_settings_paste.cpp",
    "src/console_completion.cpp",
    "src/console_execute.cpp",
    "src/console_history.cpp",
    "src/console_input.cpp",
    "src/console_paste.cpp",
    "src/console_transport.cpp",
    "src/crash_report.cpp",
    "src/heap_stats.cpp",
    "src/hex_dump.cpp",
    "src/logger.cpp",
    "src/millis.cpp",
    "src/settings_store.cpp",
    "src/settings_store_file_ops.cpp",
    "src/settings_store_internal.cpp",
    "src/settings_store_internal.hpp",
    "src/settings_store_io.cpp",
    "src/settings_store_load.cpp",
    "src/settings_store_recovery.cpp",
    "src/settings_store_reformat.cpp",
    "src/settings_store_save.cpp",
    "tests/test_checksum/test_main.cpp",
    "tests/test_console_settings_paste/test_main.cpp",
    "tests/test_console_settings_save_semantics/test_main.cpp",
    "tests/test_console_tab_completion/test_main.cpp",
    "tests/test_deadline_timer/test_main.cpp",
    "tests/test_elapsed_time/test_main.cpp",
    "tests/test_fixed_string/test_main.cpp",
    "tests/test_ordered_receive_window/test_main.cpp",
    "tests/test_perf_guard/test_main.cpp",
    "tests/test_performance_telemetry/test_main.cpp",
    "tests/test_settings_store/test_main.cpp",
    "tests/test_settings_store/test_persistence_guard.hpp",
    "tests/test_settings_store/test_repair_pending.hpp",
    "tests/test_settings_store/test_scoped_recovery.hpp",
    "tests/test_settings_store/test_scratch_cleanup.hpp",
})


def verify_cortex_source(data: bytes | None, records: dict) -> str:
    """Bind the reviewed set of integrated Cortex files to its upstream revision."""
    if not data or len(data) > MAX_MANIFEST_SIZE:
        raise ValueError("Cortex source pin missing or oversized")
    pin = json.loads(data)
    if (not isinstance(pin, dict) or set(pin) != {"repository", "commit", "license", "files"}
            or pin["repository"] != CORTEX_REPOSITORY or pin["license"] != "MPL-2.0"
            or not isinstance(pin["commit"], str) or not SOURCE_SHA.fullmatch(pin["commit"])
            or not isinstance(pin["files"], dict) or set(pin["files"]) != CORTEX_FILES
            or any(not isinstance(h, str) or not SHA256.fullmatch(h) for h in pin["files"].values())):
        raise ValueError("invalid Cortex source pin")
    observed = {name.removeprefix("lib/cortex/"): record for name, record in records.items()
                if name.startswith("lib/cortex/")}
    expected = {name: {"mode": "100644", "sha256": value}
                for name, value in {**pin["files"], "SOURCE.json": digest(data)}.items()}
    if observed != expected:
        raise ValueError("Cortex source or license differs from its pin")
    return pin["commit"]


def native_inspection_policy(expected_sha: str | None) -> dict:
    data = NATIVE_POLICY_PATH.read_bytes()
    if expected_sha is None or digest(data) == expected_sha:
        return json.loads(data)
    historical = {ARCHIVED_NATIVE_POLICY: ARCHIVED_NATIVE_POLICY_BLOB,
                  PRE_CORTEX_NATIVE_POLICY: PRE_CORTEX_NATIVE_POLICY_BLOB}
    if expected_sha in historical:
        old = subprocess.run(["git", "cat-file", "blob", historical[expected_sha]],
                             cwd=Path(__file__).resolve().parents[2], capture_output=True)
        if old.returncode == 0 and digest(old.stdout) == expected_sha:
            return json.loads(old.stdout)
    raise ValueError("unrecognized native source policy")


def safe_member(name: str, policy: dict | None = None, native: dict | None = None) -> bool:
    path = PurePosixPath(name)
    contained = (bool(name) and not path.is_absolute() and path.as_posix() == name
            and all(part not in (".", "..", ".git", ".aws", ".env") for part in path.parts)
            and "\\" not in name and not any(ord(c) < 32 or ord(c) == 127 for c in name))
    if not contained:
        return False
    if name in REQUIRED_FILES | {"bundle.json", "native_firmware.py", "native_source.json",
                                 "native_relink.json", "component_source.json"}:
        return True
    if name.startswith("objects/"):
        return path.suffix in (".o", ".a")
    if name.startswith("notices/"):
        return path.suffix in (".md", ".txt", ".json") or path.name in {
            "LICENSE", "COPYING", "NOTICE", "COPYING.LESSER",
        } or path.name.upper().startswith(("LICENSE", "COPYING", "NOTICE"))
    if name.startswith("sdk/"):
        return path.suffix in (".h", ".hpp", ".inc", ".ld")
    if name == "source/project/variants/litch_esp32s3/pins_arduino.h":
        return True
    if name.startswith("source/project/"):
        if native is None:
            native = native_inspection_policy(None)
        relative = name.removeprefix("source/project/")
        if (relative in native["project_files"]
                or any(relative.startswith(prefix) for prefix in native["project_prefixes"])
                or relative.startswith(native["engine_prefix"])):
            return True
        if policy is None:
            policy = json.loads(SOURCE_POLICY_PATH.read_text())
        return name.removeprefix("source/project/") in policy["first_party_files"] + policy["vendor_files"]
    if name.startswith("source/components/arduino/"):
        return True
    if name == "native_source.json" or name == "native_relink.json":
        return True
    if name.startswith("source/opening_book_baseline/"):
        if policy is None:
            policy = json.loads(SOURCE_POLICY_PATH.read_text())
        return name.removeprefix("source/opening_book_baseline/") in policy["opening_book_baseline"]["files"]
    if name.startswith(("source/libraries/ArduinoJson/src/", "source/libraries/NimBLE-Arduino/src/")):
        return path.suffix in (".h", ".hpp", ".inc")
    source_roots = ("source/arduino/cores/esp32/", "source/libraries/NeoPixelBus/src/", *(
        f"source/arduino/libraries/{library}/src/"
        for library in ("FS", "Wire", "SPI", "Update", "LittleFS")))
    return name.startswith(source_roots) and (path.suffix in (
        ".h", ".hpp", ".c", ".cpp", ".S", ".s", ".inc") or path.name == "LICENSE")


def canonical_json(value: object) -> bytes:
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode()


def litch_max_legal_records() -> dict[str, dict]:
    legal = json.loads(LICENSE_POLICY_PATH.read_text())
    records = {row["path"]: row for row in legal["legal_files"]
               if row["path"] in LITCH_MAX_LEGAL_PATHS}
    if records.keys() != LITCH_MAX_LEGAL_PATHS:
        raise ValueError("trusted Litch-Max license policy is incomplete")
    return records


def inspection_policy(policy_sha256: str | None, snapshot_sha256: str | None) -> dict:
    historical_blob = PRE_NNUE_RELINK_POLICIES.get(policy_sha256)
    if historical_blob and snapshot_sha256 != PRE_NNUE_SNAPSHOT_SHA256:
        raise ValueError("historical relink policy requires its authenticated pre-NNUE engine")
    current = SOURCE_POLICY_PATH.read_bytes()
    if policy_sha256 is None or policy_sha256 == digest(current):
        return json.loads(current)
    if not historical_blob:
        raise ValueError("relink policy differs from the reviewed S3 source and engine")
    # verify-archive already checks out full history. Read the exact file by its
    # reviewed blob ID even if the original shipping commit predates public history.
    archived = subprocess.run(["git", "cat-file", "blob", historical_blob],
                              cwd=Path(__file__).resolve().parents[2], capture_output=True)
    if archived.returncode or digest(archived.stdout) != policy_sha256:
        raise ValueError("archived S3 verification requires the reviewed relink policy from source history")
    return json.loads(archived.stdout)


def validate_license_text(data: bytes) -> None:
    if not 0 < len(data) <= MAX_LICENSE_SIZE:
        raise ValueError("root LICENSE must contain bounded UTF-8 text")
    try:
        value = data.decode("utf-8")
    except UnicodeDecodeError as error:
        raise ValueError("root LICENSE must contain UTF-8 text") from error
    if not value.strip() or "\x00" in value:
        raise ValueError("root LICENSE must contain nonempty text")


def source_owner(root: Path, source_sha: str, relative: str) -> tuple[Path, str, str]:
    """Resolve engine blobs through the selected superproject gitlink."""
    if relative.startswith("lib/litch-max/"):
        record = subprocess.run(["git", "ls-tree", "-z", source_sha, "--", "lib/litch-max"],
                                cwd=root, check=True, capture_output=True).stdout
        fields = record.removesuffix(b"\x00").split(b"\t")
        metadata = fields[0].split()
        if (len(fields) == 2 and fields[1] == b"lib/litch-max" and len(metadata) == 3
                and metadata[:2] == [b"160000", b"commit"]):
            owner = root / "lib/litch-max"
            if owner.is_symlink() or not owner.is_dir():
                raise ValueError("selected Litch-Max submodule is unavailable")
            return owner, metadata[2].decode("ascii"), relative.removeprefix("lib/litch-max/")
    return root, source_sha, relative


def source_bytes(root: Path, source_sha: str, relative: str) -> bytes:
    owner, revision, name = source_owner(root, source_sha, relative)
    return subprocess.run(["git", "show", f"{revision}:{name}"], cwd=owner,
                          check=True, capture_output=True).stdout


def source_license(root: Path, source_sha: str, relative: str = "LICENSE") -> bytes:
    """Return the exact candidate's regular license, never an uncommitted grant."""
    if relative not in ("LICENSE", "lib/litch-max/LICENSE"):
        raise ValueError("unapproved first-party license path")
    label = "root LICENSE" if relative == "LICENSE" else "Litch-Max LICENSE"
    if not SOURCE_SHA.fullmatch(source_sha):
        raise ValueError(f"{label} requires a complete source commit identity")
    path = root / relative
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"source-bound {label} is required before firmware packaging")
    with path.open("rb") as stream:
        working = stream.read(MAX_LICENSE_SIZE + 1)
    validate_license_text(working)
    owner, revision, name = source_owner(root, source_sha, relative)
    record = subprocess.run(["git", "ls-tree", "-z", revision, "--", name],
                            cwd=owner, check=True, capture_output=True).stdout
    fields = record.removesuffix(b"\x00").split(b"\t")
    metadata = fields[0].split()
    if (len(fields) != 2 or fields[1] != name.encode() or len(metadata) != 3
            or metadata[0] not in (b"100644", b"100755") or metadata[1] != b"blob"):
        raise ValueError(f"{label} must be a regular file in the selected source commit")
    blob = metadata[2].decode("ascii")
    size = int(subprocess.run(["git", "cat-file", "-s", blob], cwd=owner, check=True,
                              capture_output=True).stdout)
    if not 0 < size <= MAX_LICENSE_SIZE:
        raise ValueError(f"committed {label} exceeds its text bound")
    original = subprocess.run(["git", "cat-file", "blob", blob], cwd=owner, check=True,
                              capture_output=True).stdout
    validate_license_text(original)
    if original != working:
        raise ValueError(f"{label} differs from the selected Git source")
    return original


def source_snapshot(root: Path, source_sha: str) -> bytes:
    root = root.resolve()
    if not SOURCE_SHA.fullmatch(source_sha):
        raise ValueError("Litch-Max snapshot requires a complete source commit identity")
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "idf6"))
    from verify_litch_max import verify_snapshot
    data = canonical_json(verify_snapshot(root, source_sha))
    if not 0 < len(data) <= MAX_MANIFEST_SIZE:
        raise ValueError("Litch-Max snapshot exceeds its admission bound")
    return data


def installation_selector() -> bytes:
    # Use the same selector owner as tools/dev/rom_flash.py, with no device I/O.
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "dev"))
    import ota_trial
    return (ota_trial.make_selector_sector(1, ota_trial.ESP_OTA_IMG_VALID)
            + b"\xff" * ota_trial.OTA_DATA_SECTOR_SIZE)


def write_bundle(files: dict[str, bytes], source_sha: str, firmware_sha256: str,
                 original_elf_sha256: str, output: Path, *, build_system: str | None = None,
                 native_source_policy_sha256: str | None = None) -> Path:
    """Write deterministic regular-file members; never archive a directory tree."""
    native_policy = native_inspection_policy(native_source_policy_sha256)
    if "bundle.json" in files or any(not safe_member(name, native=native_policy) for name in files):
        raise ValueError("invalid compliance member name")
    manifest = {
        "schema_version": 1, "target": "esp32s3", "source_sha": source_sha,
        "firmware_sha256": firmware_sha256, "original_elf_sha256": original_elf_sha256,
        "files": {name: {"sha256": digest(data), "size_bytes": len(data)}
                  for name, data in sorted(files.items())},
    }
    if build_system is not None:
        if build_system != "idf6" or not native_source_policy_sha256 or not SHA256.fullmatch(native_source_policy_sha256):
            raise ValueError("invalid native compliance build identity")
        manifest["build_system"] = build_system
        manifest["native_source_policy_sha256"] = native_source_policy_sha256
    members = {**files, "bundle.json": canonical_json(manifest)}
    native_modes = {}
    if build_system == "idf6" and "native_source.json" in files:
        source_manifest = json.loads(files["native_source.json"])
        native_modes = {"source/project/" + name: record["mode"]
                        for name, record in source_manifest.get("files", {}).items()}
        if "component_source.json" in files:
            component_manifest = json.loads(files["component_source.json"])
            native_modes.update({"source/components/arduino/" + name: record["mode"]
                                 for name, record in component_manifest.get("files", {}).items()})
    if len(members) > MAX_MEMBERS or sum(map(len, members.values())) > MAX_EXPANDED_SIZE:
        raise ValueError("compliance bundle exceeds expanded bounds")
    buffer = io.BytesIO()
    with gzip.GzipFile(fileobj=buffer, mode="wb", filename="", mtime=0) as compressed:
        with tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as archive:
            for name, data in sorted(members.items()):
                member = tarfile.TarInfo(name)
                member.size = len(data)
                member.mode = 0o755 if native_modes.get(name) == "100755" else 0o644
                archive.addfile(member, io.BytesIO(data))
    data = buffer.getvalue()
    if len(data) > MAX_BUNDLE_SIZE:
        raise ValueError("compliance bundle exceeds compressed bound")
    output.mkdir(parents=True, exist_ok=True)
    path = output / f"firmware_compliance_{digest(data)}.tar.gz"
    with tempfile.TemporaryDirectory(prefix=".compliance-", dir=output) as temporary:
        staged = Path(temporary) / path.name
        staged.write_bytes(data)
        inspect_bundle(staged, firmware_sha256, source_sha,
                       expected_native_source_policy_sha256=native_source_policy_sha256)
        # No overwrite, even if another process creates this final name.
        os.link(staged, path)
    return path


def inspect_bundle(path: Path, expected_firmware_sha256: str,
                   expected_source_sha: str, *,
                   expected_license_sha256: str | None = None,
                   expected_litch_max_license_sha256: str | None = None,
                   expected_litch_max_snapshot_sha256: str | None = None,
                   expected_cortex_pin_sha256: str | None = None,
                   expected_relink_policy_sha256: str | None = None,
                   expected_native_source_policy_sha256: str | None = None) -> dict[str, object]:
    """Validate exact bounded asset identity, paths, inventory and every member."""
    path = Path(path)
    if not SHA256.fullmatch(expected_firmware_sha256) or not SOURCE_SHA.fullmatch(expected_source_sha):
        raise ValueError("invalid compliance source or firmware identity")
    if expected_license_sha256 is not None and not SHA256.fullmatch(expected_license_sha256):
        raise ValueError("invalid expected root LICENSE identity")
    if (expected_litch_max_license_sha256 is not None
            and not SHA256.fullmatch(expected_litch_max_license_sha256)):
        raise ValueError("invalid expected Litch-Max LICENSE identity")
    if (expected_litch_max_snapshot_sha256 is not None
            and not SHA256.fullmatch(expected_litch_max_snapshot_sha256)):
        raise ValueError("invalid expected Litch-Max snapshot identity")
    if (expected_relink_policy_sha256 is not None
            and not SHA256.fullmatch(expected_relink_policy_sha256)):
        raise ValueError("invalid expected S3 source and relink policy identity")
    if path.is_symlink() or not path.is_file() or not 0 < path.stat().st_size <= MAX_BUNDLE_SIZE:
        raise ValueError("compliance bundle must be a bounded regular file")
    data = path.read_bytes()
    asset_sha = digest(data)
    if path.name != f"firmware_compliance_{asset_sha}.tar.gz":
        raise ValueError("compliance filename must match its SHA-256")
    observed = {}
    native_policy = native_inspection_policy(expected_native_source_policy_sha256)
    policy = ({"first_party_files": [], "vendor_files": [], "opening_book_baseline": {"files": []}}
              if expected_native_source_policy_sha256 else
              inspection_policy(expected_relink_policy_sha256, expected_litch_max_snapshot_sha256))
    selector = None
    opening_manifest = None
    library_snapshot = None
    manifest = None
    member_modes = {}
    expanded = 0
    try:
        if data[:10] != b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff":
            raise ValueError("compliance gzip header must not carry ancillary metadata")
        compressed = zlib.decompressobj(wbits=31)
        tar_data = compressed.decompress(data, MAX_TAR_SIZE + 1)
        if (not compressed.eof or compressed.unused_data or compressed.unconsumed_tail
                or len(tar_data) > MAX_TAR_SIZE or len(tar_data) % 512):
            raise ValueError("compliance archive exceeds total expanded bounds or is truncated")
        offset = 0
        while offset + 512 <= len(tar_data):
            header = tar_data[offset:offset + 512]
            if not any(header):
                if len(tar_data) - offset < 1024 or any(tar_data[offset:]):
                    raise ValueError("compliance archive has hidden trailing content")
                break
            if header[257:265] != b"ustar\x0000" or header[156:157] != b"0":
                raise ValueError("only ordinary USTAR files are allowed")
            member = tarfile.TarInfo.frombuf(header, "utf-8", "strict")
            if member.tobuf(format=tarfile.USTAR_FORMAT, encoding="utf-8", errors="strict") != header:
                raise ValueError("noncanonical compliance header metadata")
            offset += 512
            if (not member.isfile() or not safe_member(member.name, policy, native_policy)
                    or member.name in observed or len(observed) >= MAX_MEMBERS
                    or member.linkname or member.uid or member.gid or member.mtime
                    or member.uname or member.gname):
                raise ValueError("invalid or repeated compliance archive member")
            expanded += member.size
            if member.size < 0 or expanded > MAX_EXPANDED_SIZE:
                raise ValueError("compliance archive exceeds expanded bound")
            if member.name == "bundle.json" and member.size > MAX_MANIFEST_SIZE:
                raise ValueError("compliance manifest is too large")
            end = offset + member.size
            padded_end = end + (-member.size % 512)
            if padded_end > len(tar_data) or any(tar_data[end:padded_end]):
                raise ValueError("truncated compliance member or nonzero padding")
            content = tar_data[offset:end]
            offset = padded_end
            reject_private_material(member.name, content)
            observed[member.name] = {"sha256": digest(content), "size_bytes": len(content)}
            member_modes[member.name] = member.mode
            if member.name == "bundle.json":
                manifest = json.loads(content)
                if canonical_json(manifest) != content:
                    raise ValueError("compliance manifest must be canonical JSON")
            elif member.name == "installation/otadata.bin":
                selector = content
            elif member.name == "notices/opening_book_baseline.json":
                opening_manifest = json.loads(content)
            elif member.name == "notices/litch-max.snapshot.json":
                if (len(content) > MAX_MANIFEST_SIZE or
                        (expected_litch_max_snapshot_sha256 is not None
                         and digest(content) != expected_litch_max_snapshot_sha256)):
                    raise ValueError("bundle Litch-Max snapshot differs from the selected Git source")
                library_snapshot = json.loads(content)
            elif member.name == "notices/LITCH-LICENSE.txt":
                validate_license_text(content)
                if expected_license_sha256 is not None and digest(content) != expected_license_sha256:
                    raise ValueError("bundle root LICENSE differs from the selected Git source")
            elif member.name == "notices/LITCH-MAX-LICENSE.txt":
                validate_license_text(content)
                if (expected_litch_max_license_sha256 is not None
                        and digest(content) != expected_litch_max_license_sha256):
                    raise ValueError("bundle Litch-Max LICENSE differs from the selected Git source")
        else:
            raise ValueError("compliance archive lacks its end markers")
    except (tarfile.TarError, zlib.error, OSError, EOFError, UnicodeError, json.JSONDecodeError) as error:
        raise ValueError("malformed compliance archive") from error
    native_manifest = isinstance(manifest, dict) and manifest.get("build_system") == "idf6"
    expected_manifest_keys = ({"schema_version", "target", "source_sha", "firmware_sha256",
                               "original_elf_sha256", "build_system",
                               "native_source_policy_sha256", "files"}
                              if native_manifest else
                              {"schema_version", "target", "source_sha", "firmware_sha256",
                               "original_elf_sha256", "files"})
    if (not isinstance(manifest, dict) or set(manifest) != expected_manifest_keys
            or manifest["schema_version"] != 1 or manifest["target"] != "esp32s3"
            or manifest["source_sha"] != expected_source_sha
            or manifest["firmware_sha256"] != expected_firmware_sha256
            or not isinstance(manifest["original_elf_sha256"], str)
            or not SHA256.fullmatch(manifest["original_elf_sha256"])):
        raise ValueError("compliance manifest does not match the admitted S3 source/image")
    observed.pop("bundle.json", None)
    if native_manifest:
        expected_keys = {"schema_version", "target", "source_sha", "firmware_sha256",
                         "original_elf_sha256", "build_system", "native_source_policy_sha256", "files"}
        if (set(manifest) != expected_keys or manifest.get("schema_version") != 1
                or manifest.get("target") != "esp32s3"
                or manifest.get("source_sha") != expected_source_sha
                or manifest.get("firmware_sha256") != expected_firmware_sha256
                or not SHA256.fullmatch(str(manifest.get("original_elf_sha256", "")))):
            raise ValueError("native compliance manifest does not match the admitted S3 source/image")
        policy_sha = manifest["native_source_policy_sha256"]
        if (not isinstance(policy_sha, str) or not SHA256.fullmatch(policy_sha)
                or (expected_native_source_policy_sha256 is not None
                    and policy_sha != expected_native_source_policy_sha256)):
            raise ValueError("native compliance source policy differs from the reviewed input")
        files_manifest = manifest["files"]
        if not isinstance(files_manifest, dict) or observed != files_manifest:
            raise ValueError("native compliance inventory differs from its manifest")
        source_data = None
        relink_data = None
        for name, expected in (("native_source.json", "source"),
                               ("native_relink.json", "relink"),
                               ("component_source.json", "Arduino source")):
            if name not in observed:
                raise ValueError(f"native bundle lacks {expected} provenance")
        def member_bytes(name: str) -> bytes:
            # Members were fully parsed and hashed above; bounded reread is safe.
            with tarfile.open(path, "r:gz") as archive:
                member = archive.extractfile(name)
                if member is None:
                    raise ValueError("native provenance member is unreadable")
                return member.read(MAX_EXPANDED_SIZE + 1)
        source_data = json.loads(member_bytes("native_source.json"))
        relink_data = json.loads(member_bytes("native_relink.json"))
        component_data = json.loads(member_bytes("component_source.json"))
        if not isinstance(source_data, dict) or not isinstance(relink_data, dict):
            raise ValueError("native source/relink provenance must be JSON objects")
        if (source_data.get("source_sha") != expected_source_sha
                or source_data.get("schema_version") != 1
                or relink_data.get("source_sha") != expected_source_sha
                or relink_data.get("firmware_sha256") != expected_firmware_sha256
                or relink_data.get("build_system") != "idf6"
                or source_data.get("engine_commit") != relink_data.get("engine_sha")):
            raise ValueError("native source and linked-image provenance disagree")
        if (relink_data.get("idf_version") != "6.1.1"
                or relink_data.get("toolchain") != "xtensa-esp-elf-gcc 15.2.0 esp-15.2.0_20251204"
                or relink_data.get("reproduction_image") != NATIVE_BUILDER_IMAGE
                or relink_data.get("build_environment") not in ("docker", "activated")
                or (relink_data.get("build_environment") == "docker"
                    and relink_data.get("builder_image") != NATIVE_BUILDER_IMAGE)
                or (relink_data.get("build_environment") == "activated"
                    and relink_data.get("builder_image") is not None)):
            raise ValueError("native relink recipe differs from the reviewed ESP-IDF/GCC environment")
        source_records = source_data.get("files")
        if not isinstance(source_records, dict):
            raise ValueError("native source manifest is invalid")
        for name, record in source_records.items():
            if (not isinstance(name, str) or not safe_member("source/project/" + name, policy, native_policy)
                    or not isinstance(record, dict) or set(record) != {"mode", "sha256"}
                    or record.get("mode") not in ("100644", "100755")
                    or not isinstance(record.get("sha256"), str)
                    or not SHA256.fullmatch(record["sha256"])):
                raise ValueError("native source manifest contains an invalid file record")
        expected_source_members = {"source/project/" + name for name in source_records}
        actual_source_members = {name.removeprefix("source/project/") for name in observed
                                 if name.startswith("source/project/")}
        if (actual_source_members != set(source_records)
                or any(observed["source/project/" + name]["sha256"] != record.get("sha256")
                       for name, record in source_records.items())):
            raise ValueError("native source tree differs from its portable manifest")
        required = {"README.md", "INSTALL.md", "relink_firmware.py", "native_firmware.py",
                    "native_source.json", "native_relink.json", "component_source.json", "firmware_artifact.py",
                    "notices/NOTICE.md", "notices/LITCH-LICENSE.txt",
                    "notices/LITCH-MAX-LICENSE.txt", "notices/sparkfun_veml6030.md"}
        native_policy = native_inspection_policy(policy_sha)
        if "lib/cortex/" in native_policy["project_prefixes"]:
            pin_name = "source/project/lib/cortex/SOURCE.json"
            verify_cortex_source(member_bytes(pin_name) if pin_name in observed else None, source_records)
            if (expected_cortex_pin_sha256 is not None
                    and observed[pin_name]["sha256"] != expected_cortex_pin_sha256):
                raise ValueError("Cortex pin differs from the selected product commit")
        elif expected_cortex_pin_sha256 is not None:
            raise ValueError("Cortex pin requires a source policy that includes Cortex")
        if policy_sha != ARCHIVED_NATIVE_POLICY:
            native_notices = {"notices/native/" + name: value
                              for name, value in native_policy["supplemental_notices"].items()}
            if (relink_data.get("supplemental_notices") != native_notices
                    or any(observed.get(name, {}).get("sha256") != value for name, value in native_notices.items())):
                raise ValueError("native runtime and component notices differ from the reviewed source policy")
        if policy_sha != ARCHIVED_NATIVE_POLICY and expected_litch_max_snapshot_sha256 is not None:
            engine_records = {name.removeprefix("lib/litch-max/"): record
                              for name, record in source_records.items() if name.startswith("lib/litch-max/")}
            if (not isinstance(library_snapshot, dict) or library_snapshot.get("schema") != 1
                    or library_snapshot.get("commit") != source_data.get("engine_commit")
                    or library_snapshot.get("files") != engine_records):
                raise ValueError("native engine source differs from the selected Git snapshot")
        if not required <= observed.keys() or not expected_source_members:
            raise ValueError("native compliance bundle is incomplete")
        for relative in source_records:
            if not (relative in native_policy["project_files"]
                    or any(relative.startswith(prefix) for prefix in native_policy["project_prefixes"])
                    or relative.startswith(native_policy["engine_prefix"])):
                raise ValueError("native source manifest contains an unreviewed source path")
        if (not isinstance(source_data.get("engine_commit"), str)
                or not SOURCE_SHA.fullmatch(source_data["engine_commit"])
                or not isinstance(source_data.get("source_date_epoch"), int)
                or set(source_data) != {"schema_version", "source_sha", "engine_commit",
                                        "source_date_epoch", "files"}
                or any(not isinstance(record, dict) or set(record) != {"mode", "sha256"}
                       or record.get("mode") not in ("100644", "100755")
                       or not isinstance(record.get("sha256"), str)
                       or not SHA256.fullmatch(record["sha256"])
                       for record in source_records.values())):
            raise ValueError("native source manifest fields are malformed")
        if any(member_modes["source/project/" + name] != (0o755 if record["mode"] == "100755" else 0o644)
               for name, record in source_records.items()):
            raise ValueError("native source file modes differ from their portable manifest")
        if (not isinstance(component_data, dict) or set(component_data) != {
                "schema_version", "component", "archive", "archive_sha256", "files"}
                or component_data["schema_version"] != 1
                or component_data["component"] != "ARDUINO_COMPONENT"
                or component_data["archive"] != "arduino-component-4.0.0.zip"
                or not isinstance(component_data["archive_sha256"], str)
                or not SHA256.fullmatch(component_data["archive_sha256"])):
            raise ValueError("native Arduino source manifest is malformed")
        component_records = component_data["files"]
        if not isinstance(component_records, dict):
            raise ValueError("native Arduino component manifest is invalid")
        for name, record in component_records.items():
            if (not isinstance(name, str) or not safe_member("source/components/arduino/" + name)
                    or not isinstance(record, dict) or set(record) != {"mode", "sha256"}
                    or record.get("mode") not in ("100644", "100755")
                    or not isinstance(record.get("sha256"), str)
                    or not SHA256.fullmatch(record["sha256"])):
                raise ValueError("native Arduino component manifest contains an invalid file record")
        actual_component = {name.removeprefix("source/components/arduino/") for name in observed
                            if name.startswith("source/components/arduino/")}
        if (actual_component != set(component_records)
                or digest(member_bytes("component_source.json")) != relink_data.get("component_source_sha256")
                or any(not isinstance(record, dict) or set(record) != {"mode", "sha256"}
                       or record.get("mode") not in ("100644", "100755")
                       or not isinstance(record.get("sha256"), str)
                       or not SHA256.fullmatch(record["sha256"])
                       for record in component_records.values())
                or any(observed["source/components/arduino/" + name]["sha256"] != record.get("sha256")
                       or member_modes["source/components/arduino/" + name] !=
                       (0o755 if record.get("mode") == "100755" else 0o644)
                       for name, record in component_records.items())):
            raise ValueError("bundled Arduino source differs from its portable manifest")
        dependencies = relink_data.get("dependencies")
        dependency_licenses = relink_data.get("dependency_licenses")
        if not isinstance(dependencies, list) or not isinstance(dependency_licenses, list):
            raise ValueError("native dependency provenance is malformed")
        # The candidate CLI is also invoked by filename, from tools/release.
        project_root = str(Path(__file__).resolve().parents[2])
        if project_root not in sys.path:
            sys.path.insert(0, project_root)
        from tools.idf6.build import DEPENDENCIES as IDF6_DEPENDENCIES
        pinned_dependencies = [{"name": name, "url": url, "sha256": archive_sha}
                               for name, url, archive_sha, _ in IDF6_DEPENDENCIES]
        if dependencies != pinned_dependencies:
            raise ValueError("native dependency archive pins differ from the reviewed build recipe")
        expected_archives = {item.get("name"): item.get("sha256") for item in dependencies
                             if isinstance(item, dict)}
        observed_archives = {item.get("archive"): item.get("archive_sha256")
                             for item in dependency_licenses if isinstance(item, dict)}
        expected_urls = {item.get("name"): item.get("url") for item in dependencies
                         if isinstance(item, dict)}
        observed_urls = {item.get("archive"): item.get("upstream_url")
                         for item in dependency_licenses if isinstance(item, dict)}
        if (expected_archives != observed_archives or expected_urls != observed_urls
                or len(expected_archives) != len(dependencies)
                or any(not isinstance(item, dict)
                       or item.get("license_status") not in ("captured",
                          "No standalone LICENSE/COPYING/NOTICE file was present in the pinned archive.")
                       for item in dependency_licenses)):
            raise ValueError("native dependency license index differs from pinned source archives")
        if expected_archives.get(component_data["archive"]) != component_data["archive_sha256"]:
            raise ValueError("bundled Arduino source does not match its pinned upstream archive")
        for dependency in dependency_licenses:
            if not isinstance(dependency, dict) or not isinstance(dependency.get("licenses"), list):
                raise ValueError("native dependency license index is malformed")
            for item in dependency["licenses"]:
                member = item.get("path") if isinstance(item, dict) else None
                if (member not in observed or observed[member]["sha256"] != item.get("sha256")
                        or observed[member]["size_bytes"] != item.get("size_bytes")):
                    raise ValueError("native upstream license bytes differ from their provenance index")
        for member, expected_sha in (("notices/LITCH-LICENSE.txt", expected_license_sha256),
                                     ("notices/LITCH-MAX-LICENSE.txt", expected_litch_max_license_sha256)):
            if expected_sha is not None and observed[member]["sha256"] != expected_sha:
                raise ValueError("native first-party license differs from the selected source grant")
        return {"filename": path.name, "size_bytes": len(data), "sha256": asset_sha,
                "firmware_sha256": expected_firmware_sha256, "source_sha": expected_source_sha,
                "build_system": "idf6", "native_source_policy_sha256": policy_sha}
    if expected_native_source_policy_sha256 is not None:
        raise ValueError("official builds require a native ESP-IDF source and relink bundle")
    if (not isinstance(library_snapshot, dict) or library_snapshot.get("schema") != 1
            or not isinstance(library_snapshot.get("files"), dict)):
        raise ValueError("bundle lacks a valid Litch-Max source snapshot")
    library_files = library_snapshot["files"]
    required_notices = litch_max_legal_records()
    for relative in required_notices.keys() - {"lib/litch-max/LICENSE"}:
        if (expected_relink_policy_sha256 in PRE_NNUE_RELINK_POLICIES
                and relative.startswith("lib/litch-max/vendor/esp32-rust-chess/")):
            continue
        expected_hash = required_notices[relative]["sha256"]
        names = ["notices/" + expected_hash + ".txt"]
        if relative.endswith("mcu_max_provenance.md"):
            names.append("notices/mcu_max_provenance.md")
        record = library_files.get(relative.removeprefix("lib/litch-max/"), {})
        if (not isinstance(record, dict) or record.get("sha256") != expected_hash
                or any(observed.get(name, {}).get("sha256") != expected_hash for name in names)):
            raise ValueError("bundle omits or changes required Litch-Max vendor notices")
    library_hash = observed.get("notices/LITCH-MAX-LICENSE.txt", {}).get("sha256")
    if (not library_hash or observed.get("notices/" + library_hash + ".txt", {}).get("sha256")
            != library_hash):
        raise ValueError("bundle Litch-Max license notice differs from its source grant")
    for relative in policy["first_party_files"] + policy["vendor_files"]:
        if relative.startswith("lib/litch-max/"):
            record = library_files.get(relative.removeprefix("lib/litch-max/"), {})
            expected_hash = record.get("sha256") if isinstance(record, dict) else None
            if (not isinstance(expected_hash, str) or not SHA256.fullmatch(expected_hash)
                    or observed.get("source/project/" + relative, {}).get("sha256") != expected_hash):
                raise ValueError("bundle Litch-Max source differs from its pinned snapshot")
    expected_project = {"source/project/" + name
                        for name in policy["first_party_files"] + policy["vendor_files"]}
    observed_project = {name for name in observed if name.startswith("source/project/")}
    expected_baseline = {"source/opening_book_baseline/" + name
                         for name in policy["opening_book_baseline"]["files"]}
    observed_baseline = {name for name in observed if name.startswith("source/opening_book_baseline/")}
    expected_opening_manifest = {"head": policy["opening_book_baseline"]["source_sha"],
        "files": {name.removeprefix("source/opening_book_baseline/"): observed[name]["sha256"]
                  for name in observed_baseline}}
    if (observed != manifest["files"] or not REQUIRED_FILES <= observed.keys()
            or not any(name.startswith("source/arduino/") for name in observed)
            or "source/libraries/NeoPixelBus/src/NeoPixelBus.h" not in observed
            or expected_project != observed_project or expected_baseline != observed_baseline
            or opening_manifest != expected_opening_manifest
            or digest(canonical_json(opening_manifest)) != policy["opening_book_baseline"]["manifest_sha256"]
            or selector != installation_selector()
            or not any(name.startswith("objects/") for name in observed)):
        raise ValueError("compliance members do not match the complete declared inventory")
    return {"filename": path.name, "size_bytes": len(data), "sha256": asset_sha,
            "firmware_sha256": expected_firmware_sha256, "source_sha": expected_source_sha}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    command = commands.add_parser("prepare")
    command.add_argument("--root", type=Path, required=True)
    command.add_argument("--build-dir", type=Path, required=True)
    command.add_argument("--source-sha", required=True)
    command.add_argument("--output", type=Path, required=True)
    command.add_argument("--native-work", type=Path, required=True,
                         help="Package a full-source ESP-IDF 6 native build receipt")
    args = parser.parse_args()
    try:
        # Build/verification diagnostics belong on stderr; stdout is one asset path.
        from contextlib import redirect_stdout
        with redirect_stdout(sys.stderr):
            from native_firmware import prepare_bundle
            path = prepare_bundle(args.root, args.build_dir, args.native_work, args.source_sha, args.output)
        print(path)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"firmware-compliance: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
