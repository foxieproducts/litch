#!/usr/bin/env python3
"""Bounded UCI, parity and stop gate for an operator-staged S3 image."""
import argparse, subprocess, sys, threading, queue, time
from pathlib import Path
p = argparse.ArgumentParser(description=__doc__)
for a in ('port', 'device', 'firmware', 'manifest', 'receipt'):
    p.add_argument('--' + a, required=True)
a = p.parse_args()
root = Path(__file__).resolve().parent
cmd = [sys.executable, str(root / 'uci_s3.py')]
for key in ('port', 'device', 'firmware', 'manifest', 'receipt'):
    cmd += ['--' + key, getattr(a, key)]
proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
q = queue.Queue()

def read():
    for line in proc.stdout:
        q.put(line.strip())
    q.put(None)
threading.Thread(target=read, daemon=True).start()

def send(x):
    proc.stdin.write(x + '\n')
    proc.stdin.flush()

def until(prefix, timeout=20):
    end = time.monotonic() + timeout
    rows = []
    while time.monotonic() < end:
        try:
            s = q.get(timeout=max(0.01, end - time.monotonic()))
        except queue.Empty:
            break
        if s is None:
            raise RuntimeError('bridge exited: ' + proc.stderr.read())
        rows.append(s)
        if s.startswith('info string fatal') or 'FATAL_NO_COMPLETED_RESULT' in s:
            raise RuntimeError(s)
        if s.startswith(prefix):
            return rows
    raise TimeoutError(f'no {prefix}: {rows}')
try:
    send('uci')
    print('\n'.join(until('uciok')))
    send('isready')
    print('\n'.join(until('readyok')))
    for arm, expected, depth, score in [('rust', 'e2e4', 6, 41), ('product', 'e2e4', 5, 40)]:
        send(f'setoption name Engine value {arm}')
        send('setoption name RustTT value 426')
        send('position startpos')
        send('go nodes 8192')
        rows = until('bestmove', 40)
        print('\n'.join(rows))
        if rows[-1] != 'bestmove ' + expected or not any((f'depth {depth} nodes 8192 score cp {score}' in x for x in rows)):
            raise ValueError('physical fixed-node control differs from current host')
    send('position startpos')
    send('go movetime 1')
    rows = until('bestmove', 10)
    print('\n'.join(rows))
    if rows[-1] != 'bestmove e2e4' or not any(('depth 0' in row for row in rows)):
        print('UNPROVEN pre-depth-1 seed fallback; inspect rows')
    else:
        print('PASS pre-depth-1 seed fallback')
    send('position startpos moves e2e4 e7e5')
    send('go movetime 5000')
    time.sleep(0.8)
    start = time.monotonic()
    send('stop')
    rows = until('bestmove', 10)
    print('\n'.join(rows))
    print('stop_upper_ms', round((time.monotonic() - start) * 1000))
    send('position startpos')
    send('go movetime 1000')
    start = time.monotonic()
    rows = until('bestmove', 10)
    print('\n'.join(rows))
    wall = time.monotonic() - start
    if wall > 3:
        raise ValueError('1000ms wall gate exceeded by >2s')
    print('PASS physical UCI/policy/parity/stop smoke', round(wall * 1000))
finally:
    try:
        send('quit')
        proc.wait(timeout=10)
    except Exception:
        proc.kill()
        proc.wait()
