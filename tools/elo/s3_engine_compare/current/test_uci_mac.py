"""Host UCI wire smoke with a fake worker; no board or chess engine required."""
import os, queue, subprocess, sys, tempfile, threading, unittest
from pathlib import Path
HERE = Path(__file__).resolve().parent

class ProtocolTest(unittest.TestCase):

    def test_handshake_position_and_nodes(self):
        with tempfile.TemporaryDirectory() as td:
            worker = Path(td) / 'worker'
            worker.write_text('#!' + sys.executable + '\nimport sys\nfor line in sys.stdin:\n print("READY",flush=True)\n print("1\\te2e4\\t8192\\t4\\t5\\t0",flush=True)\n')
            worker.chmod(493)
            p = subprocess.Popen([sys.executable, str(HERE / 'uci_mac.py'), '--worker', str(worker)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
            q = queue.Queue()

            def reader():
                for line in p.stdout:
                    q.put(line.strip())
                q.put(None)
            threading.Thread(target=reader, daemon=True).start()

            def send(x):
                p.stdin.write(x + '\n')
                p.stdin.flush()

            def until(prefix):
                lines = []
                while True:
                    line = q.get(timeout=5)
                    if line is None:
                        raise RuntimeError('early exit')
                    lines.append(line)
                    if line.startswith(prefix):
                        return lines
            try:
                send('uci')
                self.assertEqual(until('uciok')[-1], 'uciok')
                send('isready')
                self.assertEqual(until('readyok')[-1], 'readyok')
                send('position startpos')
                send('go nodes 8192')
                self.assertEqual(until('bestmove')[-1], 'bestmove e2e4')
            finally:
                send('quit')
                self.assertEqual(p.wait(timeout=5), 0)
                p.stdin.close()
                p.stdout.close()
if __name__ == '__main__':
    unittest.main()
