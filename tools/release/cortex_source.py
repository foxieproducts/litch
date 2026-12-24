#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Check the offline Cortex source or refresh it from an audited local commit."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess

if __package__:
    from . import firmware_compliance as compliance
else:
    import firmware_compliance as compliance


PRODUCT = Path(__file__).resolve().parents[2]
ROOT = PRODUCT / "lib/cortex"
APP = PRODUCT / "app/lib/src/cortex"
DART = "dart/lib/connection_session_codec.dart"
FIXTURE = "protocol/connection_session_v4.csv"
VIRTUAL = "dart/lib/virtual_hardware.dart"
SESSION = "dart/lib/connection_session.dart"
SYNC = "dart/lib/settings_sync.dart"
OTA_DIAGNOSTICS = "dart/lib/ota_update_diagnostics.dart"
OTA = {"dart/lib/ota_upload.dart", "dart/lib/ota_framing.dart", OTA_DIAGNOSTICS}
OBJECTS = {"dart/lib/object_framing.dart", "dart/lib/object_recovery.dart"}
BLUETOOTH = {"dart/lib/bluetooth_link.dart", "dart/lib/bluetooth_recovery.dart",
             "dart/lib/owner_pairing.dart"}
DIAGNOSTICS = {"dart/lib/diagnostics.dart", "dart/lib/support_collection.dart",
               "dart/lib/support_snapshot.dart"}
STORAGE = {"dart/lib/storage.dart", "dart/lib/storage_io.dart"}
DART_FILES = {DART, VIRTUAL, SESSION, SYNC} | OTA | OBJECTS | BLUETOOTH | DIAGNOSTICS | STORAGE
APP_FILES = {"LICENSE", "PROVENANCE.md", FIXTURE} | DART_FILES


def snapshot(repository: Path, commit: str, names=compliance.CORTEX_FILES) -> dict[str, bytes]:
    if not compliance.SOURCE_SHA.fullmatch(commit):
        raise ValueError("use a full lowercase Cortex commit ID")

    def git(*args):
        return subprocess.check_output(["git", "-C", str(repository), *args])

    if git("rev-parse", "--verify", commit + "^{commit}").decode().strip() != commit:
        raise ValueError("Cortex revision must identify a commit directly")
    # Read only the explicit selection, even for a larger upstream repository.
    entries = {}
    for line in git("ls-tree", "-r", "-z", commit, "--", *sorted(names)).split(b"\0"):
        if line:
            meta, path = line.split(b"\t", 1)
            entries[path.decode()] = meta
    files = {}
    for name in sorted(names):
        if not entries.get(name, b"").startswith(b"100644 blob "):
            raise ValueError(f"expected regular Cortex source at {name}")
        files[name] = git("cat-file", "blob", entries[name].split()[2].decode())
    files["SOURCE.json"] = compliance.canonical_json({
        "repository": compliance.CORTEX_REPOSITORY,
        "commit": commit,
        "license": "MPL-2.0",
        "files": {name: compliance.digest(data) for name, data in files.items()},
    })
    return files


def read_tree(root: Path) -> dict[str, bytes]:
    paths = list(root.rglob("*"))
    if root.is_symlink() or any(p.is_symlink() for p in paths):
        raise ValueError("Cortex sources must not be symlinks")
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in paths if p.is_file()}


def check(root: Path, repository: Path | None = None) -> str:
    files = read_tree(root)
    records = {"lib/cortex/" + name: {"mode": "100644", "sha256": compliance.digest(data)}
               for name, data in files.items()}
    commit = compliance.verify_cortex_source(files.get("SOURCE.json"), records)
    if repository and files != snapshot(repository, commit):
        raise ValueError("Cortex files differ from the pinned upstream commit")
    return commit


def check_app(root: Path, fixture: Path, commit: str, repository: Path | None = None,
              *, upstream_files=APP_FILES) -> None:
    files = read_tree(root)
    if set(files) != {"SOURCE.json"} | {Path(k).name for k in upstream_files - {FIXTURE}}:
        raise ValueError("unexpected Cortex companion file set")
    pin = files.pop("SOURCE.json")
    for path in upstream_files - {FIXTURE}:
        files[path] = files.pop(Path(path).name)
    if fixture.is_symlink():
        raise ValueError("Cortex vectors must be a regular file")
    files[FIXTURE] = fixture.read_bytes()
    expected = {"repository": compliance.CORTEX_REPOSITORY, "commit": commit,
                "license": "MPL-2.0", "files": {k: compliance.digest(v) for k, v in files.items()}}
    if pin != compliance.canonical_json(expected):
        raise ValueError("Cortex companion, shared vectors or revision differ from the pin")
    if repository and {**files, "SOURCE.json": pin} != snapshot(repository, commit, upstream_files):
        raise ValueError("Cortex companion differs from the pinned upstream commit")


def update(repository: Path, commit: str, root: Path, app: Path, fixture: Path) -> None:
    firmware = snapshot(repository, commit)
    companion = snapshot(repository, commit, APP_FILES)
    # This corpus freezes the existing protocol. Never silently replace it
    # when importing a new implementation.
    if fixture.is_symlink() or companion.pop(FIXTURE) != fixture.read_bytes():
        raise ValueError("upstream vectors changed, review protocol compatibility first")
    for path in DART_FILES:
        companion[Path(path).name] = companion.pop(path)
    existing = read_tree(root)
    if existing:
        if "SOURCE.json" not in existing:
            raise ValueError("refusing to overwrite unpinned Cortex sources")
        pin = json.loads(existing["SOURCE.json"])
        # Allow a previous smaller import only if it matches the old Git blobs.
        names = set(existing) - {"SOURCE.json"}
        if (not names <= compliance.CORTEX_FILES or
                existing != snapshot(repository, pin["commit"], names)):
            raise ValueError("refusing to overwrite divergent Cortex sources")
        if read_tree(app) or "src/connection_session_codec.cpp" in names:
            # Derive the expected Dart set from the verified firmware generation.
            # A missing file in the current generation is a divergent snapshot.
            old_files = APP_FILES.copy()
            # Companion-only additions do not change the firmware headers.
            # Derive their presence from Git, never from the imported tree.
            if not subprocess.check_output([
                    "git", "-C", str(repository), "ls-tree", "--name-only",
                    pin["commit"], "--", OTA_DIAGNOSTICS]):
                old_files.remove(OTA_DIAGNOSTICS)
            if "include/fxc/storage.hpp" not in names:
                old_files -= STORAGE
            if "include/fxc/support_snapshot.hpp" not in names:
                old_files -= DIAGNOSTICS
            if "include/fxc/owner_pairing.hpp" not in names:
                old_files -= BLUETOOTH
            if "include/fxc/object_transfer.hpp" not in names:
                old_files -= OBJECTS
            if "include/fxc/ota_transaction.hpp" not in names:
                old_files -= OTA
            if "include/fxc/state_sync.hpp" not in names:
                old_files -= {SESSION, SYNC}
            if "include/fxc/virtual_hardware.hpp" not in names:
                old_files.remove(VIRTUAL)
            check_app(app, fixture, pin["commit"], repository, upstream_files=old_files)
    elif read_tree(app):
        raise ValueError("orphaned Cortex companion snapshot")
    for dest, files in ((root, firmware), (app, companion)):
        for name, data in files.items():
            path = dest / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, help="compare with a local Cortex clone")
    parser.add_argument("--update", metavar="COMMIT", help="import a reviewed commit from --repo")
    args = parser.parse_args()
    fixture = PRODUCT / "test/fixtures" / Path(FIXTURE).name
    if args.update:
        if not args.repo:
            parser.error("--update requires --repo")
        update(args.repo, args.update, ROOT, APP, fixture)
    commit = check(ROOT, args.repo)
    check_app(APP, fixture, commit, args.repo)
    print("Verified Cortex firmware, companion and wire vectors", commit)


if __name__ == "__main__":
    main()
