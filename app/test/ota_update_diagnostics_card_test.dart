import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/l10n/generated/app_localizations.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics.dart';
import 'package:litch_mobile/src/services/ota/ota_update_diagnostics_store.dart';
import 'package:litch_mobile/src/widgets/ota_update_diagnostics_card.dart';

void main() {
  testWidgets('shows persisted upload and independent verification summary', (
    tester,
  ) async {
    const result = OtaDiagnosticsReadResult(
      availability: OtaDiagnosticsAvailability.available,
      latestUpload: OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.finished,
        outcome: OtaDiagnosticOutcome.pendingVerification,
        totalBytes: 8192,
        sentBytes: 8192,
        confirmedRxBytes: 8192,
        elapsedMilliseconds: 1200,
        streamMilliseconds: 1000,
        chunkBytes: 96,
        windowBytes: 4096,
        creditWaitCount: 2,
        creditWaitMilliseconds: 40,
        acceptedResumeBytes: 4096,
      ),
      lastVerification: OtaPostBootDiagnostics(
        outcome: OtaDiagnosticOutcome.verified,
        elapsedMilliseconds: 525,
      ),
    );
    await tester.pumpWidget(
      const MaterialApp(
        localizationsDelegates: AppLocalizations.localizationsDelegates,
        supportedLocales: AppLocalizations.supportedLocales,
        home: Scaffold(body: OtaUpdateDiagnosticsCard(result: result)),
      ),
    );
    await tester.tap(find.text('Update diagnostics'));
    await tester.pumpAndSettle();
    expect(find.text('Last upload'), findsOneWidget);
    expect(find.text('Confirmed'), findsOneWidget);
    expect(find.text('Last verification'), findsOneWidget);
    expect(
      find.text('Waiting for the board to reboot and verify the update...'),
      findsOneWidget,
    );
    expect(
      find.text('Selected firmware verified on this board. · 525 ms'),
      findsOneWidget,
    );
    expect(find.text('deviceId'), findsNothing);
  });

  testWidgets('reports storage downgrade without exposing file errors', (
    tester,
  ) async {
    const result = OtaDiagnosticsReadResult(
      availability: OtaDiagnosticsAvailability.unavailable,
    );
    await tester.pumpWidget(
      const MaterialApp(
        localizationsDelegates: AppLocalizations.localizationsDelegates,
        supportedLocales: AppLocalizations.supportedLocales,
        home: Scaffold(body: OtaUpdateDiagnosticsCard(result: result)),
      ),
    );
    await tester.tap(find.text('Update diagnostics'));
    await tester.pumpAndSettle();
    expect(find.text('Saved diagnostics unavailable'), findsOneWidget);
    expect(find.textContaining('Exception'), findsNothing);
  });

  testWidgets('uses the selected locale for the diagnostics heading', (
    tester,
  ) async {
    const result = OtaDiagnosticsReadResult(
      availability: OtaDiagnosticsAvailability.empty,
    );
    await tester.pumpWidget(
      const MaterialApp(
        locale: Locale('de'),
        localizationsDelegates: AppLocalizations.localizationsDelegates,
        supportedLocales: AppLocalizations.supportedLocales,
        home: Scaffold(body: OtaUpdateDiagnosticsCard(result: result)),
      ),
    );
    expect(find.text('Update-Diagnose'), findsOneWidget);
  });
}
