"""Protocol replay with fake serial; never contacts hardware."""
import contextlib, io, json, queue, runpy, sys, tempfile, unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT))
HERE = Path(__file__).resolve().parent

class Link:

    def __init__(self, fail=False):
        self.q = queue.Queue()
        self.phase = 'scalar'
        self.fail = fail
        self.commands = []

    def reset_input_buffer(self):
        while not self.q.empty():
            self.q.get_nowait()

    def write(self, b):
        line = b.decode().strip()
        self.commands.append(line)
        nonce = '0123abcd'
        if line == 'bench enable-pie':
            self.phase = 'pie'
            self.q.put(f'BENCH accepted nonce={nonce}\n')
            self.q.put(f'BENCH done nonce={nonce} ok=1 phase=pie storage_attempts=0\n')
        elif line.startswith('bench isolated '):
            _, _, arm, case, work, limit, tt = line.split()
            self.q.put(f'BENCH accepted nonce={nonce}\n')
            if not self.fail:
                self.q.put(f'BENCH result ok=1 arm={arm} case=13 work={work} limit={limit} tt={tt} core=0 mhz=240 depth=1 nodes=64 score=5 elapsed_us=2500 task_hwm=60000 move=e2e4\n')
            self.q.put(f'BENCH done nonce={nonce} ok={(0 if self.fail else 1)} phase=pie storage_attempts=0\n')
        elif line == 'bench stop':
            self.q.put('BENCH stop requested\n')
        return len(b)

    def readline(self):
        try:
            return self.q.get(timeout=0.1).encode()
        except queue.Empty:
            return b''

class ProtocolTest(unittest.TestCase):

    def exercise(self, fail=False, timer_race=False):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            image = d / 'fw.bin'
            elf = '12' * 32
            image.write_bytes(bytes(176) + bytes.fromhex(elf) + bytes(32))
            manifest = d / 'manifest.json'
            receipt = d / 'receipt.jsonl'
            meta = SimpleNamespace(chip_id=9, sha256='ab' * 32, image_sha256='cd' * 32)
            manifest.write_text(json.dumps({'benchmark_file': meta.sha256, 'benchmark_image': meta.image_sha256, 'benchmark_elf': elf}))
            link = Link(fail)

            @contextlib.contextmanager
            def opened(port, serial):
                yield link

            def query(link, command):
                if command.startswith('bench position '):
                    return ['BENCH position ok']
                if command == 'bench status':
                    return [f'BENCH status serial=abcdef123456 nonce=0123abcd elf={elf[:16]} mhz=240 worker_core=0 worker_stack=65536 opt=engine-o3 storage_attempts=0 busy=0 phase={link.phase} heap=120000 largest=110000 min_heap=100000 cpp_workspace=11600 rust_tables=67024 rust_tt_entry=12']
                raise ValueError(command)
            args = ['uci_s3.py', '--port', 'fake', '--device', 'ABCDEF123456', '--firmware', str(image), '--manifest', str(manifest), '--receipt', str(receipt)]
            commands = ('uci\nisready\nposition startpos\ngo movetime 50\nposition startpos\ngo nodes 8192\nquit\n' if timer_race else 'uci\nisready\nposition startpos\ngo nodes 8192\nstop\nquit\n')
            stdin = io.StringIO(commands)
            stdout = io.StringIO()
            class DeferredTimer:
                def __init__(self, interval, callback):
                    self.callback = callback
                def start(self):
                    pass
                def cancel(self):
                    pass
                def join(self):
                    self.callback()
            timer_patch = patch('threading.Timer', DeferredTimer) if timer_race else contextlib.nullcontext()
            with patch('sys.argv', args), patch('sys.stdin', stdin), patch('sys.stdout', stdout), patch('tools.dev.rom_flash.inspect_firmware_image', return_value=meta), patch('tools.elo.capture_s3_panel.open_console', opened), patch('tools.elo.capture_s3_panel.query', query), timer_patch:
                runpy.run_path(str(HERE / 'uci_s3.py'), run_name='__main__')
            events = [json.loads(x) for x in receipt.read_text().splitlines()]
            expected = ['bound', 'search', 'search', 'completed'] if timer_race else ['bound', 'search', 'completed']
            self.assertEqual([e['event'] for e in events], expected)
            return (stdout.getvalue(), events, link.commands)

    def test_success(self):
        out, events, commands = self.exercise()
        self.assertIn('uciok', out)
        self.assertIn('readyok', out)
        self.assertIn('bestmove e2e4', out)
        self.assertTrue(events[1]['ok'])

    def test_failure_marked_unscored(self):
        out, events, commands = self.exercise(True)
        self.assertIn('FATAL_NO_COMPLETED_RESULT', out)
        self.assertFalse(events[1]['ok'])
    def test_inflight_timer_joined_before_next_search(self):
        out, events, commands = self.exercise(timer_race=True)
        jobs = [i for i, command in enumerate(commands) if command.startswith('bench isolated ')]
        self.assertEqual(len(jobs), 2)
        stop_index = commands.index('bench stop')
        self.assertLess(jobs[0], stop_index)
        self.assertLess(stop_index, jobs[1])
        self.assertNotIn('fatal', out)

if __name__ == '__main__':
    unittest.main()
