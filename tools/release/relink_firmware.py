#!/usr/bin/env python3
"""Rebuild the source and libraries from a pinned ESP-IDF 6 firmware bundle."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys

import firmware_artifact


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def verify_original_image(image: bytes, rebuilt_elf_sha256: str,
                          original_elf_sha256: str, expected_image_sha256: str) -> bytes:
    """Admit original bytes despite the removed, non-loadable debug metadata.

    esptool embeds the complete ELF digest at offset 0xb0. Relocating/stripping
    debug data changes that digest without changing executable behavior. Restore
    only this admitted digest and its two derived checksums, and accept only if
    the resulting *entire* image has the original, externally bound SHA-256.
    A modified library must use its fresh digest and must not use this mode.
    """
    firmware_artifact.inspect_firmware_bytes(image)
    for value in (rebuilt_elf_sha256, original_elf_sha256, expected_image_sha256):
        if not firmware_artifact.SHA256_PATTERN.fullmatch(value):
            raise ValueError("invalid image verification identity")
    if (len(image) < 0xd0 or struct.unpack_from("<I", image, 32)[0] != 0xabcd5432
            or image[0xb0:0xd0].hex() != rebuilt_elf_sha256):
        raise ValueError("image does not carry the rebuilt ELF's descriptor digest")
    normalized = bytearray(image)
    normalized[0xb0:0xd0] = bytes.fromhex(original_elf_sha256)
    offset = 24
    checksum = 0xef
    for _ in range(normalized[1]):
        size = struct.unpack_from("<I", normalized, offset + 4)[0]
        offset += 8
        for value in normalized[offset:offset + size]:
            checksum ^= value
        offset += size
    checksum_offset = offset + ((15 - offset) % 16)
    normalized[checksum_offset] = checksum
    normalized[checksum_offset + 1:] = hashlib.sha256(normalized[:checksum_offset + 1]).digest()
    result = bytes(normalized)
    firmware_artifact.inspect_firmware_bytes(result)
    if sha256(result) != expected_image_sha256:
        raise ValueError("relinked image differs beyond the admitted ELF descriptor digest")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--modified", action="store_true",
                        help="retain fresh ELF identity after modifying Arduino source")
    parser.add_argument("--source", type=Path, help="alternate native source tree for --modified")
    parser.add_argument("--component-source", type=Path,
                        help="modified Arduino-ESP32 tree from a native compliance bundle")
    parser.add_argument("--work", type=Path, required=True, help="fresh native build work directory")
    parser.add_argument("--cache", type=Path, required=True, help="native pinned archive cache")
    parser.add_argument("--online", action="store_true", help="fetch missing pinned native archives")
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--idf-python", type=Path)
    parser.add_argument("--xtensa-bin", type=Path)
    parser.add_argument("--ninja", type=Path)
    args = parser.parse_args()
    try:
        descriptor = json.loads((args.bundle.resolve() / "bundle.json").read_text())
        if descriptor.get("build_system") != "idf6":
            raise ValueError("relink requires a pinned ESP-IDF 6 / GCC 15 bundle")
        if args.jobs < 1:
            parser.error("--jobs must be positive")
        if args.modified and (args.source is None) == (args.component_source is None):
            parser.error("native --modified requires exactly one of --source or --component-source")
        command = [sys.executable, str(args.bundle.resolve() / "native_firmware.py"),
                   "--bundle", str(args.bundle.resolve()), "--output", str(args.output.resolve()),
                   "--work", str(args.work.resolve()), "--cache", str(args.cache.resolve()),
                   "--jobs", str(args.jobs)]
        if args.source:
            command.extend(("--source", str(args.source.resolve())))
        if args.component_source:
            command.extend(("--component-source", str(args.component_source.resolve())))
        if args.modified:
            command.append("--modified")
        if args.online:
            command.append("--online")
        for option, value in (("--idf-python", args.idf_python),
                              ("--xtensa-bin", args.xtensa_bin), ("--ninja", args.ninja)):
            if value is not None:
                # Keep the selected IDF venv entrypoint symlink intact;
                # resolving it can silently switch to the base Python.
                path = value.absolute() if option == "--idf-python" else value.resolve()
                command.extend((option, str(path)))
        subprocess.run(command, check=True)
    except (OSError, ValueError, subprocess.SubprocessError, json.JSONDecodeError) as error:
        print(f"relink: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
