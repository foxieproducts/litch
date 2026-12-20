#!/usr/bin/env python3
"""Freeze a digest-bound paired S3 schedule before any game is played."""
import argparse
import hashlib
import json
from pathlib import Path
import chess
HERE = Path(__file__).resolve().parent

def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--firmware', type=Path, required=True)
    parser.add_argument('--openings', type=Path, required=True)
    parser.add_argument('--stockfish', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists():
        parser.error('output must be a fresh file')
    openings = json.loads(args.openings.read_text())['openings']
    if len(openings) < 24 or len({item['id'] for item in openings}) != len(openings):
        parser.error('supply at least 24 unique opening IDs')
    for item in openings:
        board = chess.Board(item['fen'])
        if not board.is_valid() or board.outcome(claim_draw=True):
            parser.error(f"invalid or terminal opening {item['id']}")
    fen = '8/5pk1/6p1/8/1P1R4/6P1/5PK1/1r6 w - - 0 35'
    schedule = {'schema': 'rust-s3-direct.v1', 'current_engine': '370570d8d44170af8cd27925c209f3df967f64d3', 'rust_source': '86d351b5ce89d990fbda38f4ac86dda63473ddb5', 'inputs': {'firmware_sha256': sha256(args.firmware), 'openings_sha256': sha256(args.openings), 'bridge_sha256': sha256(HERE / 'uci_s3.py'), 'session_sha256': sha256(HERE.parent / 'uci_session.py'), 'runner_sha256': sha256(HERE / 's3_matches.py'), 'stockfish_sha256': sha256(args.stockfish)}, 'primary_tt': {'rust_entries': 426, 'rust_bytes': 5112, 'cpp_entries': 320, 'cpp_bytes': 5120}, 'controls': {'fen_ids': [item['id'] for item in openings[:3]], 'arms': ['rust', 'product'], 'movetime_ms': 60000}, 'short_games': {'opening_ids': [item['id'] for item in openings[:2]], 'color_reversed': True, 'movetime_ms': 1000, 'ply_cap_incomplete': 200}, 'long_games': {'fen': fen, 'color_reversed': True, 'movetime_ms': 60000, 'ply_cap_incomplete': 160, 'resume_at_each_completed_ply': True}, 'stockfish_crosscheck': {'fen': fen, 'color_reversed': True, 'litch_movetime_ms': 60000, 'stockfish_movetime_ms': 1000, 'stockfish_threads': 1, 'stockfish_hash_mib': 64, 'stockfish_uci_elo': 2600, 'ply_cap_incomplete': 12}, 'adjudication': 'python-chess terminal rules and claimable repetition/50; cap is unfinished and unscored', 'scope': 'imported-position L11 compute profile; no book/ramp or prior search history'}
    args.output.write_text(json.dumps(schedule, sort_keys=True, separators=(',', ':')) + '\n')
    print(sha256(args.output))
if __name__ == '__main__':
    main()
