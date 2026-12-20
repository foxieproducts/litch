#!/usr/bin/env python3
"""Offline stock-protocol tests. No firmware artifact or serial device needed."""
import contextlib
import importlib.util
import io
import json
import queue
import sys
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3]))


class FakeLink:
    """The scalar-to-PIE admission protocol and one completed search."""
    def __init__(self, *, wrong_limit=False, duplicate=False):
        self.lines = queue.Queue()
        self.phase = 'scalar'
        self.tt = 0
        self.history = 0
        self.commands = []
        self.newgames = 0
        self.wrong_limit = wrong_limit
        self.duplicate = duplicate

    def reset_input_buffer(self):
        while not self.lines.empty():
            self.lines.get_nowait()

    def write(self, data):
        command = data.decode().strip()
        self.commands.append(command)
        if command == 'bench enable-pie':
            self.phase = 'pie'
            self.lines.put('BENCH accepted nonce=0123abcd\n')
            self.lines.put('BENCH done nonce=0123abcd ok=1 storage_attempts=0\n')
        elif command.startswith('bench isolated '):
            _, _, arm, _, work, limit, entries = command.split()
            if arm.startswith('rust'):
                self.tt = int(entries)
            self.lines.put('BENCH accepted nonce=0123abcd\n')
            effective = int(limit) + int(self.wrong_limit)
            result = (f'BENCH result ok=1 arm={arm} case=13 work={work} '
                      f'limit={effective} tt={entries} core=0 mhz=240 depth=1 '
                      'nodes=64 score=5 elapsed_us=2500 task_hwm=60000 move=g1f3\n')
            self.lines.put(result)
            if self.duplicate:
                self.lines.put(result)
            self.lines.put('BENCH done nonce=0123abcd ok=1 storage_attempts=0\n')
        elif command == 'bench stop':
            self.lines.put('BENCH stop requested\n')
        else:
            raise AssertionError(f'unexpected serial mutation: {command}')
        return len(data)

    def readline(self):
        try:
            return self.lines.get(timeout=.1).encode()
        except queue.Empty:
            return b''


class StockProtocolTest(unittest.TestCase):
    def exercise(self, commands, *, wrong_limit=False, duplicate=False,
                 setup_delay=0, expected_failure=False):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            firmware, manifest, receipt = (root / name for name in
                                           ('firmware.bin', 'manifest.json', 'receipt.jsonl'))
            elf = '12' * 32
            firmware.write_bytes(bytes(176) + bytes.fromhex(elf) + bytes(32))
            metadata = SimpleNamespace(chip_id=9, sha256='ab' * 32, image_sha256='cd' * 32)
            manifest.write_text(json.dumps({'benchmark_file': metadata.sha256,
                                           'benchmark_image': metadata.image_sha256,
                                           'benchmark_elf': elf}))
            link = FakeLink(wrong_limit=wrong_limit, duplicate=duplicate)

            @contextlib.contextmanager
            def opened(port, serial):
                self.assertEqual((port, serial), ('fake', 'abcdef123456'))
                yield link

            def query(connection, command):
                self.assertIs(connection, link)
                link.commands.append(command)
                if command.startswith('bench history-start '):
                    link.history = 0
                    return ['BENCH history ok']
                if command.startswith('bench history-push '):
                    count = len(command.split()) - 2
                    link.history += count
                    return [f'BENCH history pushed={count} total={link.history}']
                if command == 'bench newgame':
                    link.newgames += 1
                    return ['BENCH newgame ok']
                if command.startswith('bench position '):
                    time.sleep(setup_delay)
                    return ['BENCH position ok']
                if command == 'bench status':
                    return [(f'BENCH status serial=abcdef123456 nonce=0123abcd elf={elf[:16]} '
                             'mhz=240 worker_core=0 worker_stack=65536 opt=engine-o3 '
                             f'storage_attempts=0 busy=0 phase={link.phase} heap=120000 '
                             'largest=110000 min_heap=100000 cpp_workspace=11600 '
                             f'rust_tables=67024 rust_tt_entry=12 stock=1 rust_active_tt={link.tt} '
                             f'history={link.history}')]
                raise AssertionError(command)

            spec = importlib.util.spec_from_file_location('stock_bridge_under_test', HERE / 'uci_s3.py')
            module = importlib.util.module_from_spec(spec)
            args = ['--port', 'fake', '--device', 'ABCDEF123456', '--firmware', str(firmware),
                    '--manifest', str(manifest), '--receipt', str(receipt)]
            output = io.StringIO()
            with patch('tools.dev.rom_flash.inspect_firmware_image', return_value=metadata), \
                    patch('tools.elo.capture_s3_panel.open_console', opened), \
                    patch('tools.elo.capture_s3_panel.query', query), \
                    patch('sys.stdin', io.StringIO(commands)), patch('sys.stdout', output):
                spec.loader.exec_module(module)
                self.assertEqual(link.commands, [], 'import opened or queried serial')
                if expected_failure:
                    with self.assertRaises(RuntimeError):
                        module.main(args)
                else:
                    module.main(args)
            records = [json.loads(line) for line in receipt.read_text().splitlines()]
            return output.getvalue(), records, link

    def test_history_alternating_arms_and_newgame(self):
        commands = ('uci\nisready\nucinewgame\nposition startpos moves e2e4 e7e5\n'
                    'go nodes 8192\nposition startpos moves e2e4 e7e5\n'
                    'setoption name Engine value product\ngo nodes 8192\n'
                    'position startpos moves e2e4 e7e5\nsetoption name Engine value rust\n'
                    'go nodes 8192\nquit\n')
        output, records, link = self.exercise(commands)
        self.assertEqual(output.count('bestmove g1f3'), 3)
        self.assertNotIn('fatal', output)
        self.assertEqual((link.tt, link.history, link.newgames), (1365, 2, 1))
        self.assertEqual([r['event'] for r in records], ['bound', 'search', 'search', 'search', 'completed'])
        for record in records[1:-1]:
            self.assertTrue(record['idle_verified'])
            self.assertGreaterEqual(record['wall_us'], record['result_ready_us'])
        self.assertEqual(records[0]['boot_nonce'], '0123abcd')

    def test_eof_joins_search_before_final_idle_query(self):
        output, records, _ = self.exercise('position startpos\ngo nodes 8192\n')
        self.assertIn('bestmove g1f3', output)
        self.assertEqual(records[-1]['event'], 'completed')

    def test_wrong_limit_is_unscored_and_blocks_reuse(self):
        output, records, _ = self.exercise('position startpos\ngo nodes 8192\nquit\n',
                                           wrong_limit=True, expected_failure=True)
        self.assertIn('mismatched search result', output)
        self.assertEqual(records[-1]['event'], 'failed')

    def test_duplicate_result_is_not_accepted(self):
        output, _, _ = self.exercise('position startpos\ngo nodes 8192\nquit\n',
                                     duplicate=True, expected_failure=True)
        self.assertIn('duplicate search result', output)

    def test_exhausted_setup_does_not_launch_search(self):
        _, records, link = self.exercise('position startpos\ngo movetime 1\nquit\n',
                                        setup_delay=.01, expected_failure=True)
        self.assertFalse(any(c.startswith('bench isolated ') for c in link.commands))
        self.assertIn('exhausted', records[-1]['error'])


if __name__ == '__main__':
    unittest.main()
