#!/usr/bin/env python3
"""Read the private five-second Hint or nine-second CPU experiment on an identified S3."""
import argparse
import json
from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.elo import capture_s3_panel as panel

FIRMWARE = '32f353b201469b1a78906a09d8b589a6ebdc71f1'
ENGINE = '25c87bb57226b13ae3d5e205f980ccbe1eb419f0'
OVERLAY = '5cf024bd420d0fdbd2d1fbdfde6d03c82c55af626378f260347a583f1bd4d634'
POLICY = 'esp32-rust-search-mate-threat-v1'
ORDER = (1, 2, 3, 6, 4, 5)
CLOCKS = (4, 0, 1, 0, 0, 1)
KINDS = ('Unavailable', 'Book', 'ClassicPreliminary', 'ClassicFull', 'DuckCompound', 'Seed')
SOURCES = ('Search', 'Book', 'Seed')
MARKS = ('first', 'completed', 'published', 'consumed')


def read_cutoff(lines):
    result = {}
    for line in lines:
        if not line.startswith('short: '):
            continue
        text = line[7:]
        fields = dict(re.findall(r'(\w+)=([^\s]+)', text))
        fields = {key: int(value) if re.fullmatch(r'-?\d+', value) else value for key, value in fields.items()}
        label = text.partition(' ')[0]
        if label in MARKS:
            kind, source = fields['kind'], fields['source']
            if kind not in range(len(KINDS)) or source not in range(len(SOURCES)):
                raise ValueError('unknown candidate source or root type')
            fields['kind'], fields['source'] = KINDS[kind], SOURCES[source]
            result[label] = fields
        else:
            result.update(fields)
    return result


def mailbox_complete(final, mode):
    if final['active'] or final['quiescent_ms'] is None:
        return False
    # A finite worker can be quiescent one coordinator tick before the selected
    # move reaches its public mailbox. The Hint fixture deliberately cancels.
    return mode == 'hint5' or final['cancel'] or final['final_valid']


def stop_owned(link, case, request):
    if request is None:
        return
    final = panel.read_bench(panel.query(link, 'game bench status'))
    if (final['case'], final['request']) != (case, request) or not final['active']:
        return
    panel.query(link, 'game bench stop')
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        final = panel.read_bench(panel.query(link, 'game bench status'))
        if (final['case'], final['request']) != (case, request):
            raise ValueError('the worker changed owners during cleanup')
        if not final['active'] and final['quiescent_ms'] is not None:
            return
    raise TimeoutError('the diagnostic worker did not acknowledge cancellation')


def validate(mode, case, final, cutoff):
    hint = mode == 'hint5'
    if (cutoff['case'], cutoff['request'], cutoff['started'], cutoff['mode'], cutoff['clock']) != (
            case, final['request'], final['request_ms'], 2 if hint else 3, CLOCKS[case-1]):
        raise ValueError('cutoff has a different position, clock or request')
    if (final['pie_core0'] != 'ready' or not final['final_nodes_valid'] or not final['worker_stack_valid']
            or final['search_policy'] != POLICY or final['evaluation_backend'] != 'nnue'
            or final['cpu_policy'] != 'classic-quick-v2-60s' or final.get('stack_limited_nodes', -1) < 0):
        raise ValueError('worker qualification or final telemetry missing')
    if final['profiles']['requested']['time_ceiling_ms'] != (90000 if hint else 9000):
        raise ValueError('unexpected requested search ceiling')
    if hint:
        if (not 0 < cutoff['before_nodes'] <= final['final_nodes'] or not 0 < cutoff['before_ms'] <= 5000
                or not all(cutoff[key]['score_valid'] and 0 <= cutoff[key]['age_ms'] <= 5000
                           for key in MARKS)):
            raise ValueError('missing scored Hint at the board-clock boundary')
        if cutoff['after_ms']:
            if cutoff['after_ms'] <= 5000 or not 0 <= cutoff['after_nodes'] - cutoff['before_nodes'] <= 64:
                raise ValueError('invalid raw node bracket')
        elif (final['state'] != 'done' or final['stop'] != 'exhausted' or final['final_ms'] > 5000
              or cutoff['before_nodes'] != final['final_nodes']):
            raise ValueError('missing proof that search naturally ended before the sample')
    elif (final['state'] != 'done' or not final['score_valid'] or not final['final_valid']
          or cutoff['played_move'] != final['final_compute_move']):
        raise ValueError('finite Level 11 move and its scored result differ')


def one_request(link, case, mode, board, idle_timeout, minimum_stack):
    deadline = time.monotonic() + idle_timeout
    while time.monotonic() < deadline:
        if panel.identity(link) != board:
            raise ValueError('S3 image or boot changed')
        before = panel.game_fingerprint(link)
        answer = panel.query(link, f'game bench {mode} {case}')
        if 'short: started compute-only' not in answer:
            if 'short: rejected' not in answer:
                raise ValueError('unrecognized private fixture command')
            time.sleep(1)
            continue
        request = None
        work_deadline = time.monotonic() + 20
        while time.monotonic() < work_deadline:
            final = panel.read_bench(panel.query(link, 'game bench status'))
            if ((final['case'], final['level']) != (case, 11) or request not in (None, final['request'])
                    or final.get('name') != panel.HISTORICAL_ROOTS[case-1]):
                raise ValueError('another position or request owns the worker')
            request = final['request']
            if not final['worker_stack_valid'] or final['worker_stack_free'] < minimum_stack:
                stop_owned(link, case, request)
                raise ValueError('short-study development worker stack reserve reached')
            if mailbox_complete(final, mode):
                cutoff = read_cutoff(panel.query(link, 'game bench shortstatus'))
                if not cutoff.get('busy'):
                    break
            time.sleep(0.12)
        else:
            stop_owned(link, case, request)
            raise TimeoutError('private search did not retire within its bounded window')
        after = panel.game_fingerprint(link)
        if panel.identity(link) != board:
            raise ValueError('S3 reset during the measurement')
        if final['cancel']:
            continue
        if before != after:
            raise ValueError('saved game or settings changed during an uninterrupted fixture')
        validate(mode, case, final, cutoff)
        return {'case': case, 'boot': board[1], 'game_before': before,
                'game_after': after, 'cutoff': cutoff, 'final': final}
    raise TimeoutError('no uninterrupted idle window on the board')


def save(path, record):
    with tempfile.NamedTemporaryFile(mode='w', dir=path.parent, delete=False) as stream:
        temp = Path(stream.name)
        try:
            json.dump(record, stream, indent=2)
            stream.write('\n')
        except BaseException:
            temp.unlink(missing_ok=True)
            raise
    try:
        temp.replace(path)
    finally:
        temp.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('hint5', 'cpu9'))
    parser.add_argument('--port', required=True)
    parser.add_argument('--device', required=True, help='USB serial of the designated development board')
    parser.add_argument('--firmware', type=Path, required=True, help='exact HIL app binary already installed')
    parser.add_argument('--uci', type=Path, required=True, help='corresponding cold Hint or finite CPU host binary')
    parser.add_argument('--output', type=Path, required=True, help='fresh temporary JSON location')
    parser.add_argument('--resume', action='store_true', help='continue the same image, request mode and board boot')
    parser.add_argument('--idle-timeout', type=float, default=180)
    parser.add_argument('--minimum-stack-free-bytes', type=int, default=1536)
    args = parser.parse_args()
    if args.idle_timeout <= 0 or args.minimum_stack_free_bytes <= 0:
        parser.error('idle wait and worker stack threshold must be positive')
    image = panel.inspect_firmware_image(args.firmware)
    if image.chip_id != 9 or panel.file_sha(Path(__file__).with_name('probe.patch')) != OVERLAY:
        parser.error('this study requires the S3 test image and the measured overlay')
    device = panel.normalize_usb_serial(args.device)
    record = {'schema': 'litch.s3-short.v1', 'firmware': FIRMWARE, 'engine': ENGINE,
              'hardware': 'ESP32-S3 ' + device, 'search_policy': POLICY, 'cpu_pointer': 'classic-quick-v2-60s',
              'kernel': 's3-pie', 'mode': args.mode, 'request_boundary_ms': 5000 if args.mode=='hint5' else 9000,
              'source_image': {'file': str(args.firmware), 'image_sha256': image.image_sha256,
                               'sha256': image.sha256, 'size_bytes': image.size_bytes},
              'instrumentation_sha256': OVERLAY, 'host_sha256': panel.file_sha(args.uci),
              'seed': 1 if args.mode=='hint5' else 5, 'cold': True, 'book_prefix': 'absent',
              'real_game_input': False, 'rows': [], 'verified': False}
    with panel.open_console(args.port, device) as link:
        board = panel.identity(link)
        if board[0] != image.image_sha256:
            raise ValueError('running S3 image differs from the supplied HIL binary')
        if args.resume:
            previous = json.loads(args.output.read_text())
            if any(previous.get(key) != value for key, value in record.items() if key not in ('rows', 'verified')):
                raise ValueError('checkpoint metadata differs from the requested capture')
            seen = set()
            for row in previous['rows']:
                case = row['case']
                if case in seen or case not in ORDER or row['boot'] != board[1] or row['game_before'] != row['game_after']:
                    raise ValueError('checkpoint has a duplicate, foreign or interrupted row')
                validate(args.mode, case, row['final'], row['cutoff'])
                seen.add(case)
            record = previous
        else:
            seen = set()
            with args.output.open('x') as stream:
                json.dump(record, stream)
        for case in ORDER:
            if case in seen:
                continue
            row = one_request(link, case, args.mode, board, args.idle_timeout, args.minimum_stack_free_bytes)
            record['rows'].append(row)
            save(args.output, record)
            print(f'case {case} completed, {row["final"]["final_nodes"]} final nodes', flush=True)
    record['verified'] = True
    save(args.output, record)


if __name__ == '__main__':
    main()
