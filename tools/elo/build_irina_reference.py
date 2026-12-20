#!/usr/bin/env python3
"""Build the pinned novice opponent locally, with replayable personality RNG."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile


REVISION = "e71f37077f362889c8a3684a3f091e0ddda35e01"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path, help="Local checkout of lukasmonk/irina")
    parser.add_argument("--output", required=True, type=Path, help="New host executable")
    args = parser.parse_args()
    if args.output.exists():
        parser.error("output already exists")
    git = ["git", "-C", str(args.source)]
    names = subprocess.check_output(git + ["ls-tree", "--name-only", f"{REVISION}:src"], text=True)
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        for name in names.splitlines():
            if name == "Makefile" or Path(name).suffix in (".c", ".h"):
                (directory / name).write_bytes(subprocess.check_output(git + ["show", f"{REVISION}:src/{name}"]))
        # Both personality selection and the transposition keys normally read
        # the clock. Give each color pair reproducible keys and choices.
        for filename, clock_seed in (("person.c", "time(NULL)"), ("hash.c", "(unsigned int) get_ms()")):
            source = directory / filename
            original = source.read_text()
            call = f"srand({clock_seed});"
            if original.count(call) != 1:
                raise ValueError(f"unexpected upstream RNG initialization in {filename}")
            source.write_text(original.replace(call,
                'const char *match_seed = getenv("IRINA_MATCH_SEED");\n'
                f'    srand(match_seed ? (unsigned)strtoul(match_seed, NULL, 10) : (unsigned){clock_seed});'))
        subprocess.run(["make", "-j2", "CC=cc", "CFLAGS=-std=gnu17 -O3 -DNDEBUG -fcommon",
                        "LDFLAGS=-O3"], cwd=directory, check=True)
        with (directory / "irina").open("rb") as built, args.output.open("xb") as result:
            shutil.copyfileobj(built, result)
        args.output.chmod(0o755)


if __name__ == "__main__":
    main()
