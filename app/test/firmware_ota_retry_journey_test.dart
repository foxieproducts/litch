import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/constants/firmware_release.dart';
import 'package:litch_mobile/src/models/firmware_release_snapshot.dart';
import 'package:litch_mobile/src/screens/firmware_screen.dart';
import 'package:litch_mobile/src/services/connection_ota_codec.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/firmware_artifact_validator.dart';
import 'package:litch_mobile/src/services/firmware_download_service.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:package_info_plus/package_info_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'support/firmware_test_fixture.dart';
import 'support/memory_ota_target_store.dart';
import 'support/owner_pairing_board.dart';
import 'support/reboot_reply_ble.dart';

class _DroppingOwnerBoard extends OwnerPairingBoard {
  _DroppingOwnerBoard(this.image) {
    state = 5;
    flags = 7;
    dropFirstVersionReply = false;
    beginReply = '{"b":1,"proto":2,"chunk":234,"window":4096,"burst":8}';
  }

  final List<int> image;
  final secondImageBytes = <int>[];
  String? secondOffer;
  int? resumedOffset;
  bool autoConnect = false;
  bool dropped = false;
  int firstImageWrites = 0;
  final secondBegin = Completer<void>();
  final secondEnd = Completer<void>();
  bool beganBeforeAcceptance = false;
  int acceptedProofsAfterRestart = 0;

  @override
  Map<String, Object?> attemptProof(int request) {
    final proof = super.attemptProof(request);
    if (connections.length > 1 &&
        runtimeAccepted == 1 &&
        ++acceptedProofsAfterRestart == 2) {
      proof['v'] = 0;
    }
    return proof;
  }

  @override
  Stream<ConnectionStateUpdate> connectToDevice({
    required String id,
    Map<Uuid, List<Uuid>>? servicesWithCharacteristicsToDiscover,
    Duration? connectionTimeout,
  }) {
    final stream = super.connectToDevice(
      id: id,
      servicesWithCharacteristicsToDiscover:
          servicesWithCharacteristicsToDiscover,
      connectionTimeout: connectionTimeout,
    );
    if (autoConnect) {
      final connection = connections.last;
      runtimeAccepted = 0;
      // A restarted board has no live RAM admission from the old boot.
      ++bootNonce;
      admissionAttempt = 0;
      admissionPhase = 0;
      admissionSourceSlot = admissionTargetSlot = 255;
      admissionSourceSequence = admissionExpectedSequence = 0;
      Timer.run(
        () => connection.add(
          ConnectionStateUpdate(
            deviceId: id,
            connectionState: DeviceConnectionState.connected,
            failure: null,
          ),
        ),
      );
      Timer(const Duration(milliseconds: 700), () => runtimeAccepted = 1);
    }
    return stream;
  }

  @override
  void progress(int token, int sequence) {
    if (!dropped && firstImageWrites >= 36 && token == 3) return;
    super.progress(token, sequence);
  }

  @override
  Future<void> sharedWrite(Uint8List value) async {
    final packet = ConnectionSessionCodec.decode(value)!;
    final image =
        packet.kind == ConnectionSessionKind.object &&
        packet.code == ConnectionOtaCodec.dataObjectOpcode;
    if (image && dropped && connections.length == 1) {
      throw StateError('Native write retired after link loss');
    }
    if (image && connections.length > 1) {
      secondImageBytes.addAll(packet.body);
    }
    await super.sharedWrite(value);
    if (image && !dropped && ++firstImageWrites == 42) {
      dropped = true;
      connections.last.add(
        const ConnectionStateUpdate(
          deviceId: 'board-1',
          connectionState: DeviceConnectionState.disconnected,
          failure: null,
        ),
      );
      throw StateError('Native write interrupted by link loss');
    }
  }

  @override
  Future<void> commandWrite(List<int> value) async {
    final command = jsonDecode(utf8.decode(value)) as Map<String, dynamic>;
    if (command['cmd'] == 'ota_begin' && dropped) {
      secondOffer = command['r'] as String?;
      final offer = secondOffer;
      if (offer != null) {
        final offset = int.parse(offer.substring(0, 8), radix: 16);
        final header = image
            .take(16)
            .map((v) => v.toRadixString(16).padLeft(2, '0'))
            .join();
        final digest = sha256.convert(image.take(offset).toList()).toString();
        if (offer.substring(8, 40) == header && offer.substring(40) == digest) {
          resumedOffset = offset;
          beginReply = jsonEncode({
            'st': 'begin',
            'rx': offset,
            'resumed': 1,
            'proto': 2,
            'chunk': 234,
            'window': 4096,
            'burst': 8,
          });
        }
      }
    }
    await super.commandWrite(value);
    if (command['cmd'] == 'ota_begin' && resumedOffset != null) {
      received = resumedOffset!;
      lastRxAcknowledgement = resumedOffset!;
    }
    if (command['cmd'] == 'ota_begin' &&
        uploadCommands.where((c) => c == 'ota_begin').length == 2 &&
        !secondBegin.isCompleted) {
      beganBeforeAcceptance = runtimeAccepted != 1;
      secondBegin.complete();
    }
    if (command['cmd'] == 'ota_end' && !secondEnd.isCompleted) {
      secondEnd.complete();
    }
  }
}

class _LocalDownload extends FirmwareDownloadService {
  _LocalDownload(this.directory) {
    final bytes = makeEsp32s3Firmware(payloadBytes: List.filled(48000, 42));
    final release = FirmwareReleaseInfo.stable;
    final notes = 'Version: 1.2.3\n';
    snapshot = FirmwareReleaseSnapshot(
      release: release,
      manifest: makeFirmwareManifest(
        bytes,
        channel: release.channel.name,
        manifestUrl: release.manifestUrl,
        notesMarkdown: notes,
        version: '1.2.3',
      ),
      notesMarkdown: notes,
    );
    file = File('${directory.path}/firmware.bin')..writeAsBytesSync(bytes);
  }
  final Directory directory;
  late final FirmwareReleaseSnapshot snapshot;
  late final File file;

  @override
  Future<FirmwareReleaseSnapshot> fetchReleaseSnapshot(
    FirmwareReleaseInfo release,
  ) async => snapshot;

  @override
  Future<FirmwarePreparedFile> prepareFirmwareForUpdate(
    FirmwareReleaseSnapshot snapshot, {
    void Function(double)? onProgress,
  }) async => FirmwarePreparedFile(
    file: file,
    bytes: file.lengthSync(),
    downloaded: false,
    inspection: await FirmwareArtifactValidator.inspectFile(
      file,
      snapshot.manifest,
    ),
  );
}

void main() {
  testWidgets(
    'one Firmware action retries a dropped Android image stream on the same Owner',
    (tester) async {
      debugDefaultTargetPlatformOverride = TargetPlatform.android;
      const owner = '0102030405060708090a0b0c0d0e0f10';
      SharedPreferences.setMockInitialValues({
        'last_connected_board_id': 'board-1',
        'app_update_notices_disabled': true,
        'owned_litch_boards_v1': jsonEncode({
          owner: {
            'aliases': ['board-1'],
            'historyStorageKey': owner,
          },
        }),
      });
      PackageInfo.setMockInitialValues(
        appName: 'Litch',
        packageName: 'com.foxieproducts.litch_mobile',
        version: '1.0.6',
        buildNumber: '56',
        buildSignature: '',
      );
      late Directory directory;
      late _LocalDownload download;
      late _DroppingOwnerBoard board;
      late LitchBleService service;
      final initialized = await tester.runAsync(() async {
        directory = await Directory.systemTemp.createTemp('ota-retry-journey-');
        download = _LocalDownload(directory);
        board = _DroppingOwnerBoard(download.file.readAsBytesSync());
        service = LitchBleService(
          ble: board,
          pendingOtaStore: MemoryOtaTargetStore(),
          ownerPairingReadinessTimeout: const Duration(seconds: 2),
        );
        await connectBoard(service, board).timeout(const Duration(seconds: 5));
        final ready = await service
            .ensureProductReady('board-1')
            .timeout(const Duration(seconds: 5));
        return ready && service.durableBoardIdentity == owner;
      });
      expect(initialized, isTrue);
      final oldDebugPrint = debugPrint;
      final diagnostics = <String>[];
      final twoMetrics = Completer<void>();
      debugPrint = (String? message, {int? wrapWidth}) {
        if (message != null &&
            (message.contains('OTA upload requested:') ||
                message.contains('OTA stream checkpoint:') ||
                message.contains('OTA upload metrics:'))) {
          diagnostics.add(message);
          if (diagnostics
                      .where((line) => line.contains('OTA upload metrics:'))
                      .length >=
                  2 &&
              !twoMetrics.isCompleted) {
            twoMetrics.complete();
          }
        }
      };
      try {
        board.autoConnect = true;
        await tester.runAsync(() async {
          await tester.pumpWidget(
            MaterialApp(
              home: Scaffold(
                body: FirmwareScreen(
                  bleService: service,
                  boardId: 'board-1',
                  downloadService: download,
                  onRequestShowFirmwareTab: () {},
                  onUpdateActivityChanged: (_) {},
                ),
              ),
            ),
          );
        });
        for (var i = 0; i < 50; i++) {
          await tester.runAsync(() async {
            await Future<void>.delayed(const Duration(milliseconds: 20));
            await tester.pump();
          });
          final button = find.widgetWithText(FilledButton, 'Update Board');
          if (button.evaluate().isNotEmpty &&
              tester.widget<FilledButton>(button).onPressed != null) {
            break;
          }
        }
        final button = find.widgetWithText(FilledButton, 'Update Board');
        expect(button, findsOneWidget);
        expect(tester.widget<FilledButton>(button).onPressed, isNotNull);
        final restarted = await tester.runAsync(() async {
          tester.widget<FilledButton>(button).onPressed!();
          return board.secondBegin.future
              .then((_) => true)
              .timeout(const Duration(seconds: 5), onTimeout: () => false);
        });
        expect(
          restarted,
          isTrue,
          reason:
              'A transient unaccepted boot must wait without consuming a flash attempt',
        );
        expect(board.dropped, isTrue);
        expect(board.firstImageWrites, 42);
        expect(board.connections.length, 2);
        expect(
          board.uploadCommands.where((c) => c == 'ota_begin'),
          hasLength(2),
        );
        expect(board.beganBeforeAcceptance, isFalse);
        expect(
          board.acceptedProofsAfterRestart,
          greaterThanOrEqualTo(3),
          reason:
              'A transient preflight refusal does not spend a flash attempt',
        );
        final finalized = await tester.runAsync(
          () async => board.secondEnd.future
              .then((_) => true)
              .timeout(const Duration(seconds: 5), onTimeout: () => false),
        );
        expect(
          finalized,
          isTrue,
          reason: 'The second full transfer reaches End',
        );
        expect(board.resumedOffset, 4096);
        expect(board.secondOffer, startsWith('00001000'));
        expect(board.secondImageBytes, orderedEquals(board.image.skip(4096)));
        for (var i = 0; i < 50 && !twoMetrics.isCompleted; i++) {
          await tester.pump(const Duration(milliseconds: 20));
          await tester.runAsync(
            () => Future<void>.delayed(const Duration(milliseconds: 10)),
          );
        }
        expect(twoMetrics.isCompleted, isTrue);
        final retryLog = diagnostics.singleWhere(
          (line) => line.contains('resume_checkpoint_rx='),
        );
        expect(retryLog, contains('boot_changed=1'));
        final checkpointLines = diagnostics
            .where((line) => line.contains('OTA stream checkpoint:'))
            .toList();
        expect(checkpointLines, hasLength(1));
        final checkpointMatch = RegExp(
          r'start_rx=(\d+) rx=(\d+) total_bytes=(\d+)',
        ).firstMatch(checkpointLines.single);
        expect(checkpointMatch, isNotNull);
        expect(
          int.parse(checkpointMatch![2]!) - int.parse(checkpointMatch[1]!),
          greaterThanOrEqualTo(24576),
        );
        expect(checkpointMatch[3], '${board.image.length}');
        final summaries = diagnostics
            .where((line) => line.contains('OTA upload metrics:'))
            .toList();
        expect(summaries, hasLength(2));
        expect(summaries[0], contains('start_rx=0'));
        expect(summaries[1], contains('start_rx=4096'));
      } finally {
        debugPrint = oldDebugPrint;
        await tester.pumpWidget(const SizedBox.shrink());
        await tester.runAsync(() async {
          await disposeBoard(service, board);
          download.dispose();
          await directory.delete(recursive: true);
        });
        debugDefaultTargetPlatformOverride = null;
      }
    },
  );
}
