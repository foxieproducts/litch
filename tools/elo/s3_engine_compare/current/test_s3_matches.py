#!/usr/bin/env python3
"""Offline current-profile runner controls, clock failures and run windows."""
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import chess
import chess.engine

HERE = Path(__file__).resolve().parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


runner = load('current_matches', HERE / 's3_matches.py')
stock_tests = load('stock_match_fixtures', HERE.parent / 'stock/test_matches.py')


class CurrentRunnerTest(unittest.TestCase):
    def exercise(self, *, clock_ok=True, window=None, bad_session=False):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            firmware, manifest, sf = (root / name for name in ('firmware', 'manifest', 'stockfish'))
            for file in (firmware, manifest, sf):
                file.write_text('fixture')
            openings = root / 'openings.json'
            openings.write_text(json.dumps({'openings': [{'id': 1, 'fen': chess.STARTING_FEN}]}))
            schedule, events, receipt = root / 'schedule.json', root / 'events.jsonl', root / 'receipt.jsonl'
            digest = stock_tests.matches.sha
            schedule.write_text(json.dumps({
                'inputs': {'firmware_sha256': digest(firmware), 'openings_sha256': digest(openings),
                           'bridge_sha256': digest(HERE / 'uci_s3.py'),
                           'session_sha256': '0' * 64 if bad_session else digest(HERE.parent / 'uci_session.py'), 'runner_sha256': digest(HERE / 's3_matches.py'),
                           'stockfish_sha256': digest(sf)},
                'primary_tt': {'rust_entries': 426},
                'controls': {'fen_ids': [1], 'arms': ['product'], 'movetime_ms': 1000}}))
            engine = stock_tests.FakeEngine(receipt, clock_ok=clock_ok)
            args = ['--port', 'fake', '--device', 'fake', '--firmware', str(firmware),
                    '--manifest', str(manifest), '--bridge-receipt', str(receipt), '--events', str(events),
                    '--schedule', str(schedule), '--openings', str(openings), '--stockfish', str(sf),
                    '--part', 'controls']
            if window is not None:
                args += ['--max-wall-seconds', str(window)]
            with patch('chess.engine.SimpleEngine.popen_uci', return_value=engine) as opened:
                if bad_session:
                    with self.assertRaisesRegex(ValueError, 'session_sha256'):
                        runner.main(args)
                elif clock_ok:
                    runner.main(args)
                else:
                    with self.assertRaisesRegex(ValueError, 'exceeded its clock'):
                        runner.main(args)
                opens = opened.call_count
            records = [json.loads(line) for line in events.read_text().splitlines()] if events.exists() else []
            return records, engine, opens

    def test_control_checks_idle_and_closes_engine(self):
        records, engine, opens = self.exercise()
        self.assertEqual(opens, 1)
        self.assertTrue(engine.closed)
        self.assertEqual(records[-1]['type'], 'control_end')

    def test_clock_failure_is_not_a_completed_control(self):
        records, engine, _ = self.exercise(clock_ok=False)
        self.assertTrue(engine.closed)
        self.assertEqual(records[-1]['type'], 'clock_failure')

    def test_shared_session_hash_checked_before_serial(self):
        records, _, opens = self.exercise(bad_session=True)
        self.assertEqual(opens, 0)
        self.assertEqual(records, [])

    def test_short_window_never_opens_serial_bridge(self):
        records, engine, opens = self.exercise(window=.01)
        self.assertEqual(opens, 0)
        self.assertEqual(records[-1]['reason'], 'wall_window')

    def test_importing_adapters_never_starts_workers(self):
        with patch('subprocess.Popen') as process:
            load('native_adapter_import', HERE / 'uci_mac.py')
            load('current_adapter_import', HERE / 'uci_s3.py')
            load('stock_adapter_import', HERE.parent / 'stock/uci_s3.py')
            process.assert_not_called()


if __name__ == '__main__':
    unittest.main()
