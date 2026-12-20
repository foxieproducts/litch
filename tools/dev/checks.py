"""Local static and focused host-tool checks."""

from __future__ import annotations

import sys
from pathlib import Path

from .runner import Runner


def run_tools_check(workspace: object, runner: Runner, *, include_tests: bool = False) -> None:
    run_tools_static_checks(workspace, runner)
    if not include_tests:
        return
    root = Path(getattr(workspace, "root"))
    runner.run(
        [sys.executable, "-m", "unittest", "discover", "-s", "tools/dev/tests", "-v"],
        cwd=root,
        timeout_seconds=180,
    )


def run_tools_static_checks(workspace: object, runner: Runner) -> None:
    """Keep cheap source/configuration guards fresh when unit evidence is reused."""
    root = Path(getattr(workspace, "root"))
    runner.run(
        [sys.executable, "-m", "compileall", "-q", "tools/dev"],
        cwd=root,
        timeout_seconds=60,
    )
    runner.run(["git", "diff", "--check"], cwd=root, timeout_seconds=30)
