"""Process-level regression tests for opt-in native suite parallelism."""
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import supervise


FIXTURE = '''\
import os, pathlib, signal, subprocess, sys, time
names = ['test_slow', 'test_fast', 'test_fail', 'test_missing', 'test_hang', 'test_last']
if '--list' in sys.argv:
    print('[ALL_NATIVE] suites:')
    for name in names: print('[ALL_NATIVE]  - ' + name)
    sys.exit(0)
name = os.environ['LITCH_NATIVE_TEST_FILTER']
if os.environ.get('CANCEL_TEST'): name = 'test_hang'
if name == 'test_missing': sys.exit(0)
print('[ALL_NATIVE] begin ' + name, flush=True)
if name == 'test_hang':
    child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])
    def stop(*args):
        child.terminate()
        child.wait()
        sys.exit(1)
    signal.signal(signal.SIGTERM, stop)
    pathlib.Path(os.environ['PID_FILE'] + '.' + str(os.getpid())).write_text(str(os.getpid()))
    time.sleep(60)
assert pathlib.Path('test/fixtures/example').read_text() == 'fixture'
assert pathlib.Path('test/data/example').read_text() == 'data'
health = pathlib.Path('app/test/fixtures/board_health_console.jsonl')
assert health.read_text() == 'health'
health.write_text(name)
pathlib.Path('test/fixtures/example').write_text(name)
assert pathlib.Path(os.environ['TMPDIR']).resolve().parent == pathlib.Path.cwd().resolve()
pathlib.Path('build/shared').write_text(name)
with open(os.environ['EVENTS'], 'a') as stream: stream.write('+' + name + '\\n')
time.sleep(0.25 if name == 'test_slow' else 0.12)
assert pathlib.Path('build/shared').read_text() == name
with open(os.environ['EVENTS'], 'a') as stream: stream.write('-' + name + '\\n')
if name == 'test_fail':
    print('example.cpp:1:Broken:FAIL:expected failure')
    sys.exit(1)
print('[ALL_NATIVE] suite ' + name + ' elapsed_ms=100 rc=0')
'''


import run as native


class NativeDefaultParallelismTest(unittest.TestCase):
    def test_suite_jobs_selection_and_explicit_serial(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "test/test_all_native").mkdir(parents=True)
            (root / "test/test_all_native/test_main.cpp").touch()
            (root / "test/test_alpha").mkdir()
            (root / "test/test_alpha/test_main.cpp").touch()
            cases = (
                (["--all"], {}, 3),
                (["--all", "--suite-jobs", "1"], {}, 1),
                (["--all"], {"CI": "true"}, 1),
                (["--all"], {"LITCH_DEV_FAST": "0"}, 1),
                (["--all"], {"LITCH_NATIVE_TEST_FILTER": "test_alpha"}, 1),
                (["--all"], {"LITCH_UPDATE_HEALTH_FIXTURE": ""}, 1),
                (["--all"], {"LITCH_FACTORY_PLAYBACK_PATH": "out"}, 1),
                (["--all"], {"LITCH_FACTORY_MINIMAL_PLAYBACK_PATH": "out"}, 1),
                (["-f", "test_alpha"], {}, 1),
                (["--all", "--build-only"], {}, None),
            )
            for args, env, jobs in cases:
                with self.subTest(args=args, env=env), mock.patch.dict(os.environ, env, clear=True), \
                     mock.patch.object(native, "ROOT", root), \
                     mock.patch.object(sys, "argv", ["run.py", *args]), \
                     mock.patch.object(native.shutil, "which", return_value=None), \
                     mock.patch.object(native.subprocess, "run"), \
                     mock.patch.object(native.os, "chdir"), \
                     mock.patch.object(native, "NativeResults") as results, \
                     mock.patch("builtins.print"):
                    results.return_value.run.return_value = 0
                    self.assertEqual(native.main(), 0)
                    if jobs is None:
                        results.assert_not_called()
                    else:
                        self.assertEqual(results.return_value.run.call_args.kwargs["suite_jobs"], jobs)

    def test_explicit_parallel_incompatible_paths_rejected(self):
        for args, env in (
            (["-f", "test_alpha"], {}),
            (["--all", "--build-only"], {}),
            (["--all"], {"LITCH_NATIVE_TEST_FILTER": "test_alpha"}),
            (["--all"], {"LITCH_UPDATE_HEALTH_FIXTURE": ""}),
            (["--all"], {"LITCH_FACTORY_PLAYBACK_PATH": "out"}),
            (["--all"], {"LITCH_FACTORY_MINIMAL_PLAYBACK_PATH": "out"}),
        ):
            with self.subTest(args=args, env=env), mock.patch.dict(os.environ, env, clear=True), \
                 mock.patch.object(sys, "argv", ["run.py", *args, "--suite-jobs", "2"]), \
                 mock.patch.object(native.subprocess, "run") as execute:
                with self.assertRaises(SystemExit):
                    native.main()
                execute.assert_not_called()


@unittest.skipUnless(os.name == 'posix', 'POSIX process supervision')
class ParallelNativeTest(unittest.TestCase):
    def prepare(self, root):
        fixture = root / 'fixture.py'
        fixture.write_text(FIXTURE)
        source = root / 'repo' / 'test' / 'fixtures'
        source.mkdir(parents=True)
        (source / 'example').write_text('fixture')
        data = source.parent / 'data'
        data.mkdir()
        (data / 'example').write_text('data')
        app = root / 'repo' / 'app' / 'test' / 'fixtures'
        app.mkdir(parents=True)
        (app / 'board_health_console.jsonl').write_text('health')
        return fixture, {
            **os.environ, 'EVENTS': str(root / 'events'), 'PID_FILE': str(root / 'pid'),
            'LITCH_NATIVE_TEST_FILTER': '',
        }

    def test_parallel_preserves_order_coverage_failure_and_isolation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture, env = self.prepare(root)
            runner = supervise.NativeResults([sys.executable, str(fixture)])
            reader = supervise.NativeAggregateReader(runner)
            reader.suite_timeout = 1.5
            reader.termination_grace = 0.2
            output = io.StringIO()
            with mock.patch.object(supervise, 'REPOSITORY', root / 'repo'), \
                 mock.patch.dict(os.environ, env, clear=True), redirect_stdout(output):
                reader.begin(suite_jobs=2)
            names = ['test_slow', 'test_fast', 'test_fail', 'test_missing', 'test_hang', 'test_last']
            cases = [case for case in runner.cases if case.name in names]
            self.assertEqual([case.name for case in cases], names)
            self.assertEqual([case.status for case in cases], ['PASS', 'PASS', 'FAIL', 'ERROR', 'ERROR', 'PASS'])
            self.assertTrue(any(case.name == 'Broken' and case.status == 'FAIL' for case in runner.cases))
            self.assertEqual(re.findall(r'^\[ALL_NATIVE\] launch (\w+)$', output.getvalue(), re.M), names)
            self.assertIn('[ALL_NATIVE] failures=3', output.getvalue())
            self.assertFalse((root / 'repo' / 'build').exists())
            self.assertEqual((root / 'repo/test/fixtures/example').read_text(), 'fixture')
            self.assertEqual((root / 'repo/app/test/fixtures/board_health_console.jsonl').read_text(), 'health')
            self.assertEqual(list((root / 'repo' / 'test' / 'fixtures').iterdir()),
                             [root / 'repo' / 'test' / 'fixtures' / 'example'])
            pid = int(next(root.glob('pid.*')).read_text())
            with self.assertRaises(ProcessLookupError):
                os.killpg(pid, 0)
            active = peak = 0
            for event in (root / 'events').read_text().splitlines():
                active += 1 if event.startswith('+') else -1
                peak = max(peak, active)
            self.assertEqual(active, 0)
            self.assertEqual(peak, 2)

    def test_fixture_authoring_requires_serial_mode(self):
        reader = supervise.NativeAggregateReader(supervise.NativeResults(['/unused']))
        for key in ('LITCH_UPDATE_HEALTH_FIXTURE', 'LITCH_FACTORY_PLAYBACK_PATH',
                    'LITCH_FACTORY_MINIMAL_PLAYBACK_PATH'):
            with self.subTest(key=key), mock.patch.dict(os.environ, {key: ''}, clear=True), \
                 self.assertRaisesRegex(supervise.UnitTestError, 'serial mode'):
                reader.begin(suite_jobs=2)
        with mock.patch.dict(os.environ, {'LITCH_NATIVE_TEST_FILTER': 'test_one'}), \
             self.assertRaisesRegex(supervise.UnitTestError, 'unfiltered'):
            reader.begin(suite_jobs=2)

    def test_invalid_jobs_rejected_before_launch(self):
        reader = supervise.NativeAggregateReader(supervise.NativeResults(['/unused']))
        for jobs in (0, -1, supervise.MAX_SUITE_JOBS + 1, '2'):
            with self.subTest(jobs=jobs), self.assertRaises(supervise.UnitTestError):
                reader.begin(suite_jobs=jobs)

    def test_sigterm_cancels_running_groups(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture, env = self.prepare(root)
            driver = root / 'driver.py'
            driver.write_text(
                'import sys\n'
                f'sys.path.insert(0, {str(Path(supervise.__file__).resolve().parent)!r})\n'
                'import supervise\n'
                f'supervise.REPOSITORY = __import__("pathlib").Path({str(root / "repo")!r})\n'
                f'r = supervise.NativeResults([{sys.executable!r}, {str(fixture)!r}])\n'
                'r.run(True, suite_jobs=2)\n'
            )
            env['CANCEL_TEST'] = '1'
            process = subprocess.Popen([sys.executable, str(driver)], env=env,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 10
                while not list(root.glob('pid.*')):
                    if process.poll() is not None or time.monotonic() > deadline:
                        self.fail('Parallel suite did not start')
                    time.sleep(0.02)
                process.send_signal(signal.SIGTERM)
                output, _ = process.communicate(timeout=10)
                self.assertEqual(process.returncode, 128 + signal.SIGTERM, output.decode())
                for path in root.glob('pid.*'):
                    with self.assertRaises(ProcessLookupError):
                        os.killpg(int(path.read_text()), 0)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)
                process.stdout.close()


if __name__ == '__main__':
    unittest.main()
