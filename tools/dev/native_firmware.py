"""Prepare pinned sources and publish a qualified native S3 build locally."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

from .build_paths import firmware_build_directory
from .runner import DevError, Runner


_IMAGES = {
    "litch_esp32s3.bin": "firmware.bin",
    "litch_esp32s3.elf": "firmware.elf",
    "litch_esp32s3.map": "firmware.map",
    "config/sdkconfig.json": "sdkconfig.json",
    "size.json": "size.json",
    "bootloader/bootloader.bin": "bootloader.bin",
    "partition_table/partition-table.bin": "partitions.bin",
}


def _cache(root: Path) -> Path:
    configured = os.environ.get("LITCH_RELEASE_CACHE")
    if configured:
        return Path(configured).expanduser().resolve()
    user_cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
    base = user_cache / "litch" / "idf6"
    legacy = base / hashlib.sha256(os.fsencode(root.resolve())).hexdigest()[:16]
    manifest = root / "tools/idf6/dependencies.json"
    # Keep an existing checkout usable offline. Only archives are shared.
    # build.py still verifies each digest and extracts into its own work tree.
    if legacy.is_dir() or not manifest.is_file():
        return legacy
    return base / hashlib.sha256(manifest.read_bytes()).hexdigest()


def _publish(root: Path, build: Path) -> None:
    destination = firmware_build_directory(root)
    directory = destination.parent
    directory.mkdir(parents=True, exist_ok=True)
    # Each generation is complete before the public link changes. A failed
    # qualification or copy leaves the last successful build available.
    generation = Path(tempfile.mkdtemp(prefix=".s3-", dir=directory))
    previous = destination.readlink() if destination.is_symlink() else None
    try:
        for source, name in _IMAGES.items():
            shutil.copyfile(build / source, generation / name)
        with tempfile.TemporaryDirectory(dir=directory) as staging:
            link = Path(staging) / "s3"
            link.symlink_to(generation.name, target_is_directory=True)
            link.replace(destination)
    except BaseException:
        shutil.rmtree(generation)
        raise
    if previous and previous.parent == Path(".") and previous.name.startswith(".s3-"):
        old = directory / previous
        if old.is_dir() and not old.is_symlink() and {file.name for file in old.iterdir()} == set(_IMAGES.values()):
            for name in _IMAGES.values():
                (old / name).unlink()
            old.rmdir()


def run_native_firmware(root: Path, runner: Runner, *, prepare_only: bool = False,
                        incremental: bool = False) -> None:
    if incremental and not prepare_only:
        # Imported lazily because the iteration helpers use this module's audits.
        from .firmware_iteration import build_incremental
        build_incremental(root, runner)
        return
    with tempfile.TemporaryDirectory(prefix="litch-idf6-") as scratch:
        work = Path(scratch) / "work"
        argv = [sys.executable, root / "tools/idf6/build.py", "--work", work, "--cache", _cache(root)]
        if prepare_only:
            argv.extend(("--prepare-only", "--online"))
        runner.run(argv, cwd=root, timeout_seconds=60 * 60)
        if prepare_only:
            return
        build = work / "build"
        qualify_native_firmware(root, runner, build)
        try:
            _publish(root, build)
        except (OSError, ValueError, TypeError, IndexError) as error:
            raise DevError(f"Cannot publish the qualified S3 build: {error}") from error


def qualify_native_firmware(root: Path, runner: Runner, build: Path) -> None:
    """Run the full developer audits and size measurement without installing any files."""
    runner.run([sys.executable, root / "tools/dev/verify_usb_configuration.py",
                "--firmware", build / "litch_esp32s3.elf"], cwd=root, timeout_seconds=60)
    runner.run([sys.executable, root / "tools/idf6/audit_firmware.py", build, "--release"],
               cwd=root, timeout_seconds=5 * 60)
    size = runner.run([sys.executable, "-m", "esp_idf_size", "--format=json2",
                       build / "litch_esp32s3.map"], cwd=build, timeout_seconds=60, capture=True)
    compiler = runner.run(["xtensa-esp32s3-elf-gcc", "--version"], cwd=build,
                          timeout_seconds=10, capture=True)
    try:
        report = json.loads(size.stdout)
        report["compiler"] = compiler.stdout.splitlines()[0]
        (build / "size.json").write_text(json.dumps(report) + "\n", encoding="utf-8")
    except (OSError, ValueError, TypeError, IndexError) as error:
        raise DevError(f"Cannot measure the qualified S3 build: {error}") from error
