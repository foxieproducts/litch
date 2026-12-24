// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';

/// Native evidence of missing keys, rather than a generic connection failure.
final class BluetoothPairingKeyMissing {
  const BluetoothPairingKeyMissing(
    this.deviceId,
    this.generation, {
    this.encryptionKeyMissing = false,
  });
  final String deviceId;
  final int generation;
  final bool encryptionKeyMissing;
}

/// A native bond attempt ended without a bond. This does not identify its cause.
final class BluetoothPairingBondFailed {
  const BluetoothPairingBondFailed(this.deviceId, this.generation);
  final String deviceId;
  final int generation;
}

enum BluetoothPairingRecoveryReason {
  keyMissing,
  ownerVerificationFailed,
  freshBondFailed,
  savedEncryptionKeyMissing,
}

enum BluetoothPairingRepairResult { removed, unsupported, cancelled, failed }

enum BluetoothPairingBondStartResult { started, alreadyBonded, failed }

enum BluetoothPairingRecoveryStage { checking, ready, repairing, reconnecting }

final class BluetoothPairingRecoveryState {
  const BluetoothPairingRecoveryState({
    required this.deviceId,
    this.reason = BluetoothPairingRecoveryReason.keyMissing,
    this.canRepair = false,
    this.stage = BluetoothPairingRecoveryStage.checking,
    this.failed = false,
  });

  final String deviceId;
  final BluetoothPairingRecoveryReason reason;
  final bool canRepair;
  final BluetoothPairingRecoveryStage stage;
  final bool failed;
  bool get busy => stage != BluetoothPairingRecoveryStage.ready;

  BluetoothPairingRecoveryState copyWith({
    bool? canRepair,
    BluetoothPairingRecoveryStage? stage,
    bool? failed,
  }) => BluetoothPairingRecoveryState(
    deviceId: deviceId,
    reason: reason,
    canRepair: canRepair ?? this.canRepair,
    stage: stage ?? this.stage,
    failed: failed ?? this.failed,
  );
}

abstract interface class BluetoothPairingRecoveryGateway {
  Stream<BluetoothPairingKeyMissing> get keyMissing;
  Stream<BluetoothPairingBondFailed> get bondFailures;
  Future<void> watchDevice(String? deviceId, int generation);
  Future<bool> canRepairPairing();
  Future<BluetoothPairingBondStartResult> startBond(
    String deviceId,
    int generation,
    int attempt,
  );
  Future<BluetoothPairingRepairResult> repairPairing(
    String deviceId,
    int generation,
  );
  Future<bool> openBluetoothSettings();
  Future<void> dispose();
}

/// Virtual peers do not have an OS bond database.
final class UnavailableBluetoothPairingRecovery
    implements BluetoothPairingRecoveryGateway {
  const UnavailableBluetoothPairingRecovery();
  @override
  Stream<BluetoothPairingKeyMissing> get keyMissing => const Stream.empty();
  @override
  Stream<BluetoothPairingBondFailed> get bondFailures => const Stream.empty();
  @override
  Future<void> watchDevice(String? deviceId, int generation) async {}
  @override
  Future<bool> canRepairPairing() async => false;
  @override
  Future<BluetoothPairingBondStartResult> startBond(
    String deviceId,
    int generation,
    int attempt,
  ) async => BluetoothPairingBondStartResult.failed;
  @override
  Future<BluetoothPairingRepairResult> repairPairing(
    String deviceId,
    int generation,
  ) async => BluetoothPairingRepairResult.unsupported;
  @override
  Future<bool> openBluetoothSettings() async => false;
  @override
  Future<void> dispose() async {}
}

/// Native key and bond events belong to a particular generation and peer.
/// OS callbacks may arrive after a replacement link has been established.
final class BluetoothBondWatch {
  BluetoothBondWatch(
    this._gateway, {
    required int Function() currentGeneration,
    required void Function(
      String deviceId,
      BluetoothPairingRecoveryReason reason,
    )
    onMissing,
    required void Function(int generation) onFailure,
  }) {
    if (_gateway is UnavailableBluetoothPairingRecovery) return;
    _missing = _gateway.keyMissing.listen((event) {
      if (_matches(event.deviceId, event.generation, currentGeneration())) {
        onMissing(
          _deviceId!,
          event.encryptionKeyMissing
              ? BluetoothPairingRecoveryReason.savedEncryptionKeyMissing
              : BluetoothPairingRecoveryReason.keyMissing,
        );
      }
    });
    _failed = _gateway.bondFailures.listen((event) {
      if (_matches(event.deviceId, event.generation, currentGeneration())) {
        onFailure(event.generation);
      }
    });
  }

  final BluetoothPairingRecoveryGateway _gateway;
  StreamSubscription<BluetoothPairingKeyMissing>? _missing;
  StreamSubscription<BluetoothPairingBondFailed>? _failed;
  String? _deviceId;
  int _generation = 0;
  bool _disposed = false;

  bool _matches(String id, int generation, int current) =>
      !_disposed &&
      generation == _generation &&
      generation == current &&
      id.toUpperCase() == _deviceId?.toUpperCase();

  Future<void> watch(String? id, int generation) {
    if (_disposed) throw StateError('Bluetooth watch retired.');
    _deviceId = id;
    _generation = generation;
    return _gateway.watchDevice(id, generation);
  }

  Future<void> dispose() async {
    _disposed = true;
    _deviceId = null;
    await _missing?.cancel();
    await _failed?.cancel();
  }
}
