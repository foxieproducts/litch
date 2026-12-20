#!/usr/bin/env python3
"""Exercise a supplied stock UCI binary without hardware or network access."""
import argparse
import queue
import re
import subprocess
import threading
import time
import unittest
from pathlib import Path


class UciProcess:
    def __init__(self, binary):
        self.process = subprocess.Popen([str(binary), '1365'], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read_output, daemon=True)
        self.reader.start()

    def read_output(self):
        for line in self.process.stdout:
            self.lines.put(line.strip())
        self.lines.put(None)

    def send(self, command):
        self.process.stdin.write(command + '\n')
        self.process.stdin.flush()

    def until(self, prefix, timeout=5):
        deadline = time.monotonic() + timeout
        rows = []
        while time.monotonic() < deadline:
            try:
                line = self.lines.get(timeout=max(.001, deadline - time.monotonic()))
            except queue.Empty as error:
                raise TimeoutError(f'no {prefix!r} before deadline') from error
            if line is None:
                raise RuntimeError(f'worker exited before {prefix!r}')
            rows.append(line)
            if line.startswith(prefix):
                return rows
        raise TimeoutError(prefix)

    def close(self):
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait(timeout=5)
        self.reader.join(timeout=5)
        for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
            stream.close()


class StockUciTest(unittest.TestCase):
    binary = None

    def setUp(self):
        self.worker = UciProcess(self.binary)
        self.addCleanup(self.worker.close)
        self.worker.send('uci')
        self.assertEqual(self.worker.until('uciok')[-1], 'uciok')
        self.worker.send('isready')
        self.assertEqual(self.worker.until('readyok')[-1], 'readyok')
        self.worker.send('position startpos')

    def assert_start_move(self, line):
        legal = {file + '2' + file + rank for file in 'abcdefgh' for rank in '34'}
        legal.update(('b1a3', 'b1c3', 'g1f3', 'g1h3'))
        self.assertIn(line.removeprefix('bestmove '), legal)

    def begin_active_search(self):
        self.worker.send('go infinite')
        # Observe real work before cancellation; do not assume an arbitrary sleep
        # is sufficient for the worker to enter the engine.
        rows = self.worker.until('info depth 2 ')
        self.assertFalse(any(line.startswith('bestmove ') for line in rows))
        self.assertIsNone(self.worker.process.poll())

    def test_smoke_cold_warm_and_reset(self):
        def search():
            self.worker.send('go nodes 8192')
            rows = self.worker.until('bestmove ')
            self.assert_start_move(rows[-1])
            # Timing varies with host load; fixed-work search values must not.
            return [re.sub(r' time \d+', '', line) for line in rows]
        self.worker.send('ucinewgame')
        cold = search()
        search()  # Persistent warm TT remains usable.
        self.worker.send('ucinewgame')
        self.assertEqual(cold, search())
        self.worker.send('quit')
        self.assertEqual(self.worker.process.wait(timeout=5), 0)

    def test_stop_while_thinking(self):
        self.begin_active_search()
        self.worker.send('stop')
        self.assert_start_move(self.worker.until('bestmove ', timeout=5)[-1])
        self.worker.send('isready')
        self.assertEqual(self.worker.until('readyok')[-1], 'readyok')
        self.worker.send('quit')
        self.assertEqual(self.worker.process.wait(timeout=5), 0)

    def test_eof_while_thinking(self):
        self.begin_active_search()
        self.worker.process.stdin.close()
        self.assert_start_move(self.worker.until('bestmove ', timeout=5)[-1])
        self.assertEqual(self.worker.process.wait(timeout=5), 0)

    def test_quit_while_thinking(self):
        self.begin_active_search()
        self.worker.send('quit')
        self.assert_start_move(self.worker.until('bestmove ', timeout=5)[-1])
        self.assertEqual(self.worker.process.wait(timeout=5), 0)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--only', choices=('smoke', 'stop', 'eof', 'quit'))
    args = parser.parse_args(argv)
    StockUciTest.binary = args.binary.resolve(strict=True)
    names = {'smoke': 'test_smoke_cold_warm_and_reset', 'stop': 'test_stop_while_thinking',
             'eof': 'test_eof_while_thinking', 'quit': 'test_quit_while_thinking'}
    suite = (unittest.TestSuite([StockUciTest(names[args.only])]) if args.only else
             unittest.defaultTestLoader.loadTestsFromTestCase(StockUciTest))
    if not unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful():
        raise SystemExit(1)


if __name__ == '__main__':
    main()
