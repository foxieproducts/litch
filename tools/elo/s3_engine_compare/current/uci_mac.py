#!/usr/bin/env python3
"""UCI adapter for the current C++ or pinned Rust native paired benchmark."""
import argparse, os, signal, subprocess, sys, threading, time
from pathlib import Path
import chess

def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument('--worker', type=Path, required=True)
    args = parser.parse_args(argv)
    worker_binary = args.worker.resolve(strict=True)
    board = chess.Board()
    arm = 'rust'
    tt = 426
    worker = None
    thread = None
    ready = threading.Event()
    stop = threading.Event()
    io = threading.Lock()

    def say(msg):
        with io:
            print(msg, flush=True)

    def signal_worker():
        if worker and worker.poll() is None:
            try:
                os.kill(worker.pid, signal.SIGUSR1)
            except ProcessLookupError:
                pass

    def finish():
        nonlocal thread
        if thread and thread.is_alive():
            stop.set()
            if ready.is_set():
                signal_worker()
            thread.join(5)
            if thread.is_alive():
                try:
                    worker.kill()
                except ProcessLookupError:
                    pass
                thread.join()

    def search(snapshot, engine, entries, kind, limit):
        nonlocal worker
        t = time.monotonic()
        timer = None
        if kind == 'ms':

            def expire():
                stop.set()
                if ready.is_set():
                    signal_worker()
            timer = threading.Timer(limit / 1000, expire)
            timer.start()
        worker = subprocess.Popen([str(worker_binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        worker.stdin.write(f"{engine}\t{kind}\t{limit}\t{entries}\t{snapshot.fen(en_passant='fen')}\n")
        worker.stdin.flush()
        if worker.stdout.readline().strip() != 'READY':
            if timer:
                timer.cancel()
                timer.join()
            worker.stdin.close()
            worker.wait()
            say('info string FATAL_NO_COMPLETED_RESULT worker failed readiness')
            say('bestmove 0000')
            return
        ready.set()
        if stop.is_set():
            signal_worker()
        line = worker.stdout.readline().strip().split('\t')
        worker.stdin.close()
        worker.wait()
        ready.clear()
        if timer:
            timer.cancel()
            timer.join()
        if len(line) != 6 or line[0] != '1':
            mv = next(iter(snapshot.legal_moves), None)
            say('info string FATAL_NO_COMPLETED_RESULT first-legal fallback; do not score')
            say('bestmove ' + (mv.uci() if mv else '0000'))
            return
        (ok, move, nodes, depth, score, guard) = line
        try:
            parsed = chess.Move.from_uci(move)
        except ValueError:
            parsed = None
        if parsed not in snapshot.legal_moves:
            say('info string worker returned illegal move')
            say('bestmove 0000')
            return
        say(f'info depth {depth} nodes {nodes} score cp {score} time {round((time.monotonic() - t) * 1000)} string stack_guard={guard}')
        say('bestmove ' + move)

    def set_position(tokens):
        nonlocal board
        if not tokens:
            raise ValueError('missing position')
        if tokens[0] == 'startpos':
            b = chess.Board()
            tokens = tokens[1:]
        elif tokens[0] == 'fen':
            if len(tokens) < 7:
                raise ValueError('incomplete FEN')
            b = chess.Board(' '.join(tokens[1:7]))
            tokens = tokens[7:]
        else:
            raise ValueError('unknown position form')
        if tokens:
            if tokens[0] != 'moves':
                raise ValueError('expected moves')
            for text in tokens[1:]:
                b.push_uci(text)
        if not b.is_valid():
            raise ValueError('invalid position')
        board = b
    for line in sys.stdin:
        parts = line.strip().split()
        if not parts:
            continue
        command = parts[0]
        try:
            if command == 'uci':
                say('id name Litch Rust C++ paired native')
                say('id author Foxie / pinned upstream')
                say('option name Engine type combo default rust var rust var raw var product')
                say('option name RustTT type combo default 426 var 320 var 426 var 1365')
                say('uciok')
            elif command == 'isready':
                say('readyok')
            elif command == 'ucinewgame':
                finish()
                board = chess.Board()
            elif command == 'setoption':
                finish()
                text = ' '.join(parts[1:])
                (name, sep, value) = text.partition(' value ')
                name = name.removeprefix('name ').strip()
                if name == 'Engine' and value in ('rust', 'raw', 'product'):
                    arm = value
                elif name == 'RustTT' and value in ('320', '426', '1365'):
                    tt = int(value)
                else:
                    raise ValueError('unsupported option')
            elif command == 'position':
                finish()
                set_position(parts[1:])
            elif command == 'go':
                finish()
                stop.clear()
                ready.clear()
                args = parts[1:]
                if 'nodes' in args:
                    kind = 'nodes'
                    limit = int(args[args.index('nodes') + 1])
                elif 'movetime' in args:
                    kind = 'ms'
                    limit = int(args[args.index('movetime') + 1])
                elif 'infinite' in args:
                    kind = 'ms'
                    limit = 86400000
                else:
                    raise ValueError('use go nodes, go movetime or go infinite')
                if limit < 1 or (kind == 'nodes' and limit > 2000000) or (kind == 'ms' and limit > 86400000):
                    raise ValueError('limit outside supported range')
                if board.is_game_over():
                    say('bestmove 0000')
                    continue
                thread = threading.Thread(target=search, args=(board.copy(), arm, tt, kind, limit), daemon=True)
                thread.start()
            elif command == 'stop':
                finish()
            elif command == 'quit':
                finish()
                break
        except Exception as e:
            say('info string error ' + str(e))
    finish()

if __name__ == '__main__':
    main()
