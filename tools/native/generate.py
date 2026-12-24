"""Generate aggregate wrappers and their registry in the CMake build tree."""
import argparse
from pathlib import Path


def write(path, content):
    if not path.exists() or path.read_text() != content:
        path.write_text(content)


def generate(kind, suites_dir, output):
    output.mkdir(parents=True, exist_ok=True)
    suites = []
    wrappers = []
    for main in sorted(suites_dir.glob("test_*/test_main.cpp")):
        directory = main.parent
        name = directory.name
        if name == "test_all_native" or (directory / "ALL_NATIVE_OPT_IN").exists():
            continue
        if kind == "native" and name.endswith(("_long", "_manual")):
            continue
        suites.append(name)
        for source in sorted(directory.glob("*.cpp")):
            wrapper = output / (name + ("" if source == main else "__" + source.stem) + ".cpp")
            lines = []
            if kind == "native" and (source != main or "UNITY_BEGIN()" in main.read_text()):
                lines.append("#define LITCH_ALL_NATIVE_AGGREGATE 1")
            if source == main:
                lines.append(f"#define main {name}_main")
            lines.append(f'#include "{source.resolve().as_posix()}"')
            write(wrapper, "\n".join(lines) + "\n")
            wrappers.append(wrapper)
    write(output / "litch_suite_registry.hpp", "#pragma once\n#define ALL_NATIVE_TEST_SUITES(X) "
          + " \\\n".join(f"X({name})" for name in suites) + "\n")
    write(output / "sources.cmake", "set(wrappers\n"
          + "".join(f'    "{p.as_posix()}"\n' for p in wrappers) + ")\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("native", "cortex"))
    parser.add_argument("suites", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    generate(args.kind, args.suites, args.output)
