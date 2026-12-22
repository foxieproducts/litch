import 'dart:convert';
import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/ota/litch_firmware_uploader.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics_store.dart';
import 'package:litch_mobile/src/services/ota/ota_status_event.dart';

void main() {
  test(
    'resume rate counts only newly confirmed bytes and handles no progress',
    () {
      final resumed = OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.transferring,
        outcome: OtaDiagnosticOutcome.inProgress,
        totalBytes: 16384,
        sentBytes: 12288,
        confirmedRxBytes: 12288,
        startRxBytes: 8192,
        acceptedResumeBytes: 8192,
        elapsedMilliseconds: 900,
        streamMilliseconds: 250,
      );
      expect(resumed.throughputBytesPerSecond, 16384);
      expect(
        OtaUpdateDiagnostics.fromJson(
          resumed.toJson(),
        ).throughputBytesPerSecond,
        16384,
      );
      expect(
        const OtaUpdateDiagnostics(
          stage: OtaDiagnosticStage.transferring,
          outcome: OtaDiagnosticOutcome.inProgress,
          totalBytes: 100,
          sentBytes: 0,
          confirmedRxBytes: 0,
          elapsedMilliseconds: 0,
        ).throughputBytesPerSecond,
        isNull,
      );
      expect(
        const OtaUpdateDiagnostics(
          stage: OtaDiagnosticStage.transferring,
          outcome: OtaDiagnosticOutcome.inProgress,
          totalBytes: 100,
          sentBytes: 20,
          confirmedRxBytes: 20,
          elapsedMilliseconds: 20,
          streamMilliseconds: 0,
        ).throughputBytesPerSecond,
        isNull,
      );
    },
  );

  test(
    'latest upload persists atomically and stale leases cannot replace it',
    () async {
      final directory = await Directory.systemTemp.createTemp('ota-diag-');
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/summary.json');
      final store = OtaUpdateDiagnosticsStore(file);
      final first = await store.beginAttempt(
        OtaUpdateDiagnostics.initial(totalBytes: 16384),
      );
      final resumed = OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.transferring,
        outcome: OtaDiagnosticOutcome.inProgress,
        totalBytes: 16384,
        sentBytes: 12288,
        confirmedRxBytes: 12288,
        startRxBytes: 8192,
        acceptedResumeBytes: 8192,
        elapsedMilliseconds: 900,
        streamMilliseconds: 250,
        creditWaitCount: 2,
        creditWaitMilliseconds: 85,
      );
      expect(
        await store.update(first, resumed),
        OtaDiagnosticsWriteResult.saved,
      );
      await store.flush();
      final reloaded = await OtaUpdateDiagnosticsStore(file).load();
      expect(reloaded.availability, OtaDiagnosticsAvailability.available);
      expect(reloaded.latestUpload?.acceptedResumeBytes, 8192);
      expect(reloaded.latestUpload?.throughputBytesPerSecond, 16384);
      expect(reloaded.latestUpload?.creditWaitCount, 2);
      expect(await File('${file.path}.tmp').exists(), isFalse);

      final queuedStaleWrite = store.update(
        first,
        resumed.withContext(
          const OtaUpdateDiagnosticContext(objectSubmissionCount: 7),
        ),
      );
      final second = await store.beginAttempt(
        OtaUpdateDiagnostics.initial(totalBytes: 2048),
      );
      expect(await queuedStaleWrite, OtaDiagnosticsWriteResult.staleAttempt);
      expect(
        await store.update(first, resumed),
        OtaDiagnosticsWriteResult.staleAttempt,
      );
      await store.flush();
      expect((await store.load()).latestUpload?.totalBytes, 2048);
      expect(second, isNot(same(first)));

      final persistedText = await file.readAsString();
      expect(persistedText, isNot(contains('deviceId')));
      expect(persistedText, isNot(contains('artifactSha256')));
      expect(persistedText, isNot(contains('attemptId')));
      expect(jsonDecode(persistedText), isA<Map<String, Object?>>());
    },
  );

  test('resumed uploader persists accepted offset and new-byte rate', () async {
    final directory = await Directory.systemTemp.createTemp('ota-live-resume-');
    addTearDown(() => directory.delete(recursive: true));
    final firmware = File('${directory.path}/firmware.bin');
    await firmware.writeAsBytes(
      List<int>.generate(16384, (index) => index & 255),
    );
    final events = StreamController<OtaStatusEvent>.broadcast(sync: true);
    addTearDown(events.close);
    final snapshots = <OtaUpdateDiagnostics>[];
    var received = 8192;
    final uploader = LitchFirmwareUploader(
      connectionToken: 9,
      events: events.stream,
      beforeEnd: () async {},
      sendControl: (payload) async {
        if (payload['cmd'] == 'ota_begin') {
          events.add(
            OtaStatusEvent(
              deviceId: 'test-only',
              generation: 1,
              kind: OtaStatusKind.begin,
              state: 'begin',
              rawText: '{}',
              payload: const <String, Object?>{
                'st': 'begin',
                'resumed': 1,
                'rx': 8192,
                'proto': 2,
                'chunk': 96,
                'window': 12288,
                'burst': 12,
              },
              rxBytes: 8192,
            ),
          );
        } else if (payload['cmd'] == 'ota_end') {
          events.add(
            const OtaStatusEvent(
              deviceId: 'test-only',
              generation: 1,
              kind: OtaStatusKind.done,
              state: 'done',
              rawText: '{}',
              payload: <String, Object?>{},
            ),
          );
        }
        return true;
      },
      writeChunk: (bytes, {required bool reliable}) async {
        await Future<void>.delayed(const Duration(milliseconds: 1));
        received += bytes.length;
        events.add(
          OtaStatusEvent(
            deviceId: 'test-only',
            generation: 1,
            kind: OtaStatusKind.progress,
            state: 'progress',
            rawText: '{}',
            payload: const <String, Object?>{},
            rxBytes: received,
          ),
        );
      },
    );
    final result = await uploader.upload(
      firmwareFile: firmware,
      totalBytes: 16384,
      resumeConfirmedBytes: 12288,
      onDiagnosticSnapshot: snapshots.add,
    );
    expect(result, isA<OtaUploadFinalized>());
    final finalSnapshot = snapshots.last;
    expect(finalSnapshot.stage, OtaDiagnosticStage.finished);
    expect(finalSnapshot.outcome, OtaDiagnosticOutcome.finalized);
    expect(finalSnapshot.acceptedResumeBytes, 8192);
    expect(finalSnapshot.startRxBytes, 8192);
    expect(finalSnapshot.confirmedRxBytes, 16384);
    expect(finalSnapshot.throughputBytesPerSecond, greaterThan(0));
    expect(
      finalSnapshot.throughputBytesPerSecond,
      (8192 * 1000) ~/ finalSnapshot.streamMilliseconds,
    );

    final store = OtaUpdateDiagnosticsStore(
      File('${directory.path}/saved.json'),
    );
    final lease = await store.beginAttempt(
      OtaUpdateDiagnostics.initial(totalBytes: 16384),
    );
    expect(
      await store.update(lease, finalSnapshot),
      OtaDiagnosticsWriteResult.saved,
    );
    await store.flush();
    final loaded = await OtaUpdateDiagnosticsStore(store.file).load();
    expect(loaded.latestUpload?.acceptedResumeBytes, 8192);
    expect(
      loaded.latestUpload?.throughputBytesPerSecond,
      finalSnapshot.throughputBytesPerSecond,
    );
  });

  test('verification is stored independently from the last upload', () async {
    final directory = await Directory.systemTemp.createTemp('ota-verify-');
    addTearDown(() => directory.delete(recursive: true));
    final file = File('${directory.path}/summary.json');
    final store = OtaUpdateDiagnosticsStore(file);
    final lease = await store.beginAttempt(
      OtaUpdateDiagnostics.initial(totalBytes: 1024),
    );
    await store.update(
      lease,
      const OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.awaitingVerification,
        outcome: OtaDiagnosticOutcome.pendingVerification,
        totalBytes: 1024,
        sentBytes: 1024,
        confirmedRxBytes: 1024,
        elapsedMilliseconds: 110,
        streamMilliseconds: 60,
        finalizeMilliseconds: 12,
      ),
    );
    await store.flush();

    // A new process has no upload lease. Its verified workflow writes only
    // the standalone outcome, after service-side ownership validation.
    final afterRestart = OtaUpdateDiagnosticsStore(file);
    final verification = afterRestart.beginVerifiedWorkflow();
    expect(
      await afterRestart.recordVerification(
        verification,
        const OtaPostBootDiagnostics(
          outcome: OtaDiagnosticOutcome.verified,
          elapsedMilliseconds: 640,
        ),
      ),
      OtaDiagnosticsWriteResult.saved,
    );
    final loaded = await OtaUpdateDiagnosticsStore(file).load();
    expect(
      loaded.latestUpload?.outcome,
      OtaDiagnosticOutcome.pendingVerification,
    );
    expect(loaded.latestUpload?.verificationMilliseconds, isNull);
    expect(loaded.lastVerification?.outcome, OtaDiagnosticOutcome.verified);
    expect(loaded.lastVerification?.elapsedMilliseconds, 640);
  });

  test(
    'next valid capture replaces corrupt diagnostics without raw errors',
    () async {
      final directory = await Directory.systemTemp.createTemp('ota-corrupt-');
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/summary.json');
      await file.writeAsString('{not-json');
      final store = OtaUpdateDiagnosticsStore(file);
      expect(
        (await store.load()).availability,
        OtaDiagnosticsAvailability.unavailable,
      );
      final lease = await store.beginAttempt(
        OtaUpdateDiagnostics.initial(totalBytes: 50),
      );
      expect(
        await store.update(
          lease,
          const OtaUpdateDiagnostics(
            stage: OtaDiagnosticStage.finished,
            outcome: OtaDiagnosticOutcome.failed,
            totalBytes: 50,
            sentBytes: 0,
            confirmedRxBytes: 0,
            elapsedMilliseconds: 11,
            retryReason: OtaDiagnosticRetryReason.transferInterrupted,
          ),
        ),
        OtaDiagnosticsWriteResult.saved,
      );
      final loaded = await OtaUpdateDiagnosticsStore(file).load();
      expect(loaded.availability, OtaDiagnosticsAvailability.available);
      expect(
        loaded.latestUpload?.retryReason,
        OtaDiagnosticRetryReason.transferInterrupted,
      );
      expect(await File('${file.path}.tmp').exists(), isFalse);
    },
  );

  test('transport attachment stays distinct from receive-window credit', () {
    final snapshot = OtaUpdateDiagnostics.initial(totalBytes: 100).withContext(
      const OtaUpdateDiagnosticContext(
        objectSubmissionCount: 17,
        nativeTransportMilliseconds: 31,
        grantWaitMilliseconds: 9,
        admissionTailMilliseconds: 4,
      ),
    );
    final roundTrip = OtaUpdateDiagnostics.fromJson(snapshot.toJson());
    expect(roundTrip.objectSubmissionCount, 17);
    expect(roundTrip.nativeTransportMilliseconds, 31);
    expect(roundTrip.grantWaitMilliseconds, 9);
    expect(roundTrip.admissionTailMilliseconds, 4);
    expect(roundTrip.creditWaitCount, 0);
  });
}
