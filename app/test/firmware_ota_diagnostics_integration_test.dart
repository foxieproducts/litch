import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/l10n/generated/app_localizations.dart';
import 'package:litch_mobile/src/models/firmware_manifest.dart';
import 'package:litch_mobile/src/models/firmware_provenance.dart';
import 'package:litch_mobile/src/screens/connection_gate_screen.dart';
import 'package:litch_mobile/src/screens/firmware_screen.dart';
import 'package:litch_mobile/src/services/ota/litch_firmware_uploader.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics.dart';
import 'package:litch_mobile/src/services/ota/ota_post_reboot_verifier.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics_store.dart';
import 'package:litch_mobile/src/theme/litch_theme.dart';
import 'package:litch_mobile/src/widgets/firmware_update_card.dart';
import 'package:litch_mobile/src/widgets/ota_update_diagnostics_card.dart';
import 'package:litch_mobile/src/widgets/saved_ota_update_diagnostics_card.dart';
import 'package:package_info_plus/package_info_plus.dart';
// ignore: depend_on_referenced_packages
import 'package:path_provider_platform_interface/path_provider_platform_interface.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'health_render_capture.dart';
import 'firmware_screen_test.dart' as screen_fixture;
import 'support/app_upgrade_notice_fixture.dart';

class _FixturePathProvider extends PathProviderPlatform {
  _FixturePathProvider(this.applicationSupportPath);

  final String applicationSupportPath;

  @override
  Future<String?> getApplicationSupportPath() async => applicationSupportPath;
}

class _DiagnosticsFirmwareBleService
    extends screen_fixture.OtaFirmwareBleService {
  _DiagnosticsFirmwareBleService(this.diagnosticsStore);

  final OtaUpdateDiagnosticsStore diagnosticsStore;
  final StreamController<OtaPostRebootVerification> _verificationResults =
      StreamController<OtaPostRebootVerification>.broadcast(sync: true);
  bool returnFreshStore = false;
  bool verificationResolved = false;
  OtaVerificationTarget? historicalTarget;
  int diagnosticsCalls = 0;

  @override
  OtaVerificationTarget? get pendingOtaVerification => verificationResolved
      ? null
      : historicalTarget ?? super.pendingOtaVerification;

  @override
  Stream<OtaPostRebootVerification> get pendingOtaVerificationResultStream =>
      _verificationResults.stream;

  Future<void> publishBackgroundVerification(
    OtaPostRebootVerification result,
  ) async {
    verificationResolved = true;
    switch (result) {
      case OtaPostRebootVerified(:final version?):
        initialInstalledVersion = version;
      case OtaPostRebootDifferentImage(:final version):
        initialInstalledVersion = version;
      default:
        break;
    }
    final outcome = switch (result) {
      OtaPostRebootVerified() => OtaDiagnosticOutcome.verified,
      OtaPostRebootDifferentImage() => OtaDiagnosticOutcome.differentImage,
      OtaPostRebootPending() => OtaDiagnosticOutcome.pendingVerification,
      OtaPostRebootMismatch() => OtaDiagnosticOutcome.verificationFailed,
    };
    await diagnosticsStore.recordVerification(
      diagnosticsStore.beginVerifiedWorkflow(),
      OtaPostBootDiagnostics(outcome: outcome, elapsedMilliseconds: 0),
    );
    _verificationResults.add(result);
  }

  @override
  Future<void> dispose() async {
    await _verificationResults.close();
    await super.dispose();
  }

  @override
  Future<void> startScan() async {}

  @override
  Future<void> stopScan() async {}

  @override
  Future<OtaUpdateDiagnosticsStore?> get otaDiagnosticsStore async =>
      returnFreshStore
      ? OtaUpdateDiagnosticsStore(diagnosticsStore.file)
      : diagnosticsStore;

  @override
  Future<OtaPostRebootVerification?> verifyPendingOtaOnReadyLink() async {
    final result = await super.verifyPendingOtaOnReadyLink();
    if (result == null) return null;
    final outcome = switch (result) {
      OtaPostRebootVerified() => OtaDiagnosticOutcome.verified,
      OtaPostRebootDifferentImage() => OtaDiagnosticOutcome.differentImage,
      OtaPostRebootPending() => OtaDiagnosticOutcome.pendingVerification,
      OtaPostRebootMismatch() => OtaDiagnosticOutcome.verificationFailed,
    };
    await diagnosticsStore.recordVerification(
      diagnosticsStore.beginVerifiedWorkflow(),
      OtaPostBootDiagnostics(outcome: outcome, elapsedMilliseconds: 0),
    );
    return result;
  }

  @override
  Future<OtaUploadResult> uploadFirmwareFile({
    required String deviceId,
    required File firmwareFile,
    required FirmwareManifest manifest,
    OtaResumeCheckpoint? checkpoint,
    void Function(double progress)? onProgress,
    void Function(String status)? onStatus,
    void Function(OtaUpdateDiagnostics, OtaUpdateDiagnosticContext)?
    onDiagnostics,
  }) async {
    diagnosticsCalls += 1;
    final OtaUploadResult result = await super.uploadFirmwareFile(
      deviceId: deviceId,
      firmwareFile: firmwareFile,
      manifest: manifest,
      checkpoint: checkpoint,
      onProgress: onProgress,
      onStatus: onStatus,
    );
    if (result is OtaUploadPendingVerification) {
      await diagnosticsStore.recordVerification(
        diagnosticsStore.beginVerifiedWorkflow(),
        const OtaPostBootDiagnostics(
          outcome: OtaDiagnosticOutcome.pendingVerification,
          elapsedMilliseconds: 0,
        ),
      );
    }
    final int totalBytes = manifest.artifact.sizeBytes;
    onDiagnostics?.call(
      OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.awaitingVerification,
        outcome: OtaDiagnosticOutcome.pendingVerification,
        totalBytes: totalBytes,
        sentBytes: totalBytes,
        confirmedRxBytes: totalBytes,
        startRxBytes: 0,
        elapsedMilliseconds: 5432,
        beginMilliseconds: 27,
        beginControlMilliseconds: 12,
        streamMilliseconds: 3890,
        finalRxWaitMilliseconds: 410,
        finalizeMilliseconds: 95,
        terminalMilliseconds: 43,
        transferMode: 'negotiated',
        chunkBytes: 256,
        windowBytes: 4096,
        burst: 24,
        reliableWriteCount: 37,
        reliableWriteMilliseconds: 638,
        maximumReliableWriteMilliseconds: 61,
        creditWaitCount: 5,
        creditWaitMilliseconds: 273,
        maximumCreditWaitMilliseconds: 92,
        progressCount: 12,
        maximumProgressGapMilliseconds: 188,
        firmwareWriteBytes: totalBytes,
        firmwareWriteMilliseconds: 320,
        firmwareTransportErrors: 0,
      ),
      const OtaUpdateDiagnosticContext(
        selectedPacketCeilingBytes: 512,
        objectSubmissionCount: 37,
        nativeTransportMilliseconds: 638,
        grantWaitMilliseconds: 273,
        admissionTailMilliseconds: 19,
        preparationMilliseconds: 941,
        retryCount: 0,
      ),
    );

    return result;
  }
}

void main() {
  setUp(() {
    PackageInfo.setMockInitialValues(
      appName: 'Litch',
      packageName: 'com.foxieproducts.litchMobile',
      version: '0.5.0',
      buildNumber: '1',
      buildSignature: '',
    );
    SharedPreferences.setMockInitialValues(<String, Object>{
      'allow_beta_updates': false,
    });
  });

  testWidgets(
    'historical OTA target does not hide live firmware status or block reinstall',
    (WidgetTester tester) async {
      final Directory directory = (await tester.runAsync(
        () => Directory.systemTemp.createTemp('firmware-ota-history-screen-'),
      ))!;
      final OtaUpdateDiagnosticsStore store = OtaUpdateDiagnosticsStore(
        File('${directory.path}/diagnostics.json'),
      );
      final service = _DiagnosticsFirmwareBleService(store)
        ..historicalTarget = OtaVerificationTarget(
          deviceId: 'old-board-id',
          uploadConnectionToken: 2,
          version: '1.2.3',
          imageSha256: List<String>.filled(64, 'a').join(),
        )
        ..connectedProvenance = FirmwareProvenance.official(
          List<String>.filled(64, 'b').join(),
        )
        ..initialInstalledVersion = '1.2.3'
        ..installedVersion = '1.2.3'
        ..keepConnectionAfterUpload = true
        ..uploadResult = const OtaUploadPendingVerification(
          'reboot pending internal detail',
          connectionToken: 7,
        );
      addTearDown(() async {
        await service.dispose();
        await tester.runAsync(() async {
          if (await directory.exists()) await directory.delete(recursive: true);
        });
      });

      await loadHealthReviewFonts(tester);
      await tester.binding.setSurfaceSize(const Size(390, 844));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      await tester.pumpWidget(
        MaterialApp(
          theme: buildLitchTheme(),
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          home: Scaffold(
            body: FirmwareScreen(
              bleService: service,
              boardId: 'board-1',
              onRequestShowFirmwareTab: () {},
              onUpdateActivityChanged: (_) {},
              downloadService: screen_fixture.OtaFirmwareDownloadService(),
            ),
          ),
        ),
      );
      for (int i = 0; i < 20; i++) {
        await tester.pump(const Duration(milliseconds: 100));
      }

      expect(find.text('Installed version 1.2.3'), findsOneWidget);
      expect(find.text('Official firmware'), findsOneWidget);
      expect(find.text('Verify installed update'), findsNothing);
      expect(service.verificationAttempts, 0);
      expect(find.textContaining('selector'), findsNothing);
      expect(find.textContaining('Reconnect the original board'), findsNothing);
      expect(
        tester
            .widget<CheckboxListTile>(find.byType(CheckboxListTile))
            .onChanged,
        isNotNull,
      );
      final FilledButton update = tester.widget<FilledButton>(
        find.widgetWithText(FilledButton, 'Reinstall'),
      );
      expect(update.onPressed, isNotNull);

      update.onPressed!();
      await tester.pump();
      for (int i = 0; i < 20 && service.diagnosticsCalls == 0; i++) {
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 20)),
        );
        await tester.pump(const Duration(milliseconds: 20));
      }
      expect(service.diagnosticsCalls, 1);
      expect(service.verificationAttempts, 0);
      expect(service.pendingOtaVerification, isNotNull);
    },
  );

  testWidgets(
    'Board update hides diagnostics while offline Setup retains saved evidence',
    (WidgetTester tester) async {
      final Directory directory = (await tester.runAsync(
        () =>
            Directory.systemTemp.createTemp('firmware-ota-diagnostics-screen-'),
      ))!;
      final previousPathProvider = PathProviderPlatform.instance;
      PathProviderPlatform.instance = _FixturePathProvider(directory.path);
      addTearDown(() {
        PathProviderPlatform.instance = previousPathProvider;
      });
      final File file = File('${directory.path}/ota_update_diagnostics.json');
      final store = OtaUpdateDiagnosticsStore(file);
      final bleService = _DiagnosticsFirmwareBleService(store)
        ..uploadResult = const OtaUploadPendingVerification(
          'Rebooted; verification is pending.',
          connectionToken: 7,
        )
        ..keepConnectionAfterUpload = true
        ..verification = const OtaPostRebootPending(
          'The board is still checking this update.',
        );
      final downloadService = screen_fixture.OtaFirmwareDownloadService();
      bool updateActive = false;
      bool updateWasActive = false;
      bool diagnosticsPanelVisibleDuringUpdate = false;
      addTearDown(() async {
        await bleService.dispose();
        await tester.runAsync(() async {
          if (await directory.exists()) await directory.delete(recursive: true);
        });
      });

      void expectBoardDiagnosticsHidden() {
        expect(find.byType(SavedOtaUpdateDiagnosticsCard), findsNothing);
        expect(find.byType(OtaUpdateDiagnosticsCard), findsNothing);
        expect(find.text('Update diagnostics'), findsNothing);
      }

      await loadHealthReviewFonts(tester);
      SharedPreferences.setMockInitialValues(<String, Object>{});
      await tester.binding.setSurfaceSize(const Size(390, 844));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      await tester.pumpWidget(
        MaterialApp(
          theme: buildLitchTheme(),
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          home: Scaffold(
            body: FirmwareScreen(
              bleService: bleService,
              boardId: 'board-1',
              onRequestShowFirmwareTab: () {},
              onUpdateActivityChanged: (bool active) {
                updateActive = active;
                updateWasActive = updateWasActive || active;
                if (active) {
                  diagnosticsPanelVisibleDuringUpdate =
                      find.byType(SavedOtaUpdateDiagnosticsCard).evaluate().isNotEmpty ||
                      find.byType(OtaUpdateDiagnosticsCard).evaluate().isNotEmpty ||
                      find.text('Update diagnostics').evaluate().isNotEmpty;
                }
              },
              downloadService: downloadService,
            ),
          ),
        ),
      );
      for (int i = 0; i < 20; i++) {
        await tester.pump(const Duration(milliseconds: 100));
      }
      expectBoardDiagnosticsHidden();
      final Finder updateButton = find.widgetWithText(
        FilledButton,
        'Update Board',
      );
      expect(updateButton, findsOneWidget);
      final FilledButton button = tester.widget<FilledButton>(updateButton);
      expect(button.onPressed, isNotNull);
      await tester.runAsync(() async {
        button.onPressed!();
        await Future<void>.delayed(const Duration(milliseconds: 50));
      });
      expect(bleService.diagnosticsCalls, 1);
      expect(updateWasActive, isTrue);
      expect(updateActive, isTrue);
      expect(diagnosticsPanelVisibleDuringUpdate, isFalse);
      expectBoardDiagnosticsHidden();
      OtaDiagnosticsReadResult? saved;
      for (int i = 0; i < 60; i++) {
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 25)),
        );
        await tester.pump(const Duration(milliseconds: 10));
        saved = await tester.runAsync(
          () => OtaUpdateDiagnosticsStore(file).load(),
        );
        if (updateWasActive &&
            !updateActive &&
            saved?.latestUpload?.stage ==
                OtaDiagnosticStage.awaitingVerification) {
          break;
        }
      }
      for (int i = 0; i < 3; i++) {
        await tester.pump(const Duration(milliseconds: 100));
      }

      expect(bleService.diagnosticsCalls, 1);
      expect(updateActive, isFalse);
      expectBoardDiagnosticsHidden();
      expect(saved, isNotNull);
      final OtaDiagnosticsReadResult savedResult = saved!;
      expect(savedResult.availability, OtaDiagnosticsAvailability.available);
      expect(
        savedResult.latestUpload?.stage,
        OtaDiagnosticStage.awaitingVerification,
      );
      expect(
        savedResult.latestUpload?.outcome,
        OtaDiagnosticOutcome.pendingVerification,
      );
      expect(savedResult.latestUpload?.streamMilliseconds, 3890);
      expect(savedResult.latestUpload?.selectedPacketCeilingBytes, 512);
      expect(savedResult.latestUpload?.objectSubmissionCount, 37);
      expect(savedResult.latestUpload?.nativeTransportMilliseconds, 638);
      expect(savedResult.latestUpload?.grantWaitMilliseconds, 273);
      expect(savedResult.latestUpload?.admissionTailMilliseconds, 19);
      expect(savedResult.latestUpload?.preparationMilliseconds, isNotNull);
      expect(
        savedResult.latestUpload!.preparationMilliseconds,
        inInclusiveRange(0, 0x7fffffff),
      );
      expect(
        savedResult.lastVerification?.outcome,
        OtaDiagnosticOutcome.pendingVerification,
      );
      await tester.runAsync(
        () => bleService.publishBackgroundVerification(
          const OtaPostRebootVerified(version: '1.2.3'),
        ),
      );
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 100));
      expect(find.text('Installed version 1.2.3'), findsOneWidget);
      expectBoardDiagnosticsHidden();
      expect(
        tester
            .widget<FirmwareUpdateCard>(find.byType(FirmwareUpdateCard))
            .uploadProgress,
        1,
      );
      final verifiedResult = await tester.runAsync(
        () => OtaUpdateDiagnosticsStore(file).load(),
      );
      expect(
        verifiedResult?.lastVerification?.outcome,
        OtaDiagnosticOutcome.verified,
      );
      expect(find.text('Installed version 1.2.3'), findsOneWidget);
      expectBoardDiagnosticsHidden();
      bleService
        ..connected = false
        ..currentConnectedId = null
        ..returnFreshStore = true;
      await tester.pumpWidget(const SizedBox.shrink());
      await tester.pumpWidget(
        MaterialApp(
          theme: buildLitchTheme(),
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          home: ConnectionGateScreen(
            bleService: bleService,
            appUpgradeNoticeService: firstInstallNoticeService(),
          ),
        ),
      );
      for (int i = 0; i < 6; i++) {
        await tester.pump(const Duration(milliseconds: 100));
      }
      await tester.tap(
        find.byKey(const ValueKey('disconnected-destination-setup')),
      );
      for (int i = 0; i < 6; i++) {
        await tester.pump(const Duration(milliseconds: 100));
      }
      expect(find.byType(SavedOtaUpdateDiagnosticsCard), findsOneWidget);
      expect(
        find.byKey(const ValueKey('open-contact-support')),
        findsOneWidget,
      );
      final OtaDiagnosticsReadResult? remountedRead = await tester.runAsync(
        () async {
          final setupStore = await OtaUpdateDiagnosticsStore.open();
          expect(setupStore.file.path, file.path);
          return setupStore.load();
        },
      );
      expect(remountedRead?.availability, OtaDiagnosticsAvailability.available);
      expect(
        remountedRead?.lastVerification?.outcome,
        OtaDiagnosticOutcome.verified,
      );
      for (int i = 0; i < 20; i++) {
        if (find.byType(OtaUpdateDiagnosticsCard).evaluate().isNotEmpty) break;
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 25)),
        );
        await tester.pump(const Duration(milliseconds: 25));
      }
      await tester.ensureVisible(find.text('Update diagnostics'));
      await tester.tap(find.text('Update diagnostics'));
      await tester.pump(const Duration(milliseconds: 300));
      expect(find.byType(OtaUpdateDiagnosticsCard), findsOneWidget);
      expect(find.text('Update diagnostics'), findsOneWidget);
      expect(find.text('Selected packet ceiling'), findsOneWidget);
      expect(find.text('512 bytes'), findsOneWidget);
      expect(find.text('Native transport'), findsOneWidget);
      expect(find.text('638 ms'), findsWidgets);
      expect(find.text('Grant wait'), findsOneWidget);
      expect(find.text('273 ms'), findsWidgets);
      expect(find.text('Preparation'), findsOneWidget);
      expect(find.text('Last verification'), findsOneWidget);
    },
  );
}
