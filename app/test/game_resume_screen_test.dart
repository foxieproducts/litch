import 'package:litch_mobile/src/models/litch_piece_color.dart';
import 'dart:async';

import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:litch_mobile/src/models/home_state_notification.dart';
import 'package:litch_mobile/src/models/litch_device_capabilities.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:litch_mobile/src/widgets/home_chessboard.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/src/screens/game_resume_screen.dart';
import 'package:litch_mobile/src/screens/post_game_review_screen.dart';
import 'package:litch_mobile/src/widgets/game_resume_scope.dart';

import 'game_resume_test_transport.dart';
import 'post_game_review_test_fixture.dart';

class _NoBle implements FlutterReactiveBle {
  @override
  dynamic noSuchMethod(Invocation invocation) => super.noSuchMethod(invocation);
}

class _BoardSettings extends LitchBleService {
  _BoardSettings() : super(ble: _NoBle());
  bool online = true;
  int sessionToken = 0;
  LitchDeviceCapabilities capabilities = LitchDeviceCapabilities.unavailable;
  final values = <String, Object>{};
  final settingEvents = StreamController<String>.broadcast(sync: true);
  final connectionEvents = StreamController<ConnectionStateUpdate>.broadcast(
    sync: true,
  );
  final readinessEvents = StreamController<bool>.broadcast(sync: true);
  final homeEvents = StreamController<HomeStateNotification>.broadcast(
    sync: true,
  );
  @override
  bool get isConnected => online;
  @override
  String? get connectedId => online ? 'board' : null;
  @override
  bool get productReady => online;
  @override
  int get connectionSessionToken => sessionToken;
  @override
  LitchDeviceCapabilities deviceCapabilities(String deviceId) => capabilities;
  @override
  Object? latestSettingValue(String key) => values[key];
  @override
  Stream<String> get settingsChangedStream => settingEvents.stream;
  @override
  Stream<ConnectionStateUpdate> get connectionStream => connectionEvents.stream;
  @override
  Stream<bool> get productReadinessStream => readinessEvents.stream;
  @override
  Stream<HomeStateNotification> get homeStateStream => homeEvents.stream;
  @override
  HomeStateNotification? get latestHomeState => null;
  void update(String key, Object value) {
    values[key] = value;
    settingEvents.add(key);
  }

  void readiness(bool value) {
    online = value;
    readinessEvents.add(value);
  }

  @override
  Future<void> dispose() async {
    settingEvents.close();
    connectionEvents.close();
    readinessEvents.close();
    homeEvents.close();
    await super.dispose();
  }
}

void main() {
  late FakeGameResumeTransport transport;
  late GameResumeController controller;
  setUp(() {
    transport = FakeGameResumeTransport();
    controller = GameResumeController(transport, nextRequestId: () => 42);
  });
  tearDown(() => controller.dispose());
  Widget harness(Widget screen) => GameResumeScope(
    controller: controller,
    child: MaterialApp(home: screen),
  );
  Future<void> tap(WidgetTester tester, String key) async {
    final finder = find.byKey(ValueKey(key));
    await tester.ensureVisible(finder);
    await tester.tap(finder);
    await tester.pumpAndSettle();
  }

  testWidgets(
    'connected resume follows physical viewing end without changing the target',
    (tester) async {
      final board = _BoardSettings();
      addTearDown(board.dispose);
      final position = GameResumePosition.fromFen(classicAfterE5);
      await tester.pumpWidget(
        GameResumeScope(
          controller: controller,
          bleService: board,
          child: MaterialApp(home: GameResumeScreen(position: position)),
        ),
      );
      await tester.pumpAndSettle();
      HomeChessboard view() =>
          tester.widget<HomeChessboard>(find.byType(HomeChessboard));
      expect(
        view().snapshot.physicalStatus,
        isNull,
        reason: 'Missing settings must not invent board orientation',
      );
      board.update('P1_PIECE_WHEEL', 185);
      board.update('P2_PIECE_WHEEL', 76);
      for (final rotated in [false, true]) {
        for (final first in [1, 2]) {
          board.update('BOARD_ROTATE', rotated);
          board.update('GAME_FIRST_PLAYER', first);
          await tester.pump();
          final whiteAtTop = rotated != (first == 2);
          expect(view().snapshot.p1AtTop, whiteAtTop);
          expect(
            tester.getTopLeft(find.byKey(const ValueKey('square-e1'))).dy <
                tester.getTopLeft(find.byKey(const ValueKey('square-e8'))).dy,
            whiteAtTop,
          );
          expect(
            litchPieceAccentColor(view().snapshot, whitePiece: true),
            litchWheelPreviewColor(first == 2 ? 76 : 185),
          );
          expect(view().snapshot.physicalStatus!.p1AtOppositeEnd, first == 2);
          expect(view().snapshot.p1PieceWheel, 185);
          expect(view().snapshot.p2PieceWheel, 76);
          expect(view().snapshot.playerColorsConfirmed, isTrue);
          expect(view().snapshot.position!.fen, classicAfterE5);
          expect(position.position.fen, classicAfterE5);
        }
      }
      board.readiness(false);
      await tester.pump();
      expect(
        view().snapshot.physicalStatus,
        isNull,
        reason: 'Disconnected view returns to logical FEN',
      );
      board.values.clear();
      board.readiness(true);
      await tester.pump();
      expect(
        view().snapshot.physicalStatus,
        isNull,
        reason: 'Reconnect waits for fresh settings',
      );
      board.update('BOARD_ROTATE', false);
      board.update('GAME_FIRST_PLAYER', 2);
      await tester.pump();
      expect(view().snapshot.p1AtTop, isTrue);
      expect(view().snapshot.playerColorsConfirmed, isFalse);
      expect(transport.calls, ['refresh', 'refresh']);
    },
  );

  testWidgets('recovery-only board does not auto-query from Game Resume', (
    tester,
  ) async {
    final board = _BoardSettings()
      ..capabilities = const LitchDeviceCapabilities(
        contractVersion: 3,
        hardwareRevision: LitchHardwareRevision.unknown,
        capabilityMask: 0,
        explicitlyReported: true,
        recoveryOnly: true,
      );
    addTearDown(board.dispose);
    await tester.pumpWidget(
      GameResumeScope(
        controller: controller,
        bleService: board,
        child: MaterialApp(
          home: GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE5),
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    expect(transport.calls, isEmpty);
    expect(
      tester.widget<OutlinedButton>(
        find.byKey(const ValueKey('resume-refresh')),
      ).onPressed,
      isNull,
    );
  });

  testWidgets('terminal FEN remains reviewable and announces its result', (
    tester,
  ) async {
    await tester.pumpWidget(
      harness(
        GameResumeScreen(
          position: GameResumePosition.fromFen(
            '7k/6Q1/5K2/8/8/8/8/8 b - - 0 42',
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    expect(find.text('Checkmate'), findsOneWidget);
    expect(find.byKey(const ValueKey('resume-prepare')), findsOneWidget);
  });

  testWidgets(
    'a pasted FEN cannot claim a saved-game setup for the same position',
    (tester) async {
      final archived = GameResumePosition.fromArchive(
        partialClassicArchive(),
        0,
      );
      final pasted = GameResumePosition.fromFen(archived.position.fen);
      await controller.refresh();
      await controller.prepare(archived);
      await tester.pumpWidget(harness(GameResumeScreen(position: pasted)));
      await tester.pumpAndSettle();
      expect(
        find.textContaining('A board setup is already in progress'),
        findsOneWidget,
      );
      expect(find.byKey(const ValueKey('resume-identity-check')), findsNothing);

      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: 42,
        ),
      );
      await tester.pump();
      expect(find.text('Your new game is ready on the board.'), findsNothing);
      expect(find.textContaining('original saved game'), findsNothing);
      expect(find.byKey(const ValueKey('resume-prepare')), findsOneWidget);
      await tap(tester, 'resume-prepare');
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
        ),
      );
      await tester.pump();
      await tap(tester, 'resume-identity-check');
      await tap(tester, 'resume-start');
      expect(find.textContaining('from your FEN'), findsOneWidget);
      expect(find.textContaining('saved source'), findsNothing);
    },
  );

  testWidgets(
    'return reconciliation shows held game and no new-game history claim',
    (tester) async {
      transport.returnPosition = GameResumePosition.fromFen(classicInitialFen);
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 42,
        occupancyMatches: true,
      );
      await tester.pumpWidget(
        harness(
          GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE4),
          ),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text(classicInitialFen), findsOneWidget);
      expect(find.text(classicAfterE4), findsNothing);
      expect(find.textContaining('starts without a clock'), findsNothing);
      await tap(tester, 'resume-identity-check');
      await tap(tester, 'resume-start');
      expect(transport.calls, contains('confirmReturn:42'));
      expect(
        transport.calls.where((call) => call.startsWith('commit')),
        isEmpty,
      );
    },
  );

  testWidgets(
    'selected partial archive final frame opens exact position without changing it',
    (tester) async {
      final archive = partialClassicArchive();
      await tester.pumpWidget(harness(PostGameReviewScreen(archive: archive)));
      await tap(tester, 'resume-position');
      expect(find.text(classicAfterE5), findsOneWidget);
      expect(controller.position, isNull);
      expect(transport.calls.where((e) => e.startsWith('prepare')), isEmpty);
      expect(archive.currentPly, 2);
    },
  );

  testWidgets(
    'resume route keeps a healthy setup but rejects stale intent after board replacement',
    (tester) async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        connectionEpoch: 0,
        revision: 1,
      );
      await controller.refresh();
      final position = GameResumePosition.fromArchive(
        partialClassicArchive(),
        0,
      );
      expect(controller.busy, isFalse);
      expect(controller.state.phase, GameResumePhase.idle);
      await controller.prepare(position);
      expect(transport.calls, contains('prepare:42'));
      expect(controller.state.phase, GameResumePhase.setup);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
          connectionEpoch: 0,
          revision: 2,
        ),
      );
      await tester.pumpWidget(
        harness(PostGameReviewScreen(archive: partialClassicArchive())),
      );
      await tap(tester, 'resume-position');
      expect(find.byType(GameResumeScreen), findsOneWidget);
      await tester.pumpAndSettle();
      expect(controller.canCommit, isTrue);

      final navigator = tester.state<NavigatorState>(find.byType(Navigator));
      unawaited(
        navigator.push<void>(
          MaterialPageRoute<void>(
            builder: (_) => const Scaffold(body: Text('Temporary route')),
          ),
        ),
      );
      await tester.pumpAndSettle();
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
          connectionEpoch: 0,
          revision: 3,
        ),
      );
      await tester.pump();
      navigator.pop();
      await tester.pumpAndSettle();
      expect(find.byType(GameResumeScreen), findsOneWidget);
      expect(controller.canCommit, isTrue);

      // The old setup status belongs to A. A disconnect and a newer idle
      // status from B must not authorize the saved-position intent on B.
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.disconnected,
          connectionEpoch: 1,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.idle,
          connectionEpoch: 2,
          revision: 1,
        ),
      );
      await tester.pumpAndSettle();
      expect(controller.canCommit, isFalse);
      await controller.commit(identitiesConfirmed: true);
      expect(
        transport.calls.where((call) => call.startsWith('commit:')),
        isEmpty,
      );
      expect(
        transport.calls.where((call) => call.startsWith('prepare:')),
        hasLength(1),
      );
    },
  );

  testWidgets(
    'piece confirmation and customer replacement confirmation both precede commit',
    (tester) async {
      await tester.pumpWidget(
        harness(
          GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE4),
          ),
        ),
      );
      await tester.pumpAndSettle();
      await tap(tester, 'resume-prepare');
      expect(transport.calls, contains('begin:42'));
      final start = find.byKey(const ValueKey('resume-start'));
      expect(tester.widget<FilledButton>(start).onPressed, isNull);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
        ),
      );
      await tester.pumpAndSettle();
      await tap(tester, 'resume-identity-check');
      await tap(tester, 'resume-start');
      expect(transport.calls.where((e) => e.startsWith('commit')), isEmpty);
      expect(find.text('Replace the board game?'), findsOneWidget);
      await tap(tester, 'resume-replace-confirm');
      expect(transport.calls.where((e) => e.startsWith('commit')), [
        'commit:42',
      ]);
      expect(controller.state.phase, GameResumePhase.saving);
    },
  );

  testWidgets(
    'automatic placement confirms replacement before prepare and names setup pieces',
    (tester) async {
      final semantics = tester.ensureSemantics();
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        automaticPlacement: true,
      );
      await tester.pumpWidget(
        harness(
          GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE4),
          ),
        ),
      );
      await tester.pumpAndSettle();

      await tap(tester, 'resume-prepare');
      expect(find.text('Replace the board game?'), findsOneWidget);
      expect(transport.calls.where((e) => e.startsWith('prepare:')), isEmpty);
      await tester.tap(find.text('Cancel'));
      await tester.pumpAndSettle();
      expect(transport.calls.where((e) => e.startsWith('prepare:')), isEmpty);
      expect(transport.calls.where((e) => e.startsWith('beginAuto:')), isEmpty);

      await tap(tester, 'resume-prepare');
      await tap(tester, 'resume-replace-confirm');
      expect(transport.calls.where((e) => e.startsWith('prepare:')), ['prepare:42']);
      expect(transport.calls.where((e) => e.startsWith('beginAuto:')), ['beginAuto:42']);
      expect(controller.state.phase, GameResumePhase.setup);
      expect(controller.state.automaticPlacement, isTrue);

      expect(
        find.text('Place each piece on its shown square. Play starts when the pieces are in place.'),
        findsOneWidget,
      );
      expect(find.text('e1 — king'), findsOneWidget);
      expect(find.text('e8 — king'), findsOneWidget);
      expect(find.text('e4 — pawn'), findsOneWidget);
      expect(tester.getSemantics(find.byKey(const ValueKey('square-e1'))).label, 'e1, king');
      expect(tester.getSemantics(find.byKey(const ValueKey('square-e8'))).label, 'e8, king');
      expect(tester.getSemantics(find.byKey(const ValueKey('square-e4'))).label, 'e4, pawn');
      expect(find.byKey(const ValueKey('resume-identity-check')), findsNothing);
      expect(find.byKey(const ValueKey('resume-start')), findsNothing);
      expect(find.text('Replace the board game?'), findsNothing);

      transport.emit(const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 42,
        automaticPlacement: true,
      ));
      await tester.pumpAndSettle();
      expect(find.text('Your new game is ready on the board.'), findsOneWidget);
      expect(find.text('Replace the board game?'), findsNothing);
      expect(transport.calls.where((e) => e.startsWith('commit:')), isEmpty);
      semantics.dispose();
    },
  );

  testWidgets('replacement confirmation is retired when the BLE session changes', (
    tester,
  ) async {
    final board = _BoardSettings();
    addTearDown(board.dispose);
    board.sessionToken = 1;
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      automaticPlacement: true,
      connectionEpoch: 1,
    );
    await tester.pumpWidget(
      GameResumeScope(
        controller: controller,
        bleService: board,
        child: MaterialApp(
          home: GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE4),
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tap(tester, 'resume-prepare');
    expect(find.text('Replace the board game?'), findsOneWidget);

    board.sessionToken = 2;
    board.readiness(true);
    await tester.pumpAndSettle();
    await tap(tester, 'resume-replace-confirm');

    expect(transport.calls.where((e) => e.startsWith('prepare:')), isEmpty);
    expect(transport.calls.where((e) => e.startsWith('beginAuto:')), isEmpty);
  });

  testWidgets('ordinary live board semantics keep player names', (tester) async {
    final semantics = tester.ensureSemantics();
    await tester.pumpWidget(
      MaterialApp(
        home: Scaffold(
          body: HomeChessboard(
            snapshot: GameResumePosition.fromFen(classicAfterE4).snapshot,
            showCoordinates: true,
          ),
        ),
      ),
    );
    await tester.pumpAndSettle();
    expect(
      tester.getSemantics(find.byKey(const ValueKey('square-e1'))).label,
      'e1, P1 king',
    );
    expect(
      tester.getSemantics(find.byKey(const ValueKey('square-e8'))).label,
      'e8, P2 king',
    );
    semantics.dispose();
  });

  testWidgets('legacy firmware keeps manual identity and Start controls', (
    tester,
  ) async {
    transport.current = const GameResumeBoardState(phase: GameResumePhase.idle);
    await tester.pumpWidget(
      harness(
        GameResumeScreen(position: GameResumePosition.fromFen(classicAfterE4)),
      ),
    );
    await tester.pumpAndSettle();
    await tap(tester, 'resume-prepare');
    expect(transport.calls, ['refresh', 'prepare:42', 'begin:42']);
    expect(find.text('Replace the board game?'), findsNothing);
    transport.emit(const GameResumeBoardState(
      phase: GameResumePhase.setup,
      requestId: 42,
      occupancyMatches: true,
    ));
    await tester.pumpAndSettle();
    expect(find.byKey(const ValueKey('resume-identity-check')), findsOneWidget);
    expect(find.byKey(const ValueKey('resume-start')), findsOneWidget);
    await tap(tester, 'resume-identity-check');
    await tap(tester, 'resume-start');
    expect(find.text('Replace the board game?'), findsOneWidget);
    expect(transport.calls.where((e) => e.startsWith('commit:')), isEmpty);
    await tap(tester, 'resume-replace-confirm');
    expect(transport.calls.where((e) => e.startsWith('commit:')), ['commit:42']);
  });

  testWidgets(
    'disconnected review remains visible without enabling board writes',
    (tester) async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.disconnected,
      );
      await tester.pumpWidget(
        harness(
          GameResumeScreen(
            position: GameResumePosition.fromFen(classicAfterE4),
          ),
        ),
      );
      await tester.pumpAndSettle();
      expect(find.text(classicAfterE4), findsOneWidget);
      expect(find.byKey(const ValueKey('resume-prepare')), findsNothing);
      expect(find.text('Connect to your board to continue.'), findsOneWidget);
      expect(transport.calls, ['refresh']);
    },
  );

  testWidgets('Prepare returns after a committed request and foreign terminal', (
    tester,
  ) async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      connectionEpoch: 1,
    );
    await controller.refresh();
    final position = GameResumePosition.fromFen(classicAfterE4);
    await controller.prepare(position);
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 42,
        connectionEpoch: 2,
      ),
    );
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.disconnected,
        connectionEpoch: 2,
      ),
    );
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 99,
        connectionEpoch: 3,
      ),
    );
    await tester.pumpWidget(harness(GameResumeScreen(position: position)));
    await tester.pumpAndSettle();
    expect(controller.hasPendingIntent, isFalse);
    expect(find.byKey(const ValueKey('resume-prepare')), findsOneWidget);
    expect(
      tester.widget<FilledButton>(
        find.byKey(const ValueKey('resume-prepare')),
      ).onPressed,
      isNotNull,
    );
  });

  testWidgets('a new board setup displays its own snapshot after A completed', (
    tester,
  ) async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      connectionEpoch: 1,
    );
    await controller.refresh();
    final source = GameResumePosition.fromFen(classicAfterE4);
    await controller.prepare(source);
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 42,
        connectionEpoch: 1,
      ),
    );
    transport.returnPosition = GameResumePosition.fromFen(classicAfterE5);
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.setup,
        requestId: 99,
        connectionEpoch: 2,
        occupancyMatches: true,
      ),
    );

    await tester.pumpWidget(harness(GameResumeScreen(position: source)));
    await tester.pumpAndSettle();
    expect(controller.position, isNull);
    expect(controller.state.requestId, 99);
    expect(find.text(classicAfterE5), findsOneWidget);
    expect(find.text(classicAfterE4), findsNothing);
    expect(find.byKey(const ValueKey('resume-start')), findsNothing);
  });
}
