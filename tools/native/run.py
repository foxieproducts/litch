#!/usr/bin/env python3
"""Build and run the Litch host suites with CMake and the system C++ compiler."""
import argparse
import fnmatch
import os
from pathlib import Path
import shutil
import subprocess
import sys

from supervise import NativeResults, UnitTestError


ROOT = Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--filter", "-f", action="append", metavar="SUITE")
    selection.add_argument("--all", action="store_true")
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--build-dir", type=Path, default=os.environ.get("LITCH_NATIVE_BUILD_DIR", ROOT / "build/native"))
    parser.add_argument("-j", "--jobs", type=int, default=os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or min(os.cpu_count() or 1, 8))
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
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
        subprocess.run([sys.executable, ROOT / "tools/idf6/verify_litch_max.py", ROOT], check=True)
        configure = ["cmake", "-S", ROOT / "tools/native", "-B", build, "-DCMAKE_BUILD_TYPE=Debug"]
        for key, variable in (("CFLAGS", "CMAKE_C_FLAGS"), ("CXXFLAGS", "CMAKE_CXX_FLAGS"),
                              ("LDFLAGS", "CMAKE_EXE_LINKER_FLAGS")):
            configure.append(f"-D{variable}={os.getenv(key, '')}")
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
                result |= results.run(name == "test_all_native", timeout=1800)
        return result
    except (OSError, UnitTestError, subprocess.SubprocessError) as exc:
        print(f"Native tests: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
