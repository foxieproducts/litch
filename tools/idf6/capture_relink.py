"""Capture a completed native S3 link and optionally reproduce it with rebuilt Arduino."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

from build import NVS_PAGE_PATCHED_SHA256, NVS_PAGE_SOURCE


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

MAX_NODES = 20000
MAX_FILE_BYTES = 512 * 1024 * 1024
MAX_HASH_BYTES = 4 * 1024 * 1024 * 1024


def map_load_paths(text, cwd):
    """GNU ld's LOAD records include implicit compiler runtime objects/libs."""
    result = set()
    for line in text.splitlines():
        if line.startswith("LOAD "):
            path = line[5:].strip()
            if not path or "\x00" in path:
                raise ValueError("invalid linker map LOAD record")
            result.add(str((Path(cwd) / path).resolve()))
    if not result:
        raise ValueError("linker map contains no LOAD records")
    return sorted(result)


class InputFiles:
    def __init__(self):
        self.records = {}
        self.total_bytes = 0

    def add(self, filename):
        path = Path(filename).resolve()
        key = str(path)
        if key in self.records:
            return self.records[key]
        if len(self.records) >= MAX_NODES or not path.is_file():
            raise ValueError(f"missing or excessive relink input: {path}")
        size = path.stat().st_size
        if size > MAX_FILE_BYTES or self.total_bytes + size > MAX_HASH_BYTES:
            raise ValueError("relink inputs exceed their byte bound")
        digest = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        self.total_bytes += size
        record = {"path": key, "size": size, "sha256": digest.hexdigest()}
        self.records[key] = record
        return record


def selected_build_environment(root: Path, environment: dict[str, str] | None = None) -> dict:
    """Bind local versus container execution without attributing local builds to Docker."""
    environment = os.environ if environment is None else environment
    reproduction_image = (root / "tools/idf6/container-image.txt").read_text().strip()
    docker_image = environment.get("LITCH_RELEASE_DOCKER_IMAGE", "").strip()
    if docker_image and docker_image != reproduction_image:
        raise ValueError("native build container differs from the reviewed reproduction image")
    return {"build_environment": "docker" if docker_image else "activated",
            "builder_image": docker_image or None,
            "reproduction_image": reproduction_image}


def capture_native(build: Path, work: Path, source_sha: str, output: Path) -> None:
    """Record the source and linked-image identity for a native IDF candidate."""
    from build import DEPENDENCIES
    import hashlib
    import re

    root = ROOT.resolve()
    if not re.fullmatch(r"[0-9a-f]{40}", source_sha):
        raise ValueError("native capture requires a full source commit SHA")
    if subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip() != source_sha:
        raise ValueError("native capture source SHA differs from checkout HEAD")
    engine_sha = subprocess.check_output(["git", "rev-parse", f"{source_sha}:lib/litch-max"],
                                         cwd=root, text=True).strip()
    app = build / "litch_esp32s3"
    artifacts = {
        "firmware.bin": app.with_suffix(".bin"),
        "litch_esp32s3.elf": app.with_suffix(".elf"),
        "litch_esp32s3.map": app.with_suffix(".map"),
        "partition-table.bin": build / "partition_table/partition-table.bin",
        "sdkconfig": work / "sdkconfig",
    }
    if any(path.is_symlink() or not path.is_file() for path in artifacts.values()):
        raise ValueError("native capture is missing an audited build artifact")
    audit_path = build / "firmware_audit.json"
    if not audit_path.is_file():
        with audit_path.open("wb") as stream:
            subprocess.run([sys.executable, str(root / "tools/idf6/audit_firmware.py"), str(build)],
                           cwd=root, check=True, stdout=stream)
    audit_bytes = audit_path.read_bytes()
    audit = json.loads(audit_bytes)
    records = {}
    for name, path in artifacts.items():
        data = path.read_bytes()
        records[name] = {"path": str(path.resolve()), "size_bytes": len(data),
                         "sha256": hashlib.sha256(data).hexdigest()}
    if (audit.get("artifact", {}).get("sha256") != records["firmware.bin"]["sha256"]
            or audit.get("partition_table_sha256") != records["partition-table.bin"]["sha256"]):
        raise ValueError("native audit does not bind the captured image and partition table")
    output.parent.mkdir(parents=True, exist_ok=True)
    receipt = {
        "schema_version": 1, "build_system": "idf6", "source_sha": source_sha,
        "engine_sha": engine_sha, "idf_version": "6.1.1",
        "toolchain": "xtensa-esp-elf-gcc 15.2.0 esp-15.2.0_20251204",
        **selected_build_environment(root),
        "dependencies": [{"name": name, "url": url, "sha256": digest}
                          for name, url, digest, _ in DEPENDENCIES],
        "artifacts": records, "audit": audit,
        "audit_sha256": hashlib.sha256(audit_bytes).hexdigest(),
    }
    output.write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n")


def run(argv, directory):
    return subprocess.check_output(argv, cwd=directory, text=True)


def command_for(lines, predicate):
    commands = []
    for line in lines.splitlines():
        words = shlex.split(line)
        # CMake emits no-op pre/post steps and tool-owned cd prefixes.
        if words[:2] == [":", "&&"]:
            words = words[2:-2]
        elif words[:1] == ["cd"] and words[2:3] == ["&&"]:
            words = words[3:]
            if "&&" in words:
                words = words[:words.index("&&")]
        if predicate(words):
            if any(word in {"&&", "||", "|", ">", "<", ";"} for word in words):
                raise ValueError("The native relink command has unexpected shell steps")
            commands.append(words)
    if len(commands) != 1:
        raise ValueError(f"Expected one native build command, found {len(commands)}")
    return commands[0]


def replace_value(argv, option, value):
    updated = list(argv)
    updated[updated.index(option) + 1] = str(value)
    return updated


def build_epoch(source, obj):
    # These Arduino TUs record the local wall clock in the original object.
    # Replay that string via GCC's UTC SOURCE_DATE_EPOCH support.
    if source.name not in ("chip-debug-report.cpp", "firmware_msc_fat.c"):
        return None
    data = obj.read_bytes()
    date_pattern = rb"[A-Z][a-z]{2} [ 0-9][0-9] [0-9]{4}"
    time_pattern = rb"[0-2][0-9]:[0-5][0-9]:[0-5][0-9]"
    if source.name == "chip-debug-report.cpp":
        dates = set(re.findall(rb"(?<=\0)" + date_pattern + rb"(?=\0)", data))
        times = set(re.findall(rb"(?<=\0)" + time_pattern + rb"(?=\0)", data))
        if len(dates) != 1 or len(times) != 1:
            raise ValueError(f"Ambiguous Arduino compile timestamp in {obj}")
        timestamp = dates.pop() + b" " + times.pop()
    else:
        timestamps = set(re.findall(rb"(?<=\0)" + date_pattern + b" " + time_pattern + rb"(?=\0)", data))
        if len(timestamps) != 1:
            raise ValueError(f"Ambiguous Arduino compile timestamp in {obj}")
        timestamp = timestamps.pop()
    when = datetime.strptime(timestamp.decode("ascii"), "%b %d %Y %H:%M:%S")
    return str(int(when.replace(tzinfo=timezone.utc).timestamp()))


def capture(args):
    build = args.build.resolve()
    app = args.app
    # CMake's configure-dependent source glob always schedules a dry-run
    # recheck. Let Ninja complete it and materialize any changed inputs.
    subprocess.run([args.ninja, app + ".elf", "app"], cwd=build, check=True)
    inputs = InputFiles()
    elf, binary, map_file = (build / f"{app}.{suffix}" for suffix in ("elf", "bin", "map"))
    ld = command_for(
        run([args.ninja, "-t", "commands", elf.name], build),
        lambda argv: "-o" in argv and argv[argv.index("-o") + 1] == elf.name,
    )
    image = command_for(
        run([args.ninja, "-t", "commands", "app"], build),
        lambda argv: "elf2image" in argv and str(elf) in argv,
    )
    loaded = map_load_paths(map_file.read_text(), build)
    for name in loaded:
        inputs.add(name)
    for token in ld + image:
        path = build / token.removeprefix("@")
        if path.is_file():
            inputs.add(path)
    arduino = args.arduino.resolve()
    headers = run([args.ninja, "-t", "deps"], build).splitlines()
    dependencies = {}
    for line in headers:
        if not line:
            continue
        if not line[0].isspace():
            active_object = Path(line.split(": #deps ", 1)[0])
            dependencies[active_object] = []
        else:
            dependencies[active_object].append(line.strip())
    units = []
    nvs_units = []
    for entry in json.loads((build / "compile_commands.json").read_text()):
        directory = build / entry["directory"]
        source = (directory / entry["file"]).resolve()
        is_nvs_page = source.match(NVS_PAGE_SOURCE)
        if not (source.is_relative_to(arduino) or is_nvs_page):
            continue
        obj = (directory / entry["output"]).resolve().relative_to(build)
        if obj not in dependencies:
            raise ValueError(f"Missing dependency graph for {obj}")
        source_record = inputs.add(source)
        object_record = inputs.add(build / obj)
        unit = {
            "directory": str(directory),
            "source": source_record,
            "object": object_record,
            "dependencies": [inputs.add(build / path)["path"] for path in dependencies[obj]],
            "argv": shlex.split(entry["command"]),
        }
        epoch = build_epoch(source, build / obj)
        if epoch is not None:
            unit["env"] = {"SOURCE_DATE_EPOCH": epoch}
        (nvs_units if is_nvs_page else units).append(unit)
    archive = build / "esp-idf/arduino/libarduino.a"
    if str(archive) not in loaded or not units:
        raise ValueError("No linked Arduino source component")
    nvs_archive = build / "esp-idf/nvs_flash/libnvs_flash.a"
    if (str(nvs_archive) not in loaded or len(nvs_units) != 1
            or nvs_units[0]["source"]["sha256"] != NVS_PAGE_PATCHED_SHA256):
        raise ValueError("The linked NVS component lacks the pinned source recovery fix")
    artifacts = {path.suffix[1:]: inputs.add(path) for path in (elf, binary, map_file)}
    record = {
        "app": app, "cwd": str(build), "artifacts": artifacts,
        "link_argv": ld, "image_argv": image,
        "arduino_archive": inputs.add(archive), "arduino_units": units,
        "nvs_archive": inputs.add(nvs_archive), "nvs_page_unit": nvs_units[0],
        "linked_inputs": [inputs.records[name] for name in loaded],
        "inputs": list(inputs.records.values()),
    }
    if args.verify:
        record["proof"] = verify(args.verify, record)
    args.output.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")


def verify(output, record):
    output = output.resolve()
    output.mkdir(exist_ok=False)
    build = Path(record["cwd"])
    linker = Path(record["link_argv"][0])
    ar = linker.with_name(linker.name.removesuffix("g++") + "ar")
    ranlib = linker.with_name(linker.name.removesuffix("g++") + "ranlib")
    original_archive = Path(record["arduino_archive"]["path"])
    archive = output / original_archive.name
    members = {Path(unit["object"]["path"]).name: unit for unit in record["arduino_units"]}
    order = run([ar, "t", original_archive], build).splitlines()
    if len(order) != len(set(order)) or set(order) != members.keys():
        raise ValueError("Arduino archive member order has unexpected or ambiguous members")

    def compile_unit(unit):
        obj = output / Path(unit["object"]["path"]).name
        env = os.environ | unit.get("env", {})
        subprocess.run(replace_value(unit["argv"], "-o", obj),
                       cwd=unit.get("directory", build), env=env, check=True)
        if InputFiles().add(obj)["sha256"] != unit["object"]["sha256"]:
            raise ValueError(f"Rebuilt object differs: {obj.name}")
        return obj

    with ThreadPoolExecutor(max_workers=4) as workers:
        objects = list(workers.map(compile_unit, [members[name] for name in order]))
    subprocess.run([ar, "qc", archive, *objects], cwd=build, check=True)
    subprocess.run([ranlib, archive], cwd=build, check=True)
    nvs_obj = compile_unit(record["nvs_page_unit"])
    original_nvs = Path(record["nvs_archive"]["path"])
    if subprocess.check_output([ar, "p", original_nvs, nvs_obj.name]) != nvs_obj.read_bytes():
        raise ValueError("The linked NVS archive does not contain the source-built Page object")
    nvs_archive = output / original_nvs.name
    shutil.copyfile(original_nvs, nvs_archive)
    subprocess.run([ar, "r", nvs_archive, nvs_obj], cwd=build, check=True)
    subprocess.run([ranlib, nvs_archive], cwd=build, check=True)
    app = record["app"]
    elf = output / f"{app}.elf"
    binary = output / f"{app}.bin"
    map_path = output / f"{app}.map"
    replacements = {str(original.relative_to(build)): str(rebuilt) for original, rebuilt in (
        (original_archive, archive), (original_nvs, nvs_archive),
    )}
    ld = [f"-Wl,--Map={map_path}" if word.startswith("-Wl,--Map=")
          else replacements.get(word, word) for word in record["link_argv"]]
    if not set(replacements.values()) <= set(ld):
        raise ValueError("Both rebuilt archives must replace their originals in the link")
    subprocess.run(replace_value(ld, "-o", elf), cwd=build, check=True)
    original_elf = record["artifacts"]["elf"]["path"]
    image = [str(elf) if word == original_elf else word for word in record["image_argv"]]
    run(replace_value(image, "-o", binary), build)
    hashes = InputFiles()
    results = {name: hashes.add(path) for name, path in (("elf", elf), ("bin", binary))}
    for name, result in results.items():
        if result["sha256"] != record["artifacts"][name]["sha256"]:
            raise ValueError(f"Relinked {name} differs from its source application")
    return {**results, "arduino": hashes.add(archive), "recompiled_objects": len(objects),
            "nvs_archive": hashes.add(nvs_archive), "nvs_page_object": hashes.add(nvs_obj)}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native-work", "--work", dest="native_work", type=Path,
                        help="Capture the full native IDF6 application instead of Arduino-only inputs")
    parser.add_argument("--source-sha", help="Selected native product commit SHA")
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--arduino", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--app", default="litch_esp32s3")
    parser.add_argument("--ninja", default="ninja")
    args = parser.parse_args()
    if args.native_work is not None:
        if not args.source_sha or args.arduino is not None or args.verify is not None:
            parser.error("native capture needs --source-sha and does not accept --arduino or --verify")
        capture_native(args.build.resolve(), args.native_work.resolve(), args.source_sha,
                       args.output.resolve())
    else:
        if args.arduino is None:
            parser.error("legacy capture requires --arduino")
        capture(args)
