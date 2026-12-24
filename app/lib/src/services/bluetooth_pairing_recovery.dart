import 'dart:async';

import 'package:flutter/services.dart';

import '../cortex/bluetooth_recovery.dart';

export '../cortex/bluetooth_recovery.dart';

const iosPairingKeyMissingMarker = 'LITCH_PAIRING_KEY_MISSING:CBErrorDomain:14';

bool isNativePairingKeyMissing(String? message) =>
    message?.split('\n').first == iosPairingKeyMissingMarker;

/// Narrow OS pairing operations. This grants no board/session authority.
final class MethodChannelBluetoothPairingRecovery
    implements BluetoothPairingRecoveryGateway {
  MethodChannelBluetoothPairingRecovery({MethodChannel? channel})
    : _channel =
          channel ??
          const MethodChannel('com.foxieproducts.litch/bluetooth_recovery') {
    _channel.setMethodCallHandler(_handle);
  }

  final MethodChannel _channel;
  final _events = StreamController<BluetoothPairingKeyMissing>.broadcast(
    sync: true,
  );

  final _bondFailures = StreamController<BluetoothPairingBondFailed>.broadcast(
    sync: true,
  );

  @override
  Stream<BluetoothPairingBondFailed> get bondFailures => _bondFailures.stream;

  Future<void> _handle(MethodCall call) async {
    if (call.method == 'pairingBondFailed' && !_bondFailures.isClosed) {
      final arguments = call.arguments;
      if (arguments is! Map || arguments['source'] != 'android_bond_failed') {
        return;
      }
      final id = arguments['deviceId'];
      final generation = arguments['generation'];
      if (id is String &&
          id.isNotEmpty &&
          generation is int &&
          generation >= 0) {
        _bondFailures.add(BluetoothPairingBondFailed(id, generation));
      }
      return;
    }
    if (call.method != 'pairingKeyMissing' || _events.isClosed) return;
    final arguments = call.arguments;
    if (arguments is! Map ||
        (arguments['source'] != 'android_key_missing' &&
            arguments['source'] != 'android_encryption_key_missing')) {
      return;
    }
    final id = arguments['deviceId'];
    final generation = arguments['generation'];
    if (id is String && id.isNotEmpty && generation is int && generation >= 0) {
      _events.add(
        BluetoothPairingKeyMissing(
          id,
          generation,
          encryptionKeyMissing:
              arguments['source'] == 'android_encryption_key_missing',
        ),
      );
    }
  }

  @override
  Stream<BluetoothPairingKeyMissing> get keyMissing => _events.stream;

  Future<T?> _call<T>(String method, [Map<String, Object?>? arguments]) async {
    try {
      return await _channel.invokeMethod<T>(method, arguments);
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  @override
  Future<void> watchDevice(String? deviceId, int generation) async {
    await _call<void>('watchDevice', {
      'deviceId': deviceId,
      'generation': generation,
    });
  }

  @override
  Future<bool> canRepairPairing() async =>
      await _call<bool>('canRepairPairing') == true;

  @override
  Future<BluetoothPairingBondStartResult> startBond(
    String deviceId,
    int generation,
    int attempt,
  ) async {
    final result = await _call<Object?>('startBond', {
      'deviceId': deviceId,
      'generation': generation,
      'attempt': attempt,
    });
    return switch (result) {
      'started' => BluetoothPairingBondStartResult.started,
      'alreadyBonded' => BluetoothPairingBondStartResult.alreadyBonded,
      _ => BluetoothPairingBondStartResult.failed,
    };
  }

  @override
  Future<BluetoothPairingRepairResult> repairPairing(
    String deviceId,
    int generation,
  ) async {
    final reply = await _call<Map>('repairPairing', {
      'deviceId': deviceId,
      'generation': generation,
    });
    return switch (reply?['status']) {
      'removed' => BluetoothPairingRepairResult.removed,
      'cancelled' => BluetoothPairingRepairResult.cancelled,
      'failed' => BluetoothPairingRepairResult.failed,
      _ => BluetoothPairingRepairResult.unsupported,
    };
  }

  @override
  Future<bool> openBluetoothSettings() async =>
      await _call<bool>('openBluetoothSettings') == true;

  @override
  Future<void> dispose() async {
    _channel.setMethodCallHandler(null);
    await _events.close();
    await _bondFailures.close();
  }
}
