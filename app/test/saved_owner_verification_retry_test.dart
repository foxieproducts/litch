import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart'
    show debugDefaultTargetPlatformOverride;
import 'package:flutter/material.dart';
import 'package:flutter_reactive_ble/flutter_reactive_ble.dart'
    show ConnectionStateUpdate, DeviceConnectionState;
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/models/litch_board.dart';
import 'package:litch_mobile/src/screens/connection_gate_screen.dart';
import 'package:litch_mobile/src/services/app_trace_recorder.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:litch_mobile/src/services/ota/ota_post_reboot_verifier.dart';
import 'package:package_info_plus/package_info_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'support/memory_ota_target_store.dart';
import 'support/owner_pairing_board.dart';
import 'support/reboot_reply_ble.dart';

const boardId = 'board-1';
const identity = '0102030405060708090a0b0c0d0e0f10';
const otherIdentity = '1102030405060708090a0b0c0d0e0f10';
const saved = LitchBoard(id: boardId, name: 'Litch', rssi: -40);
const nearby = LitchBoard(id: 'other-alias', name: 'Litch', rssi: -40);

class _RetryTrace implements AppTraceSink {
  final retries = <Map<String, Object?>>[];
  @override
  void record(String event, {Map<String, Object?> fields = const {}}) {
    if (event == 'ble.saved_owner_verification_retry') {
      retries.add(Map.of(fields));
    }
  }
}

class _Service extends LitchBleService {
  _Service(
    OwnerPairingBoard board,
    MemoryOtaTargetStore store,
    _RetryTrace trace,
  ) : super(ble: board, pendingOtaStore: store, appTrace: trace);
  final advertisements = StreamController<List<LitchBoard>>.broadcast(
    sync: true,
  );
  @override
  Stream<List<LitchBoard>> get boardsStream => advertisements.stream;
  @override
  Future<void> startScan() async {}
}

Future<void> settleTransport(WidgetTester tester) async {
  // Android/iOS method-channel completions use the platform event loop. Keep
  // the widget, owner State notifications and retry timer in the test clock.
  for (var turn = 0; turn < 8; turn++) {
    await tester.pump(Duration.zero);
    await tester.runAsync(() => turns(1));
  }
}

void background(WidgetTester tester) {
  for (final state in [
    AppLifecycleState.inactive,
    AppLifecycleState.hidden,
    AppLifecycleState.paused,
  ]) {
    tester.binding.handleAppLifecycleStateChanged(state);
  }
}

void foreground(WidgetTester tester) {
  for (final state in [
    AppLifecycleState.hidden,
    AppLifecycleState.inactive,
    AppLifecycleState.resumed,
  ]) {
    tester.binding.handleAppLifecycleStateChanged(state);
  }
}

Future<void> turns([int n = 30]) async {
  for (var i = 0; i < n; i++) {
    await Future<void>.delayed(Duration.zero);
  }
}

void registry(Map<String, List<String>> records) {
  SharedPreferences.setMockInitialValues({
    'last_connected_board_id': boardId,
    'app_update_notices_disabled': true,
    'owned_litch_boards_v1': jsonEncode({
      for (final r in records.entries)
        r.key: {'aliases': r.value, 'historyStorageKey': r.key},
    }),
  });
}

void link(OwnerPairingBoard board, DeviceConnectionState state) {
  board.connections.last.add(
    ConnectionStateUpdate(
      deviceId: boardId,
      connectionState: state,
      failure: null,
    ),
  );
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  setUp(() {
    registry({
      identity: [boardId],
    });
    PackageInfo.setMockInitialValues(
      appName: 'Litch',
      packageName: 'com.foxieproducts.litchMobile',
      version: '1.0.6',
      buildNumber: '56',
      buildSignature: '',
    );
  });

  for (final outcome in [
    'confirmed',
    'unpaired',
    'add',
    'wrong identity',
    'claim',
    'foreign',
    'missing identity',
    'owner capability absent',
    'shared session closes',
    'retired',
  ]) {
    test('saved owner verification on fresh link: $outcome', () async {
      debugDefaultTargetPlatformOverride = TargetPlatform.iOS;
      addTearDown(() => debugDefaultTargetPlatformOverride = null);
      final board = OwnerPairingBoard()
        ..state = 6
        ..flags = 5;
      final service = LitchBleService(
        ble: board,
        pendingOtaStore: MemoryOtaTargetStore(),
        ownerPairingReadinessTimeout: const Duration(seconds: 1),
      );
      addTearDown(() => disposeBoard(service, board));
      await connectBoard(service, board);
      await turns();
      expect(service.quietSavedOwnerIdentity, identity);
      final old = service.connectionSessionToken;
      final retry = service.verifySavedOwnerOnFreshLink(boardId, identity);
      // Retirement happens before any asynchronous native work. An old
      // State replay cannot enable products in the replacement generation.
      expect(service.connectionSessionToken, greaterThan(old));
      board.setState(5, nextFlags: 7);
      expect(service.productReady, isFalse);
      await turns();
      expect(board.connections, hasLength(2));
      board.state = switch (outcome) {
        'unpaired' => 1,
        'claim' => 2,
        'add' ||
        'foreign' ||
        'missing identity' ||
        'shared session closes' ||
        'retired' => 6,
        _ => 5,
      };
      board.flags = switch (outcome) {
        'unpaired' || 'claim' => 4,
        'add' => 13,
        'foreign' ||
        'missing identity' ||
        'shared session closes' ||
        'retired' => 5,
        _ => 7,
      };
      board.reason = outcome == 'add' || outcome == 'foreign' ? 8 : 0;
      board.attempt = outcome == 'claim' ? 1 : 0;
      if (outcome == 'wrong identity') board.identity[0] = 0x11;
      if (outcome == 'missing identity') board.includeIdentity = false;
      if (outcome == 'owner capability absent') board.capabilityMask = 31;
      ++board.revision;
      link(board, DeviceConnectionState.connected);
      await turns();
      if (outcome == 'shared session closes') {
        final session = await service.openConnectionSession(boardId);
        expect(session?.isActivated, isTrue);
        await session!.dispose();
        expect(await service.openConnectionSession(boardId), isNull);
        expect(board.connections, hasLength(2));
        await service.disconnect();
      }
      if (outcome == 'retired' || outcome == 'missing identity') {
        expect(service.productReady, isFalse);
        await service.disconnect();
      }
      expect(await retry, outcome == 'confirmed');
      expect(service.productReady, outcome == 'confirmed');
      if (outcome == 'confirmed') {
        board.attempt = 1;
        board.setState(9, nextFlags: 7);
        await turns();
        expect(
          service.productReady,
          isTrue,
          reason: 'verified link retains ordinary clear-prompt access',
        );
      }
      if (outcome != 'confirmed') {
        if (service.isConnected) {
          board.setState(5, nextFlags: 7);
          await turns();
          expect(service.productReady, isFalse);
        }
        expect(board.productQueries, isEmpty);
      }
      expect(board.pairingCommands, isEmpty);
    });
  }

  for (final scenario in [
    'timeout',
    'healthy',
    'late-before-deadline',
    'no registry',
    'ambiguous alias',
    'unknown alias',
    'restored OTA history',
    'claim',
    'cancel',
    'background',
    'background resume',
    'identity arrives after neutral',
    'native drop and exact rediscovery',
    'rediscovery before queued disconnect',
    'replacement drops',
    'replacement refusal and manual selection',
    'usable link starts a new journey',
    'Android',
  ]) {
    final platform = scenario == 'Android'
        ? TargetPlatform.android
        : TargetPlatform.iOS;
    testWidgets(
      'saved owner retry journey: $scenario',
      (tester) async {
        if (scenario == 'no registry') {
          registry({});
        } else if (scenario == 'unknown alias') {
          registry({
            identity: [nearby.id],
          });
        } else if (scenario == 'ambiguous alias') {
          registry({
            identity: [boardId],
            otherIdentity: [boardId],
          });
        }
        final board = OwnerPairingBoard()
          ..state = 6
          ..flags = 5
          ..includeIdentity = scenario != 'identity arrives after neutral';
        final store = MemoryOtaTargetStore();
        if (scenario == 'restored OTA history') {
          store.target = const OtaVerificationTarget(
            deviceId: boardId,
            uploadConnectionToken: -1,
            version: '1.0.6',
            imageSha256:
                'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
          );
        }
        final restored = store.target;
        final trace = _RetryTrace();
        final service = _Service(board, store, trace);
        var paused = false;
        try {
          // Start from the actual saved board rediscovered in Play. This makes
          // the first and replacement native stream observable independently.
          await tester.pumpWidget(
            MaterialApp(home: ConnectionGateScreen(bleService: service)),
          );
          await settleTransport(tester);
          service.advertisements.add(const [nearby, saved]);
          await settleTransport(tester);
          expect(
            board.connections,
            hasLength(1),
            reason: 'initial saved-board transport',
          );
          link(board, DeviceConnectionState.connected);
          await settleTransport(tester);
          final originalToken = service.connectionSessionToken;
          if (!board.includeIdentity) {
            expect(service.ownerPairingStatus?.quietSavedOwner, isTrue);
            expect(service.quietSavedOwnerIdentity, isNull);
            await tester.pump(const Duration(seconds: 6));
            expect(board.connections, hasLength(1));
            board.includeIdentity = true;
            board.emitState(41, board.identity.sublist(0, 8));
            await tester.pump();
            expect(service.quietSavedOwnerIdentity, isNull);
            board.emitState(42, board.identity.sublist(8));
            await settleTransport(tester);
          }
          expect(service.quietSavedOwnerIdentity, identity);
          expect(service.productReady, isFalse);
          expect(board.pairingCommands, isEmpty);
          if (scenario == 'healthy') {
            board.setState(5, nextFlags: 7);
            await settleTransport(tester);
          }
          await tester.pump(const Duration(milliseconds: 4900));
          expect(board.connections, hasLength(1));
          if (scenario == 'late-before-deadline') {
            board.setState(5, nextFlags: 7);
            await settleTransport(tester);
          } else if (scenario == 'claim') {
            board.attempt = 1;
            board.setState(2, nextFlags: 4);
            await settleTransport(tester);
          } else if (scenario == 'cancel') {
            final cancel = find.byKey(const ValueKey('chosen-board-cancel'));
            await tester.tap(cancel);
            await settleTransport(tester);
          } else if (scenario == 'background' ||
              scenario == 'background resume') {
            background(tester);
            paused = true;
            await tester.pump(const Duration(seconds: 7));
            expect(board.connections, hasLength(1));
            expect(trace.retries, isEmpty);
            if (scenario == 'background resume') {
              foreground(tester);
              paused = false;
              await settleTransport(tester);
              await tester.pump(const Duration(milliseconds: 4900));
              expect(board.connections, hasLength(1));
            }
          } else if (scenario == 'rediscovery before queued disconnect') {
            link(board, DeviceConnectionState.disconnected);
            service.advertisements.add(const [nearby, saved]);
          } else if (scenario == 'native drop and exact rediscovery') {
            link(board, DeviceConnectionState.disconnected);
            await settleTransport(tester);
            service.advertisements.add(const [nearby]);
            await tester.pump(const Duration(seconds: 4));
            expect(board.connections, hasLength(1));
            expect(trace.retries, isEmpty);
            service.advertisements.add(const [nearby, saved]);
          }
          await tester.pump(const Duration(milliseconds: 101));
          await settleTransport(tester);
          final dropped =
              scenario == 'native drop and exact rediscovery' ||
              scenario == 'rediscovery before queued disconnect';
          final retried = [
            'timeout',
            // Only an acknowledged End on its original live link fences
            // reconnect. A restored record has no live session authority.
            'restored OTA history',
            'background resume',
            'identity arrives after neutral',
            'native drop and exact rediscovery',
            'rediscovery before queued disconnect',
            'replacement drops',
            'replacement refusal and manual selection',
            'usable link starts a new journey',
          ].contains(scenario);
          expect(trace.retries, [
            if (retried)
              {
                'generation': dropped ? originalToken + 1 : originalToken,
                'reason': dropped
                    ? 'rediscovered_after_drop'
                    : 'neutral_deadline',
              },
          ]);
          expect(board.connections, hasLength(retried ? 2 : 1));
          if (restored != null) {
            expect(service.pendingOtaRebootExpected, isFalse);
            expect(service.pendingOtaVerification, same(restored));
            expect(store.target, same(restored));
          }
          if (!retried) {
            if (scenario == 'healthy' || scenario == 'late-before-deadline') {
              expect(service.productReady, isTrue);
            }
            return;
          }
          expect(board.productQueries, isEmpty);
          expect(board.protectedReads, isEmpty);
          if (scenario == 'replacement refusal and manual selection') {
            board.reason = 8;
          }
          ++board.revision;
          link(board, DeviceConnectionState.connected);
          await settleTransport(tester);
          if (scenario == 'replacement refusal and manual selection') {
            expect(service.ownerPairingRefusedDeviceId, boardId);
            expect(service.productReady, isFalse);
            expect(board.productQueries, isEmpty);
            final cancel = find.byKey(const ValueKey('owner-pairing-cancel'));
            await tester.ensureVisible(cancel);
            await tester.pump();
            expect(cancel.hitTestable(), findsOneWidget);
            await tester.tap(cancel);
            await settleTransport(tester);
            service.advertisements.add(const [nearby, saved]);
            await tester.pump(const Duration(seconds: 8));
            expect(board.connections, hasLength(2));
            final card = find.byKey(const ValueKey('discovered-board-board-1'));
            final connect = find.descendant(
              of: card,
              matching: find.widgetWithText(FilledButton, 'Connect'),
            );
            await tester.ensureVisible(connect);
            await tester.pump();
            expect(connect.hitTestable(), findsOneWidget);
            await tester.tap(connect);
            await settleTransport(tester);
            expect(board.connections, hasLength(3));
            board.reason = 0;
            ++board.revision;
            link(board, DeviceConnectionState.connected);
            await settleTransport(tester);
            final newToken = service.connectionSessionToken;
            await tester.pump(const Duration(seconds: 5));
            await settleTransport(tester);
            expect(trace.retries.last, {
              'generation': newToken,
              'reason': 'neutral_deadline',
            });
            expect(trace.retries, hasLength(2));
            expect(board.connections, hasLength(4));
            return;
          }
          if (scenario == 'replacement drops') {
            link(board, DeviceConnectionState.disconnected);
            await settleTransport(tester);
            service.advertisements.add(const [saved]);
            await tester.pump(const Duration(seconds: 9));
            await settleTransport(tester);
            expect(trace.retries, hasLength(1));
            expect(board.connections, hasLength(2));
            expect(service.productReady, isFalse);
            return;
          }
          await tester.pump(const Duration(seconds: 9));
          await settleTransport(tester);
          expect(board.connections, hasLength(2));
          expect(service.productReady, isFalse);
          board.setState(5, nextFlags: 7);
          await settleTransport(tester);
          expect(service.productReady, isTrue);
          if (restored != null) {
            expect(service.pendingOtaVerification, same(restored));
            expect(store.target, same(restored));
          }
          if (scenario == 'usable link starts a new journey') {
            link(board, DeviceConnectionState.disconnected);
            await settleTransport(tester);
            service.advertisements.add(const [saved]);
            await settleTransport(tester);
            expect(board.connections, hasLength(3));
            board.state = 6;
            board.flags = 5;
            ++board.revision;
            link(board, DeviceConnectionState.connected);
            await settleTransport(tester);
            final newToken = service.connectionSessionToken;
            await tester.pump(const Duration(seconds: 5));
            await settleTransport(tester);
            expect(trace.retries.last, {
              'generation': newToken,
              'reason': 'neutral_deadline',
            });
            expect(trace.retries, hasLength(2));
            expect(board.connections, hasLength(4));
          }
        } finally {
          expect(board.pairingCommands, isEmpty);
          await tester.pumpWidget(const SizedBox.shrink());
          if (paused) {
            foreground(tester);
            await tester.pump();
          }
          await tester.runAsync(() async {
            await disposeBoard(service, board);
            await service.advertisements.close();
          });
        }
      },
      variant: TargetPlatformVariant.only(platform),
    );
  }
}
