#!/usr/bin/env python3
"""Run frozen two-arm S3 games; staging and recovery remain external."""
import argparse
import hashlib
import json
import math
import os
import sys
import time
from pathlib import Path

import chess
import chess.engine

HERE = Path(__file__).resolve().parent
STOP_AND_IDLE_SECONDS = 15


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def emit(path, record):
    with path.open('a') as stream:
        stream.write(json.dumps(record, sort_keys=True) + '\n')
        stream.flush()
        os.fsync(stream.fileno())


def load_checkpoint(events, schedule_hash):
    header = {'type': 'schedule', 'sha256': schedule_hash}
    if events.exists():
        records = [json.loads(line) for line in events.read_text().splitlines()]
        if not records or records[0] != header:
            raise ValueError('checkpoint belongs to another schedule or is empty')
        return records
    with events.open('x') as stream:
        stream.write(json.dumps(header) + '\n')
    return []


def resume_board(game, records):
    board = chess.Board(game.get('initial_fen', chess.STARTING_FEN))
    for move in game.get('opening_moves', []):
        board.push_uci(move)
    prior = [record for record in records
             if record.get('key') == game['key'] and record['type'] == 'ply']
    for index, record in enumerate(prior):
        if record['ply'] != index or board.fen(en_passant='fen') != record['fen_before']:
            raise ValueError('checkpoint position/ply mismatch')
        if record.get('clock_ok') is False:
            raise ValueError('checkpoint contains a clock failure; this game is unscored')
        board.push_uci(record['move'])
    if len(board.move_stack) + game['ply_cap'] - len(prior) > 256:
        raise ValueError('game can exceed stock history capacity')
    return board, len(prior)


def verify_idle_receipt(path):
    records = [json.loads(line) for line in Path(path).read_text().splitlines()]
    if not records or records[-1] != {'event': 'completed', 'storage_attempts': 0}:
        raise RuntimeError('bridge did not confirm idle, unchanged boot and zero storage attempts')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('port', 'device', 'firmware', 'manifest', 'bridge-receipt', 'events', 'schedule'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--key', action='append', help='run only these predeclared game keys')
    parser.add_argument('--max-new-plies', type=int, help='pause after this many completed plies')
    parser.add_argument('--max-wall-seconds', type=float,
                        help='stop admitting moves that cannot fit their clock plus 15s stop/idle reserve')
    args = parser.parse_args(argv)
    for name in ('max_new_plies', 'max_wall_seconds'):
        value = getattr(args, name)
        if value is not None and (not math.isfinite(value) or value <= 0):
            parser.error('--' + name.replace('_', '-') + ' must be positive')
    started = time.monotonic()
    deadline = started + args.max_wall_seconds if args.max_wall_seconds else None
    schedule_path = Path(args.schedule)
    schedule = json.loads(schedule_path.read_text())
    for label, path in (('firmware', args.firmware), ('manifest', args.manifest),
                        ('bridge', HERE / 'uci_s3.py'), ('session', HERE.parent / 'uci_session.py'),
                        ('runner', __file__)):
        if sha(path) != schedule['inputs'].get(label):
            raise ValueError(f'frozen {label} hash mismatch')
    keys = [game['key'] for game in schedule['games']]
    if len(keys) != len(set(keys)) or (args.key and set(args.key) - set(keys)):
        raise ValueError('duplicate or unknown game key')
    events = Path(args.events)
    old = load_checkpoint(events, sha(schedule_path))
    completed = {record['key'] for record in old if record['type'] == 'game_end'}
    games = [game for game in schedule['games']
             if game['key'] not in completed and (not args.key or game['key'] in args.key)]
    # Validate every selected resume and clock before opening the physical port.
    for game in games:
        resume_board(game, old)
        if game['white'] not in ('rust', 'raw', 'product') or game['black'] not in ('rust', 'raw', 'product'):
            raise ValueError('unsupported scheduled arm')
        if not 1 <= game['ply_cap'] <= 256 or any(not 1 <= value <= 120000 for value in game['clock_ms'].values()):
            raise ValueError('invalid scheduled clock or ply cap')
    if not games:
        return
    if deadline and time.monotonic() + 45 + STOP_AND_IDLE_SECONDS >= deadline:
        emit(events, {'type': 'run_paused', 'reason': 'wall_window', 'elapsed_s': time.monotonic() - started})
        return
    command = [sys.executable, str(HERE / 'uci_s3.py'), '--port', args.port,
               '--device', args.device, '--firmware', args.firmware,
               '--manifest', args.manifest, '--receipt', args.bridge_receipt]
    engine = chess.engine.SimpleEngine.popen_uci(command, timeout=45)
    engine.timeout = 15
    new_plies = 0
    try:
        for game in games:
            key = game['key']
            board, index = resume_board(game, old)
            game_id = object()
            emit(events, {'type': 'game_session', 'key': key,
                          'resumed': bool(index), 'rust_tt_reset': True})
            for ply in range(index, game['ply_cap']):
                if board.outcome(claim_draw=True):
                    break
                arm = game['white'] if board.turn else game['black']
                clock = game['clock_ms'][arm]
                if deadline and time.monotonic() + clock / 1000 + STOP_AND_IDLE_SECONDS >= deadline:
                    emit(events, {'type': 'game_paused', 'key': key, 'next_ply': ply,
                                  'reason': 'wall_window', 'elapsed_s': time.monotonic() - started})
                    return
                engine.configure({'Engine': arm, 'RustTT': str(game['rust_tt'])})
                start = time.monotonic_ns()
                result = engine.play(board, chess.engine.Limit(time=clock / 1000),
                                     game=game_id, info=chess.engine.INFO_ALL)
                wall = (time.monotonic_ns() - start) / 1e6
                message = result.info.get('string', '')
                if result.move is None or result.move not in board.legal_moves or 'FATAL_NO_COMPLETED_RESULT' in message:
                    raise ValueError('engine failed; this game remains unscored')
                if 'idle_verified=1' not in message:
                    raise ValueError('bridge result lacks verified idle; game unscored')
                clock_ok = wall <= clock and 'clock_ok=0' not in message
                emit(events, {'type': 'ply', 'key': key, 'ply': ply, 'arm': arm,
                              'fen_before': board.fen(en_passant='fen'),
                              'move': result.move.uci(), 'requested_ms': clock,
                              'wall_ms': wall, 'clock_ok': clock_ok,
                              'nodes': result.info.get('nodes'), 'depth': result.info.get('depth'),
                              'info': message})
                if not clock_ok:
                    raise ValueError('move exceeded its clock; recorded but game remains unscored')
                board.push(result.move)
                new_plies += 1
                if (args.max_new_plies is not None and new_plies >= args.max_new_plies
                        and ply + 1 < game['ply_cap'] and not board.outcome(claim_draw=True)):
                    emit(events, {'type': 'game_paused', 'key': key, 'next_ply': ply + 1,
                                  'reason': 'ply_window'})
                    return
            outcome = board.outcome(claim_draw=True)
            emit(events, {'type': 'game_end', 'key': key, 'scored': bool(outcome),
                          'termination': outcome.termination.name if outcome else 'INCOMPLETE_CAP',
                          'winner': None if not outcome or outcome.winner is None else ('white' if outcome.winner else 'black')})
            if args.max_new_plies is not None and new_plies >= args.max_new_plies:
                return
    finally:
        try:
            engine.quit()
        finally:
            engine.close()
        verify_idle_receipt(args.bridge_receipt)


if __name__ == '__main__':
    main()
