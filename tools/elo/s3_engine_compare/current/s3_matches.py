#!/usr/bin/env python3
"""Checkpointed same-S3 UCI controls and games; staging/restoration is external."""
import argparse
import hashlib
import json
import math
import os
import sys
import time
from pathlib import Path
import chess, chess.engine
root = Path(__file__).resolve().parent

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    for arg in ('port', 'device', 'firmware', 'manifest', 'bridge-receipt', 'events'):
        p.add_argument('--' + arg, required=True)
    p.add_argument('--schedule', type=Path, required=True)
    p.add_argument('--openings', type=Path, required=True)
    p.add_argument('--part', choices=('controls', 'short', 'long', 'sf', 'all'), default='all')
    p.add_argument('--stockfish', required=True)
    p.add_argument('--max-wall-seconds', type=float, help='stop admitting moves without clock plus15s cleanup room')
    a = p.parse_args(argv)
    if a.max_wall_seconds is not None and (not math.isfinite(a.max_wall_seconds) or a.max_wall_seconds <= 0):
        p.error('--max-wall-seconds must be positive')
    deadline = time.monotonic() + a.max_wall_seconds if a.max_wall_seconds else None

    class WindowEnd(Exception):
        pass
    schedule_path = a.schedule
    schedule = json.loads(schedule_path.read_text())
    digest = hashlib.sha256(schedule_path.read_bytes()).hexdigest()
    events_path = Path(a.events)
    old = []

    def sha256(path):
        return hashlib.sha256(Path(path).read_bytes()).hexdigest()
    expected = schedule.get('inputs', {})
    actual = {'firmware_sha256': sha256(a.firmware), 'openings_sha256': sha256(a.openings), 'bridge_sha256': sha256(root / 'uci_s3.py'), 'session_sha256': sha256(root.parent / 'uci_session.py'), 'runner_sha256': sha256(Path(__file__))}
    actual['stockfish_sha256'] = sha256(a.stockfish)
    for (name, value) in actual.items():
        if expected.get(name) != value:
            raise ValueError(f'frozen input mismatch: {name}')
    if events_path.exists():
        old = [json.loads(l) for l in events_path.read_text().splitlines()]
        if not old or old[0].get('schedule_sha256') != digest:
            raise ValueError('different schedule or corrupted checkpoint')
    else:
        with events_path.open('x') as f:
            f.write(json.dumps({'type': 'schedule', 'schedule_sha256': digest}) + '\n')
    if any(record['type'] == 'clock_failure' for record in old):
        raise ValueError('checkpoint contains a clock failure; affected games remain unscored')
    completed = {x['key'] for x in old if x['type'] in ('game_end', 'control_end')}
    positions = {o['id']: o for o in json.loads(a.openings.read_text())['openings']}
    command = [sys.executable, str(root / 'uci_s3.py'), '--port', a.port, '--device', a.device, '--firmware', a.firmware, '--manifest', a.manifest, '--receipt', a.bridge_receipt]
    if deadline and time.monotonic() + 60 >= deadline:
        with events_path.open('a') as stream:
            stream.write(json.dumps({'type': 'run_paused', 'reason': 'wall_window'}) + '\n')
        return
    s3 = chess.engine.SimpleEngine.popen_uci(command, timeout=45)
    s3.timeout = 15
    sf = None

    def emit(item):
        with events_path.open('a') as f:
            f.write(json.dumps(item, sort_keys=True) + '\n')
            f.flush()
            os.fsync(f.fileno())

    def seek(key, fen):
        board = chess.Board(fen)
        prior = [x for x in old if x.get('key') == key and x['type'] == 'ply']
        for event in prior:
            if board.fen(en_passant='fen') != event['fen_before']:
                raise ValueError('checkpoint FEN mismatch')
            board.push_uci(event['move'])
        return (board, len(prior))

    def play_s3(board, arm, ms):
        if deadline and time.monotonic() + ms / 1000 + 15 >= deadline:
            emit({'type': 'run_paused', 'reason': 'wall_window', 'key': key})
            raise WindowEnd()
        s3.configure({'Engine': arm, 'RustTT': str(schedule['primary_tt']['rust_entries'])})
        t = time.monotonic_ns()
        r = s3.play(board, chess.engine.Limit(time=ms / 1000), info=chess.engine.INFO_ALL)
        wall = (time.monotonic_ns() - t) / 1000000.0
        if r.move is None or r.move not in board.legal_moves or 'FATAL_NO_COMPLETED_RESULT' in r.info.get('string', ''):
            raise ValueError('S3 no valid completed/seed result; game unscored')
        if 'idle_verified=1' not in r.info.get('string', ''):
            raise ValueError('S3 result lacks verified idle; game unscored')
        if wall > ms or 'clock_ok=0' in r.info.get('string', ''):
            emit({'type': 'clock_failure', 'key': key, 'arm': arm, 'requested_ms': ms, 'wall_ms': wall, 'info': r.info.get('string')})
            raise ValueError('move exceeded its clock; game remains unscored')
        return (r, wall)
    try:
        if a.part in ('controls', 'all'):
            for oid in schedule['controls']['fen_ids']:
                for arm in schedule['controls']['arms']:
                    key = f'control:{oid}:{arm}'
                    if key in completed:
                        continue
                    board = chess.Board(positions[oid]['fen'])
                    (r, wall) = play_s3(board, arm, schedule['controls']['movetime_ms'])
                    emit({'type': 'control_end', 'key': key, 'fen': board.fen(en_passant='fen'), 'arm': arm, 'move': r.move.uci(), 'wall_ms': wall, 'depth': r.info.get('depth'), 'score_cp': r.info['score'].relative.score(mate_score=100000) if 'score' in r.info else None, 'nodes': r.info.get('nodes')})
        if a.part in ('short', 'all'):
            for oid in schedule['short_games']['opening_ids']:
                for (white, black) in [('product', 'rust'), ('rust', 'product')]:
                    key = f'short:{oid}:{white}'
                    cfg = schedule['short_games']
                    if key in completed:
                        continue
                    (board, index) = seek(key, positions[oid]['fen'])
                    if not index:
                        emit({'type': 'game_start', 'key': key, 'fen': board.fen(en_passant='fen'), 'white': white, 'black': black, 'clock_ms': cfg['movetime_ms']})
                    for ply in range(index, cfg['ply_cap_incomplete']):
                        outcome = board.outcome(claim_draw=True)
                        if outcome:
                            break
                        arm = white if board.turn else black
                        (r, wall) = play_s3(board, arm, cfg['movetime_ms'])
                        emit({'type': 'ply', 'key': key, 'ply': ply, 'fen_before': board.fen(en_passant='fen'), 'arm': arm, 'move': r.move.uci(), 'wall_ms': wall, 'nodes': r.info.get('nodes'), 'depth': r.info.get('depth'), 'score_cp': r.info['score'].relative.score(mate_score=100000) if 'score' in r.info else None})
                        board.push(r.move)
                    outcome = board.outcome(claim_draw=True)
                    emit({'type': 'game_end', 'key': key, 'winner': None if not outcome or outcome.winner is None else 'white' if outcome.winner else 'black', 'termination': outcome.termination.name if outcome else 'INCOMPLETE_CAP', 'scored': bool(outcome)})
        if a.part in ('long', 'all'):
            cfg = schedule['long_games']
            for (white, black) in [('product', 'rust'), ('rust', 'product')]:
                key = f'long:{white}'
                if key in completed:
                    continue
                (board, index) = seek(key, cfg['fen'])
                if not index:
                    emit({'type': 'game_start', 'key': key, 'fen': board.fen(en_passant='fen'), 'white': white, 'black': black, 'clock_ms': cfg['movetime_ms']})
                for ply in range(index, cfg['ply_cap_incomplete']):
                    outcome = board.outcome(claim_draw=True)
                    if outcome:
                        break
                    arm = white if board.turn else black
                    (r, wall) = play_s3(board, arm, cfg['movetime_ms'])
                    emit({'type': 'ply', 'key': key, 'ply': ply, 'fen_before': board.fen(en_passant='fen'), 'arm': arm, 'move': r.move.uci(), 'wall_ms': wall, 'nodes': r.info.get('nodes'), 'depth': r.info.get('depth'), 'score_cp': r.info['score'].relative.score(mate_score=100000) if 'score' in r.info else None})
                    board.push(r.move)
                outcome = board.outcome(claim_draw=True)
                emit({'type': 'game_end', 'key': key, 'winner': None if not outcome or outcome.winner is None else 'white' if outcome.winner else 'black', 'termination': outcome.termination.name if outcome else 'INCOMPLETE_CAP', 'scored': bool(outcome)})
        if a.part in ('sf', 'all'):
            cfg = schedule['stockfish_crosscheck']
            sf = chess.engine.SimpleEngine.popen_uci(a.stockfish, timeout=10)
            sf.configure({'Threads': cfg['stockfish_threads'], 'Hash': cfg['stockfish_hash_mib'], 'UCI_LimitStrength': True, 'UCI_Elo': cfg['stockfish_uci_elo']})
            emit({'type': 'stockfish_provenance', 'sha256': hashlib.sha256(Path(a.stockfish).read_bytes()).hexdigest(), 'threads': cfg['stockfish_threads'], 'hash_mib': cfg['stockfish_hash_mib'], 'uci_elo': cfg['stockfish_uci_elo']})
            for (white, black) in [('product', 'sf'), ('sf', 'product')]:
                key = f'sf:{white}'
                if key in completed:
                    continue
                (board, index) = seek(key, cfg['fen'])
                if not index:
                    emit({'type': 'game_start', 'key': key, 'fen': board.fen(en_passant='fen'), 'white': white, 'black': black, 'litch_ms': cfg['litch_movetime_ms'], 'sf_ms': cfg['stockfish_movetime_ms']})
                for ply in range(index, cfg['ply_cap_incomplete']):
                    outcome = board.outcome(claim_draw=True)
                    if outcome:
                        break
                    arm = white if board.turn else black
                    if arm == 'product':
                        (r, wall) = play_s3(board, arm, cfg['litch_movetime_ms'])
                    else:
                        if deadline and time.monotonic() + cfg['stockfish_movetime_ms'] / 1000 + 15 >= deadline:
                            emit({'type': 'run_paused', 'reason': 'wall_window', 'key': key})
                            raise WindowEnd()
                        t = time.monotonic_ns()
                        r = sf.play(board, chess.engine.Limit(time=cfg['stockfish_movetime_ms'] / 1000), info=chess.engine.INFO_ALL)
                        wall = (time.monotonic_ns() - t) / 1000000.0
                    if r.move is None or r.move not in board.legal_moves:
                        raise ValueError('illegal or missing move')
                    emit({'type': 'ply', 'key': key, 'ply': ply, 'fen_before': board.fen(en_passant='fen'), 'arm': arm, 'move': r.move.uci(), 'wall_ms': wall, 'nodes': r.info.get('nodes'), 'depth': r.info.get('depth'), 'score_cp': r.info['score'].relative.score(mate_score=100000) if 'score' in r.info else None})
                    board.push(r.move)
                outcome = board.outcome(claim_draw=True)
                emit({'type': 'game_end', 'key': key, 'winner': None if not outcome or outcome.winner is None else 'white' if outcome.winner else 'black', 'termination': outcome.termination.name if outcome else 'INCOMPLETE_CAP', 'scored': bool(outcome)})
    except WindowEnd:
        pass
    finally:
        try:
            if sf:
                sf.quit()
        finally:
            try:
                s3.quit()
            finally:
                s3.close()
        receipts = [json.loads(line) for line in Path(a.bridge_receipt).read_text().splitlines()]
        if not receipts or receipts[-1] != {'event': 'completed', 'storage_attempts': 0}:
            raise RuntimeError('bridge did not verify idle and zero storage attempts')
if __name__ == '__main__':
    main()
