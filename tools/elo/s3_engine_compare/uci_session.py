"""Shared, image-bound UCI session for operator-staged S3 diagnostics.

The current and stock entry points differ only in their explicit profile policy.
Dependency functions are looked up at call time so offline serial mocks remain
valid when this module is imported once and reused by several tests.
"""
import argparse
import json
import re
import sys
import threading
import time

from pathlib import Path

import chess

from tools.dev import rom_flash
from tools.dev.devices import normalize_usb_serial
from tools.elo import capture_s3_panel as console

PHYSICAL_ARMS = {'rust': 'rust-pie', 'raw': 'cpp-raw-pie', 'product': 'cpp-product-pie'}
TT_CHOICES = (320, 426, 1365)


def fields(line):
    return dict(re.findall(r'(\w+)=([^\s]+)', line))


def parse_position(tokens):
    if not tokens:
        raise ValueError('missing position')
    if tokens[0] == 'startpos':
        board, remaining = chess.Board(), tokens[1:]
    elif tokens[0] == 'fen' and len(tokens) >= 7:
        board, remaining = chess.Board(' '.join(tokens[1:7])), tokens[7:]
    else:
        raise ValueError('expected startpos or a complete FEN')
    if remaining:
        if remaining[0] != 'moves':
            raise ValueError('expected moves')
        for move in remaining[1:]:
            board.push_uci(move)
    if not board.is_valid():
        raise ValueError('invalid position')
    return board


def parse_go(tokens, max_movetime_ms):
    if 'nodes' in tokens:
        key, kind, maximum = 'nodes', 'nodes', 2000000
    elif 'movetime' in tokens:
        key, kind, maximum = 'movetime', 'ms', max_movetime_ms
    else:
        raise ValueError('use go nodes or go movetime')
    index = tokens.index(key) + 1
    if index >= len(tokens):
        raise ValueError(f'missing {key} value')
    limit = int(tokens[index])
    if not 1 <= limit <= maximum:
        raise ValueError(f'{key} outside supported range')
    return kind, limit


class CurrentProfile:
    """Cold/no-pre-root-history diagnostic with the near-byte-match default TT."""
    default_tt = 426
    max_movetime_ms = 60000

    def check_status(self, status):
        if status.get('stock', '0') != '0':
            raise ValueError('current adapter requires a non-stock diagnostic')

    def new_game(self, link):
        pass  # The current firmware recreates its Rust engine for each request.

    def prepare_history(self, link, board, arm):
        pass

    def check_search_status(self, status, board, arm, entries):
        pass

    def receipt_fields(self, board):
        return {}

    def check_tt_change(self, game_active, old, new):
        pass


class StockProfile(CurrentProfile):
    """Persistent Rust TT, explicit game reset and at most 256 history plies."""
    default_tt = 1365
    max_movetime_ms = 120000

    def check_status(self, status):
        if status.get('stock') != '1':
            raise ValueError('stock adapter requires a stock diagnostic')

    def new_game(self, link):
        if 'BENCH newgame ok' not in console.query(link, 'bench newgame'):
            raise ValueError('newgame rejected')

    def prepare_history(self, link, board, arm):
        if arm != 'rust':
            return
        history = [move.uci() for move in board.move_stack]
        if len(history) > 256:
            raise ValueError('Rust history exceeds diagnostic capacity of 256 plies')
        origin = board.root().fen(en_passant='fen')
        if 'BENCH history ok' not in console.query(link, 'bench history-start ' + origin):
            raise ValueError('history root rejected')
        for offset in range(0, len(history), 24):
            chunk = history[offset:offset + 24]
            reply = console.query(link, 'bench history-push ' + ' '.join(chunk))
            expected = f'BENCH history pushed={len(chunk)} total={offset + len(chunk)}'
            if expected not in reply:
                raise ValueError('history push rejected')

    def check_search_status(self, status, board, arm, entries):
        if arm == 'rust':
            if (status.get('rust_active_tt') != str(entries)
                    or int(status.get('history', '-1')) != len(board.move_stack)):
                raise ValueError('Rust TT/history status mismatch')

    def receipt_fields(self, board):
        return {'history_plies': min(len(board.move_stack), 256)}

    def check_tt_change(self, game_active, old, new):
        if game_active and new != old:
            raise ValueError('change TT only before a new game')


class SerialSession:
    def __init__(self, args, profile, image, elf, link, receipt):
        self.args, self.profile = args, profile
        self.image, self.elf, self.link, self.receipt = image, elf, link, receipt
        self.serial = normalize_usb_serial(args.device)
        self.nonce = None
        self.output_lock = threading.Lock()
        self.write_lock = threading.Lock()
        self.stopped = threading.Event()
        self.accepted = threading.Event()
        self.failed = threading.Event()
        self.thread = None
        self.board = chess.Board()
        self.arm, self.tt = 'rust', profile.default_tt
        self.game_active = False

    def say(self, text):
        with self.output_lock:
            print(text, flush=True)

    def record(self, event):
        self.receipt.write(json.dumps(event, sort_keys=True) + '\n')
        self.receipt.flush()

    def status(self):
        rows = [fields(line) for line in console.query(self.link, 'bench status')
                if line.startswith('BENCH status ')]
        if len(rows) != 1:
            raise ValueError('missing status')
        status = rows[0]
        expected = {'elf': self.elf[:16], 'mhz': '240', 'worker_core': '0',
                    'worker_stack': '65536', 'opt': 'engine-o3',
                    'storage_attempts': '0', 'busy': '0'}
        if any(status.get(key) != value for key, value in expected.items()):
            raise ValueError('board identity, worker or storage guard mismatch')
        if normalize_usb_serial(status['serial']) != self.serial:
            raise ValueError('board serial mismatch')
        if self.nonce is not None and status['nonce'] != self.nonce:
            raise ValueError('board boot changed')
        self.profile.check_status(status)
        return status

    def send_raw(self, command):
        request = (command + '\n').encode()
        with self.write_lock:
            if self.link.write(request) != len(request):
                raise OSError('partial serial write')

    def request_stop(self):
        self.stopped.set()
        if self.accepted.is_set():
            self.send_raw('bench stop')

    def stop_search(self):
        if self.thread and self.thread.is_alive():
            self.request_stop()
            self.thread.join(10)
            if self.thread.is_alive():
                raise TimeoutError('search failed to stop; operator must recover')

    def response_done(self, timeout, admitted=False):
        deadline, result, done = time.monotonic() + timeout, None, None
        while time.monotonic() < deadline:
            line = self.link.readline().decode('ascii', 'replace').strip()
            if line.startswith('BENCH accepted '):
                if admitted:
                    raise ValueError('duplicate admission')
                if fields(line).get('nonce') != self.nonce:
                    raise ValueError('different boot')
                admitted = True
                self.accepted.set()
                if self.stopped.is_set():
                    self.send_raw('bench stop')
            elif line.startswith('BENCH result '):
                if result is not None:
                    raise ValueError('duplicate search result')
                result = fields(line)
            elif line.startswith('BENCH done '):
                done = fields(line)
                break
            elif line.startswith(('BENCH rejected', 'Guru Meditation', 'abort()', 'Rebooting')):
                raise RuntimeError(line)
        if (not admitted or not done or done.get('nonce') != self.nonce
                or done.get('storage_attempts') != '0'):
            raise TimeoutError('unbound, failed or incomplete diagnostic command')
        return result, done

    def bind(self):
        status = self.status()  # Read-only identity checks precede diagnostic commands.
        self.nonce = status['nonce']
        self.link.reset_input_buffer()
        self.send_raw('bench enable-pie')
        _, done = self.response_done(20)
        self.accepted.clear()
        if done.get('ok') != '1' or self.status()['phase'] != 'pie':
            raise RuntimeError('PIE not ready')
        retained = ('mhz', 'worker_core', 'worker_stack', 'cpp_workspace',
                    'rust_tables', 'rust_tt_entry', 'heap', 'largest', 'min_heap')
        self.record({'event': 'bound', 'file_sha256': self.image.sha256,
                     'runtime_sha256': self.image.image_sha256, 'elf': self.elf,
                     'usb_serial': self.serial, 'port': self.args.port, 'boot_nonce': self.nonce,
                     'status': {key: status[key] for key in retained}})

    def search(self, board, arm, entries, kind, limit):
        start, timer = time.monotonic(), None
        try:
            position = board.fen(en_passant='fen')
            self.profile.prepare_history(self.link, board, arm)
            if 'BENCH position ok' not in console.query(self.link, 'bench position ' + position):
                raise ValueError('position rejected')
            elapsed_ms = int((time.monotonic() - start) * 1000)
            if kind == 'ms' and elapsed_ms >= limit:
                raise TimeoutError('movetime exhausted during position/history setup')
            remaining = limit - elapsed_ms if kind == 'ms' else limit
            physical_arm = PHYSICAL_ARMS[arm]
            physical_tt = entries if arm == 'rust' else 320
            self.link.reset_input_buffer()
            self.send_raw(f'bench isolated {physical_arm} 13 {kind} {remaining} {physical_tt}')
            if kind == 'ms':
                timer = threading.Timer(max(0, limit / 1000 - (time.monotonic() - start)),
                                        self.request_stop)
                timer.start()
            result, done = self.response_done((limit / 1000 if kind == 'ms' else 120) + 15)
            if timer:
                timer.cancel()
                timer.join()
            self.accepted.clear()
            result_ready = time.monotonic()
            status = self.status()
            end = time.monotonic()
            expected = {'arm': physical_arm, 'case': '13', 'work': kind,
                        'limit': str(remaining), 'tt': str(physical_tt), 'core': '0', 'mhz': '240'}
            if result and any(result.get(key) != value for key, value in expected.items()):
                raise ValueError('mismatched search result')
            self.profile.check_search_status(status, board, arm, entries)
            info = {'event': 'search', 'fen': position, 'arm': arm, 'tt_entries': physical_tt,
                    'work': kind, 'limit': limit, 'board_limit': remaining,
                    'result_ready_us': round((result_ready - start) * 1000000),
                    'idle_verified': True, 'clock_ok': kind != 'ms' or (end - start) * 1000 <= limit,
                    'wall_us': round((end - start) * 1000000), 'board': result,
                    'ok': done.get('ok') == '1', 'heap_after': int(status['heap']),
                    'largest_after': int(status['largest']), **self.profile.receipt_fields(board)}
            self.record(info)
            self.publish_result(board, result, done, info)
        except Exception as error:
            self.failed.set()
            self.record({'event': 'failed', 'error': str(error), 'arm': arm, 'work': kind, 'limit': limit})
            if timer:
                timer.cancel()
                timer.join()
            self.stopped.set()
            if self.accepted.is_set():
                try:
                    self.send_raw('bench stop')
                    self.response_done(10, admitted=True)
                except Exception as stop_error:
                    self.record({'event': 'stop_failed', 'error': str(stop_error)})
            self.accepted.clear()
            self.say('info string fatal ' + str(error))
            self.say('bestmove 0000')

    def publish_result(self, board, result, done, info):
        if result and done.get('ok') == '1' and result.get('ok') == '1':
            move = chess.Move.from_uci(result['move'])
            if move not in board.legal_moves:
                raise ValueError('board returned illegal move')
            self.say(f"info depth {result['depth']} nodes {result['nodes']} score cp {result['score']} "
                     f"time {round(info['wall_us'] / 1000)} string board_us={result['elapsed_us']} "
                     f"stack_free={result['task_hwm']} idle_verified=1 clock_ok={int(info['clock_ok'])}")
            self.say('bestmove ' + move.uci())
        else:
            move = next(iter(board.legal_moves), None)
            self.say('info string FATAL_NO_COMPLETED_RESULT first-legal fallback; do not score')
            self.say('bestmove ' + (move.uci() if move else '0000'))

    def set_option(self, tokens):
        self.stop_search()
        name, separator, value = ' '.join(tokens).partition(' value ')
        name = name.removeprefix('name ').strip()
        if separator and name == 'Engine' and value in PHYSICAL_ARMS:
            self.arm = value
        elif separator and name == 'RustTT' and value in tuple(map(str, TT_CHOICES)):
            entries = int(value)
            self.profile.check_tt_change(self.game_active, self.tt, entries)
            self.tt = entries
        else:
            raise ValueError('unsupported option')

    def start_search(self, tokens):
        self.stop_search()
        self.stopped.clear()
        self.accepted.clear()
        kind, limit = parse_go(tokens, self.profile.max_movetime_ms)
        if self.board.is_game_over():
            self.say('bestmove 0000')
            return
        self.game_active = True
        self.thread = threading.Thread(target=self.search,
                                       args=(self.board.copy(), self.arm, self.tt, kind, limit),
                                       daemon=True)
        self.thread.start()

    def run(self):
        self.bind()
        for line in sys.stdin:
            tokens = line.strip().split()
            if not tokens:
                continue
            command = tokens[0]
            try:
                if self.failed.is_set() and command != 'quit':
                    raise RuntimeError('bridge failed; close it and verify the board before reuse')
                if command == 'uci':
                    self.say('id name Litch paired S3 diagnostic')
                    self.say('id author Foxie / pinned upstream')
                    self.say('option name Engine type combo default rust var rust var raw var product')
                    self.say(f'option name RustTT type combo default {self.profile.default_tt} '
                             'var 320 var 426 var 1365')
                    self.say('uciok')
                elif command == 'isready':
                    self.say('readyok')
                elif command == 'ucinewgame':
                    self.stop_search()
                    self.profile.new_game(self.link)
                    self.board, self.game_active = chess.Board(), False
                elif command == 'setoption':
                    self.set_option(tokens[1:])
                elif command == 'position':
                    self.stop_search()
                    self.board = parse_position(tokens[1:])
                elif command == 'go':
                    self.start_search(tokens[1:])
                elif command == 'stop':
                    self.stop_search()
                elif command == 'quit':
                    self.stop_search()
                    break
            except Exception as error:
                self.say('info string error ' + str(error))
        self.stop_search()
        self.status()
        if self.failed.is_set():
            raise RuntimeError('bridge failed; no successful completion receipt')
        self.record({'event': 'completed', 'storage_attempts': 0})


def main(profile, argv=None):
    parser = argparse.ArgumentParser(description='UCI bridge to one operator-staged, digest-bound S3 app.')
    parser.add_argument('--port', required=True)
    parser.add_argument('--device', required=True)
    for name in ('firmware', 'manifest', 'receipt'):
        parser.add_argument('--' + name, required=True, type=Path)
    args = parser.parse_args(argv)
    if args.receipt.exists():
        parser.error('fresh temporary receipt required')
    image = rom_flash.inspect_firmware_image(args.firmware)
    elf = args.firmware.read_bytes()[176:208].hex()
    manifest = json.loads(args.manifest.read_text())
    expected = (manifest['benchmark_file'], manifest['benchmark_image'], manifest['benchmark_elf'])
    if image.chip_id != 9 or (image.sha256, image.image_sha256, elf) != expected:
        raise ValueError('staged image manifest mismatch')
    serial = normalize_usb_serial(args.device)
    with args.receipt.open('x') as receipt, console.open_console(args.port, serial) as link:
        SerialSession(args, profile, image, elf, link, receipt).run()
