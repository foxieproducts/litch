"""Build once, then supervise every registered native suite independently.

Nested Unity summaries are case data, not the end of the outer qualification.
A failed, signaled or stalled suite cannot hide the remaining registered suites.
"""

import os
from pathlib import Path
import re
import selectors
import shutil
import signal
import subprocess
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor, TimeoutError as FutureTimeout

from typing import NamedTuple, Optional


class UnitTestError(RuntimeError):
    pass


class SuiteCancelled(RuntimeError):
    pass


REPOSITORY = Path(__file__).resolve().parents[2]
MAX_SUITE_JOBS = 8


class Case(NamedTuple):
    name: str
    status: str
    message: Optional[str] = None
    duration: float = 0.0


ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
UNITY_CASE = re.compile(r"^.+?:\d+:([^:]+):(PASS|FAIL|IGNORE)(?::(.*))?$")


class NativeAggregateReader:
    """Reuse one build while bounding each registered suite's process lifetime."""

    suite_timeout = 120.0
    listing_timeout = 10.0
    listing_limit = 128 * 1024
    diagnostic_limit = 16 * 1024
    termination_grace = 1.0
    reap_timeout = 5.0

    def __init__(self, test_runner, *, cancel_event=None):
        self.test_runner = test_runner
        self.cancel_event = cancel_event

    def _stop(self, process):
        # A descendant may retain the pipe after its leader has already exited.
        previous = ({sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM)}
                    if threading.current_thread() is threading.main_thread() else {})
        try:
            for sig in previous:
                signal.signal(sig, signal.SIG_IGN)
            for sig, timeout in ((signal.SIGTERM, self.termination_grace),
                                 (signal.SIGKILL, self.reap_timeout)):
                try:
                    os.killpg(process.pid, sig)
                except ProcessLookupError:
                    pass
                try:
                    process.wait(timeout=timeout)
                except subprocess.TimeoutExpired:
                    if sig == signal.SIGKILL:
                        raise UnitTestError("Could not reap native suite process")
        finally:
            for sig, handler in previous.items():
                signal.signal(sig, handler)

    def _run(self, command, environment, timeout, *, capture=False, cwd=None):
        process = None
        handlers = ({sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM)}
                    if threading.current_thread() is threading.main_thread() else {})
        pending = []

        def defer(signum, _frame):
            if signum not in pending:
                pending.append(signum)

        deadline = time.monotonic() + timeout
        output = bytearray()
        try:
            # Popen may be interrupted after fork but before it returns its
            # owner. Defer cancellation until that owner is inside cleanup.
            for sig in handlers:
                signal.signal(sig, defer)
            process = subprocess.Popen(
                command, env=environment, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, start_new_session=True, cwd=cwd,
            )
            for sig, handler in handlers.items():
                signal.signal(sig, handler)
            for sig in pending:
                handler = handlers[sig]
                if callable(handler):
                    handler(sig, None)
                elif handler != signal.SIG_IGN:
                    raise SystemExit(128 + sig)
            with selectors.DefaultSelector() as selector:
                selector.register(process.stdout, selectors.EVENT_READ)
                while selector.get_map():
                    if self.cancel_event is not None and self.cancel_event.is_set():
                        raise SuiteCancelled("Native suite cancelled")
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise subprocess.TimeoutExpired(command, timeout)
                    for key, _ in selector.select(min(remaining, 0.2)):
                        data = os.read(key.fd, 4096)
                        if not data:
                            selector.unregister(key.fileobj)
                        elif capture:
                            if len(output) + len(data) > self.listing_limit:
                                raise UnitTestError("Native suite listing exceeds its bound")
                            output.extend(data)
                        else:
                            output.extend(data)
                            del output[:-self.diagnostic_limit]
                            self.test_runner.on_testing_data_output(data)
            while True:
                if self.cancel_event is not None and self.cancel_event.is_set():
                    raise SuiteCancelled("Native suite cancelled")
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise subprocess.TimeoutExpired(command, timeout)
                try:
                    interval = min(remaining, 0.2) if self.cancel_event is not None else remaining
                    return process.wait(timeout=interval), bytes(output)
                except subprocess.TimeoutExpired:
                    if self.cancel_event is None or time.monotonic() >= deadline:
                        raise
        except BaseException as error:
            if isinstance(error, subprocess.TimeoutExpired):
                error.output = bytes(output)
            if process is not None:
                self._stop(process)
            raise
        finally:
            for sig, handler in handlers.items():
                signal.signal(sig, handler)
            if process is not None:
                process.stdout.close()

    @staticmethod
    def _suite_names(listing):
        try:
            lines = listing.decode("utf-8").splitlines()
        except UnicodeDecodeError as error:
            raise UnitTestError("Invalid native suite listing encoding") from error
        if not lines or lines[0] != "[ALL_NATIVE] suites:":
            raise UnitTestError("Missing native suite registry")
        names = []
        for line in lines[1:]:
            match = re.fullmatch(r"\[ALL_NATIVE\]  - (test_[A-Za-z0-9_]+)", line)
            if match is None:
                raise UnitTestError("Malformed native suite registry")
            names.append(match.group(1))
        if not names or len(set(names)) != len(names):
            raise UnitTestError("Empty or duplicate native suite registry")
        return names

    def _suite(self, name, command, environment, *, cwd=None):
        self.test_runner.on_testing_line_output(f"[ALL_NATIVE] launch {name}\n")
        started = time.monotonic()
        first_case = len(self.test_runner.cases)
        self.test_runner._native_begun = None
        status, message = "PASS", None
        code = None
        output = b""
        try:
            code, output = self._run(
                command, {**environment, "LITCH_NATIVE_TEST_FILTER": name},
                self.suite_timeout, cwd=cwd,
            )
        except subprocess.TimeoutExpired as timeout:
            status = "ERROR"
            message = f"timed out after {self.suite_timeout:g}s"
            output = timeout.output or b""
        finally:
            if self.test_runner._testing_output_buffer:
                self.test_runner.on_testing_data_output("\n")
        if status == "PASS":
            if code < 0:
                status = "ERROR"
                message = f"terminated by signal {-code}"
            elif code != 0:
                status, message = "FAIL", f"exited with {code}"
            elif self.test_runner._native_begun != name:
                status = "ERROR"
                message = "did not enter its registered body"
            elif any(case.status in ("FAIL", "ERROR")
                     for case in self.test_runner.cases[first_case:]):
                status, message = "FAIL", "reported failed assertions"
        if status != "PASS":
            if output and not self.test_runner.verbose:
                self.test_runner._emit(f"[ALL_NATIVE] diagnostics {name}: last {len(output)} output bytes\n")
                self.test_runner._emit(ANSI.sub("", output.decode("utf-8", errors="replace")))
                if not output.endswith(b"\n"):
                    self.test_runner._emit("\n")
            prefix = "TIMEOUT" if message.startswith("timed out") else "FAIL"
            self.test_runner.on_testing_line_output(f"[ALL_NATIVE] {prefix}: {name} ({message})\n")
        self.test_runner.cases.append(Case(
            name=name, status=status, message=message,
            duration=time.monotonic() - started,
        ))
        return status != "PASS"

    def _parallel(self, names, command, environment, jobs):
        if not Path(command[0]).is_absolute():
            raise UnitTestError("Parallel native execution requires an absolute executable path")
        cancelled = threading.Event()
        failures = 0

        with tempfile.TemporaryDirectory(prefix="litch-native-") as temporary:
            root = Path(temporary)

            def execute(name):
                if cancelled.is_set():
                    raise SuiteCancelled("Native suite cancelled")
                directory = root / name
                directory.mkdir()
                (directory / "build").mkdir()
                # Some suites use paths relative to the repo root. Keep their
                # data private too, including the app's shared watchdog oracle.
                for relative in ("test/data", "test/fixtures"):
                    shutil.copytree(REPOSITORY / relative, directory / relative)
                health = Path("app/test/fixtures/board_health_console.jsonl")
                (directory / health.parent).mkdir(parents=True)
                shutil.copyfile(REPOSITORY / health, directory / health)
                (directory / "tmp").mkdir()
                local_env = {**environment, **{key: str(directory / "tmp") for key in ("TMPDIR", "TMP", "TEMP")}}
                with (directory / "output.log").open("w", encoding="utf-8") as output:
                    child = NativeResults(command, self.test_runner.verbose, emit=output.write)
                    reader = NativeAggregateReader(child, cancel_event=cancelled)
                    reader.suite_timeout = self.suite_timeout
                    reader.termination_grace = self.termination_grace
                    reader.reap_timeout = self.reap_timeout
                    reader.diagnostic_limit = self.diagnostic_limit
                    try:
                        reader._suite(name, command, local_env, cwd=directory)
                    except (OSError, UnitTestError) as error:
                        child.on_testing_line_output(f"[ALL_NATIVE] FAIL: {name} ({error})\n")
                        child.cases.append(Case(name, "ERROR", str(error)))
                return child.cases

            executor = ThreadPoolExecutor(max_workers=jobs)
            try:
                futures = [executor.submit(execute, name) for name in names]
                # Report in registry order even when workers finish out of order.
                for name, future in zip(names, futures):
                    while True:
                        try:
                            cases = future.result(timeout=0.2)
                            break
                        except FutureTimeout:
                            if future.done():
                                cases = future.result()
                                break
                            continue
                    with (root / name / "output.log").open(encoding="utf-8") as output:
                        for line in output:
                            self.test_runner._emit(line)
                    self.test_runner.cases.extend(cases)
                    failures += cases[-1].status != "PASS"
            finally:
                cancelled.set()
                # A second interrupt must not strand worker process groups.
                handlers = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM)}
                try:
                    for sig in handlers:
                        signal.signal(sig, signal.SIG_IGN)
                    executor.shutdown(wait=True, cancel_futures=True)
                finally:
                    for sig, handler in handlers.items():
                        signal.signal(sig, handler)
        return failures

    def begin(self, suite_jobs=1):
        if os.name != "posix":
            raise UnitTestError("Native aggregate supervision requires macOS or Linux")
        if not isinstance(suite_jobs, int) or not 1 <= suite_jobs <= MAX_SUITE_JOBS:
            raise UnitTestError(f"Native suite jobs must be between 1 and {MAX_SUITE_JOBS}")
        if suite_jobs > 1:
            if os.getenv("LITCH_NATIVE_TEST_FILTER"):
                raise UnitTestError("Parallel execution requires the unfiltered aggregate")
            for key in ("LITCH_UPDATE_HEALTH_FIXTURE", "LITCH_FACTORY_PLAYBACK_PATH",
                        "LITCH_FACTORY_MINIMAL_PLAYBACK_PATH"):
                if key in os.environ:
                    raise UnitTestError(f"Use serial mode for fixture output with {key}")
        previous_term = signal.getsignal(signal.SIGTERM)

        def interrupted(signum, _frame):
            raise SystemExit(128 + signum)

        signal.signal(signal.SIGTERM, interrupted)
        try:
            command = self.test_runner.command
            if "--list" in command[1:]:
                raise UnitTestError("List-only native execution cannot qualify suites")
            environment = dict(os.environ)
            try:
                code, listing = self._run(
                    [*command, "--list"], environment, self.listing_timeout, capture=True,
                )
            except subprocess.TimeoutExpired as error:
                raise UnitTestError("Native suite listing timed out") from error
            if code != 0:
                raise UnitTestError(f"Native suite listing exited with {code}")
            names = self._suite_names(listing)
            selected = environment.get("LITCH_NATIVE_TEST_FILTER", "")
            if selected:
                if selected not in names:
                    raise UnitTestError(f"No native suite matched {selected!r}")
                names = [selected]
            if suite_jobs == 1:
                failures = sum(self._suite(name, command, environment) for name in names)
            else:
                failures = self._parallel(names, command, environment, suite_jobs)
            self.test_runner.on_testing_line_output(
                f"[ALL_NATIVE] failures={failures}\n" if failures else "[ALL_NATIVE] ok\n"
            )
        finally:
            signal.signal(signal.SIGTERM, previous_term)


class NativeResults:
    def __init__(self, command, verbose=False, *, emit=None):
        self.command = command
        self.verbose = verbose
        self.cases = []
        self._native_begun = None
        self._testing_output_buffer = b""
        self._emit = emit or self._print

    @staticmethod
    def _print(text):
        print(text, end="", flush=True)

    def on_testing_data_output(self, data):
        if isinstance(data, str):
            data = data.encode()
        lines = (self._testing_output_buffer + data).split(b"\n")
        self._testing_output_buffer = lines.pop()
        for line in lines:
            self.on_testing_line_output(line.decode("utf-8", errors="replace") + "\n")

    def on_testing_line_output(self, line):
        normalized = ANSI.sub("", line).strip()
        if normalized.startswith("[ALL_NATIVE] begin "):
            self._native_begun = normalized.removeprefix("[ALL_NATIVE] begin ")
        case = UNITY_CASE.fullmatch(normalized)
        if case:
            self.cases.append(Case(*case.groups()))
        if self.verbose or case or normalized.startswith((
            "[FAIL]", "[ALL_NATIVE] FAIL:", "[ALL_NATIVE] failures=", "[ALL_NATIVE] begin ",
            "[ALL_NATIVE] launch ", "[ALL_NATIVE] TIMEOUT:", "[ALL_NATIVE] suite ",
        )):
            self._emit(line)

    def run(self, aggregate, timeout=120, suite_jobs=1):
        reader = NativeAggregateReader(self)
        if aggregate:
            reader.begin(suite_jobs=suite_jobs)
        else:
            code, output = reader._run(self.command, dict(os.environ), timeout)
            if self._testing_output_buffer:
                self.on_testing_data_output("\n")
            if code:
                if not self.verbose:
                    print(output.decode("utf-8", errors="replace"))
                self.cases.append(Case(os.path.basename(self.command[0]), "FAIL", f"exited with {code}"))
            elif not self.cases:
                self.cases.append(Case(os.path.basename(self.command[0]), "PASS"))
        failed = sum(case.status in ("FAIL", "ERROR") for case in self.cases)
        ignored = sum(case.status == "IGNORE" for case in self.cases)
        print(f"{len(self.cases)} cases, {len(self.cases) - failed - ignored} passed, "
              f"{failed} failed, {ignored} ignored", flush=True)
        return int(bool(failed))
