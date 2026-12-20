#!/usr/bin/env python3
"""Offline runner tests: resume, clocks, run windows and idle completion."""
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import chess.engine

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('stock_matches_under_test', HERE / 'matches.py')
matches = importlib.util.module_from_spec(spec)
spec.loader.exec_module(matches)


class FakeEngine:
    def __init__(self, receipt, *, clock_ok=True, idle=True):
        self.receipt = receipt
        self.clock_ok = clock_ok
        self.idle = idle
        self.moves = 0
        self.closed = False

    def configure(self, options):
        pass

    def play(self, board, limit, game=None, info=None):
        self.moves += 1
        message = f'idle_verified=1 clock_ok={int(self.clock_ok)}'
        return chess.engine.PlayResult(next(iter(board.legal_moves)), None,
                                       {'nodes': 10, 'depth': 1, 'string': message})

    def quit(self):
        record = {'event': 'completed', 'storage_attempts': 0} if self.idle else {'event': 'failed'}
        self.receipt.write_text(json.dumps(record) + '\n')

    def close(self):
        self.closed = True


class MatchRunnerTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.firmware, self.manifest = self.root / 'firmware', self.root / 'manifest'
        self.firmware.write_text('test firmware')
        self.manifest.write_text('test manifest')
        self.schedule, self.events = self.root / 'schedule.json', self.root / 'events.jsonl'
        self.schedule.write_text(json.dumps({
            'inputs': {'firmware': matches.sha(self.firmware), 'manifest': matches.sha(self.manifest),
                       'bridge': matches.sha(HERE / 'uci_s3.py'),
                       'session': matches.sha(HERE.parent / 'uci_session.py'), 'runner': matches.sha(HERE / 'matches.py')},
            'games': [{'key': 'fixture', 'white': 'rust', 'black': 'product', 'rust_tt': 1365,
                       'clock_ms': {'rust': 1000, 'product': 1000},
                       'opening_moves': ['e2e4', 'e7e5'], 'ply_cap': 2}]}))
        self.invocations = 0

    def run_match(self, extra=(), **engine_options):
        self.invocations += 1
        receipt = self.root / f'bridge-{self.invocations}.jsonl'
        engine = FakeEngine(receipt, **engine_options)
        args = ['--port', 'fake', '--device', 'fake', '--firmware', str(self.firmware),
                '--manifest', str(self.manifest), '--bridge-receipt', str(receipt),
                '--events', str(self.events), '--schedule', str(self.schedule), *extra]
        with patch('chess.engine.SimpleEngine.popen_uci', return_value=engine) as opened:
            self.opened = opened
            matches.main(args)
        return engine, opened.call_count

    def records(self):
        return [json.loads(line) for line in self.events.read_text().splitlines()]

    def test_resume_preserves_unfinished_status_and_resets_tt(self):
        engine, _ = self.run_match(['--max-new-plies', '1'])
        self.assertTrue(engine.closed)
        self.run_match()
        records = self.records()
        self.assertEqual([r['type'] for r in records],
                         ['schedule', 'game_session', 'ply', 'game_paused', 'game_session', 'ply', 'game_end'])
        self.assertTrue(records[4]['resumed'] and records[4]['rust_tt_reset'])
        self.assertFalse(records[-1]['scored'])
        self.assertEqual(records[-1]['termination'], 'INCOMPLETE_CAP')
        _, opens = self.run_match()
        self.assertEqual(opens, 0, 'completed checkpoints must not open a board')
        self.assertEqual(self.records(), records)

    def test_changed_firmware_rejected_before_open(self):
        self.firmware.write_text('changed')
        with patch('chess.engine.SimpleEngine.popen_uci') as opened:
            with self.assertRaisesRegex(ValueError, 'hash mismatch'):
                self.run_match()
            self.opened.assert_not_called()

    def test_clock_failure_is_recorded_unscored_and_cannot_resume(self):
        with self.assertRaisesRegex(ValueError, 'exceeded its clock'):
            self.run_match(clock_ok=False)
        self.assertFalse(self.records()[-1]['clock_ok'])
        self.assertNotIn('game_end', [r['type'] for r in self.records()])
        with self.assertRaisesRegex(ValueError, 'clock failure'):
            self.run_match()

    def test_changed_shared_session_rejected_before_open(self):
        schedule = json.loads(self.schedule.read_text())
        schedule['inputs']['session'] = '0' * 64
        self.schedule.write_text(json.dumps(schedule))
        with self.assertRaisesRegex(ValueError, 'session hash mismatch'):
            self.run_match()
        self.opened.assert_not_called()

    def test_wall_window_pauses_before_a_move(self):
        engine, opens = self.run_match(['--max-wall-seconds', '.01'])
        self.assertEqual(engine.moves, 0)
        self.assertEqual(opens, 0)
        self.assertEqual(self.records()[-1]['reason'], 'wall_window')

    def test_missing_idle_receipt_is_not_success(self):
        with self.assertRaisesRegex(RuntimeError, 'did not confirm idle'):
            self.run_match(['--max-new-plies', '1'], idle=False)


if __name__ == '__main__':
    unittest.main()
