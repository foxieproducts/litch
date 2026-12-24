"""Build and audit S3 images in local development sessions.

Run with python3 -m tools.dev.firmware_iteration in an activated IDF environment.
Managed local builds reuse only a sealed private work directory. Images are
qualified before local publication and are never installed by this module.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import time

from .native_firmware import _cache, _publish, qualify_native_firmware
from .runner import DevError, Runner


ROOT = Path(__file__).resolve().parents[2]
VERSION_HEADER = "include/firmware/firmware_version.hpp"


def _digest(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _tree(root: Path, *, contents: bool = True) -> str:
    """Bind a private tree, including symlink destinations, without traversing links."""
    digest = hashlib.sha256()

    def visit(directory):
        with os.scandir(directory) as entries:
            for item in sorted(entries, key=lambda entry: entry.name):
                path = Path(item.path)
                info = item.stat(follow_symlinks=False)
                identity = [str(path.relative_to(root)), info.st_mode]
                if stat.S_ISLNK(info.st_mode):
                    identity.append(os.readlink(path))
                elif stat.S_ISREG(info.st_mode):
                    if contents:
                        identity.append(_digest(path))
                    else:
                        # Same-process change detector for installed tools. ctime
                        # also changes on a replaced file with a preserved mtime.
                        identity.extend((info.st_dev, info.st_ino, info.st_size,
                                         info.st_mtime_ns, info.st_ctime_ns))
                elif not stat.S_ISDIR(info.st_mode):
                    raise DevError(f"Unexpected special file in build inputs: {path}")
                digest.update(json.dumps(identity).encode())
                if stat.S_ISDIR(info.st_mode):
                    visit(path)

    visit(root)
    return digest.hexdigest()


def _tool(name: str) -> Path:
    binary = shutil.which(name)
    if not binary:
        raise DevError(f"Activate the ESP-IDF 6.1.1 environment. Missing {name}")
    return Path(binary).absolute()


def _inputs(root: Path, cache: Path) -> tuple[dict, dict]:
    """Only edits to existing source and header files can use Ninja's depfiles."""
    def git(*args):
        return subprocess.check_output(["git", *args], cwd=root, text=True).strip()

    xtensa = _tool("xtensa-esp32s3-elf-gcc")
    toolchain = xtensa.resolve().parents[1]
    if not (toolchain / "lib/gcc/xtensa-esp-elf").is_dir():
        raise DevError("Use the unpacked, pinned Espressif Xtensa toolchain for S3 iteration")
    recipe = {
        "head": git("rev-parse", "HEAD"),
        "branch": git("rev-parse", "--abbrev-ref", "HEAD"),
        "epoch": git("show", "-s", "--format=%ct", "HEAD"),
        "compiler": str(xtensa),
        "toolchain": _tree(toolchain, contents=False),
        "tools": [(str(tool), _digest(tool)) for tool in
                  (Path(sys.executable), _tool("cmake"), _tool("ninja"))],
    }
    # Bind overrides without retaining potentially sensitive environment values.
    overrides = ("CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS",
                 "CMAKE_GENERATOR", "CMAKE_TOOLCHAIN_FILE", "CMAKE_PREFIX_PATH",
                 "CMAKE_C_FLAGS", "CMAKE_CXX_FLAGS", "IDF_PATH", "IDF_TOOLS_PATH",
                 "IDF_PYTHON_ENV_PATH", "IDF_TARGET", "IDF_COMPONENT_MANAGER",
                 "SDKCONFIG_DEFAULTS", "SOURCE_DATE_EPOCH", "PYTHONPATH")
    recipe["environment"] = hashlib.sha256(json.dumps(
        {key: os.environ.get(key) for key in overrides}, sort_keys=True).encode()).hexdigest()
    for name in ("variants", "tools/partitions", "lib/cortex", "lib/PCA95x5",
                 "lib/SparkFun_Ambient_Light_Sensor_Arduino_Library"):
        recipe[name] = _tree(root / name)
    # IDF may write Python bytecode beside its entry points. It is never a
    # configuration input. Include all SDK patches, manifests and CMake files.
    for path in sorted((root / "tools/idf6").rglob("*")):
        if "__pycache__" not in path.parts and path.is_file():
            recipe[str(path.relative_to(root))] = _digest(path)
    pins = json.loads((root / "tools/idf6/dependencies.json").read_text())
    idf = next(pin for pin in pins["archives"] if pin["name"] == "esp-idf")
    recipe["idf"] = idf["directory"]
    recipe["idf_version"] = idf["version"]
    for pin in pins["archives"]:
        archive = cache / pin["archive"]
        if not archive.is_file():
            raise DevError(f"Missing pinned offline archive: {archive}")
        recipe[str(archive)] = _digest(archive)
        if recipe[str(archive)] != pin["sha256"]:
            raise DevError(f"Cached archive has unexpected SHA-256: {archive}")
    sources = {}
    for area in ("include", "src"):
        for path in sorted((root / area).rglob("*")):
            if path.is_symlink():
                raise DevError(f"Unexpected source link: {path}")
            if path.is_file():
                name = path.relative_to(root).as_posix()
                if name != VERSION_HEADER and path.suffix in (".cpp", ".h", ".hpp", ".inc", ".S"):
                    sources[name] = (_digest(path), path.stat().st_mtime_ns)
                else:
                    recipe[name] = _digest(path)
    return recipe, sources


def _reusable(previous: tuple[dict, dict], current: tuple[dict, dict], finished_ns: int) -> bool:
    if (not isinstance(previous, (list, tuple)) or len(previous) != 2
            or not all(isinstance(part, dict) for part in previous)
            or type(finished_ns) is not int or finished_ns < 0):
        return False
    recipe, sources = previous
    new_recipe, new_sources = current
    if recipe != new_recipe or sources.keys() != new_sources.keys():
        return False
    # A restored or backdated edit may be older than the consuming object.
    if any(not isinstance(value, (list, tuple)) or len(value) != 2
           or not isinstance(value[0], str) or type(value[1]) is not int
           for value in sources.values()):
        return False
    return all(digest == sources[name][0] or timestamp > finished_ns
               for name, (digest, timestamp) in new_sources.items())


def _rebuild(root: Path, work: Path, recipe: dict, jobs: int, runner: Runner) -> None:
    runner.run([sys.executable, root / "tools/idf6/verify_litch_max.py", root],
               cwd=root, timeout_seconds=60)
    # Match build.py's environment for Ninja's generated rules and nested builds.
    python = Path(sys.executable).absolute()
    idf = work / "source-components" / recipe["idf"]
    env = {
        "IDF_PATH": str(idf), "ESP_IDF_VERSION": recipe["idf_version"], "IDF_TARGET": "esp32s3",
        "IDF_COMPONENT_MANAGER": "0", "IDF_PYTHON_ENV_PATH": str(python.parents[1]),
        "SOURCE_DATE_EPOCH": recipe["epoch"], "PYTHONPYCACHEPREFIX": str(work / "pycache"),
        "PATH": os.pathsep.join((str(python.parent), str(Path(recipe["compiler"]).parent),
                                 os.environ["PATH"])),
    }
    runner.run([_tool("ninja"), "-C", work / "build", "-j", str(jobs), "-d", "keeprsp"],
               cwd=root, extra_env=env, timeout_seconds=3600)


def _private_session(root: Path) -> Path:
    """Use a private directory per user and checkout. Never follow a cache link."""
    base = Path(tempfile.gettempdir()).resolve()
    name = hashlib.sha256(os.fsencode(root.resolve())).hexdigest()
    directory = base / f"litch-s3-{os.getuid()}-{name}"
    try:
        directory.mkdir(mode=0o700)
    except FileExistsError:
        pass
    info = directory.lstat()
    if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid()
            or stat.S_IMODE(info.st_mode) != 0o700):
        raise DevError("Unsafe local S3 cache directory")
    for name in ("work", "state.json"):
        path = directory / name
        try:
            info = path.lstat()
        except FileNotFoundError:
            continue
        expected = stat.S_ISDIR if name == "work" else stat.S_ISREG
        if (not expected(info.st_mode) or info.st_uid != os.getuid()
                or (name == "state.json" and stat.S_IMODE(info.st_mode) & 0o077)
                or (name == "state.json" and info.st_nlink != 1)):
            raise DevError("Unsafe local S3 cache entry")
    return directory


def build_incremental(root: Path, runner: Runner, jobs: int = 6) -> None:
    """Build under the caller's worktree lock and publish only after qualification."""
    try:
        _build_incremental(root, runner, jobs)
    except (OSError, ValueError, KeyError, TypeError, StopIteration, subprocess.SubprocessError) as error:
        raise DevError(f"Cannot build local S3 firmware: {error}") from error


def _build_incremental(root: Path, runner: Runner, jobs: int) -> None:
    directory = _private_session(root)
    work, state = directory / "work", directory / "state.json"
    cache = _cache(root)
    inputs = _inputs(root, cache)
    reusable = False
    if state.exists() and work.exists():
        try:
            saved = json.loads(state.read_text())
            reusable = (_reusable(saved["inputs"], json.loads(json.dumps(inputs)), saved["finished_ns"])
                        and _tree(work) == saved["seal"])
        except (OSError, ValueError, KeyError, TypeError):
            reusable = False
    # A killed build must never leave a reusable state, including during audit.
    state.unlink(missing_ok=True)
    if reusable:
        _rebuild(root, work, inputs[0], jobs, runner)
    else:
        if work.exists():
            shutil.rmtree(work)
        runner.run([sys.executable, root / "tools/idf6/build.py", "--work", work,
                    "--cache", cache, "--jobs", str(jobs)], cwd=root, timeout_seconds=3600)
    build = work / "build"
    qualify_native_firmware(root, runner, build)
    runner.run([sys.executable, root / "tools/idf6/verify_litch_max.py", root],
               cwd=root, timeout_seconds=60)
    if inputs != _inputs(root, cache):
        raise DevError("Inputs changed during the build. Retry the build.")
    seal = _tree(work)
    _publish(root, build)
    with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False) as stream:
        temporary = Path(stream.name)
        json.dump({"inputs": inputs, "finished_ns": time.time_ns(), "seal": seal}, stream)
    try:
        temporary.replace(state)
    finally:
        temporary.unlink(missing_ok=True)


def session(root: Path, cache: Path, jobs: int, runner: Runner) -> None:
    started = time.monotonic()
    while True:
        with tempfile.TemporaryDirectory(prefix="litch-iterate-") as scratch:
            work = Path(scratch) / "work"
            previous = None
            sealed, finished_ns = "", 0
            while True:
                inputs = _inputs(root, cache)
                if previous is None:
                    runner.run([sys.executable, root / "tools/idf6/build.py", "--work", work,
                                "--cache", cache, "--jobs", str(jobs)],
                               cwd=root, timeout_seconds=3600)
                elif not _reusable(previous, inputs, finished_ns) or _tree(work) != sealed:
                    print("Build inputs or generated files changed. Starting a clean build.", flush=True)
                    break
                else:
                    _rebuild(root, work, inputs[0], jobs, runner)
                build = work / "build"
                qualify_native_firmware(root, runner, build)
                # The engine has its own Git checkout. Check it again before
                # reporting success, even if the product HEAD did not move.
                runner.run([sys.executable, root / "tools/idf6/verify_litch_max.py", root],
                           cwd=root, timeout_seconds=60)
                sealed = _tree(work)
                finished_ns = time.time_ns()
                if inputs != _inputs(root, cache):
                    raise DevError("Inputs changed during the build. Restart the session.")
                print(json.dumps({"build": "clean" if previous is None else "incremental",
                                  "elapsed_s": round(time.monotonic() - started, 3),
                                  "image_sha256": _digest(build / "litch_esp32s3.bin"),
                                  "temporary_build": str(build)}), flush=True)
                previous = inputs
                try:
                    if input("Enter to rebuild, q to end the session: ").strip().lower() == "q":
                        return
                except EOFError:
                    return
                started = time.monotonic()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=_cache(ROOT), help="Pinned offline archive cache")
    parser.add_argument("--jobs", type=int, default=6)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        session(ROOT, args.cache.expanduser().resolve(), args.jobs, Runner())
    except (DevError, OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"S3 iteration failed: {error}\n")


if __name__ == "__main__":
    main()
