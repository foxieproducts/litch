#!/usr/bin/env python3
"""Prepare a disposable paired-engine S3 diagnostic from exact pinned checkouts."""
import argparse
import shutil
import subprocess
from pathlib import Path

HISTORICAL_PINS = {
    'firmware': '945f90dd2fa673a4e3337d355dfc0ce81942c487',
    'engine': '25c87bb57226b13ae3d5e205f980ccbe1eb419f0',
    'upstream': '86d351b5ce89d990fbda38f4ac86dda63473ddb5',
}

CURRENT_PINS = {
    'firmware': '242b7744892343fa9757b022c9fe6f54b1e0c63a',
    'engine': '370570d8d44170af8cd27925c209f3df967f64d3',
    'upstream': '86d351b5ce89d990fbda38f4ac86dda63473ddb5',
}

def check(path, pin, label):
    actual = subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()
    if actual != pin:
        raise SystemExit(f'{label}: expected {pin}, got {actual}')
    dirty = subprocess.check_output(['git', '-C', str(path), 'status', '--porcelain', '--untracked-files=no'], text=True)
    if dirty:
        raise SystemExit(f'{label} has tracked changes; use a clean pinned checkout')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--profile', choices=('historical', 'current', 'stock'), default='historical')
    parser.add_argument('--firmware', required=True, type=Path)
    parser.add_argument('--upstream', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    fw, upstream, out = (p.expanduser().resolve() for p in (args.firmware, args.upstream, args.out))
    pins = CURRENT_PINS if args.profile in ('current', 'stock') else HISTORICAL_PINS
    check(fw, pins['firmware'], 'firmware')
    check(fw / 'lib/litch-max', pins['engine'], 'engine')
    check(upstream, pins['upstream'], 'upstream')
    if out.exists():
        raise SystemExit(f'output already exists: {out}')
    package = Path(__file__).resolve().parent
    shutil.copytree(package / 'template', out)
    if args.profile in ('current', 'stock'):
        overlay = package / 'current/overlay.patch'
        subprocess.run(['git', 'apply', '--check', str(overlay)], cwd=out, check=True)
        subprocess.run(['git', 'apply', str(overlay)], cwd=out, check=True)
    if args.profile == 'stock':
        overlay = package / 'stock/overlay.patch'
        subprocess.run(['git', 'apply', '--check', str(overlay)], cwd=out, check=True)
        subprocess.run(['git', 'apply', str(overlay)], cwd=out, check=True)
        shutil.copytree(package / 'stock/native', out / 'stock-uci')
    for name in ('boards', 'tools', 'variants'):
        (out / 'app' / name).symlink_to(fw / name, target_is_directory=True)
    (out / 'app/src/board_cases.cpp').symlink_to(fw / 'src/engine_benchmark.cpp')
    (out / 'app/lib').mkdir()
    (out / 'app/lib/litch-max').symlink_to(fw / 'lib/litch-max', target_is_directory=True)
    (out / 'upstream').symlink_to(upstream, target_is_directory=True)
    print(f'Prepared {out}; pinned source verified. Build instructions: README.md beside prepare.py.')

if __name__ == '__main__':
    main()
