#!/usr/bin/env python3
"""Run the production S3 sleep path with recording SDK hardware boundaries."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.dev.tests.sdk_test_inputs import arduinojson_include, idf_include_paths, pinned_idf_path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--idf-path', type=Path)
    parser.add_argument('--json-include', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    try:
        idf_root = pinned_idf_path(root, args.idf_path)
        include_paths = idf_include_paths(idf_root)
        json_include = arduinojson_include(root, args.json_include)
    except ValueError as error:
        parser.error(str(error))
    fixture = root / 'tools/dev/tests/sleep_sdk_wake'
    with tempfile.TemporaryDirectory(prefix='litch-sleep-sdk-') as temporary:
        build = Path(temporary)
        # These are SDK hardware boundaries, not copied SDK implementations.
        for name in ('Arduino.h', 'Wire.h', 'esp_attr.h',
                     'esp_system.h', 'esp_err.h', 'esp_assert.h', 'tusb.h',
                     'driver/gpio.h', 'driver/rtc_io.h',
                     'hal/touch_sensor_types.h', 'soc/gpio_periph.h'):
            header = build / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text('#include "' + str(fixture / 'sdk_boundary.hpp') + '"\n')
        executable = build / 'sleep-wake'
        sources = [fixture / 'fixture.cpp', root / 'lib/foxie_embedded/src/millis.cpp',
                   root / 'lib/foxie_embedded/src/settings_store.cpp',
                   root / 'lib/foxie_embedded/src/settings_store_internal.cpp',
                   root / 'lib/foxie_embedded/src/logger.cpp',
                   root / 'src/support_runtime_stats.cpp']
        dead_strip = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
        subprocess.run(['c++', '-std=c++17', '-Wno-c99-designator', '-Wno-c++11-narrowing',
                        '-ffunction-sections', '-fdata-sections', dead_strip,
                        '-I' + str(build), '-I' + str(fixture),
                        *[flag for path in include_paths for flag in ('-I', str(path))],
                        '-I' + str(root / 'include'),
                        '-I' + str(root / 'lib/foxie_embedded/include'),
                        '-I' + str(json_include), *map(str, sources),
                        '-o', str(executable)], check=True)
        return subprocess.run([str(executable)], check=False).returncode


if __name__ == '__main__':
    raise SystemExit(main())
