#!/usr/bin/env python3
"""Compile the exact SDK software owners with controlled hardware boundaries."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

if __package__ in (None, ""):
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.tests.sdk_test_inputs import (
    arduinojson_include,
    idf_include_paths,
    pinned_idf_path,
    pinned_tinyusb_path,
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--idf-path', type=Path)
    parser.add_argument('--tinyusb-root', type=Path)
    parser.add_argument('--json-include', type=Path)
    parser.add_argument('--baseline-root', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    fixture = root / 'tools/dev/tests/usb_sdk_recovery'
    manifest = json.loads((fixture / 'manifest.json').read_text(encoding='utf-8'))
    try:
        idf_root = pinned_idf_path(root, args.idf_path)
        idf_includes = idf_include_paths(idf_root)
        tinyusb_root = pinned_tinyusb_path(root, args.tinyusb_root)
        json_include = arduinojson_include(root, args.json_include)
    except ValueError as error:
        parser.error(str(error))
    source_root = (args.baseline_root or root).resolve()
    with tempfile.TemporaryDirectory(prefix='litch-usb-sdk-') as temporary:
        build = Path(temporary)
        tinyusb = manifest['current']
        core = tinyusb_root / 'src/device/usbd.c'
        observed_core_hash = hashlib.sha256(core.read_bytes()).hexdigest()
        if observed_core_hash == tinyusb['patched_device_core_sha256']:
            device_core = core
        elif observed_core_hash == tinyusb['unpatched_device_core_sha256']:
            overlay = build / 'patched-tinyusb'
            device_core = overlay / 'src/device/usbd.c'
            device_core.parent.mkdir(parents=True)
            device_core.write_bytes(core.read_bytes())
            patch = root / tinyusb['patch']
            subprocess.run(['git', 'apply', str(patch)], cwd=overlay, check=True)
            if hashlib.sha256(device_core.read_bytes()).hexdigest() != tinyusb['patched_device_core_sha256']:
                parser.error('Litch TinyUSB reset/SETUP patch produced an unexpected device core')
        else:
            parser.error(f'unrecognized pinned TinyUSB device core: {core} (sha256={observed_core_hash})')
        source_files = []
        for relative, expected in tinyusb['sources'].items():
            path = tinyusb_root / relative
            checked_path = device_core if relative == 'src/device/usbd.c' else path
            actual = hashlib.sha256(checked_path.read_bytes()).hexdigest() if checked_path.is_file() else None
            expected_hash = tinyusb['patched_device_core_sha256'] if relative == 'src/device/usbd.c' else expected
            if actual != expected_hash:
                parser.error(f'pinned TinyUSB source missing or changed: {checked_path}')
            source_files.append(checked_path)
        tinyusb_include = tinyusb_root / 'src'
        includes = ['-I' + str(p) for p in (
            fixture, tinyusb_include, tinyusb_include / 'device', tinyusb_include / 'common',
            tinyusb_include / 'class/cdc', tinyusb_include / 'osal', json_include, *idf_includes,
        )]
        objects = []
        for source in source_files:
            obj = build / (source.name + '.o')
            flags = ['-Ddcd_event_handler=__real_dcd_event_handler'] if source.name == 'usbd.c' else []
            subprocess.run(['cc', '-std=c11', *flags, *includes, '-c', str(source), '-o', str(obj)], check=True)
            objects.append(str(obj))
        defines = ['-D'+name+'="'+str(source_root/'src'/file)+'"' for name,file in [
            ('LITCH_USB_RECOVERY_SOURCE','native_usb_reset_recovery.cpp'),
            ('LITCH_USB_IRQ_SOURCE','usb_irq_probe.cpp'),
            ('LITCH_USB_EVENT_SOURCE','usb_boot_probe.cpp')]]
        if args.baseline_root:
            defines.append('-DLITCH_USB_OLD_SOURCE=1')
        executable = build / 'recovery'
        subprocess.run(['c++', '-std=c++17', '-Wno-c++11-narrowing', *defines, *includes,
                        '-I'+str(root/'include'), '-I'+str(root/'test/include'),
                        '-I'+str(root/'lib/foxie_embedded/include'),
                        str(fixture/'fixture.cpp'), str(root/'lib/foxie_embedded/src/millis.cpp'),
                        *objects, '-o', str(executable)], check=True)
        result = subprocess.run([str(executable)], text=True, capture_output=True)
        print(result.stdout + result.stderr, end='')
        if args.output:
            args.output.write_text(result.stdout + result.stderr)
        return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
