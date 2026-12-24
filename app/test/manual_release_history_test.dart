import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/l10n/generated/app_localizations.dart';
import 'package:litch_mobile/src/models/manual_release_history.dart';
import 'package:litch_mobile/src/screens/manual_screen.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  test('offline firmware history matches canonical release notes', () {
    final source = File('../docs/release/firmware_notes.md').readAsStringSync();
    final sections = source.split(RegExp(r'^## ', multiLine: true)).skip(1);
    expect(ManualReleaseHistory.firmware.length, sections.length);
    for (final (index, section) in sections.indexed) {
      final lines = section.split('\n');
      final entry = ManualReleaseHistory.firmware[index];
      expect(entry.version, lines.first);
      final content = lines
          .skip(1)
          .where((line) => line.trim().isNotEmpty)
          .toList();
      final expected = content
          .map(
            (line) => line
                .trim()
                .replaceFirst(RegExp(r'^-\s+'), '')
                .replaceAll('**', '')
                .replaceAll('`', ''),
          )
          .toList();
      expect(entry.lines, expected);
      expect(entry.lines, isNotEmpty);
      expect(entry.bullets, {
        for (final (i, line) in content.indexed)
          if (line.trimLeft().startsWith('- ')) i,
      });
    }
  });
  test('history preserves app text, order and actual builds', () {
    final source =
        jsonDecode(
              File('assets/releases/app_store_notes.json').readAsStringSync(),
            )
            as Map<String, dynamic>;
    final releases = source['releases'] as List<dynamic>;
    expect(ManualReleaseHistory.apps.length, releases.length);
    for (final (index, release) in releases.indexed) {
      final entry = ManualReleaseHistory.apps[index];
      expect(entry.version, release['version']);
      expect(entry.build, release['build_number']);
      expect(entry.lines, [release['notes']]);
      expect(entry.bullets, isEmpty);
    }
  });
  test('firmware versions have unique nonempty content', () {
    final entries = ManualReleaseHistory.firmware;
    expect(
      entries.map((entry) => entry.version).toSet().length,
      entries.length,
    );
    for (final entry in entries) {
      expect(entry.lines, isNotEmpty);
      expect(entry.lines.toSet().length, entry.lines.length);
    }
  });
  testWidgets('initial firmware release is searchable and readable with Back', (
    tester,
  ) async {
    await tester.pumpWidget(
      MaterialApp(
        localizationsDelegates: AppLocalizations.localizationsDelegates,
        supportedLocales: AppLocalizations.supportedLocales,
        home: const ManualScreen(),
      ),
    );
    await tester.enterText(
      find.byKey(const ValueKey('manual-search')),
      'Initial release',
    );
    await tester.pumpAndSettle();
    final result = find.byKey(
      const ValueKey('manual-search-firmware-release-notes'),
    );
    await tester.ensureVisible(result);
    await tester.tap(result);
    await tester.pumpAndSettle();
    final heading = find.text('1.0.2');
    await tester.ensureVisible(heading);
    await tester.pumpAndSettle();
    expect(heading.hitTestable(), findsOneWidget);
    expect(find.text('Initial release'), findsOneWidget);
    expect(
      find.textContaining('Play Classic or Duck Chess with a friend'),
      findsOneWidget,
    );
    expect(
      find.textContaining('Use the Foxie Litch app to review saved games'),
      findsOneWidget,
    );
    await tester.tap(find.byType(BackButton));
    await tester.pumpAndSettle();
    expect(result, findsOneWidget);
  });
  for (final locale in AppLocalizations.supportedLocales) {
    testWidgets('release topics are searchable and return offline $locale', (
      tester,
    ) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(320, 640);
      addTearDown(tester.view.resetDevicePixelRatio);
      addTearDown(tester.view.resetPhysicalSize);
      await tester.pumpWidget(
        MaterialApp(
          locale: locale,
          localizationsDelegates: AppLocalizations.localizationsDelegates,
          supportedLocales: AppLocalizations.supportedLocales,
          home: const ManualScreen(),
        ),
      );
      await tester.pumpAndSettle();
      final search = find.byKey(const ValueKey('manual-search'));
      for (final id in ['app-release-notes', 'firmware-release-notes']) {
        await tester.enterText(search, '1.0.8');
        await tester.pumpAndSettle();
        final result = find.byKey(ValueKey('manual-search-$id'));
        expect(result, findsOneWidget);
        await tester.ensureVisible(result);
        await tester.tap(result);
        await tester.pumpAndSettle();
        expect(
          find
              .byKey(PageStorageKey<String>('manual-$id-article-scroll'))
              .hitTestable(),
          findsOneWidget,
        );
        expect(find.byKey(ValueKey('manual-$id-body')), findsOneWidget);
        final strings = lookupAppLocalizations(locale);
        final heading = id == 'app-release-notes'
            ? '1.0.8 (${strings.manualReleaseBuildLabel} 58)'
            : '1.0.8';
        expect(find.text(heading), findsWidgets);
        expect(find.textContaining('## 1.0.8'), findsNothing);
        expect(find.textContaining('**'), findsNothing);
        if (locale.languageCode == 'en') {
          expect(find.text('Published notes in English'), findsNothing);
        }
        await tester.tap(find.byType(BackButton));
        await tester.pumpAndSettle();
      }
    });
  }
}
