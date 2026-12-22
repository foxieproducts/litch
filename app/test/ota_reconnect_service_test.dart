import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/foundation.dart'
    show debugPrint, debugDefaultTargetPlatformOverride, TargetPlatform;
import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:shared_preferences/shared_preferences.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:litch_mobile/src/services/connection_ota_codec.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/app_trace_recorder.dart';
import 'package:litch_mobile/src/models/firmware_manifest.dart';
import 'package:litch_mobile/src/models/support_diagnostics.dart';
import 'package:litch_mobile/src/services/firmware_status_text.dart';
import 'package:litch_mobile/src/services/ota/litch_firmware_uploader.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics.dart';
import 'package:litch_mobile/src/services/ota/ota_post_reboot_verifier.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics_store.dart';

import 'package:litch_mobile/src/services/ota/pending_ota_target_store.dart';

import 'support/memory_ota_target_store.dart';
import 'support/owner_pairing_board.dart';
import 'support/reboot_reply_ble.dart';
import 'support/firmware_test_fixture.dart';

class _HeldStore extends MemoryOtaTargetStore {
  final entered = Completer<void>();
  final release = Completer<void>();
  bool fail = false;

  @override
  Future<void> save(OtaVerificationTarget value) async {
    entered.complete();
    await release.future;
    if (fail) throw const FileSystemException('injected durable write failure');
    await super.save(value);
  }
}

class _Journey {
  _Journey(
    this.ble,
    this.service,
    this.directory,
    this.file,
    this.manifest,
    this.deviceId,
    this.diagnosticsStore,
  );
  final RebootReplyBle ble;
  final LitchBleService service;
  final Directory directory;
  final File file;
  final FirmwareManifest manifest;
  final String deviceId;
  final OtaUpdateDiagnosticsStore diagnosticsStore;

  static Future<_Journey> create({
    RebootReplyBle? board,
    OtaPendingTargetStore? store,
    Uint8List? firmwareBytes,
    AppTraceSink? trace,
    String deviceId = 'board-1',
  }) async {
    final ble = board ?? (RebootReplyBle()..dropFirstVersionReply = false);
    final directory = await Directory.systemTemp.createTemp('litch-attempt-');
    final diagnosticsStore = OtaUpdateDiagnosticsStore(
      File('${directory.path}/ota-diagnostics.json'),
    );
    final service = LitchBleService(
      ble: ble,
      pendingOtaStore: store ?? MemoryOtaTargetStore(),
      updateDiagnosticsStore: diagnosticsStore,
      appTrace: trace,
    );
    final bytes = firmwareBytes ?? makeEsp32s3Firmware();
    final manifest = makeFirmwareManifest(bytes, version: '0.8');
    ble.runningDigest = manifest.artifact.imageSha256;
    final file = await File(
      '${directory.path}/firmware.bin',
    ).writeAsBytes(bytes);
    await connectBoard(service, ble, deviceId: deviceId);
    return _Journey(
      ble,
      service,
      directory,
      file,
      manifest,
      deviceId,
      diagnosticsStore,
    );
  }

  Future<OtaUploadResult> upload() => service.uploadFirmwareFile(
    deviceId: deviceId,
    firmwareFile: file,
    manifest: manifest,
  );

  Future<OtaPostRebootVerification> verify() => service.verifyFirmwareAfterOta(
    deviceId: deviceId,
    uploadConnectionToken:
        service.pendingOtaVerification?.uploadConnectionToken ?? -1,
    expectedVersion: manifest.version,
    expectedImageSha256: manifest.artifact.imageSha256,
  );

  Future<void> reconnect() async {
    await service.disconnect();
    await connectBoard(service, ble, deviceId: deviceId);
  }

  Future<void> dispose() async {
    await disposeBoard(service, ble);
    await directory.delete(recursive: true);
  }
}

OtaVerificationTarget _legacyAliasTarget({OtaAttemptIdentity? attempt}) =>
    OtaVerificationTarget(
      deviceId: 'ios-old-peripheral',
      uploadConnectionToken: -1,
      version: '1.2.3',
      imageSha256: 'a' * 64,
      artifactSha256: 'b' * 64,
      attempt:
          attempt ??
          const OtaAttemptIdentity(
            preBootNonce: '1234567890abcdef',
            attempt: 1,
            sourceSlot: 0,
            sourceSector: 0,
            sourceSequence: 1,
            targetSlot: 1,
            targetSector: 1,
            expectedSequence: 2,
          ),
    );

const _legacyAliasOwner = '0102030405060708090a0b0c0d0e0f10';

void _rememberLegacyAlias({
  String oldId = 'ios-old-peripheral',
  String owner = _legacyAliasOwner,
  List<(String owner, String alias)> additional = const [],
}) {
  final records = <String, Object>{
    owner: {
      'aliases': [oldId],
      'historyStorageKey': owner,
    },
    for (final (identity, alias) in additional)
      identity: {
        'aliases': [alias],
        'historyStorageKey': identity,
      },
  };
  SharedPreferences.setMockInitialValues({
    'owned_litch_boards_v1': jsonEncode(records),
  });
}

class _RetirementTrace implements AppTraceSink {
  final retirements = <Map<String, Object?>>[];

  @override
  void record(String event, {Map<String, Object?> fields = const {}}) {
    if (event == 'ble.connection_session_retired') {
      retirements.add(Map.of(fields));
    }
  }
}

// Hold only image admission replies; the board still receives native writes.
class _HeldImageAdmissionBle extends RebootReplyBle {
  _HeldImageAdmissionBle() {
    beginReply = '{"b":1,"proto":2,"chunk":234,"window":4096,"burst":48}';
  }
  final firstBatch = Completer<void>();
  final secondBatch = Completer<void>();
  final thirdBatch = Completer<void>();
  final finalImage = Completer<void>();
  bool holding = true;
  bool imageStarted = false;
  int lastImageSequence = 0;
  final imageSequences = <int>[];

  @override
  Future<void> sharedWrite(Uint8List value) async {
    final packet = ConnectionSessionCodec.decode(value)!;
    if (packet.kind == ConnectionSessionKind.object &&
        packet.code == ConnectionOtaCodec.dataObjectOpcode) {
      imageStarted = true;
      lastImageSequence = packet.sequence;
      imageSequences.add(packet.sequence);
    }
    await super.sharedWrite(value);
    if (imageWrites == 8 && !firstBatch.isCompleted) firstBatch.complete();
    if (imageWrites == 16 && !secondBatch.isCompleted) secondBatch.complete();
    if (imageWrites == 24 && !thirdBatch.isCompleted) thirdBatch.complete();
    if (imageStarted &&
        received == expectedImageBytes &&
        !finalImage.isCompleted) {
      finalImage.complete();
    }
  }

  @override
  void progress(int token, int sequence) {
    if (holding && imageStarted && token == 3) return;
    super.progress(token, sequence);
  }

  void release() {
    holding = false;
    super.progress(3, lastImageSequence);
  }

  void releaseFirstBatch() => super.progress(3, imageSequences[7]);
}

class _InterruptedImageBle extends RebootReplyBle {
  _InterruptedImageBle(this.failure) {
    beginReply = '{"b":1,"proto":2,"chunk":234,"window":4096,"burst":8}';
    dropFirstVersionReply = false;
  }

  final String failure;
  bool injected = false;

  @override
  Future<void> sharedWrite(Uint8List value) async {
    final packet = ConnectionSessionCodec.decode(value)!;
    if (!injected &&
        failure == 'writer_state' &&
        packet.kind == ConnectionSessionKind.object &&
        packet.code == ConnectionOtaCodec.dataObjectOpcode) {
      injected = true;
      throw StateError('Simulated native writer retirement');
    }
    await super.sharedWrite(value);
    if (!injected &&
        packet.kind == ConnectionSessionKind.object &&
        packet.code == ConnectionOtaCodec.dataObjectOpcode) {
      injected = true;
      if (failure == 'disconnect') {
        connections.last.add(
          const ConnectionStateUpdate(
            deviceId: 'board-1',
            connectionState: DeviceConnectionState.disconnected,
            failure: null,
          ),
        );
      } else {
        emitStatus(jsonEncode({'e': failure}));
      }
    }
  }
}

void main() {
  test('diagnostic verification write drops a stale service fence', () async {
    final directory = await Directory.systemTemp.createTemp(
      'litch-diagnostics-fence-',
    );
    final file = File('${directory.path}/diagnostics.json');
    final store = OtaUpdateDiagnosticsStore(file);
    var ownsLink = true;
    final lease = store.beginVerifiedWorkflow();
    final writing = store.recordVerification(
      lease,
      const OtaPostBootDiagnostics(
        outcome: OtaDiagnosticOutcome.verified,
        elapsedMilliseconds: 10,
      ),
      stillCurrent: () => ownsLink,
    );
    ownsLink = false;
    try {
      expect(await writing, OtaDiagnosticsWriteResult.staleAttempt);
      expect(await file.exists(), isFalse);
    } finally {
      await directory.delete(recursive: true);
    }
  });

  test('firmware retry reconnects only the authorized saved owner', () async {
    const owner = '0102030405060708090a0b0c0d0e0f10';
    SharedPreferences.setMockInitialValues({
      'last_connected_board_id': 'board-1',
      'owned_litch_boards_v1': jsonEncode({
        owner: {
          'aliases': ['board-1'],
          'historyStorageKey': owner,
        },
      }),
    });
    final board = OwnerPairingBoard()
      ..state = 5
      ..flags = 7
      ..dropFirstVersionReply = false;
    final service = LitchBleService(
      ble: board,
      pendingOtaStore: MemoryOtaTargetStore(),
      ownerPairingReadinessTimeout: const Duration(seconds: 1),
    );
    try {
      await connectBoard(service, board);
      expect(await service.ensureProductReady('board-1'), isTrue);
      expect(service.durableBoardIdentity, owner);
      expect(
        await service.prepareFirmwareRetryConnection(
          deviceId: 'board-1',
          ownerIdentity: 'wrong-owner',
          isCurrent: () => true,
        ),
        isFalse,
      );
      expect(
        await service.prepareFirmwareRetryConnection(
          deviceId: 'board-1',
          ownerIdentity: owner,
          isCurrent: () => false,
        ),
        isFalse,
      );
      expect(board.connections, hasLength(1));
      await service.disconnect();
      final historicalTarget = OtaVerificationTarget(
        deviceId: 'board-1',
        uploadConnectionToken: -1,
        version: '0.7',
        imageSha256: 'c' * 64,
        artifactSha256: 'd' * 64,
      );
      await service.rememberPendingOtaVerification(historicalTarget);
      final retry = service.prepareFirmwareRetryConnection(
        deviceId: 'board-1',
        ownerIdentity: owner,
        isCurrent: () => true,
      );
      for (var i = 0; i < 200 && board.connections.length < 2; i++) {
        await Future<void>.delayed(const Duration(milliseconds: 20));
      }
      expect(board.connections, hasLength(2));
      board.connections.last.add(
        const ConnectionStateUpdate(
          deviceId: 'board-1',
          connectionState: DeviceConnectionState.connected,
          failure: null,
        ),
      );
      expect(await retry.timeout(const Duration(seconds: 5)), isTrue);
      expect(service.productReady, isTrue);
      expect(service.durableBoardIdentity, owner);
      expect(service.pendingOtaVerification, same(historicalTarget));
      expect(board.pairingCommands, isEmpty);
    } finally {
      await disposeBoard(service, board);
    }
  });

  for (final needsPhysicalAddPhone in [false, true]) {
    test(
      'pending OTA authorizes unknown iOS ID only after saved owner proof; physical add=${needsPhysicalAddPhone ? 'required' : 'not required'}',
      () async {
        _rememberLegacyAlias();
        final target = _legacyAliasTarget();
        final store = MemoryOtaTargetStore()..target = target;
        final board = OwnerPairingBoard()
          ..state = needsPhysicalAddPhone ? 6 : 5
          ..flags = needsPhysicalAddPhone ? 13 : 7
          ..reason = needsPhysicalAddPhone ? 8 : 0;
        final service = LitchBleService(
          ble: board,
          pendingOtaStore: store,
          ownerPairingReadinessTimeout: const Duration(seconds: 2),
        );
        try {
          var reservedToken = -1;
          final connecting = service.connectForPendingOtaOwnerAlias(
            'ios-new-peripheral',
            isCurrent: () => true,
            onConnectionReserved: (token) => reservedToken = token,
          );
          for (var turn = 0; turn < 100 && board.connections.isEmpty; turn++) {
            await Future<void>.delayed(Duration.zero);
          }
          expect(board.connections, hasLength(1));
          board.connections.single.add(
            const ConnectionStateUpdate(
              deviceId: 'ios-new-peripheral',
              connectionState: DeviceConnectionState.connected,
              failure: null,
            ),
          );
          if (needsPhysicalAddPhone) {
            for (
              var turn = 0;
              turn < 100 && board.pairingCommands.isEmpty;
              turn++
            ) {
              await Future<void>.delayed(Duration.zero);
            }
            expect(board.pairingCommands, hasLength(1));
            expect(service.productReady, isFalse);
            board.setState(5, nextFlags: 7);
          }
          final connected = await connecting.timeout(
            const Duration(seconds: 5),
          );
          expect(
            connected,
            isTrue,
            reason:
                'status=${service.ownerPairingStatus}, identity=${service.durableBoardIdentity}, ready=${service.productReady}, id=${service.connectedId}',
          );
          expect(reservedToken, service.connectionSessionToken);
          expect(service.productReady, isTrue);
          expect(service.durableBoardIdentity, _legacyAliasOwner);
          expect(
            await service.pendingOtaVerificationDeviceIdForCurrentConnection(),
            'ios-new-peripheral',
          );
          expect(store.target, same(target));

          expect(
            await service.clearPendingOtaVerification(
              target,
              verifiedDeviceId: 'ios-new-peripheral',
              verifiedConnectionToken: reservedToken - 1,
            ),
            isFalse,
          );
          expect(store.target, same(target));
          expect(
            await service.clearPendingOtaVerification(
              target,
              verifiedDeviceId: 'ios-new-peripheral',
              verifiedConnectionToken: reservedToken,
            ),
            isTrue,
          );
          expect(store.target, isNull);
        } finally {
          await disposeBoard(service, board);
        }
      },
    );
  }

  test(
    'owner-proven iOS alias completes the real post-reboot verifier',
    () async {
      const oldId = 'ios-old-peripheral';
      const newId = 'ios-new-peripheral';
      _rememberLegacyAlias(oldId: oldId);
      final board = OwnerPairingBoard()
        ..state = 5
        ..flags = 7;
      final store = MemoryOtaTargetStore();
      final journey = await _Journey.create(
        board: board,
        store: store,
        deviceId: oldId,
      );
      final result = journey.service.pendingOtaVerificationResultStream.first
          .timeout(const Duration(seconds: 15));
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        final target = journey.service.pendingOtaVerification!;
        board.activateAcceptedTarget();
        await journey.service.disconnect();
        var connectionToken = -1;
        final aliasConnection = journey.service.connectForPendingOtaOwnerAlias(
          newId,
          isCurrent: () => true,
          onConnectionReserved: (token) => connectionToken = token,
        );
        final connectionIndex = board.connections.length;
        for (
          var turn = 0;
          turn < 100 && board.connections.length == connectionIndex;
          turn++
        ) {
          await Future<void>.delayed(Duration.zero);
        }
        board.connections.last.add(
          const ConnectionStateUpdate(
            deviceId: newId,
            connectionState: DeviceConnectionState.connected,
            failure: null,
          ),
        );
        expect(
          await aliasConnection.timeout(const Duration(seconds: 10)),
          isTrue,
        );
        expect(connectionToken, greaterThan(target.uploadConnectionToken));
        expect(await result, isA<OtaPostRebootVerified>());
        expect(store.target, isNull);
      } finally {
        await journey.dispose();
      }
    },
  );

  test(
    'ready original link retries and finalizes OTA verification once',
    () async {
      final journey = await _Journey.create();
      final results = <OtaPostRebootVerification>[];
      final subscription = journey.service.pendingOtaVerificationResultStream
          .listen(results.add);
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        final target = journey.service.pendingOtaVerification!;
        journey.ble.activateAcceptedTarget();
        await journey.service.disconnect();
        await connectBoard(journey.service, journey.ble);
        expect(
          await journey.service.ensureProductReady(journey.deviceId),
          isTrue,
        );
        final duplicate = journey.service.verifyPendingOtaOnReadyLink();

        for (
          var turn = 0;
          turn < 250 && journey.service.pendingOtaVerification != null;
          turn++
        ) {
          await Future<void>.delayed(const Duration(milliseconds: 20));
        }
        expect(journey.service.pendingOtaVerification, isNull);
        expect(results, hasLength(1));
        expect(results.single, isA<OtaPostRebootVerified>());
        expect(await duplicate, isA<OtaPostRebootVerified>());
        expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
        expect(target.attempt?.isValid, isTrue);
        expect(
          (await journey.diagnosticsStore.load()).lastVerification?.outcome,
          OtaDiagnosticOutcome.verified,
        );
      } finally {
        await subscription.cancel();
        await journey.dispose();
      }
    },
  );

  test('foreground resume retries a ready pending verification once', () async {
    final journey = await _Journey.create();
    final results = <OtaPostRebootVerification>[];
    final subscription = journey.service.pendingOtaVerificationResultStream
        .listen(results.add);
    try {
      expect(await journey.upload(), isA<OtaUploadFinalized>());
      journey.ble.activateAcceptedTarget();
      await journey.service.setAppForegroundActive(false);
      await journey.service.disconnect();
      await connectBoard(journey.service, journey.ble);
      expect(
        await journey.service.ensureProductReady(journey.deviceId),
        isTrue,
      );
      await Future<void>.delayed(const Duration(milliseconds: 50));
      expect(journey.service.pendingOtaVerification, isNotNull);
      expect(results, isEmpty);

      await journey.service.setAppForegroundActive(true);
      for (
        var turn = 0;
        turn < 250 && journey.service.pendingOtaVerification != null;
        turn++
      ) {
        await Future<void>.delayed(const Duration(milliseconds: 20));
      }
      expect(journey.service.pendingOtaVerification, isNull);
      expect(results, hasLength(1));
      expect(results.single, isA<OtaPostRebootVerified>());
    } finally {
      await subscription.cancel();
      await journey.dispose();
    }
  });

  test(
    'quiet pending alias requires both IDs already saved to one owner',
    () async {
      _rememberLegacyAlias();
      final target = _legacyAliasTarget();
      final store = MemoryOtaTargetStore()..target = target;
      final board = OwnerPairingBoard()
        ..state = 5
        ..flags = 7;
      final service = LitchBleService(
        ble: board,
        pendingOtaStore: store,
        ownerPairingReadinessTimeout: const Duration(seconds: 1),
      );
      try {
        expect(
          await service.connectForPendingOtaKnownOwnerAlias(
            'ios-new-peripheral',
            isCurrent: () => true,
            onConnectionReserved: (_) {},
          ),
          isFalse,
        );
        expect(board.connections, isEmpty);
        expect(board.pairingCommands, isEmpty);
        expect(service.pendingOtaVerification, same(target));
      } finally {
        await disposeBoard(service, board);
      }
    },
  );

  test('quiet pending alias never starts physical Add Phone', () async {
    SharedPreferences.setMockInitialValues({
      'owned_litch_boards_v1': jsonEncode({
        _legacyAliasOwner: {
          'aliases': ['ios-old-peripheral', 'ios-new-peripheral'],
          'historyStorageKey': _legacyAliasOwner,
        },
      }),
    });
    final target = _legacyAliasTarget();
    final store = MemoryOtaTargetStore()..target = target;
    final board = OwnerPairingBoard()
      ..state = 6
      ..flags = 13
      ..reason = 8;
    final service = LitchBleService(
      ble: board,
      pendingOtaStore: store,
      ownerPairingReadinessTimeout: const Duration(seconds: 1),
    );
    try {
      final connecting = service.connectForPendingOtaKnownOwnerAlias(
        'ios-new-peripheral',
        isCurrent: () => true,
        onConnectionReserved: (_) {},
      );
      for (var turn = 0; turn < 100 && board.connections.isEmpty; turn++) {
        await Future<void>.delayed(Duration.zero);
      }
      expect(board.connections, hasLength(1));
      board.connections.single.add(
        const ConnectionStateUpdate(
          deviceId: 'ios-new-peripheral',
          connectionState: DeviceConnectionState.connected,
          failure: null,
        ),
      );
      expect(await connecting.timeout(const Duration(seconds: 5)), isFalse);
      expect(board.pairingCommands, isEmpty);
      expect(store.target, same(target));
      expect(service.productReady, isFalse);
      expect(service.isConnected, isFalse);

      board.state = 5;
      board.flags = 7;
      board.reason = 0;
      final recovered = service.connectForPendingOtaKnownOwnerAlias(
        'ios-new-peripheral',
        isCurrent: () => true,
        onConnectionReserved: (_) {},
      );
      for (var turn = 0; turn < 100 && board.connections.length < 2; turn++) {
        await Future<void>.delayed(Duration.zero);
      }
      expect(board.connections, hasLength(2));
      board.connections.last.add(
        const ConnectionStateUpdate(
          deviceId: 'ios-new-peripheral',
          connectionState: DeviceConnectionState.connected,
          failure: null,
        ),
      );
      expect(await recovered.timeout(const Duration(seconds: 5)), isTrue);
      expect(service.productReady, isTrue);
      expect(board.pairingCommands, isEmpty);
      await service.disconnect();
    } finally {
      await disposeBoard(service, board);
    }
  });

  test(
    'known same-owner alias gets a fresh quiet proof then auto-verifies',
    () async {
      const owner = _legacyAliasOwner;
      SharedPreferences.setMockInitialValues({
        'owned_litch_boards_v1': jsonEncode({
          owner: {
            'aliases': ['ios-old-peripheral', 'ios-new-peripheral'],
            'historyStorageKey': owner,
          },
        }),
      });
      final board = OwnerPairingBoard()
        ..state = 5
        ..flags = 7;
      final store = MemoryOtaTargetStore();
      final journey = await _Journey.create(
        board: board,
        store: store,
        deviceId: 'ios-old-peripheral',
      );
      final results = <OtaPostRebootVerification>[];
      final subscription = journey.service.pendingOtaVerificationResultStream
          .listen(results.add);
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        board.activateAcceptedTarget();
        await journey.service.disconnect();
        final connecting = journey.service.connectForPendingOtaKnownOwnerAlias(
          'ios-new-peripheral',
          isCurrent: () => true,
          onConnectionReserved: (_) {},
        );
        for (var turn = 0; turn < 100 && board.connections.length < 2; turn++) {
          await Future<void>.delayed(Duration.zero);
        }
        expect(board.connections, hasLength(2));
        board.connections.last.add(
          const ConnectionStateUpdate(
            deviceId: 'ios-new-peripheral',
            connectionState: DeviceConnectionState.connected,
            failure: null,
          ),
        );
        expect(await connecting.timeout(const Duration(seconds: 5)), isTrue);
        expect(board.pairingCommands, isEmpty);
        for (
          var turn = 0;
          turn < 500 && journey.service.pendingOtaVerification != null;
          turn++
        ) {
          await Future<void>.delayed(const Duration(milliseconds: 20));
        }
        expect(results, hasLength(1));
        expect(results.single, isA<OtaPostRebootVerified>());
        expect(store.target, isNull);
      } finally {
        await subscription.cancel();
        await journey.dispose();
      }
    },
  );

  test(
    'ordinary unseen alias is not retroactively admitted for pending OTA',
    () async {
      _rememberLegacyAlias();
      final target = _legacyAliasTarget();
      final store = MemoryOtaTargetStore()..target = target;
      final board = OwnerPairingBoard()
        ..state = 5
        ..flags = 7;
      final service = LitchBleService(
        ble: board,
        pendingOtaStore: store,
        ownerPairingReadinessTimeout: const Duration(seconds: 1),
      );
      final results = <OtaPostRebootVerification>[];
      final subscription = service.pendingOtaVerificationResultStream.listen(
        results.add,
      );
      try {
        await connectBoard(service, board, deviceId: 'ios-new-peripheral');
        expect(await service.ensureProductReady('ios-new-peripheral'), isTrue);
        expect(
          await service.pendingOtaVerificationDeviceIdForCurrentConnection(),
          isNull,
        );
        await Future<void>.delayed(const Duration(milliseconds: 50));
        expect(service.pendingOtaVerification, same(target));
        expect(results, isEmpty);
        expect(board.pairingCommands, isEmpty);
      } finally {
        await subscription.cancel();
        await disposeBoard(service, board);
      }
    },
  );

  for (final wrongAttempt in ['zero', 'different']) {
    test(
      'pending alias rejects a physical claim with $wrongAttempt attempt',
      () async {
        _rememberLegacyAlias();
        final target = _legacyAliasTarget();
        final store = MemoryOtaTargetStore()..target = target;
        final board = OwnerPairingBoard()
          ..state = 6
          ..flags = 13
          ..reason = 8;
        final service = LitchBleService(
          ble: board,
          pendingOtaStore: store,
          ownerPairingReadinessTimeout: const Duration(seconds: 2),
        );
        try {
          final connecting = service.connectForPendingOtaOwnerAlias(
            'ios-new-peripheral',
            isCurrent: () => true,
            onConnectionReserved: (_) {},
          );
          for (var turn = 0; turn < 100 && board.connections.isEmpty; turn++) {
            await Future<void>.delayed(Duration.zero);
          }
          board.connections.single.add(
            const ConnectionStateUpdate(
              deviceId: 'ios-new-peripheral',
              connectionState: DeviceConnectionState.connected,
              failure: null,
            ),
          );
          for (
            var turn = 0;
            turn < 100 && board.pairingCommands.isEmpty;
            turn++
          ) {
            await Future<void>.delayed(Duration.zero);
          }
          expect(board.pairingCommands, hasLength(1));
          final command = board.pairingCommands.single;
          final acceptedAttempt = command.body[2] | (command.body[3] << 8);
          board.attempt = wrongAttempt == 'zero'
              ? 0
              : (acceptedAttempt == 0xffff ? 1 : acceptedAttempt + 1);
          board.setState(5, nextFlags: 7);
          expect(await connecting.timeout(const Duration(seconds: 5)), isFalse);
          expect(service.productReady, isFalse);
          expect(store.target, same(target));
        } finally {
          await disposeBoard(service, board);
        }
      },
    );
  }

  test(
    'pending alias recovery rejects missing, ambiguous and unpaired proof',
    () async {
      Future<(LitchBleService, OwnerPairingBoard, MemoryOtaTargetStore)>
      create({
        required OtaVerificationTarget target,
        String? duplicateOwner,
        int boardState = 1,
        int boardFlags = 4,
        bool differentOwner = false,
      }) async {
        _rememberLegacyAlias(
          additional: duplicateOwner == null
              ? const []
              : [(duplicateOwner, 'ios-old-peripheral')],
        );
        final board = OwnerPairingBoard()
          ..state = boardState
          ..flags = boardFlags;
        if (differentOwner) board.identity[0] = 0xaa;
        final store = MemoryOtaTargetStore()..target = target;
        return (
          LitchBleService(ble: board, pendingOtaStore: store),
          board,
          store,
        );
      }

      final cases =
          <
            ({
              String label,
              OtaVerificationTarget target,
              String? duplicateOwner,
              int boardState,
              int boardFlags,
              bool current,
              bool expectedConnection,
              bool differentOwner,
            })
          >[
            (
              label: 'missing attempt',
              target: OtaVerificationTarget(
                deviceId: 'ios-old-peripheral',
                uploadConnectionToken: -1,
                version: '1.2.3',
                imageSha256: 'a' * 64,
                artifactSha256: 'b' * 64,
              ),
              duplicateOwner: null,
              boardState: 5,
              boardFlags: 7,
              current: true,
              expectedConnection: false,
              differentOwner: false,
            ),
            (
              label: 'ambiguous legacy alias',
              target: _legacyAliasTarget(),
              duplicateOwner: '11111111111111111111111111111111',
              boardState: 5,
              boardFlags: 7,
              current: true,
              expectedConnection: false,
              differentOwner: false,
            ),
            (
              label: 'unpaired current link',
              target: _legacyAliasTarget(),
              duplicateOwner: null,
              boardState: 1,
              boardFlags: 4,
              current: true,
              expectedConnection: true,
              differentOwner: false,
            ),
            (
              label: 'different durable owner',
              target: _legacyAliasTarget(),
              duplicateOwner: null,
              boardState: 5,
              boardFlags: 7,
              current: true,
              expectedConnection: true,
              differentOwner: true,
            ),
            (
              label: 'stale selection',
              target: _legacyAliasTarget(),
              duplicateOwner: null,
              boardState: 5,
              boardFlags: 7,
              current: false,
              expectedConnection: false,
              differentOwner: false,
            ),
          ];
      for (final scenario in cases) {
        final (service, board, store) = await create(
          target: scenario.target,
          duplicateOwner: scenario.duplicateOwner,
          boardState: scenario.boardState,
          boardFlags: scenario.boardFlags,
          differentOwner: scenario.differentOwner,
        );
        try {
          final connecting = service.connectForPendingOtaOwnerAlias(
            'ios-new-peripheral',
            isCurrent: () => scenario.current,
            onConnectionReserved: (_) {},
          );
          if (scenario.expectedConnection) {
            for (
              var turn = 0;
              turn < 100 && board.connections.isEmpty;
              turn++
            ) {
              await Future<void>.delayed(Duration.zero);
            }
            board.connections.single.add(
              const ConnectionStateUpdate(
                deviceId: 'ios-new-peripheral',
                connectionState: DeviceConnectionState.connected,
                failure: null,
              ),
            );
          }
          final connected = await connecting.timeout(
            const Duration(seconds: 5),
          );
          expect(connected, isFalse, reason: scenario.label);
          expect(
            board.connections,
            scenario.expectedConnection ? hasLength(1) : isEmpty,
            reason: scenario.label,
          );
          expect(board.pairingCommands, isEmpty, reason: scenario.label);
          expect(store.target, same(scenario.target), reason: scenario.label);
        } finally {
          await disposeBoard(service, board);
        }
      }
    },
  );
  for (final failure in [
    'write_failed',
    'queue_full',
    'timeout',
    'disconnect',
    'writer_state',
    'checksum_mismatch',
  ]) {
    test('OTA classifies pre-End image $failure', () async {
      final ble = _InterruptedImageBle(failure);
      final journey = await _Journey.create(
        board: ble,
        firmwareBytes: makeEsp32s3Firmware(payloadBytes: List.filled(5000, 42)),
      );
      try {
        final result = await journey.upload().timeout(
          const Duration(seconds: 12),
        );
        expect(ble.injected, isTrue);
        expect(result, isA<OtaUploadFailed>());
        expect(
          (result as OtaUploadFailed).retryableTransfer,
          failure != 'checksum_mismatch',
        );
        expect(ble.uploadCommands, isNot(contains('ota_end')));
        expect(journey.service.pendingOtaVerification, isNull);
      } finally {
        await journey.dispose();
      }
    });
  }
  test('OTA image batches pipeline within the peer admission window', () async {
    final ble = _HeldImageAdmissionBle()..dropFirstVersionReply = false;
    final journey = await _Journey.create(
      board: ble,
      firmwareBytes: makeEsp32s3Firmware(payloadBytes: List.filled(8000, 42)),
    );
    try {
      final upload = journey.upload();
      await ble.firstBatch.future.timeout(const Duration(seconds: 3));
      await ble.secondBatch.future.timeout(const Duration(seconds: 3));
      await Future<void>.delayed(const Duration(milliseconds: 100));
      expect(ble.imageWrites, 16, reason: 'Two batches fit without replies');
      ble.releaseFirstBatch();
      await ble.thirdBatch.future.timeout(const Duration(seconds: 3));
      expect(
        ble.imageWrites,
        24,
        reason: 'The second batch remains outstanding',
      );
      expect(ble.uploadCommands, isNot(contains('ota_end')));
      ble.release();
      expect(
        await upload.timeout(const Duration(seconds: 5)),
        isA<OtaUploadFinalized>(),
      );
      expect(ble.imageWrites, greaterThan(24));
      expect(ble.uploadCommands, contains('ota_end'));
    } finally {
      await journey.dispose();
    }
  });
  test('OTA image admission stall retires without sending End', () async {
    final trace = _RetirementTrace();
    final ble = _HeldImageAdmissionBle()..dropFirstVersionReply = false;
    final journey = await _Journey.create(
      board: ble,
      trace: trace,
      firmwareBytes: makeEsp32s3Firmware(payloadBytes: List.filled(5000, 42)),
    );
    try {
      final result = await journey.upload().timeout(
        const Duration(seconds: 12),
      );
      expect(result, isA<OtaUploadFailed>());
      expect(ble.imageWrites, 16);
      expect(ble.uploadCommands, isNot(contains('ota_end')));
      expect(
        trace.retirements,
        contains(
          predicate<Map<String, Object?>>(
            (fields) => fields['cause'] == 'object_deadline',
          ),
        ),
      );
    } finally {
      await journey.dispose();
    }
  });
  test('OTA final short batch drains before End even after final Rx', () async {
    final ble = _HeldImageAdmissionBle()..dropFirstVersionReply = false;
    final journey = await _Journey.create(
      board: ble,
      firmwareBytes: makeEsp32s3Firmware(payloadBytes: List.filled(2000, 42)),
    );
    try {
      final upload = journey.upload();
      await ble.finalImage.future.timeout(const Duration(seconds: 3));
      expect(ble.imageWrites, greaterThan(8));
      expect(ble.imageWrites, lessThan(16));
      expect(ble.uploadCommands, isNot(contains('ota_end')));
      ble.release();
      expect(
        await upload.timeout(const Duration(seconds: 5)),
        isA<OtaUploadFinalized>(),
      );
    } finally {
      await journey.dispose();
    }
  });
  test(
    'OTA missing Begin admission retires shared owner with zero image bytes',
    () async {
      final trace = _RetirementTrace();
      final gate = Completer<void>();
      final ble = RebootReplyBle()
        ..dropFirstVersionReply = false
        ..holdBeginAdmission = true
        ..beginWorkGate = gate;
      final journey = await _Journey.create(board: ble, trace: trace);
      final firstConnectionToken = journey.service.connectionSessionToken;
      final firstBootNonce = ble.bootNonce;
      final hostLines = <String>[];
      final previousDebugPrint = debugPrint;
      debugPrint = (message, {wrapWidth}) {
        if (message != null) hostLines.add(message);
        previousDebugPrint(message, wrapWidth: wrapWidth);
      };
      try {
        final upload = journey.upload();
        await ble.beginWorkEntered.future.timeout(const Duration(seconds: 3));
        final result = await upload.timeout(const Duration(seconds: 10));
        expect(result, isA<OtaUploadFailed>());
        expect(result.message, contains('Failed to send OTA start'));
        expect(ble.imageWrites, 0);
        expect(ble.uploadCommands, isNot(contains('ota_end')));
        final retired = trace.retirements.single;
        expect(retired['cause'], 'object_deadline');
        expect(retired['object_pending'], 1);
        expect(retired['head_op'], 0x32);
        expect(retired['head_seq'], (retired['obj_accepted'] as int) + 1);
        expect(retired['obj_query'], isTrue);
        expect(retired['query_write'], isFalse);
        final hostLine = hostLines
            .where((line) => line.contains('BLE shared session retired:'))
            .single;
        expect(hostLine.length, lessThanOrEqualTo(525));
        expect(
          hostLine,
          matches(
            RegExp(
              r'^\d{2}:\d{2}:\d{2}\.\d{3} BLE shared session retired: '
              r'generation=\d+ cause=object_deadline kind=TimeoutException '
              r'ordered_pending=\d+ ord_head_seq=(?:\d+|-) '
              r'ord_head_op=(?:\d+|-) ord_terminal=\d+ ord_ahead=\d+ '
              r'object_pending=1 head_op=50 '
              r'head_seq=\d+ obj_accepted=\d+ obj_grant=\d+ '
              r'reverse_confirmed=\d+ reverse_grant=\d+ '
              r'obj_query=1 query_write=0$',
            ),
          ),
        );
        expect(hostLine, contains(' head_seq=${retired['head_seq']} '));
        expect(hostLine, contains(' obj_accepted=${retired['obj_accepted']} '));
        for (final field in [
          'ord_head_seq',
          'ord_head_op',
          'ord_terminal',
          'ord_ahead',
        ]) {
          expect(hostLine, contains(' $field=${retired[field] ?? '-'} '));
        }
        expect(journey.service.consoleLinesSnapshot, contains(hostLine));
        expect(ble.disconnectBeforeBeginReply, isFalse);
        expect(ble.disconnectBeforeFinalReply, isFalse);
        expect(journey.service.pendingOtaVerification, isNull);
        expect(ble.proofRequests, 1);
        ble.holdBeginAdmission = false;
        ble.beginWorkGate = null;
        gate.complete();
        await Future<void>.delayed(Duration.zero);
        expect(ble.imageWrites, 0);
        final retryCommandsFrom = ble.uploadCommands.length;
        final connectionIndex = ble.connections.length;
        final retry = journey.upload();
        // Only the SDK callback is supplied here. The retry must ask the
        // production connection owner to replace its retired session itself.
        for (
          var turn = 0;
          turn < 50 && ble.connections.length == connectionIndex;
          ++turn
        ) {
          await Future<void>.delayed(Duration.zero);
        }
        expect(ble.connections.length, connectionIndex + 1);
        ble.connections[connectionIndex].add(
          const ConnectionStateUpdate(
            deviceId: 'board-1',
            connectionState: DeviceConnectionState.connected,
            failure: null,
          ),
        );
        final retryResult = await retry.timeout(const Duration(seconds: 5));
        expect(retryResult, isA<OtaUploadFinalized>());
        final retryToken = journey.service.connectionSessionToken;
        expect(retryToken, greaterThan(firstConnectionToken));
        expect((retryResult as OtaUploadFinalized).connectionToken, retryToken);
        expect(
          ble.bootNonce,
          firstBootNonce,
          reason: 'No board reboot occurred',
        );
        expect(ble.uploadCommands.skip(retryCommandsFrom), [
          'ota_begin',
          'ota_end',
        ]);
        expect(
          ble.uploadCommands.where((command) => command == 'ota_begin'),
          hasLength(2),
        );
        expect(ble.received, journey.manifest.artifact.sizeBytes);
        expect(ble.proofRequests, 3);
        expect(ble.imageBytesAtProof, [
          0,
          0,
          journey.manifest.artifact.sizeBytes,
        ]);
        final pending = journey.service.pendingOtaVerification!;
        expect(pending.uploadConnectionToken, retryToken);
        expect(pending.attempt!.preBootNonce, '0000000000000002');
        expect(pending.attempt!.attempt, ble.admissionAttempt);
      } finally {
        debugPrint = previousDebugPrint;
        if (!gate.isCompleted) gate.complete();
        await Future<void>.delayed(Duration.zero);
        await journey.dispose();
      }
    },
  );

  test(
    'OTA admission survives slow Begin work before any image bytes',
    () async {
      final trace = _RetirementTrace();
      final gate = Completer<void>();
      final ble = RebootReplyBle()
        ..dropFirstVersionReply = false
        ..beginWorkGate = gate;
      final journey = await _Journey.create(board: ble, trace: trace);
      try {
        final upload = journey.upload();
        await ble.beginWorkEntered.future.timeout(const Duration(seconds: 3));
        await Future<void>.delayed(const Duration(milliseconds: 2100));
        expect(trace.retirements, isEmpty);
        expect(ble.imageWrites, 0);
        expect(ble.uploadCommands, isNot(contains('ota_end')));
        gate.complete();
        final result = await upload.timeout(const Duration(seconds: 5));
        expect(result, isA<OtaUploadFinalized>());
        expect(
          ble.uploadCommands.where((cmd) => cmd == 'ota_begin'),
          hasLength(1),
        );
        expect(
          ble.uploadCommands.where((cmd) => cmd == 'ota_end'),
          hasLength(1),
        );
        expect(ble.imageWrites, greaterThan(0));
      } finally {
        if (!gate.isCompleted) gate.complete();
        await journey.dispose();
      }
    },
  );

  for (final rejection in [
    (
      detail: 'begin_failed',
      message:
          'The board could not start the update. Contact support for help.',
    ),
    (
      detail: 'busy_digest',
      message:
          'The board is checking its installed software. Wait a moment and try again.',
    ),
    (
      detail: 'busy_store_clear',
      message: 'The board is busy. Wait a moment and try again.',
    ),
    (
      detail: 'image_too_large',
      message:
          'This update does not fit on this board. Contact support for help.',
    ),
    (
      detail: 'future_board_error',
      message:
          'The board could not start the update. Contact support for help.',
    ),
  ]) {
    test('OTA start preserves shared refusal ${rejection.detail}', () async {
      final ble = RebootReplyBle()
        ..beginReply = jsonEncode({'e': rejection.detail});
      final service = LitchBleService(
        ble: ble,
        pendingOtaStore: MemoryOtaTargetStore(),
      );
      final directory = await Directory.systemTemp.createTemp(
        'litch-start-refused-',
      );
      try {
        await connectBoard(service, ble);
        final file = await File(
          '${directory.path}/firmware.bin',
        ).writeAsBytes(makeEsp32s3Firmware());
        final statuses = <String>[];
        final result = await service
            .uploadFirmwareFile(
              deviceId: 'board-1',
              firmwareFile: file,
              manifest: makeFirmwareManifest(
                await file.readAsBytes(),
                version: '0.8',
              ),
              onStatus: statuses.add,
            )
            .timeout(const Duration(seconds: 2));
        expect(ble.sessionActivated, isTrue);
        expect(result, isA<OtaUploadFailed>());
        final failure = result as OtaUploadFailed;
        expect(failure.detail, rejection.detail);
        expect(failure.message, rejection.message);
        expect(failure.message, isNot(contains(rejection.detail)));
        expect(statuses, [rejection.message]);
        expect(
          simplifyFirmwareStatus(statuses.single),
          failure.message,
          reason: 'The live Firmware screen must preserve the refusal meaning.',
        );
        expect(ble.imageWrites, 0);
        expect(ble.received, 0);
        expect(
          ble.uploadCommands,
          rejection.detail == 'busy_digest'
              ? ['ota_begin']
              : ['ota_begin', 'ota_abort'],
        );
        expect(
          service.consoleLinesSnapshot,
          contains(contains('OTA: error (${rejection.detail})')),
          reason: 'The fragmented status must reach the production channel.',
        );
      } finally {
        await disposeBoard(service, ble);
        await directory.delete(recursive: true);
      }
    });
  }

  test(
    'OTA start distinguishes lost connection from missing acceptance',
    () async {
      final ble = RebootReplyBle()..disconnectBeforeBeginReply = true;
      final service = LitchBleService(
        ble: ble,
        pendingOtaStore: MemoryOtaTargetStore(),
      );
      final directory = await Directory.systemTemp.createTemp(
        'litch-start-disconnected-',
      );
      try {
        await connectBoard(service, ble);
        final file = await File(
          '${directory.path}/firmware.bin',
        ).writeAsBytes(makeEsp32s3Firmware());
        final result = await service.uploadFirmwareFile(
          deviceId: 'board-1',
          firmwareFile: file,
          manifest: makeFirmwareManifest(
            await file.readAsBytes(),
            version: '0.8',
          ),
        );
        expect(result, isA<OtaUploadFailed>());
        expect(
          result.message,
          'The board disconnected before the update could start. Reconnect it and try again.',
        );
        expect((result as OtaUploadFailed).detail, isEmpty);
        expect(ble.imageWrites, 0);
        expect(ble.uploadCommands, ['ota_begin']);
      } finally {
        await disposeBoard(service, ble);
        await directory.delete(recursive: true);
      }
    },
  );

  test('OTA start keeps the six-second silence timeout', () async {
    final ble = RebootReplyBle()..beginReply = null;
    final service = LitchBleService(
      ble: ble,
      pendingOtaStore: MemoryOtaTargetStore(),
    );
    final directory = await Directory.systemTemp.createTemp(
      'litch-start-silent-',
    );
    try {
      await connectBoard(service, ble);
      final file = await File(
        '${directory.path}/firmware.bin',
      ).writeAsBytes(makeEsp32s3Firmware());
      final clock = Stopwatch()..start();
      final result = await service.uploadFirmwareFile(
        deviceId: 'board-1',
        firmwareFile: file,
        manifest: makeFirmwareManifest(
          await file.readAsBytes(),
          version: '0.8',
        ),
      );
      clock.stop();
      expect(result, isA<OtaUploadFailed>());
      expect(result.message, 'Board did not acknowledge OTA start.');
      expect((result as OtaUploadFailed).detail, isEmpty);
      expect(clock.elapsed, greaterThanOrEqualTo(const Duration(seconds: 6)));
      expect(ble.imageWrites, 0);
      expect(ble.uploadCommands, ['ota_begin', 'ota_abort']);
    } finally {
      await disposeBoard(service, ble);
      await directory.delete(recursive: true);
    }
  });

  test('shared upload has no starting digest prerequisite', () async {
    for (final platform in [TargetPlatform.android, TargetPlatform.iOS]) {
      debugDefaultTargetPlatformOverride = platform;
      final journey = await _Journey.create(
        board: RebootReplyBle()
          ..digestAvailable = false
          ..mtu = platform == TargetPlatform.android ? 517 : 512,
        firmwareBytes: makeEsp32s3Firmware(
          payloadBytes: List.filled(2048, 0x5a),
        ),
      );
      try {
        final session = await journey.service.openConnectionSession('board-1');
        expect(session!.selectedPacketMaximum, 495);
        final reads = journey.ble.digestRequests;
        final mtuRequests = journey.ble.mtuRequests;
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        expect(journey.ble.digestRequests, reads);
        expect(journey.ble.mtuRequests, mtuRequests);
        expect(journey.ble.imageChunkLengths.first, 485);
        expect(
          journey.ble.nativeWriteLengths,
          everyElement(lessThanOrEqualTo(495)),
        );
        expect(journey.ble.received, journey.manifest.artifact.sizeBytes);
        expect(journey.ble.proofRequests, 2);
        expect(journey.ble.proofRequestIds, [1, 2]);
        expect(journey.ble.imageBytesAtProof, [
          0,
          journey.manifest.artifact.sizeBytes,
        ]);
        expect(journey.ble.admissionPhasesAtProof, [0, 1]);
        final pending = journey.service.pendingOtaVerification!;
        expect(pending.artifactSha256, journey.manifest.artifact.sha256);
        expect(pending.attempt!.sourceSequence, 23);
        expect(pending.attempt!.expectedSequence, 24);
        expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
      } finally {
        await journey.dispose();
        debugDefaultTargetPlatformOverride = null;
      }
    }
  });

  test('unsupported capability contract is refused before Begin', () async {
    final journey = await _Journey.create(
      board: RebootReplyBle()..supportsSession = false,
    );
    try {
      expect(await journey.upload(), isA<OtaUploadFailed>());
      expect(journey.ble.uploadCommands, isEmpty);
      expect(journey.ble.imageWrites, 0);
    } finally {
      await journey.dispose();
    }
  });

  test('recovery VALID source uploads without runtime acceptance', () async {
    final journey = await _Journey.create(
      board: RebootReplyBle()
        ..recoveryOnly = true
        ..runtimeAccepted = 0,
    );
    try {
      final result = await journey.upload();
      expect(
        journey.service.deviceCapabilities('board-1').recoveryOnly,
        isTrue,
      );
      expect(result, isA<OtaUploadFinalized>());
      expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
      expect(journey.ble.received, journey.manifest.artifact.sizeBytes);
      expect(journey.ble.proofRequests, 2);
      expect(
        journey.service.pendingOtaVerification!.attempt!.sourceSequence,
        23,
      );
    } finally {
      await journey.dispose();
    }
  });

  test('wrong same-size manifest is refused before Begin', () async {
    final store = _HeldStore();
    store.release.complete();
    final journey = await _Journey.create(store: store);
    try {
      final otherManifest = makeFirmwareManifest(
        makeEsp32s3Firmware(payloadBytes: List<int>.filled(16, 0x7a)),
        version: '0.8',
      );
      expect(
        otherManifest.artifact.sizeBytes,
        journey.manifest.artifact.sizeBytes,
      );
      expect(
        otherManifest.artifact.sha256,
        isNot(journey.manifest.artifact.sha256),
      );
      final result = await journey.service.uploadFirmwareFile(
        deviceId: 'board-1',
        firmwareFile: journey.file,
        manifest: otherManifest,
      );
      expect(result, isA<OtaUploadFailed>());
      expect(
        result.message,
        'This firmware package cannot be installed safely. Check for a newer update or contact support.',
      );
      expect(result.message, isNot(contains('Restart')));
      _expectNoOtaMutation(journey, store);
      expect(journey.ble.proofRequests, 0);
    } finally {
      await journey.dispose();
    }
  });

  final policyCorpus =
      jsonDecode(
            File(
              '../test/fixtures/firmware_boot_policy.json',
            ).readAsStringSync(),
          )
          as Map<String, dynamic>;
  final policyCases = (policyCorpus['cases'] as List<dynamic>)
      .cast<Map<String, dynamic>>();
  final refusedImages = <String, Uint8List>{
    for (final name in [
      'record_policy_1',
      'legacy_absent',
      'unknown_epoch',
      'reserved_nonzero',
    ])
      name: _bytesFromHex(
        policyCases.firstWhere((entry) => entry['name'] == name)['image_hex']
            as String,
      ),
    'unavailable': makeEsp32s3Firmware(segmentBytes: [1, 2, 3, 4]),
  };
  for (final entry in refusedImages.entries) {
    test('actual service refuses selected ${entry.key} before Begin', () async {
      final store = _HeldStore();
      store.release.complete();
      final journey = await _Journey.create(
        store: store,
        firmwareBytes: entry.value,
      );
      try {
        final result = await journey.upload();
        expect(result, isA<OtaUploadFailed>());
        expect(
          result.message,
          'This firmware package cannot be installed safely. Check for a newer update or contact support.',
        );
        expect(result.message, isNot(contains('Restart')));
        _expectNoOtaMutation(journey, store);
        expect(journey.ble.proofRequests, 0);
      } finally {
        await journey.dispose();
      }
    });
  }

  for (final fault in [
    'unaccepted',
    'unavailable',
    'running_selected_mismatch',
    'newer_NEW_selector',
    'newer_PENDING_selector',
    'old_acceptance_without_proof',
  ]) {
    test('actual service refuses $fault preflight before Begin', () async {
      final store = _HeldStore();
      store.release.complete();
      final journey = await _Journey.create(store: store);
      try {
        switch (fault) {
          case 'unaccepted':
            journey.ble.runtimeAccepted = 0;
          case 'unavailable':
            journey.ble.transformProof = (payload) => {
              'op': 1,
              'q': payload['q'],
              'e': 'unavailable',
            };
          case 'running_selected_mismatch':
            journey.ble.selectedSlot = 1;
          case 'newer_NEW_selector':
            journey.ble.selectorSequences[1] = 24;
            journey.ble.selectorStates[1] = 0;
          case 'newer_PENDING_selector':
            journey.ble.selectorSequences[1] = 24;
            journey.ble.selectorStates[1] = 1;
          case 'old_acceptance_without_proof':
            journey.ble.transformProof = (_) => {'ov': 'v'};
        }
        final result = await journey.upload();
        expect(result, isA<OtaUploadFailed>());
        if (fault == 'unaccepted') {
          expect(
            result.message,
            'The board has not confirmed it is ready for an update. Keep it powered on, then try again. If this continues, open Help for support.',
          );
        }
        _expectNoOtaMutation(journey, store);
        expect(journey.ble.proofRequests, 1);
      } finally {
        await journey.dispose();
      }
    });
  }

  for (final fault in [
    'running_selected_mismatch',
    'newer_PENDING_selector',
    'running_PENDING',
    'unavailable',
  ]) {
    test('recovery refuses $fault source before Begin', () async {
      final store = _HeldStore();
      store.release.complete();
      final journey = await _Journey.create(
        board: RebootReplyBle()
          ..recoveryOnly = true
          ..runtimeAccepted = 0,
        store: store,
      );
      try {
        switch (fault) {
          case 'running_selected_mismatch':
            journey.ble.selectedSlot = 1;
          case 'newer_PENDING_selector':
            journey.ble.selectorSequences[1] = 24;
            journey.ble.selectorStates[1] = 1;
          case 'running_PENDING':
            journey.ble.runningState = 1;
            journey.ble.selectorStates[0] = 1;
          case 'unavailable':
            journey.ble.transformProof = (payload) => {
              'op': 1,
              'q': payload['q'],
              'e': 'unavailable',
            };
        }
        expect(await journey.upload(), isA<OtaUploadFailed>());
        expect(
          journey.service.deviceCapabilities('board-1').recoveryOnly,
          isTrue,
        );
        _expectNoOtaMutation(journey, store);
        expect(journey.ble.proofRequests, 1);
      } finally {
        await journey.dispose();
      }
    });
  }

  test('durable store completion precedes the actual service End', () async {
    final store = _HeldStore();
    final journey = await _Journey.create(store: store);
    try {
      final upload = journey.upload();
      await store.entered.future;
      expect(journey.ble.received, journey.manifest.artifact.sizeBytes);
      expect(journey.ble.uploadCommands, ['ota_begin']);
      expect(journey.service.pendingOtaVerification, isNull);
      store.release.complete();
      expect(await upload, isA<OtaUploadFinalized>());
      expect(store.target, same(journey.service.pendingOtaVerification));
      expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
    } finally {
      await journey.dispose();
    }
  });

  test('durable store failure permits zero End submissions', () async {
    final store = _HeldStore()..fail = true;
    final journey = await _Journey.create(store: store);
    try {
      final upload = journey.upload();
      await store.entered.future;
      expect(journey.ble.uploadCommands, ['ota_begin']);
      store.release.complete();
      expect(await upload, isA<OtaUploadFailed>());
      expect(journey.ble.uploadCommands, ['ota_begin', 'ota_abort']);
      expect(store.target, isNull);
    } finally {
      await journey.dispose();
    }
  });

  test(
    'lost End reply without activation never verifies matching bytes',
    () async {
      final journey = await _Journey.create(
        board: RebootReplyBle()
          ..dropFirstVersionReply = false
          ..disconnectBeforeFinalReply = true,
      );
      try {
        final nonce = journey.ble.bootNonce;
        expect(await journey.upload(), isA<OtaUploadPendingVerification>());
        expect(journey.service.pendingOtaVerification, isNotNull);
        expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
        await connectBoard(journey.service, journey.ble);
        expect(journey.ble.bootNonce, nonce);
        expect(await journey.verify(), isA<OtaPostRebootPending>());
        journey.ble.failTarget(reboot: false);
        final failure = await journey.verify();
        expect(failure, isA<OtaPostRebootFailedAttempt>());
        expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
      } finally {
        await journey.dispose();
      }
    },
  );

  test(
    'Reinstall requires explicit target activation and a changed Hello nonce',
    () async {
      final journey = await _Journey.create();
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        final token = journey.service.connectionSessionToken;
        final nonce = journey.ble.bootNonce;
        await journey.service.setAppForegroundActive(false);
        await journey.service.setAppForegroundActive(true);
        expect(journey.service.connectionSessionToken, token);
        final previousReads = journey.ble.versionRequests;
        final verification = journey.verify();
        await Future<void>.delayed(Duration.zero);
        expect(journey.ble.versionRequests, previousReads);
        await journey.reconnect();
        expect(journey.ble.bootNonce, nonce);
        expect(await verification, isA<OtaPostRebootPending>());
        await journey.service.disconnect();
        journey.ble.activateAcceptedTarget();
        await connectBoard(journey.service, journey.ble);
        expect(await journey.verify(), isA<OtaPostRebootVerified>());
        expect(journey.ble.runningSlot, 1);
        expect(journey.ble.selectedSequence, 24);
      } finally {
        await journey.dispose();
      }
    },
  );

  test(
    'End acknowledgement waits for a fresh link before ready-link proof',
    () async {
      final journey = await _Journey.create();
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        final target = journey.service.pendingOtaVerification!;
        final requestsBefore = journey.ble.versionRequests;

        expect(await journey.service.verifyPendingOtaOnReadyLink(), isNull);
        expect(journey.ble.versionRequests, requestsBefore);
        expect(journey.service.pendingOtaVerification, same(target));

        final verified = Completer<OtaPostRebootVerification>();
        final subscription = journey.service.pendingOtaVerificationResultStream
            .listen((result) {
              if (!verified.isCompleted) verified.complete(result);
            });
        try {
          await journey.service.disconnect();
          journey.ble.activateAcceptedTarget();
          await connectBoard(journey.service, journey.ble);
          expect(await journey.service.ensureProductReady('board-1'), isTrue);
          expect(await verified.future, isA<OtaPostRebootVerified>());
          expect(journey.service.pendingOtaVerification, isNull);
        } finally {
          await subscription.cancel();
        }
      } finally {
        await journey.dispose();
      }
    },
  );

  test('actual service rejects same-image ABORTED fallback', () async {
    final journey = await _Journey.create();
    try {
      expect(await journey.upload(), isA<OtaUploadFinalized>());
      await journey.service.disconnect();
      journey.ble.failTarget();
      await connectBoard(journey.service, journey.ble);
      final result = await journey.verify();
      expect(result, isA<OtaPostRebootFailedAttempt>());
      final failed = result as OtaPostRebootFailedAttempt;
      expect(failed.expected.expectedSequence, 24);
      expect(failed.observed.selectedSequence, 23);
      expect(failed.observed.selectors[1].state, 4);
      expect(failed.imageSha256, journey.manifest.artifact.imageSha256);
    } finally {
      await journey.dispose();
    }
  });

  test(
    'selector support reason is current, exact, and cleared on recovery',
    () async {
      final journey = await _Journey.create();
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        await journey.service.disconnect();
        journey.ble.activateAcceptedTarget();
        journey.ble.selectorCrcValid[0] = 0;
        final firstResult = journey
            .service
            .pendingOtaVerificationResultStream
            .first
            .timeout(const Duration(seconds: 5));
        await connectBoard(journey.service, journey.ble);
        expect(await firstResult, isA<OtaPostRebootPending>());
        expect(
          journey
              .service
              .supportSessionDiagnostics
              .lastOtaVerificationSupportReason,
          LitchSupportSessionDiagnostics.missingPreservedSelectorsReason,
        );

        journey.ble.selectorCrcValid[0] = 1;
        final recoveredResult = journey
            .service
            .pendingOtaVerificationResultStream
            .first
            .timeout(const Duration(seconds: 5));
        await journey.reconnect();
        expect(await recoveredResult, isA<OtaPostRebootVerified>());
        expect(
          journey
              .service
              .supportSessionDiagnostics
              .lastOtaVerificationSupportReason,
          isNull,
        );
      } finally {
        await journey.dispose();
      }
    },
  );

  for (final fault in ['request', 'hello', 'malformed']) {
    test('actual service rejects $fault proof on the fresh channel', () async {
      final journey = await _Journey.create();
      try {
        expect(await journey.upload(), isA<OtaUploadFinalized>());
        await journey.service.disconnect();
        journey.ble.activateAcceptedTarget();
        await connectBoard(journey.service, journey.ble);
        journey.ble.transformProof = (payload) => {
          ...payload,
          if (fault == 'request') 'q': (payload['q']! as int) - 1,
          if (fault == 'hello') 'n': '0000000000000009',
          if (fault == 'malformed') 's': [1],
        };
        expect(await journey.verify(), isA<OtaPostRebootPending>());
        expect(journey.service.pendingOtaVerification, isNotNull);
      } finally {
        await journey.dispose();
      }
    });
  }

  test(
    'disconnect invalidates in-flight proof and old status fragments',
    () async {
      final journey = await _Journey.create();
      try {
        await journey.upload();
        await journey.service.disconnect();
        journey.ble.activateAcceptedTarget();
        await connectBoard(journey.service, journey.ble);
        journey.ble.onProofRequest = (_) {
          journey.ble.connections.last.add(
            const ConnectionStateUpdate(
              deviceId: 'board-1',
              connectionState: DeviceConnectionState.disconnected,
              failure: null,
            ),
          );
        };
        expect(await journey.verify(), isA<OtaPostRebootPending>());
        expect(journey.service.pendingOtaVerification, isNotNull);
      } finally {
        await journey.dispose();
      }
    },
  );

  test('another board cannot verify or replace the pending target', () async {
    final journey = await _Journey.create();
    try {
      await journey.upload();
      final target = journey.service.pendingOtaVerification;
      await journey.service.disconnect();
      await connectBoard(journey.service, journey.ble, deviceId: 'board-2');
      final result = await journey.service.verifyFirmwareAfterOta(
        deviceId: 'board-2',
        uploadConnectionToken: -1,
        expectedVersion: journey.manifest.version,
        expectedImageSha256: journey.manifest.artifact.imageSha256,
      );
      expect(result, isA<OtaPostRebootPending>());
      expect(journey.service.connectedId, 'board-2');
      expect(journey.service.pendingOtaVerification, same(target));
    } finally {
      await journey.dispose();
    }
  });

  for (final previousDeviceId in ['board-1', 'board-previous']) {
    test(
      'a deliberate upload replaces an older pending record for $previousDeviceId',
      () async {
        final journey = await _Journey.create();
        try {
          final oldTarget = OtaVerificationTarget(
            deviceId: previousDeviceId,
            uploadConnectionToken: -1,
            version: '0.7',
            imageSha256: 'c' * 64,
            artifactSha256: 'd' * 64,
          );
          await journey.service.rememberPendingOtaVerification(oldTarget);

          expect(await journey.upload(), isA<OtaUploadFinalized>());
          final successor = journey.service.pendingOtaVerification;
          expect(successor, isNotNull);
          expect(successor, isNot(same(oldTarget)));
          expect(successor!.deviceId, journey.deviceId);
          expect(successor.version, journey.manifest.version);
          expect(successor.imageSha256, journey.manifest.artifact.imageSha256);
          expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
        } finally {
          await journey.dispose();
        }
      },
    );
  }

  test('a failed new admission does not clear the historical target', () async {
    final board = RebootReplyBle()
      ..dropFirstVersionReply = false
      ..beginReply = jsonEncode({'e': 'busy_store_clear'});
    final journey = await _Journey.create(board: board);
    try {
      final oldTarget = OtaVerificationTarget(
        deviceId: journey.deviceId,
        uploadConnectionToken: journey.service.connectionSessionToken,
        version: '0.7',
        imageSha256: 'c' * 64,
        artifactSha256: 'd' * 64,
      );
      await journey.service.rememberPendingOtaVerification(oldTarget);

      expect(await journey.upload(), isA<OtaUploadFailed>());
      expect(journey.service.pendingOtaVerification, same(oldTarget));
      expect(board.uploadCommands, ['ota_begin', 'ota_abort']);
    } finally {
      await journey.dispose();
    }
  });

  test('acknowledged End fences only its upload link', () async {
    final journey = await _Journey.create();
    try {
      expect(await journey.upload(), isA<OtaUploadFinalized>());
      final firstTarget = journey.service.pendingOtaVerification;
      final firstToken = journey.service.connectionSessionToken;
      expect(journey.service.pendingOtaRebootExpected, isTrue);

      expect(await journey.upload(), isA<OtaUploadFailed>());
      expect(journey.ble.uploadCommands, ['ota_begin', 'ota_end']);
      expect(journey.service.pendingOtaVerification, same(firstTarget));

      await journey.reconnect();
      expect(journey.service.connectionSessionToken, greaterThan(firstToken));
      expect(await journey.upload(), isA<OtaUploadFinalized>());
      final replacement = journey.service.pendingOtaVerification;
      expect(replacement, isNotNull);
      expect(replacement, isNot(same(firstTarget)));
      expect(journey.ble.uploadCommands, [
        'ota_begin',
        'ota_end',
        'ota_begin',
        'ota_end',
      ]);
    } finally {
      await journey.dispose();
    }
  });

  for (final acceptedTarget in [false, true]) {
    test(
      'new service restores file intent and exact outcome accepted=$acceptedTarget',
      () async {
        final directory = await Directory.systemTemp.createTemp(
          'litch-process-',
        );
        final file = File('${directory.path}/pending.json');
        final ble = RebootReplyBle()..dropFirstVersionReply = false;
        final first = await _Journey.create(
          board: ble,
          store: FilePendingOtaTargetStore(file),
        );
        LitchBleService? second;
        try {
          expect(await first.upload(), isA<OtaUploadFinalized>());
          final nonce =
              first.service.pendingOtaVerification!.attempt!.preBootNonce;
          await first.service.dispose();
          if (acceptedTarget) {
            ble.activateAcceptedTarget();
          } else {
            ble.failTarget();
          }
          second = LitchBleService(
            ble: ble,
            pendingOtaStore: FilePendingOtaTargetStore(file),
            updateDiagnosticsStore: OtaUpdateDiagnosticsStore(
              File('${directory.path}/diagnostics.json'),
            ),
          );
          await second.restorePendingOtaVerification();
          final restored = second.pendingOtaVerification!;
          expect(restored.attempt!.preBootNonce, nonce);
          expect(restored.uploadConnectionToken, -1);
          final results = <OtaPostRebootVerification>[];
          final subscription = second.pendingOtaVerificationResultStream.listen(
            results.add,
          );
          await connectBoard(second, ble);
          expect(await second.ensureProductReady('board-1'), isTrue);
          for (var turn = 0; turn < 250 && await file.exists(); turn++) {
            await Future<void>.delayed(const Duration(milliseconds: 20));
          }
          expect(results, hasLength(1));
          expect(
            results.single,
            acceptedTarget
                ? isA<OtaPostRebootVerified>()
                : isA<OtaPostRebootFailedAttempt>(),
          );
          expect(ble.uploadCommands, ['ota_begin', 'ota_end']);
          expect(await file.exists(), isFalse);
          expect(second.pendingOtaVerification, isNull);
          await subscription.cancel();
        } finally {
          if (second != null) {
            await disposeBoard(second, ble);
          } else {
            await disposeBoard(first.service, ble);
          }
          await first.directory.delete(recursive: true);
          await directory.delete(recursive: true);
        }
      },
    );
  }
}

void _expectNoOtaMutation(_Journey journey, _HeldStore store) {
  expect(journey.ble.uploadCommands, isEmpty);
  expect(journey.ble.imageWrites, 0);
  expect(journey.ble.received, 0);
  expect(journey.service.pendingOtaVerification, isNull);
  expect(store.entered.isCompleted, isFalse);
}

Uint8List _bytesFromHex(String text) => Uint8List.fromList([
  for (int offset = 0; offset < text.length; offset += 2)
    int.parse(text.substring(offset, offset + 2), radix: 16),
]);
