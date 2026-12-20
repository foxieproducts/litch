#!/usr/bin/env python3
"""Exercise the production formatter/readback through a controlled SDK seam.

The explicit format, remount and primary verification code is unchanged. Save
writes use SettingsStore's native filesystem backend; physical flash remains a
separate, explicitly authorized gate.
"""
from pathlib import Path
import os
import sys
import subprocess
import tempfile


def main() -> None:
    project = Path(__file__).resolve().parents[2]
    build = Path(os.environ.get("LITCH_NATIVE_BUILD_DIR", project / "build/native")).resolve()
    subprocess.run([sys.executable, project / "tools/native/run.py", "--build-dir", build,
                    "--build-only", "-f", "storage_reformat_fault_matrix"], check=True)
    with tempfile.TemporaryDirectory(prefix="litch-reformat-check-") as output:
        subprocess.run([build / "bin/storage_reformat_fault_matrix"], cwd=output, check=True)


if __name__ == "__main__":
    main()
