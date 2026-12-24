// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:io';

import 'package:litch_mobile/src/cortex/virtual_hardware.dart';

/// Keep the production journey's board options here. Cortex owns the child,
/// temporary working directory, request IDs, pipe failures and shutdown.
class VirtualLitchProcess {
  VirtualLitchProcess._(this._device);

  VirtualLitchProcess.fromProcess(
    Process process, {
    Duration requestTimeout = const Duration(seconds: 15),
    Duration shutdownTimeout = const Duration(seconds: 10),
    Duration terminateTimeout = const Duration(seconds: 1),
  }) : _device = VirtualDeviceProcess.fromProcess(
         process,
         label: 'VirtualLitch',
         requestTimeout: requestTimeout,
         shutdownTimeout: shutdownTimeout,
         terminateTimeout: terminateTimeout,
       );

  final VirtualDeviceProcess _device;

  int get pendingRequestCount => _device.pendingRequestCount;
  Future<int> get exitCode => _device.exitCode;
  Future<Map<String, dynamic>> request(Map<String, Object?> operation) =>
      _device.request(operation);
  Future<void> close() => _device.close();

  static Future<VirtualLitchProcess> start(
    int firstPlayer,
    bool rotate, {
    bool hardwareV3 = false,
    bool liveHistory = false,
    bool secondPlayerCpu = false,
  }) async {
    final executable = Platform.environment['LITCH_VIRTUAL_BRIDGE'];
    if (executable == null) {
      throw StateError('Run python3 tools/virtual_litch/coaching_journey.py');
    }
    return VirtualLitchProcess._(
      await VirtualDeviceProcess.start(
        executable,
        label: 'VirtualLitch',
        arguments: <String>['$firstPlayer', rotate ? '1' : '0', if (hardwareV3) 'v3'],
        environment: {
          'LITCH_VIRTUAL_HISTORY': liveHistory ? '1' : '0',
          'LITCH_CURRENT_GAMES_CPU_FIXTURE': secondPlayerCpu ? '1' : '0',
        },
      ),
    );
  }
}
