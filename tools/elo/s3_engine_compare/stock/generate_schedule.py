#!/usr/bin/env python3
"""Freeze a stock or near-byte-match physical schedule before collecting results."""
import argparse
import hashlib
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
ENDGAME = '8/5pk1/6p1/8/1P1R4/6P1/5PK1/1r6 w - - 0 35'


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('firmware', 'manifest', 'openings', 'output'):
        parser.add_argument('--' + name, required=True, type=Path)
    parser.add_argument('--rust-tt', required=True, type=int, choices=(426, 1365))
    args = parser.parse_args()
    openings = json.loads(args.openings.read_text())['openings']
    if len(openings) < 5:
        raise ValueError('at least five frozen openings required')
    games = []
    def add(key, white, black, clocks, cap, *, fen=None, moves=None):
        entry = {'key': key, 'white': white, 'black': black, 'clock_ms': clocks,
                 'rust_tt': args.rust_tt, 'ply_cap': cap}
        if fen:
            entry['initial_fen'] = fen
        if moves:
            entry['opening_moves'] = moves.split()
        games.append(entry)
    for rust_ms in (60000, 48000, 40000):
        clocks = {'rust': rust_ms, 'product': 60000}
        for white, black in (('rust', 'product'), ('product', 'rust')):
            add(f'endgame:{rust_ms}:{white}', white, black, clocks, 200, fen=ENDGAME)
        for root in openings[:3]:
            for arm in ('rust', 'product'):
                other = 'product' if arm == 'rust' else 'rust'
                add(f'control:{rust_ms}:{root["id"]}:{arm}', arm, other, clocks, 1,
                    moves=root['moves'])
    for root in openings[3:5]:
        for white, black in (('rust', 'product'), ('product', 'rust')):
            add(f'short:{root["id"]}:{white}', white, black,
                {'rust': 1000, 'product': 1000}, 200, moves=root['moves'])
    spec = {'description': 'Two separate TT profiles; one profile per process. One-ply controls are unscored.',
            'inputs': {'firmware': sha(args.firmware), 'manifest': sha(args.manifest),
                       'bridge': sha(HERE / 'uci_s3.py'),
                       'session': sha(HERE.parent / 'uci_session.py'), 'runner': sha(HERE / 'matches.py')},
            'openings_sha256': sha(args.openings), 'games': games}
    with args.output.open('x') as stream:
        json.dump(spec, stream, indent=2)
        stream.write('\n')
    print(f'{len(games)} scheduled games/controls; sha256={sha(args.output)}')


if __name__ == '__main__':
    main()
