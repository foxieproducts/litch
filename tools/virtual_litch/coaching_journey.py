#!/usr/bin/env python3
"""Build the production VirtualLitch bridge and run the real iOS Home journey."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--skip-build', action='store_true')
    parser.add_argument('--build-only', action='store_true',
                        help='Build only the native bridge; do not invoke Flutter')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    output = (args.output or root / 'build' / 'virtual-litch-coaching').resolve()
    build = output / 'build'
    evidence = output / 'evidence'
    evidence.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env.setdefault("CMAKE_BUILD_PARALLEL_LEVEL", "2")
    nice = ['nice', '-n', '15']
    if not args.build_only and not (root / 'app' / '.dart_tool' / 'package_config.json').is_file():
        subprocess.run([*nice, 'flutter', 'pub', 'get'],
                       cwd=root / 'app', env=env, check=True)
    if not args.skip_build:
        subprocess.run([*nice, sys.executable, 'tools/native/run.py', '-f',
                        'test_virtual_litch_app_bridge_manual',
                        '--build-dir', str(build), '--build-only'], cwd=root, env=env, check=True)
    program = build / 'bin/test_virtual_litch_app_bridge_manual'
    if not program.is_file():
        parser.error(f'Bridge executable missing: {program}')
    if args.build_only:
        print(program)
        return
    # Widget tests need the platform font explicitly; iOS otherwise falls back
    # to Ahem even when the common review helper loads Roboto.
    cupertino_font = Path('/System/Library/Fonts/SFNS.ttf')
    if cupertino_font.is_file():
        env.setdefault('LITCH_HEALTH_CUPERTINO_FONT', str(cupertino_font))
    if not env.get('LITCH_HEALTH_CUPERTINO_FONT'):
        parser.error('Readable iOS captures require LITCH_HEALTH_CUPERTINO_FONT '
                     'pointing to an available system font')
    env.update(LITCH_VIRTUAL_BRIDGE=str(program),
               LITCH_VIRTUAL_EVIDENCE=str(evidence),
               LITCH_HEALTH_CAPTURE_DIR=str(evidence))
    subprocess.run([*nice, 'flutter', 'test', '--no-pub', '--concurrency=1',
                    'test/virtual_litch_bridge_failure_test.dart',
                    'test/virtual_litch_coaching_journey_test.dart',
                    'test/virtual_litch_clock_setup_journey_test.dart',
                    'test/virtual_litch_bootstrap_journey_test.dart',
                    '--reporter', 'expanded'], cwd=root / 'app', env=env, check=True)


if __name__ == '__main__':
    main()
