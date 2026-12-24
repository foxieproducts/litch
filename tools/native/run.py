#!/usr/bin/env python3
"""Build and run the Litch host suites with CMake and the system C++ compiler."""
import argparse
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

from supervise import MAX_SUITE_JOBS, NativeResults, UnitTestError


ROOT = Path(__file__).resolve().parents[2]
FIXTURE_OUTPUTS = ("LITCH_UPDATE_HEALTH_FIXTURE", "LITCH_FACTORY_PLAYBACK_PATH",
                   "LITCH_FACTORY_MINIMAL_PLAYBACK_PATH")


def local_fast_enabled():
    setting = os.getenv("LITCH_DEV_FAST", "1")
    if setting not in ("0", "1"):
        raise ValueError("LITCH_DEV_FAST must be 0 or 1")
    return setting == "1" and not os.getenv("CI")


def native_cxx_flags(fast):
    flags = os.getenv("CXXFLAGS", "")
    # Instrumented builds retain their original flags and PCH defaults.
    all_flags = " ".join(os.getenv(key, "") for key in ("CFLAGS", "CXXFLAGS", "LDFLAGS"))
    instrumented = any(flag.startswith(("-fsanitize", "-fno-sanitize", "--coverage",
                                        "-fprofile", "-ftest-coverage"))
                       for flag in shlex.split(all_flags))
    optimized = any(flag.startswith(("-O", "/O")) for flag in shlex.split(flags))
    if fast and not instrumented and not optimized:
        flags = (flags + " -O1").strip()
    return flags, instrumented


def suite_jobs_default(args, fast):
    parallel = (fast and args.all and not args.build_only and not os.getenv("LITCH_NATIVE_TEST_FILTER")
                and not any(key in os.environ for key in FIXTURE_OUTPUTS))
    return min(3, MAX_SUITE_JOBS) if parallel else 1


def compiler_environment(build):
    # CMake only consults CC/CXX and the toolchain environment on initial
    # configuration. Detect changes before an existing cache can mask them.
    values = {key: os.getenv(key) for key in (
        "CC", "CXX", "CMAKE_TOOLCHAIN_FILE", "CMAKE_GENERATOR", "SDKROOT", "DEVELOPER_DIR",
        "MACOSX_DEPLOYMENT_TARGET", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "LIBRARY_PATH",
    )}
    for key, default in (("CC", "cc"), ("CXX", "c++")):
        words = shlex.split(values[key] or default)
        if words:
            resolved = shutil.which(words[0])
            if resolved:
                compiler = Path(resolved).resolve()
                info = compiler.stat()
                values[key + "_resolved"] = (str(compiler), info.st_ino, info.st_size, info.st_ctime_ns)
    if values["CMAKE_TOOLCHAIN_FILE"]:
        path = Path(values["CMAKE_TOOLCHAIN_FILE"])
        if not path.is_absolute():
            path = next((candidate for candidate in (build / path, ROOT / "tools/native" / path)
                         if candidate.is_file()), build / path)
        values["toolchain_digest"] = hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else None
    return hashlib.sha256(json.dumps(values, sort_keys=True).encode()).hexdigest()


def check_compiler_environment(build, fingerprint):
    cache = build / "CMakeCache.txt"
    if not cache.exists():
        return
    entries = (line.split("=", 1)[1] for line in cache.read_text().splitlines()
               if line.startswith("LITCH_NATIVE_COMPILER_ENV:STRING="))
    previous = next(entries, "")
    if previous and previous != fingerprint:
        raise ValueError("compiler or generator environment changed; select a fresh --build-dir")
    if not previous and any(os.getenv(key) for key in ("CC", "CXX", "CMAKE_TOOLCHAIN_FILE")):
        raise ValueError("existing CMake cache has no compiler fingerprint; select a fresh --build-dir")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--filter", "-f", action="append", metavar="SUITE")
    selection.add_argument("--all", action="store_true")
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--build-dir", type=Path, default=os.environ.get("LITCH_NATIVE_BUILD_DIR", ROOT / "build/native"))
    parser.add_argument("-j", "--jobs", type=int, default=os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or min(os.cpu_count() or 1, 8))
    parser.add_argument("--suite-jobs", type=int, default=None, choices=range(1, MAX_SUITE_JOBS + 1),
                        help="run the full aggregate in separate temporary directories")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        fast = local_fast_enabled()
        cxx_flags, instrumented = native_cxx_flags(fast)
    except ValueError as exc:
        parser.error(str(exc))
    if args.suite_jobs is None:
        args.suite_jobs = suite_jobs_default(args, fast)
    if args.suite_jobs > 1 and (not args.all or args.build_only or os.getenv("LITCH_NATIVE_TEST_FILTER")):
        parser.error("--suite-jobs requires an unfiltered --all run")
    if args.suite_jobs > 1:
        for key in FIXTURE_OUTPUTS:
            if key in os.environ:
                parser.error(f"Use serial mode for fixture output with {key}")
    build = args.build_dir.resolve()
    names = sorted(p.parent.name for p in (ROOT / "test").glob("test_*/test_main.cpp"))
    names.append("storage_reformat_fault_matrix")
    selected = []
    for pattern in args.filter or ["test_all_native"]:
        matches = fnmatch.filter(names, pattern)
        if not matches:
            parser.error(f"No native suite matched {pattern!r}")
        selected.extend(name for name in matches if name not in selected)
    try:
        fingerprint = compiler_environment(build)
        check_compiler_environment(build, fingerprint)
        pch = os.getenv("LITCH_NATIVE_PCH", "1" if fast and not instrumented else "0")
        if pch not in ("0", "1"):
            raise ValueError("LITCH_NATIVE_PCH must be 0 or 1")
        subprocess.run([sys.executable, ROOT / "tools/idf6/verify_litch_max.py", ROOT], check=True)
        configure = ["cmake", "-S", ROOT / "tools/native", "-B", build, "-DCMAKE_BUILD_TYPE=Debug",
                     f"-DLITCH_NATIVE_TARGETS={';'.join(selected)}",
                     f"-DLITCH_NATIVE_PCH={'ON' if pch == '1' else 'OFF'}",
                     f"-DLITCH_NATIVE_COMPILER_ENV:STRING={fingerprint}"]
        for key, variable in (("CFLAGS", "CMAKE_C_FLAGS"), ("CXXFLAGS", "CMAKE_CXX_FLAGS"),
                              ("LDFLAGS", "CMAKE_EXE_LINKER_FLAGS")):
            configure.append(f"-D{variable}={cxx_flags if key == 'CXXFLAGS' else os.getenv(key, '')}")
        if not (build / "CMakeCache.txt").exists() and not os.getenv("CMAKE_GENERATOR") and shutil.which("ninja"):
            configure.extend(["-G", "Ninja"])
        subprocess.run(configure, check=True)
        subprocess.run(["cmake", "--build", build, "--parallel", str(args.jobs), "--target", *selected], check=True)
        result = 0
        for name in selected:
            program = build / "bin" / (name + (".exe" if os.name == "nt" else ""))
            if args.build_only:
                print(program)
            else:
                os.chdir(ROOT)
                results = NativeResults([str(program)], args.verbose)
                result |= results.run(name == "test_all_native", timeout=1800, suite_jobs=args.suite_jobs)
        return result
    except (OSError, ValueError, UnitTestError, subprocess.SubprocessError) as exc:
        print(f"Native tests: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
