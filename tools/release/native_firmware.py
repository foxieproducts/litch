#!/usr/bin/env python3
"""Native ESP-IDF firmware source packaging and full-image rebuild support."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
POLICY = ROOT / "tools/release/firmware_native_sources.json"
SOURCE_SHA = __import__("re").compile(r"[0-9a-f]{40}\Z")
SHA256 = __import__("re").compile(r"[0-9a-f]{64}\Z")
MAX_SOURCE_FILES = 12000
MAX_SOURCE_BYTES = 256 * 1024 * 1024


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonical_json(value: object) -> bytes:
    return (json.dumps(value, indent=2, sort_keys=True) + "\n").encode()


def audit_matches_artifacts(audit: dict, artifacts: dict) -> bool:
    """Check the audit schema emitted by audit_firmware.py against captured bytes."""
    return (isinstance(audit, dict)
            and audit.get("artifact", {}).get("sha256") == artifacts["firmware.bin"]["sha256"]
            and audit.get("partition_table_sha256") == artifacts["partition-table.bin"]["sha256"])


def run(argv: list[str], cwd: Path) -> str:
    return subprocess.run(argv, cwd=cwd, check=True, text=True,
                          capture_output=True).stdout.strip()


def source_policy() -> dict:
    policy = json.loads(POLICY.read_text())
    if (policy.get("schema_version") != 1 or policy.get("target") != "litch-esp32s3-idf6"
            or not isinstance(policy.get("project_prefixes"), list)
            or not isinstance(policy.get("project_files"), list)
            or policy.get("engine_prefix") != "lib/litch-max/"):
        raise ValueError("native source policy is invalid")
    return policy


def git_tree_files(repository: Path, revision: str, paths: list[str]) -> list[tuple[str, str, str]]:
    command = ["git", "ls-tree", "-rz", "--full-tree", revision, "--", *paths]
    raw = subprocess.run(command, cwd=repository, check=True, capture_output=True).stdout
    records = []
    for entry in raw.split(b"\0"):
        if not entry:
            continue
        metadata, name = entry.split(b"\t", 1)
        mode, kind, object_id = metadata.decode("ascii").split()
        relative = name.decode("utf-8")
        if kind != "blob" or mode not in ("100644", "100755"):
            raise ValueError(f"native source contains a nonregular tracked entry: {relative}")
        records.append((relative, mode, object_id))
    return records


def selected_source_records(root: Path, source_sha: str) -> tuple[str, list[tuple[str, str, bytes]]]:
    if not SOURCE_SHA.fullmatch(source_sha):
        raise ValueError("native source packaging requires a full product commit SHA")
    actual = run(["git", "rev-parse", "HEAD"], root)
    if actual != source_sha:
        raise ValueError("native source SHA does not match the selected checkout")
    policy = source_policy()
    selected = {}
    for name, mode, blob in git_tree_files(root, source_sha,
                                           policy["project_prefixes"] + policy["project_files"]):
        selected[name] = (mode, blob, root)
    engine_pin = run(["git", "rev-parse", f"{source_sha}:lib/litch-max"], root)
    engine = root / "lib/litch-max"
    if engine.is_symlink() or not engine.is_dir() or run(["git", "rev-parse", "HEAD"], engine) != engine_pin:
        raise ValueError("native package requires the exact initialized Litch-Max gitlink")
    for name, mode, blob in git_tree_files(engine, engine_pin, ["."]):
        relative = policy["engine_prefix"] + name
        if relative in selected:
            raise ValueError(f"duplicate native source path: {relative}")
        selected[relative] = (mode, blob, engine)
    if not selected or len(selected) > MAX_SOURCE_FILES:
        raise ValueError("native source selection is empty or exceeds its file limit")
    result = []
    total = 0
    for relative in sorted(selected):
        mode, blob, repository = selected[relative]
        data = subprocess.run(["git", "cat-file", "blob", blob], cwd=repository,
                              check=True, capture_output=True).stdout
        total += len(data)
        if total > MAX_SOURCE_BYTES:
            raise ValueError("native source selection exceeds its expanded-size limit")
        result.append((relative, mode, data))
    return engine_pin, result


def make_source_manifest(source_sha: str, engine_sha: str, epoch: int,
                         records: list[tuple[str, str, bytes]]) -> dict:
    files = {name: {"mode": mode, "sha256": sha256(data)}
             for name, mode, data in records}
    return {"schema_version": 1, "source_sha": source_sha,
            "engine_commit": engine_sha, "source_date_epoch": epoch, "files": files}


def write_source_tree(destination: Path, source_sha: str) -> tuple[dict, bytes]:
    root = ROOT
    engine_sha, records = selected_source_records(root, source_sha)
    epoch = int(run(["git", "show", "-s", "--format=%ct", source_sha], root))
    manifest = make_source_manifest(source_sha, engine_sha, epoch, records)
    for relative, mode, data in records:
        path = destination / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        path.chmod(0o755 if mode == "100755" else 0o644)
    return manifest, canonical_json(manifest)


def manifest_from_tree(source_root: Path, base: dict) -> dict:
    """Create a transient manifest after an explicit user source modification."""
    if source_root.is_symlink():
        raise ValueError("modified native source tree cannot be a symlink")
    source_root = source_root.resolve()
    files = {}
    total = 0
    count = 0
    for path in sorted(source_root.rglob("*")):
        if path.is_symlink():
            raise ValueError("modified native source trees cannot contain symlinks")
        if not path.is_file():
            continue
        relative = path.relative_to(source_root).as_posix()
        parts = PurePosixPath(relative).parts
        if (any(part.startswith(".") for part in parts[:-1])
                or any(part in (".git", ".cache", "build", "__pycache__") for part in parts)):
            raise ValueError("modified native source tree contains generated or repository metadata")
        data = path.read_bytes()
        total += len(data)
        count += 1
        if count > MAX_SOURCE_FILES or total > MAX_SOURCE_BYTES:
            raise ValueError("modified native source tree exceeds its portable manifest limits")
        files[relative] = {"mode": "100755" if path.stat().st_mode & 0o111 else "100644",
                           "sha256": sha256(data)}
    baseline_files = base.get("files", {})
    if set(files) != set(baseline_files):
        raise ValueError("modified native source must preserve the admitted tracked file set")
    changed = [name for name, record in files.items()
               if record["sha256"] != baseline_files[name].get("sha256")]
    if not changed or any(not name.startswith("lib/") for name in changed):
        raise ValueError("--modified accepts changes only to included product/engine library sources")
    if any(record["mode"] != baseline_files[name].get("mode") for name, record in files.items()):
        raise ValueError("modified native source must preserve admitted file modes")
    if not files:
        raise ValueError("modified native source tree is empty")
    return {"schema_version": 1, "source_sha": base["source_sha"],
            "engine_commit": base["engine_commit"],
            "source_date_epoch": base["source_date_epoch"], "files": files}


def build_native(bundle: Path, work: Path, cache: Path, *, source_root: Path | None,
                 component_source: Path | None, modified: bool, online: bool, jobs: int, idf_python: Path | None,
                 xtensa_bin: Path | None, ninja: Path | None) -> Path:
    bundle = bundle.resolve()
    embedded_root = bundle / "source/project"
    baseline_path = bundle / "native_source.json"
    baseline = json.loads(baseline_path.read_text())
    selected_project = source_root or embedded_root
    if selected_project.is_symlink():
        raise ValueError("native project source must not be a symlink")
    project = selected_project.resolve()
    if project.is_symlink() or not project.is_dir():
        raise ValueError("native project source must be an ordinary directory")
    if project != embedded_root.resolve() and not modified:
        raise ValueError("alternate native sources require explicit --modified")
    component_manifest = bundle / "component_source.json"
    if component_source is not None and not modified:
        raise ValueError("Arduino source overlays require explicit --modified")
    if modified and source_root is None and component_source is None:
        raise ValueError("--modified requires a product --source or Arduino --component-source")
    if source_root is not None and component_source is not None:
        raise ValueError("select one modified source tree per build")
    work.mkdir(parents=True, exist_ok=False)
    if modified and source_root is not None:
        manifest = manifest_from_tree(project, baseline)
        manifest_path = work / "native_source.modified.json"
        manifest_path.write_bytes(canonical_json(manifest))
    else:
        manifest, manifest_path = baseline, baseline_path
    cache.mkdir(parents=True, exist_ok=True)
    builder = project / "tools/idf6/build.py"
    if not builder.is_file():
        raise ValueError("native source tree omits the pinned ESP-IDF build entry point")
    args = [sys.executable, str(builder), "--work", str(work / "work"),
            "--cache", str(cache), "--source-manifest", str(manifest_path),
            "--source-sha", manifest["source_sha"], "--jobs", str(jobs)]
    if component_source is not None:
        if not component_manifest.is_file():
            raise ValueError("native bundle lacks the pinned Arduino component source manifest")
        args.extend(("--arduino-source", str(component_source.resolve()),
                     "--arduino-source-manifest", str(component_manifest.resolve())))
    if online:
        args.append("--online")
    if idf_python is not None:
        # Preserve the venv entrypoint symlink: dereferencing it selects the
        # shared base Python and loses ESP-IDF's installed Python packages.
        args.extend(("--idf-python", str(idf_python.absolute())))
    if xtensa_bin is not None:
        args.extend(("--xtensa-bin", str(xtensa_bin.resolve())))
    if ninja is not None:
        args.extend(("--ninja", str(ninja.resolve())))
    build_env = os.environ.copy()
    # The portable tree is authenticated against tracked files. Python cache
    # files produced by this build must not appear inside that source tree.
    build_env["PYTHONDONTWRITEBYTECODE"] = "1"
    subprocess.run(args, cwd=project, check=True, env=build_env)
    build = work / "work/build"
    audit = build / "native-audit.json"
    audit_script = project / "tools/idf6/audit_firmware.py"
    audit_cmd = [sys.executable, str(audit_script), str(build)]
    if xtensa_bin is not None:
        audit_cmd.extend(("--nm", str(xtensa_bin.resolve() / "xtensa-esp32s3-elf-nm")))
    with audit.open("wb") as output:
        subprocess.run(audit_cmd, cwd=project, check=True, stdout=output, env=build_env)
    return build / "litch_esp32s3.bin"


def prepare_bundle(root: Path, build: Path, work: Path, source_sha: str, output: Path) -> Path:
    """Create a source-complete native IDF bundle from an audited build."""
    import firmware_compliance as compliance

    root, build, work = root.resolve(), build.resolve(), work.resolve()
    if run(["git", "rev-parse", "HEAD"], root) != source_sha:
        raise ValueError("native package source commit differs from the selected checkout")
    receipt_path = build / "firmware_relink.json"
    if not receipt_path.is_file() or receipt_path.stat().st_size > 16 * 1024 * 1024:
        raise ValueError("native relink capture is missing or oversized")
    receipt = json.loads(receipt_path.read_text())
    if (receipt.get("schema_version") != 1 or receipt.get("build_system") != "idf6"
            or receipt.get("source_sha") != source_sha or not receipt.get("engine_sha")):
        raise ValueError("native relink capture has the wrong source/build identity")
    required = {"firmware.bin", "litch_esp32s3.elf", "litch_esp32s3.map", "sdkconfig",
                "partition-table.bin"}
    artifacts = receipt.get("artifacts")
    if not isinstance(artifacts, dict) or not required <= artifacts.keys():
        raise ValueError("native capture omits firmware, ELF, map, sdkconfig or partition table")
    for record in artifacts.values():
        path = Path(record["path"])
        data = path.read_bytes()
        if len(data) != record["size_bytes"] or sha256(data) != record["sha256"]:
            raise ValueError("native build artifact changed since capture")
    firmware_sha = artifacts["firmware.bin"]["sha256"]
    elf_sha = artifacts["litch_esp32s3.elf"]["sha256"]
    audit = receipt.get("audit")
    if not audit_matches_artifacts(audit, artifacts):
        raise ValueError("native firmware audit does not agree with captured artifacts")
    engine_sha, records = selected_source_records(root, source_sha)
    if engine_sha != receipt["engine_sha"]:
        raise ValueError("captured engine gitlink differs from selected source")
    epoch = int(run(["git", "show", "-s", "--format=%ct", source_sha], root))
    source_manifest = make_source_manifest(source_sha, engine_sha, epoch, records)
    source_policy_bytes = POLICY.read_bytes()
    source_policy_sha = sha256(source_policy_bytes)
    files: dict[str, bytes] = {"native_source.json": canonical_json(source_manifest)}
    for name, _, data in records:
        files["source/project/" + name] = data
    # The native bundle is source-complete for the product and engine. Espressif
    # archives remain public, hash-pinned build inputs and are fetched separately.
    first = compliance.source_bytes(root, source_sha, "LICENSE")
    engine_license = compliance.source_bytes(root, source_sha, "lib/litch-max/LICENSE")
    compliance.validate_license_text(first)
    compliance.validate_license_text(engine_license)
    files["notices/LITCH-LICENSE.txt"] = first
    files["notices/LITCH-MAX-LICENSE.txt"] = engine_license
    files["notices/litch-max.snapshot.json"] = compliance.source_snapshot(root, source_sha)
    supplemental_notices = {}
    for relative, expected_hash in source_policy()["supplemental_notices"].items():
        data = compliance.source_bytes(root, source_sha, "tools/release/license_evidence/idf6/" + relative)
        if sha256(data) != expected_hash:
            raise ValueError(f"native release notice differs from the reviewed source: {relative}")
        member = "notices/native/" + relative
        files[member] = data
        supplemental_notices[member] = expected_hash
    idf_tools = root / "tools/idf6"
    sys.path.insert(0, str(idf_tools))
    from build import DEPENDENCIES
    components = work / "source-components"
    dependency_licenses = []
    license_bytes = 0
    moved = {"arduino-esp32": "arduino", "littlefs": "joltwallet__littlefs",
             "NimBLE-Arduino-2.3.7": "litch_nimble"}
    for archive, url, archive_sha, directory in DEPENDENCIES:
        upstream_root = components / moved.get(directory, directory)
        if not upstream_root.is_dir():
            raise ValueError(f"native source build lacks extracted pinned dependency {archive}")
        selected = []
        for path in sorted(upstream_root.rglob("*")):
            if path.is_symlink() or not path.is_file():
                continue
            if not path.name.upper().startswith(("LICENSE", "COPYING", "NOTICE")):
                continue
            if not 0 < path.stat().st_size <= compliance.MAX_MANIFEST_SIZE:
                raise ValueError(f"upstream license/notice is outside bounds: {archive}")
            relative = path.relative_to(upstream_root).as_posix()
            member = f"notices/upstream/{archive}/{relative}"
            if not compliance.safe_member(member):
                raise ValueError("upstream license/notice has an unsafe path")
            data = path.read_bytes()
            license_bytes += len(data)
            if license_bytes > 8 * 1024 * 1024:
                raise ValueError("upstream license/notice texts exceed the bundle bound")
            files[member] = data
            selected.append({"path": member, "sha256": sha256(data), "size_bytes": len(data)})
        dependency_licenses.append({"archive": archive, "archive_sha256": archive_sha,
                                    "upstream_url": url, "licenses": selected,
                                    "license_status": ("captured" if selected else
                                        "No standalone LICENSE/COPYING/NOTICE file was present in the pinned archive.")})
    from build import source_tree_records
    arduino_root = components / "arduino"
    arduino_records = source_tree_records(arduino_root, allow_project_variant=True)
    if not arduino_records:
        raise ValueError("prepared Arduino-ESP32 component source is empty")
    component_source = {"schema_version": 1, "component": "ARDUINO_COMPONENT",
                        "archive": "arduino-component-4.0.0.zip",
                        "archive_sha256": next(row[2] for row in DEPENDENCIES
                                                if row[0] == "arduino-component-4.0.0.zip"),
                        "files": arduino_records}
    for relative, record in arduino_records.items():
        path = arduino_root / relative
        data = path.read_bytes()
        files["source/components/arduino/" + relative] = data
    files["component_source.json"] = canonical_json(component_source)
    files["notices/sparkfun_veml6030.md"] = compliance.source_bytes(
        root, source_sha, "docs/vendor/sparkfun_veml6030.md")
    files["notices/NOTICE.md"] = (
        "# Native S3 source and build notices\n\n"
        "Foxie Cortex is distributed under MPL-2.0. Its complete integrated source, LICENSE, "
        "PROVENANCE.md and SOURCE.json (upstream commit and file hashes) are included in "
        "source/project/lib/cortex/. No repository access is required.\n\n"
        "Litch firmware and the pinned Litch-Max submodule sources are included under their "
        "respective licenses in this directory. The Litch-Max tree also includes its nested "
        "mcu-max, esp32-rust-chess, tinychess and Dog notices. SparkFun VEML6030 attribution "
        "and its reviewed license disposition are in sparkfun_veml6030.md. The submodule commit "
        "and every included source file are recorded in native_source.json.\n\n"
        "ESP-IDF 6.1.1, Arduino-ESP32 4.0.0, NimBLE-Arduino 2.3.7, TinyUSB, LittleFS, "
        "ArduinoJson 6.21.5 and the Xtensa GCC 15.2.0 toolchain are public, SHA-256-pinned "
        "inputs. The notices/native directory carries the Arduino LGPL, the USB configuration notice, "
        "and the GCC runtime and Newlib license texts. native_relink.json binds these texts and each archive URL/hash and enumerates the upstream "
        "license/notice files copied under notices/upstream/, including archives with no standalone "
        "license file so that status is explicit.\n"
    ).encode()
    recipe = {
        "schema_version": 1, "build_system": "idf6", "source_sha": source_sha,
        "engine_sha": engine_sha, "firmware_sha256": firmware_sha,
        "original_elf_sha256": elf_sha,
        "partition_sha256": artifacts["partition-table.bin"]["sha256"],
        "sdkconfig_sha256": artifacts["sdkconfig"]["sha256"],
        "audit_sha256": receipt["audit_sha256"],
        "native_source_policy_sha256": source_policy_sha,
        "idf_version": receipt["idf_version"], "toolchain": receipt["toolchain"],
        "build_environment": receipt["build_environment"],
        "builder_image": receipt["builder_image"],
        "reproduction_image": receipt["reproduction_image"],
        "dependencies": receipt["dependencies"],
        "dependency_licenses": dependency_licenses,
        "supplemental_notices": supplemental_notices,
        "component_source_sha256": sha256(canonical_json(component_source)),
        "build_command": "python3 tools/idf6/build.py --source-manifest native_source.json --source-sha " + source_sha,
    }
    files["native_relink.json"] = canonical_json(recipe)
    files["README.md"] = (
        "# Native Litch ESP32-S3 firmware source and rebuild\n\n"
        f"This bundle is bound to firmware SHA-256 `{firmware_sha}` and product source "
        f"`{source_sha}` with Litch-Max gitlink `{engine_sha}`. It includes the complete selected "
        "product and engine source trees under `source/project/`, plus a portable hash/mode "
        "manifest. ESP-IDF and component archives are fetched from public origins using the "
        "exact hashes in `native_relink.json`.\n\n"
        "For a clean reproduction, unpack this bundle and run `python3 relink_firmware.py "
        "--bundle . --output /tmp/litch-output --work /tmp/litch-work --cache /tmp/litch-cache "
        "[--online]`. The clean build is accepted only if its complete firmware image SHA-256 "
        "matches the admitted image. The cache is local; prepopulate it with the exact archives "
        "named and hashed in native_relink.json for an offline build.\n\n"
        "To rebuild a deliberate Arduino-ESP32 modification, copy `source/components/arduino/` "
        "with modes preserved to a separate directory, edit an existing source file, and run "
        "the same relink command with `--modified --component-source <directory>`. The original "
        "source is hash-bound in "
        "component_source.json; the build checks the pinned prepared component before applying "
        "the overlay and records each changed file. Product/engine library edits can instead use "
        "`--modified --source <copy of source/project>`. Both modified paths require the same "
        "file set and modes and intentionally produce a new image identity. Neither mode claims "
        "the original firmware SHA-256 or flashes, signs, uploads or publishes firmware.\n"
    ).encode()
    files["INSTALL.md"] = (
        "# Native image handling\n\n"
        "A rebuild creates a local firmware.bin only. Installation is separate and must use "
        "the supported board-specific OTA/ROM procedure. This bundle does not perform device "
        "I/O or alter selectors, settings or filesystem data.\n"
    ).encode()
    for name in ("native_firmware.py", "relink_firmware.py", "firmware_artifact.py"):
        files[name] = (root / "tools/release" / name).read_bytes()
    return compliance.write_bundle(files, source_sha, firmware_sha, elf_sha, output,
                                   build_system="idf6",
                                   native_source_policy_sha256=source_policy_sha)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--source", type=Path)
    parser.add_argument("--component-source", type=Path,
                        help="Modified Arduino-ESP32 source tree copied from source/components/arduino")
    parser.add_argument("--online", action="store_true")
    parser.add_argument("--modified", action="store_true")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--idf-python", type=Path)
    parser.add_argument("--xtensa-bin", type=Path)
    parser.add_argument("--ninja", type=Path)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    output = args.output.resolve()
    if args.output.is_symlink():
        parser.error("output directory cannot be a symlink")
    if output.exists():
        parser.error("output directory must be new")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".idf6-rebuild-", dir=output.parent) as temp:
        pending = Path(temp) / "verified"
        pending.mkdir()
        build = build_native(args.bundle, args.work.resolve(), args.cache.resolve(),
            source_root=args.source, component_source=args.component_source,
            modified=args.modified, online=args.online,
            jobs=args.jobs, idf_python=args.idf_python, xtensa_bin=args.xtensa_bin,
            ninja=args.ninja)
        image_data = build.read_bytes()
        recipe = json.loads((args.bundle.resolve() / "native_relink.json").read_text())
        if args.modified:
            elf = build.with_suffix(".elf")
            if (len(image_data) < 0xd0
                    or image_data[0xb0:0xd0].hex() != sha256(elf.read_bytes())):
                raise ValueError("modified native image does not bind its rebuilt ELF")
        else:
            from relink_firmware import verify_original_image
            elf = build.with_suffix(".elf")
            image_data = verify_original_image(
                image_data, sha256(elf.read_bytes()), recipe["original_elf_sha256"],
                recipe["firmware_sha256"])
        actual = sha256(image_data)
        artifact = pending / "firmware.bin"
        artifact.write_bytes(image_data)
        receipt = {
            "build_system": "idf6", "modified": args.modified,
            "firmware_sha256": actual, "size_bytes": len(image_data),
            "source_sha": recipe["source_sha"], "engine_sha": recipe["engine_sha"],
        }
        overlay_receipt = args.work.resolve() / "work/arduino-source-overlay.json"
        if overlay_receipt.is_file():
            receipt["arduino_source_overlay"] = json.loads(overlay_receipt.read_text())
        (pending / "rebuild.json").write_bytes(canonical_json(receipt))
        os.rename(pending, output)
    print(f"{'modified' if args.modified else 'reproduced'} native image sha256={actual}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"native-firmware: {error}", file=sys.stderr)
        raise SystemExit(1)
