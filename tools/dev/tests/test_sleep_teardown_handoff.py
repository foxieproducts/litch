#!/usr/bin/env python3
"""Compile actual S3 sleep owners; native shutdown refusal and SDK hardware are leaves."""
import argparse
from pathlib import Path
import subprocess
import sys
import os
import unittest
import tempfile
from tools.dev.tests.sdk_test_inputs import arduinojson_include, idf_include_paths, pinned_idf_path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--idf-path', type=Path)
    parser.add_argument('--json-include', type=Path)
    args = parser.parse_args()
    root = Path(os.environ.get('LITCH_SLEEP_TEST_ROOT', str(Path(__file__).resolve().parents[3])))
    fixture = Path(__file__).resolve().parent / 'sleep_teardown'
    try:
        idf_root = pinned_idf_path(root, args.idf_path)
        include_paths = idf_include_paths(idf_root)
        json_include = arduinojson_include(root, args.json_include)
    except ValueError as error:
        parser.error(str(error))
    with tempfile.TemporaryDirectory(prefix='litch-sleep-teardown-') as temporary:
        build = Path(temporary)
        # These are SDK hardware boundaries, not copied SDK implementations.
        for name in ('Arduino.h', 'Wire.h', 'esp_attr.h',
                     'esp_system.h', 'esp_err.h', 'esp_assert.h', 'tusb.h',
                     'esp_task_wdt.h', 'freertos/FreeRTOS.h', 'freertos/task.h', 'sdkconfig.h',
                     'foxie_embedded/console.hpp',
                     'driver/gpio.h', 'driver/rtc_io.h',
                     'hal/touch_sensor_types.h', 'soc/gpio_periph.h'):
            header = build / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text('#include "' + str(fixture / 'sdk_boundary.hpp') + '"\n')
        def function(path, signature):
            source = path.read_text()
            start = source.index(signature)
            end = source.index("{", start) + 1
            depth = 1
            while depth:
                if source[end] == "{": depth += 1
                elif source[end] == "}": depth -= 1
                end += 1
            return source[start:end]
        runtime = (root / 'src/ble_service_runtime.cpp').read_text()
        stop_type = 'bool' if 'bool BleService::Stop()' in runtime else 'void'
        (build / 'ble_stop.inc').write_text(function(root / 'src/ble_service_runtime.cpp', stop_type + ' BleService::Stop()'))
        adapter_source = (root / 'src/firmware_app_boot_services.cpp').read_text()
        adapter_type = 'bool' if 'bool StopBleBeforeSleep(' in adapter_source else 'void'
        (build / 'sleep_adapter.inc').write_text(function(root / 'src/firmware_app_boot_services.cpp', adapter_type + ' StopBleBeforeSleep('))
        (build / 'sleep_request.inc').write_text(function(
            root / 'src/firmware_app_boot_services.cpp',
            'modules::ControlCoordinatorResult RequestControlSleep('))
        loop = (root / 'src/firmware_app_runtime.cpp').read_text()
        suppression_start = loop.index('    const bool sleepSuppressed =')
        suppression_end = loop.index('\n\n    runtime::NoteProgress', suppression_start)
        (build / 'sleep_suppression.inc').write_text(loop[suppression_start:suppression_end])
        source_defines = []
        for name in ('sleep_transition', 'sleep_controller', 'p1x_deep_wake', 'sleep_controller_wake',
                     'sleep_controller_hardware', 'sleep_controller_enter_sleep', 'sleep_entry_orchestration'):
            source_defines.append('-DLITCH_SOURCE_' + name.upper() + '="' + str(root / 'src' / (name + '.cpp')) + '"')
        executable = build / 'sleep-wake'
        sources = [fixture / 'fixture.cpp', root / 'lib/foxie_embedded/src/millis.cpp',
                   root / 'lib/foxie_embedded/src/settings_store.cpp',
                   root / 'lib/foxie_embedded/src/settings_store_internal.cpp',
                   root / 'lib/foxie_embedded/src/logger.cpp',
                   root / 'src/progress_watchdog.cpp', root / 'src/runtime_health.cpp',
                   root / 'src/support_runtime_stats.cpp']
        dead_strip = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
        subprocess.run(['c++', '-std=c++17', '-Wno-c99-designator', '-Wno-c++11-narrowing',
                        '-ffunction-sections', '-fdata-sections', dead_strip,
                        '-I' + str(build), '-I' + str(fixture),
                        *[flag for path in include_paths for flag in ('-I', str(path))],
                        '-I' + str(root / 'include'),
                        '-I' + str(root / 'lib/foxie_embedded/include'),
                        '-I' + str(json_include), *source_defines, *map(str, sources),
                        '-o', str(executable)], check=True)
        result = subprocess.run([str(executable)], check=False)
        if result.returncode:
            return result.returncode
        return 0


class SleepTeardownHandoffTest(unittest.TestCase):
    def test_native_stop_refusal_prevents_sdk_entry_and_uses_restart_recovery(self):
        saved = sys.argv
        try:
            sys.argv = [saved[0]]
            self.assertEqual(main(), 0)
        finally:
            sys.argv = saved


if __name__ == '__main__':
    raise SystemExit(main())
