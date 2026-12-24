import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/engine/native_connected_engine.dart';
import 'package:litch_mobile/src/models/home_board_snapshot.dart';
import 'package:litch_mobile/src/screens/home_screen.dart';
import 'package:litch_mobile/src/services/connected_engine_codec.dart';
import 'package:litch_mobile/src/services/connected_engine_provider.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';
import 'package:litch_mobile/src/services/litch_gatt_session.dart';
import 'package:litch_mobile/src/theme/litch_theme.dart';

import 'health_render_capture.dart';
import 'support/memory_ota_target_store.dart';
import 'virtual_litch/native_process.dart';
import 'virtual_litch/sdk_ble.dart';

const _boardId = 'virtual-connected-engine';
const _hintFen = '4k3/8/8/8/4q3/8/4R3/6K1 w - - 0 1';
const _otherHintFen = '4k3/8/8/8/q7/8/R7/6K1 w - - 0 1';
// Reachable by 1.e4 f5 2.f4 Nf6 3.c3 h5. The handoff starts immediately at
// Qxh5+, an irreversible capture that resets the representable context.
const _cpuBeforeFen =
    'rnbqkb1r/ppppp1p1/5n2/5p1p/4PP2/2P5/PP1P2PP/RNBQKBNR w KQkq h6 0 4';
// Wire requests retain the engine's normalized counters. Home projects history.
const _cpuCheckedFen =
    'rnbqkb1r/ppppp1p1/5n2/5p1Q/4PP2/2P5/PP1P2PP/RNB1KBNR b KQkq - 0 1';
const _cpuCheckedHomeFen =
    'rnbqkb1r/ppppp1p1/5n2/5p1Q/4PP2/2P5/PP1P2PP/RNB1KBNR b KQkq - 0 4';
const _cpuAfterFen =
    'rnbqkb1r/ppppp1p1/8/5p1n/4PP2/2P5/PP1P2PP/RNB1KBNR w KQkq - 0 5';
const _cpuAfterRookCaptureFen =
    'rnbqkb2/ppppp1p1/5n2/5p1r/4PP2/2P5/PP1P2PP/RNB1KBNR w KQq - 0 5';
// Keep the original quiet Qd1-h5+ line as a local-only policy regression.
const _cpuQuietBeforeFen =
    'rnbqkb1r/p1ppp2p/5n2/5p2/4PP1p/2P5/P1PP2P1/1RBQKBNR w Kkq - 0 1';
const _cpuQuietCheckedHomeFen =
    'rnbqkb1r/p1ppp2p/5n2/5p1Q/4PP1p/2P5/P1PP2P1/1RB1KBNR b Kkq - 1 1';
const _cpuQuietAfterFen =
    'rnbqkb1r/p1ppp2p/8/5p1n/4PP1p/2P5/P1PP2P1/1RB1KBNR w Kkq - 0 2';

void main() {
  testWidgets(
    'connected engine: subscribed position hint stays hidden until O and reuses cached result',
    (tester) async {
      final phone = _Phone(progressive: true);
      final journey = await _Journey.open(tester, phone);
      try {
        await journey.load(_hintFen);
        await journey.until(
          () =>
              phone.searches.any((search) => search.request.isPositionContext),
          'authenticated standing subscription publishes settled position context',
        );
        final context = phone.searches.singleWhere(
          (search) => search.request.isPositionContext,
        );
        expect(context.request.wireVersion, 2);
        expect(context.request.fen, _hintFen);
        expect(
          phone.searches.where((search) => !search.request.isPositionContext),
          isEmpty,
          reason:
              'no individual Hint request arrives before the user presses O',
        );
        expect(
          journey.ble.emitted.any(
            (packet) =>
                packet.sessionPacket?.kind == ConnectionSessionKind.state &&
                packet.sessionPacket?.code ==
                    ConnectedEngineCodec.progressiveCapabilityStateCode &&
                packet.sessionPacket?.body.single == 2,
          ),
          isTrue,
          reason: 'State 50 authorizes the authenticated standing subscription',
        );
        expect(
          journey.phoneControlWrites.where(
            (packet) =>
                packet.body.length == 2 &&
                packet.body[0] == 1 &&
                packet.body[1] == 8,
          ),
          hasLength(1),
          reason: 'the app submits one positions subscription before context',
        );
        expect(find.text('COMPUTER MOVE'), findsNothing);
        expect(
          journey.service.latestHomeState?.assistance?.isReady,
          isNot(true),
        );

        context.complete(const ConnectedEngineResult(from: 52, to: 36));
        for (
          var elapsed = 0;
          elapsed < 1000 && await journey.acceptedCount() != 1;
          elapsed += 20
        ) {
          await journey.ble.advance(tester, 20);
        }
        expect(
          await journey.acceptedCount(),
          1,
          reason:
              'the board accepts the phone result while Hint remains hidden',
        );
        await journey.ble.flush(tester);
        expect(phone.searches, hasLength(1));
        expect(phone.searches.single, same(context));
        expect(find.text('COMPUTER MOVE'), findsNothing);
        expect(
          journey.service.latestHomeState?.assistance?.isReady,
          isNot(true),
        );
        List<String> writeSignatures() => journey.phoneControlWrites
            .map((packet) => '${packet.kind}:${packet.code}:${packet.body}')
            .toList();

        final writesBeforeO = writeSignatures();
        expect(find.byIcon(Icons.smartphone_outlined), findsNothing);
        await journey.physicalHint();
        await journey.until(
          () => journey.service.latestHomeState?.assistance?.isReady == true,
          'physical O reveals the already cached board decision',
        );
        expect(journey.service.latestHomeState?.assistance?.move, (
          from: 52,
          to: 36,
        ));
        await journey.until(
          () => find.byIcon(Icons.smartphone_outlined).evaluate().isNotEmpty,
          'the visible, board-confirmed hint carries the phone icon',
        );
        expect(
          phone.searches,
          hasLength(1),
          reason: 'O reuses the context result without a new phone search',
        );
        expect(phone.searches.single, same(context));
        expect(
          writeSignatures(),
          writesBeforeO,
          reason: 'O reveals cached work without another engine command',
        );

        await journey.load(_otherHintFen);
        await journey.until(
          () => phone.searches.length == 2,
          'a new human root starts a new position-context search',
        );
        expect(phone.searches.last.request.isPositionContext, isTrue);
        expect(phone.searches.last.request.fen, _otherHintFen);
        expect(find.byIcon(Icons.smartphone_outlined), findsNothing);
        expect(
          journey.service.latestHomeState?.assistance?.move,
          isNot((from: 52, to: 36)),
          reason: 'the old root’s cached decision is evicted',
        );
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  testWidgets(
    'connected engine: quiet prior move declines phone CPU and proceeds locally',
    (tester) async {
      final phone = _Phone();
      final journey = await _Journey.open(tester, phone);
      try {
        await journey.configureCpu();
        await journey.load(_cpuQuietBeforeFen);
        final acceptedBefore = await journey.acceptedCount();
        final connectedRequestBefore = await journey.connectedHintRequestId();
        final startsBeforeMove = await journey.localSearchStarts();
        await journey.move(59, 31); // Quiet Qd1-h5+ has unrepresented history.
        expect(
          phone.searches,
          isEmpty,
          reason: 'the local-only context is not sent to the phone',
        );
        expect(
          await journey.connectedHintRequestId(),
          connectedRequestBefore,
          reason: 'no board-originated phone CPU request is admitted',
        );
        await journey.until(
          () =>
              journey.service.latestHomeState?.position.fen ==
              _cpuQuietCheckedHomeFen,
          'settle-confirmed quiet move commits before measuring local search start',
          budgetMs: 2500,
        );
        final settledAt = await journey.nativeNow();
        await journey.waitForLocalSearchAfter(startsBeforeMove, budgetMs: 850);
        expect(
          await journey.nativeNow() - settledAt,
          lessThan(850),
          reason: 'local search starts without an offload timeout delay',
        );
        await journey.until(
          () =>
              journey.service.latestHomeState?.action == HomeStateAction.cpu &&
              journey.service.latestHomeState?.physicalMovePrompt != null,
          'unrepresentable quiet-line CPU result is produced locally without phone wait',
          budgetMs: 2500,
        );
        expect(
          journey.service.latestHomeState!.position.fen,
          _cpuQuietCheckedHomeFen,
        );
        expect(
          phone.searches,
          isEmpty,
          reason: 'a quiet prior move is not projected to the phone',
        );
        expect(
          await journey.acceptedCount(),
          acceptedBefore,
          reason: 'the local result is not recorded as a phone acceptance',
        );
        expect(
          await journey.connectedHintRequestId(),
          connectedRequestBefore,
          reason: 'local CPU completion does not advance the phone request ID',
        );
        expect(journey.phoneResultWrites, 0);
        expect(find.byIcon(Icons.smartphone_outlined), findsNothing);
        await journey.finishCpuCapture(
          phoneSelected: false,
          checkedHomeFen: _cpuQuietCheckedHomeFen,
          afterFen: _cpuQuietAfterFen,
        );
        expect(phone.searches, isEmpty);
        expect(find.byIcon(Icons.smartphone_outlined), findsNothing);
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  for (final platform in [TargetPlatform.iOS, TargetPlatform.android]) {
    testWidgets(
      'connected engine ${platform.name} SDK fixture: automatic Classic CPU capture keeps physical handoff',
      (tester) async {
        final phone = _Phone();
        final journey = await _Journey.open(tester, phone, platform: platform);
        try {
          await journey.gateLocalSearch(true);
          await journey.prepareCpuCapturePosition();
          final acceptedBefore = await journey.acceptedCount();
          final requestIdBefore = await journey.connectedHintRequestId();
          await journey.move(59, 31, captureSquare: 31); // Qxh5+.
          final search = await journey.waitForSearch(
            phone,
            ConnectedEnginePurpose.cpu,
            _cpuCheckedFen,
          );
          expect(
            await journey.connectedHintRequestId(),
            isNot(requestIdBefore),
            reason: 'the board admitted this CPU request over BLE',
          );
          expect(search.request.phase, ConnectedEnginePhase.classic);
          expect(
            search.request.clock,
            0,
            reason: 'the prior capture establishes the known reversible clock',
          );
          expect(
            search.request.maxTime.inMilliseconds,
            inInclusiveRange(1, 600),
          );
          final requestedAt = await journey.nativeNow();
          // The phone owns an outstanding Future while the board still accepts
          // transport work and Flutter frames. This is lifecycle evidence,
          // not a measured smartphone search time.
          final pendingMs = (search.request.maxTime.inMilliseconds ~/ 4)
              .clamp(1, 40)
              .toInt();
          await journey.ble.advance(tester, pendingMs);
          expect(search.completed, isFalse);
          expect(find.byType(HomeScreen), findsOneWidget);
          expect(
            await journey.nativeNow(),
            greaterThanOrEqualTo(requestedAt + pendingMs),
          );
          search.complete(const ConnectedEngineResult(from: 21, to: 31));
          await journey.until(
            () =>
                journey
                        .service
                        .latestHomeState
                        ?.physicalMovePrompt
                        ?.fromSquare ==
                    21 &&
                journey.service.latestHomeState?.physicalMovePrompt?.toSquare ==
                    31,
            'the phone-selected legal Nf6xh5 reaches board-owned CPU guidance',
            budgetMs: 900,
          );
          expect(await journey.acceptedCount(), acceptedBefore + 1);
          expect(await journey.nativeNow() - requestedAt, lessThan(1000));
          await journey.finishCpuCapture();
        } finally {
          await journey.close();
        }
      },
      variant: TargetPlatformVariant.only(platform),
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }

  testWidgets(
    'connected engine real C ABI: Classic CPU request reaches native search and physical board',
    (tester) async {
      final native = NativeConnectedEngine.tryOpen(
        localLibraryPath: Platform.environment['LITCH_VIRTUAL_NATIVE_ENGINE'],
      );
      expect(
        native,
        isNotNull,
        reason: 'explicit host C ABI fixture library must open',
      );
      final engine = native!;
      addTearDown(() {
        if (engine.isAvailable) return tester.runAsync(engine.close);
      });
      final provider = _ObservedNative(engine);
      final journey = await _Journey.open(
        tester,
        provider,
        allowNativeWork: true,
      );
      try {
        await journey.gateLocalSearch(true);
        await journey.prepareCpuCapturePosition();
        final acceptedBefore = await journey.acceptedCount();
        final requestIdBefore = await journey.connectedHintRequestId();
        await journey.move(59, 31, captureSquare: 31);
        try {
          await journey.until(
            () => provider.requests.any(
              (request) =>
                  request.purpose == ConnectedEnginePurpose.cpu &&
                  request.fen == _cpuCheckedFen,
            ),
            'real board CPU request enters the native C ABI provider',
          );
        } catch (error) {
          throw StateError(
            '$error; final_board_request_id=${await journey.connectedHintRequestId()}, '
            'native_cpu_requests=${provider.requests.where((request) => request.purpose == ConnectedEnginePurpose.cpu).map((request) => "${request.fen}|clock=${request.clock}").toList()}',
          );
        }
        expect(
          await journey.connectedHintRequestId(),
          isNot(requestIdBefore),
          reason: 'the board admitted this CPU request over BLE',
        );
        expect(
          provider.requests
              .firstWhere(
                (request) =>
                    request.purpose == ConnectedEnginePurpose.cpu &&
                    request.fen == _cpuCheckedFen,
              )
              .clock,
          0,
          reason: 'the prior capture establishes the known reversible clock',
        );
        await journey.until(
          () => journey.service.latestHomeState?.physicalMovePrompt != null,
          'actual native search result becomes the board CPU capture',
        );
        expect(await journey.acceptedCount(), acceptedBefore + 1);
        await journey.finishCpuCapture(
          expectedFromSquare: 7,
          afterFen: _cpuAfterRookCaptureFen,
        );
        debugPrint(
          'CONNECTED_ENGINE_C_ABI protocol_only=true '
          'worker=real_native local_poll_gate=true board=VirtualLitch '
          'cpu_request=Qxh5 result=Rh8xh5 physical_ack=complete',
        );
      } finally {
        try {
          await journey.close();
        } finally {
          await tester.runAsync(engine.close);
        }
      }
    },
    skip:
        Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null ||
        Platform.environment['LITCH_VIRTUAL_NATIVE_ENGINE'] == null,
  );

  testWidgets(
    'connected engine: Duck compound CPU result preserves chess and Duck handoffs',
    (tester) async {
      final phone = _Phone();
      final journey = await _Journey.open(tester, phone);
      try {
        await journey.gateLocalSearch(true);
        await journey.configureCpu(owner: 1);
        journey.occupancy =
            BigInt.parse('FFFF00000000FFFF', radix: 16) |
            (BigInt.one << 27); // Real opening pieces and Duck on d5.
        await journey.hall();
        Iterable<_Search> requests() => phone.searches.where(
          (search) =>
              search.request.purpose == ConnectedEnginePurpose.cpu &&
              search.request.phase == ConnectedEnginePhase.duckCompound,
        );
        await journey.until(
          () => requests().isNotEmpty,
          'raw Duck setup requests one complete computer turn from the phone',
        );
        expect(requests(), hasLength(1));
        final search = requests().single;
        expect(search.request.duckOrigin, 27);
        final acceptedBefore = await journey.acceptedCount();
        search.complete(
          const ConnectedEngineResult(from: 52, to: 36, duckDestination: 24),
        ); // e2-e4, Duck d5-a5.
        await journey.until(
          () =>
              journey.service.latestHomeState?.physicalMovePrompt?.fromSquare ==
                  52 &&
              journey.service.latestHomeState?.physicalMovePrompt?.toSquare ==
                  36,
          'phone compound result queues the physical chess move',
          budgetMs: 900,
        );
        expect(await journey.acceptedCount(), acceptedBefore + 1);
        expect(journey.service.latestHomeState!.gameStatus.variant, 'duck');
        expect(find.text('COMPUTER MOVE'), findsOneWidget);
        await journey.expectSideGuidance([52, 36]);
        await journey.move(52, 36);
        await journey.until(
          () =>
              journey.service.latestHomeState?.duckRelocationPrompt?.toSquare ==
              24,
          'chess acknowledgment preserves the phone-selected Duck target',
        );
        final duck = journey.service.latestHomeState!.duckRelocationPrompt!;
        expect(
          (duck.owner, duck.fromSquare, duck.toSquare),
          (HomeDuckRelocationOwner.cpu, 27, 24),
        );
        expect(find.text('COMPUTER MOVE'), findsOneWidget);
        expect(find.text('YOUR MOVE'), findsNothing);
        await journey.expectSideGuidance([27, 24]);
        await journey.move(27, 24);
        await journey.until(
          () =>
              journey.service.latestHomeState?.position.sideToMove ==
                  HomeSide.black &&
              journey.service.latestHomeState?.action == HomeStateAction.idle,
          'both physical acknowledgments finish one compound computer turn',
        );
        final frame = await journey.ble.frame(tester);
        expect(frame['occupancy'], frame['expected']);
        expect(frame['duck_square'], 24);
        expect(frame['pending_token'], 0);
        expect(journey.service.latestHomeState!.physicalMovePrompt, isNull);
        expect(await journey.acceptedCount(), acceptedBefore + 1);
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  testWidgets(
    'connected engine: app and physical Hint plus Coaching keep board presentation',
    (tester) async {
      final phone = _Phone();
      final journey = await _Journey.open(tester, phone);
      try {
        for (final physical in [false, true]) {
          final fen = physical ? _otherHintFen : _hintFen;
          await journey.gateLocalSearch(true);
          await journey.load(fen);
          final before = await journey.acceptedCount();
          final priorSearches = phone.searches.length;
          if (physical) {
            await journey.physicalHint();
          } else {
            await journey.tapHint();
          }
          final search = await journey.waitForSearch(
            phone,
            ConnectedEnginePurpose.manualHint,
            fen,
            after: priorSearches,
          );
          final from = physical ? 48 : 52;
          final to = physical ? 32 : 36;
          search.complete(ConnectedEngineResult(from: from, to: to));
          await journey.until(
            () =>
                journey.service.latestHomeState?.assistance?.isReady == true &&
                journey.service.latestHomeState?.assistance?.move ==
                    (from: from, to: to),
            'accepted phone Hint appears in the production Home state',
            budgetMs: 900,
          );
          expect(await journey.acceptedCount(), before + 1);
          final home = journey.service.latestHomeState!;
          expect(home.position.fen, fen);
          expect(home.assistance!.requested, isTrue);
          expect(home.assistance!.coachingOwned, isFalse);
          await journey.expectSideGuidance([from]);
          await journey.expectCaptureRemoval(to);
          expect(
            find.byKey(ValueKey('capture-removal-${_square(to)}')),
            findsOneWidget,
          );
        }
        await journey.gateLocalSearch(true);
        final beforeCoaching = await journey.acceptedCount();
        final priorSearches = phone.searches.length;
        final coaching = find.byKey(const ValueKey('control:coaching:p1'));
        await journey.ble.finishTesterWork(
          tester,
          tester.ensureVisible(coaching),
        );
        await journey.ble.finishTesterWork(tester, tester.pump());
        await journey.ble.finishTesterWork(tester, tester.tap(coaching));
        await journey.ble.flush(tester);
        // Enabling Coaching can reuse the already accepted Hint. A fresh
        // position starts a new automatic analysis under the saved preference.
        await journey.load(_hintFen);
        final automatic = await journey.waitForSearch(
          phone,
          ConnectedEnginePurpose.coaching,
          _hintFen,
          after: priorSearches,
        );
        expect(automatic.request.selectedLevel, 11);
        expect(automatic.request.effectiveLevel, 11);
        automatic.complete(const ConnectedEngineResult(from: 52, to: 36));
        await journey.until(
          () =>
              journey.service.latestHomeState?.assistance?.coachingOwned ==
                  true &&
              journey.service.latestHomeState?.assistance?.isReady == true &&
              journey.service.latestHomeState?.assistance?.move ==
                  (from: 52, to: 36),
          'automatic Coaching consumes the phone result through board authority',
          budgetMs: 900,
        );
        expect(await journey.acceptedCount(), beforeCoaching + 1);
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  testWidgets(
    'connected engine: position replacement rejects late phone Hint completion',
    (tester) async {
      final phone = _Phone();
      final journey = await _Journey.open(tester, phone);
      try {
        await journey.gateLocalSearch(true);
        await journey.load(_hintFen);
        await journey.tapHint();
        final retired = await journey.waitForSearch(
          phone,
          ConnectedEnginePurpose.manualHint,
          _hintFen,
        );
        final acceptedBefore = await journey.acceptedCount();
        await journey.load(_otherHintFen);
        expect(retired.cancelled, isTrue);
        final resultWrites = journey.phoneResultWrites;
        retired.complete(const ConnectedEngineResult(from: 52, to: 36));
        await journey.ble.flush(tester);
        await journey.ble.advance(tester, 100);
        expect(
          journey.phoneResultWrites,
          resultWrites,
          reason:
              'cancelled Future completion cannot acquire new session authority',
        );
        expect(await journey.acceptedCount(), acceptedBefore);
        expect(journey.service.latestHomeState!.position.fen, _otherHintFen);
        expect(
          journey.service.latestHomeState!.assistance?.move,
          isNot((from: 52, to: 36)),
        );
        await journey.gateLocalSearch(true);
        await journey.tapHint();
        final current = await journey.waitForSearch(
          phone,
          ConnectedEnginePurpose.manualHint,
          _otherHintFen,
        );
        expect(current.request.requestId, isNot(retired.request.requestId));
        current.complete(const ConnectedEngineResult(from: 48, to: 32));
        await journey.until(
          () =>
              journey.service.latestHomeState?.assistance?.move ==
              (from: 48, to: 32),
          'a fresh request can complete after stale work was retired',
          budgetMs: 900,
        );
        expect(await journey.acceptedCount(), acceptedBefore + 1);
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  testWidgets(
    'connected engine: disconnect cancels phone work while local CPU handoff survives',
    (tester) async {
      final phone = _Phone();
      final journey = await _Journey.open(tester, phone);
      try {
        await journey.gateLocalSearch(true);
        await journey.prepareCpuCapturePosition();
        final requestIdBefore = await journey.connectedHintRequestId();
        await journey.move(59, 31, captureSquare: 31);
        final retired = await journey.waitForSearch(
          phone,
          ConnectedEnginePurpose.cpu,
          _cpuCheckedFen,
        );
        final requestIdAfterAdmission = await journey.connectedHintRequestId();
        expect(
          requestIdAfterAdmission,
          isNot(requestIdBefore),
          reason: 'the board admitted this CPU request over BLE',
        );
        final acceptedBefore = await journey.acceptedCount();
        await journey.ble.completeTransaction(
          tester,
          journey.service.disconnect(),
        );
        expect(retired.cancelled, isTrue);
        expect(journey.service.latestHomeState, isNull);
        final resultWrites = journey.phoneResultWrites;
        final phoneRequestsBeforeReconnect = phone.searches.length;
        retired.complete(const ConnectedEngineResult(from: 21, to: 31));
        await journey.ble.flush(tester);
        await journey.gateLocalSearch(false);
        await journey.ble.advance(tester, 900);
        expect(journey.phoneResultWrites, resultWrites);
        expect(await journey.acceptedCount(), acceptedBefore);
        // Reconnect observes the board's retained local result. An unavailable
        // phone does not renegotiate offload or supply a replacement result.
        phone.available = false;
        expect(
          await journey.ble.completeTransaction(
            tester,
            journey.service.connect(_boardId),
          ),
          isTrue,
        );
        await journey.until(
          () => journey.service.latestHomeState?.physicalMovePrompt != null,
          'disconnected board search supplies an ordinary local CPU plan',
        );
        expect(phone.searches, hasLength(phoneRequestsBeforeReconnect));
        expect(
          await journey.connectedHintRequestId(),
          requestIdAfterAdmission,
          reason: 'reconnect did not issue a second CPU request',
        );
        expect(await journey.acceptedCount(), acceptedBefore);
        await journey.finishCpuCapture(
          phoneSelected: false,
          expectedFromSquare: 7,
          afterFen: _cpuAfterRookCaptureFen,
        );
      } finally {
        await journey.close();
      }
    },
    skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
  );

  for (final missingAdvertisement in [false, true]) {
    testWidgets(
      'connected engine compatibility: ${missingAdvertisement ? 'unadvertised peer' : 'no-provider app'} keeps local Hint and CPU',
      (tester) async {
        final phone = missingAdvertisement ? _Phone() : null;
        final journey = await _Journey.open(
          tester,
          phone,
          receiveSupport: !missingAdvertisement,
        );
        try {
          await journey.load(_hintFen);
          await journey.tapHint();
          await journey.until(
            () => journey.service.latestHomeState?.assistance?.isReady == true,
            'existing app obtains its ordinary local Hint without an offload handshake',
          );
          expect(journey.service.latestHomeState!.assistance!.move, (
            from: 52,
            to: 36,
          ));
          await journey.prepareCpuCapturePosition();
          await journey.move(59, 31, captureSquare: 31);
          await journey.until(
            () => journey.service.latestHomeState?.physicalMovePrompt != null,
            'existing app receives ordinary local CPU guidance',
          );
          await journey.finishCpuCapture(
            phoneSelected: false,
            expectedFromSquare: 7,
            afterFen: _cpuAfterRookCaptureFen,
          );
          expect(journey.phoneControlWrites, isEmpty);
          if (phone != null) expect(phone.searches, isEmpty);
          expect(
            journey.ble.emitted.where(
              (packet) =>
                  packet.sessionPacket?.kind == ConnectionSessionKind.object &&
                  packet.sessionPacket?.code == 0x47,
            ),
            isEmpty,
          );
          expect(await journey.acceptedCount(), 0);
        } finally {
          await journey.close();
        }
      },
      skip: Platform.environment['LITCH_VIRTUAL_BRIDGE'] == null,
    );
  }
}

class _ObservedNative implements ConnectedEngineProvider {
  _ObservedNative(this.native);
  final NativeConnectedEngine native;
  final requests = <ConnectedEngineRequest>[];
  @override
  bool get isAvailable => native.isAvailable;
  @override
  ConnectedEngineSearch start(ConnectedEngineRequest request) {
    requests.add(request);
    return native.start(request);
  }
}

class _Phone implements ProgressiveConnectedEngineProvider {
  _Phone({this.progressive = false});

  final bool progressive;
  bool available = true;
  final searches = <_Search>[];

  @override
  bool get supportsProgressive => progressive;

  @override
  bool get isAvailable => available;

  @override
  ConnectedEngineSearch start(ConnectedEngineRequest request) {
    final search = _Search(request);
    searches.add(search);
    return search;
  }
}

class _Search implements ConnectedEngineSearch {
  _Search(this.request);
  final ConnectedEngineRequest request;
  final _result = Completer<ConnectedEngineResult?>();
  bool cancelled = false;
  bool get completed => _result.isCompleted;

  @override
  Future<ConnectedEngineResult?> get result => _result.future;

  @override
  // Deliberately delay settlement until the test completes this Future. A real
  // worker can finish after cancellation; its retired result must stay fenced.
  void cancel() => cancelled = true;

  void complete(ConnectedEngineResult? result) {
    if (!_result.isCompleted) _result.complete(result);
  }
}

class _Journey {
  _Journey(
    this.tester,
    this.ble,
    this.service,
    this.phone,
    this.allowNativeWork,
  );
  final WidgetTester tester;
  final VirtualLitchGattBle ble;
  final LitchBleService service;
  final _Phone? phone;
  final bool allowNativeWork;
  BigInt occupancy = BigInt.zero;
  final Zone _creationZone = Zone.current;
  Future<void>? _closing;
  bool _retired = false;

  static Future<_Journey> open(
    WidgetTester tester,
    ConnectedEngineProvider? provider, {
    TargetPlatform platform = TargetPlatform.iOS,
    bool receiveSupport = true,
    bool allowNativeWork = false,
  }) async {
    tester.view.physicalSize = const Size(390, 844);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    await loadHealthReviewFonts(tester, useSdkFonts: true);
    final native = (await tester.runAsync(
      () => VirtualLitchProcess.start(1, false, hardwareV3: true),
    ))!;
    final ble = VirtualLitchGattBle(native);
    if (!receiveSupport) {
      // Firmware without phone search advertises neither capability.
      ble.dropSessionPacket = (packet) =>
          packet.kind == ConnectionSessionKind.state &&
          (packet.code == ConnectedEngineCodec.capabilityStateCode ||
              packet.code ==
                  ConnectedEngineCodec.progressiveCapabilityStateCode);
    }
    final service = LitchBleService(
      ble: ble,
      gattSessionFactory: ReactiveBleGattSessionFactory(ble),
      pendingOtaStore: MemoryOtaTargetStore(),
      connectedEngineProvider: provider,
    );
    final journey = _Journey(
      tester,
      ble,
      service,
      provider is _Phone ? provider : null,
      allowNativeWork,
    );
    addTearDown(() {
      // Body-owned cleanup already joined its fake-zone Future. Returning it
      // again from the external teardown zone can strand a completed barrier.
      if (!journey._retired) return journey.close();
    });
    expect(
      await ble.completeTransaction(tester, service.connect(_boardId)),
      isTrue,
    );
    await ble.confirmSetting(tester, service, 'VS_CPU_LEVEL', 0);
    await ble.finishTesterWork(
      tester,
      tester.pumpWidget(
        MaterialApp(
          theme: buildLitchTheme().copyWith(platform: platform),
          home: Scaffold(
            body: HomeScreen(bleService: service, boardId: _boardId),
          ),
        ),
      ),
    );
    await ble.flush(tester);
    expect(
      ble.emitted.any(
        (packet) =>
            packet.sessionPacket?.kind == ConnectionSessionKind.state &&
            packet.sessionPacket?.code == 48 &&
            packet.sessionPacket?.body.length == 1 &&
            packet.sessionPacket?.body[0] == 1,
      ),
      isTrue,
      reason:
          'new firmware publishes the optional capability through its real authenticated session',
    );
    return journey;
  }

  Iterable<ConnectionSessionPacket> get phoneControlWrites =>
      ble.sessionWrites.where(
        (packet) =>
            packet.kind == ConnectionSessionKind.ordered && packet.code == 30,
      );
  int get phoneResultWrites => phoneControlWrites
      .where(
        (packet) =>
            packet.body.length >= 2 &&
            packet.body[0] == 1 &&
            packet.body[1] == 2,
      )
      .length;

  Future<void> until(
    bool Function() predicate,
    String reason, {
    int budgetMs = 4000,
  }) async {
    if (!allowNativeWork) {
      await ble.advanceUntil(tester, predicate, reason, timeoutMs: budgetMs);
      return;
    }
    // The host C ABI engine has a real worker clock. Give it real event-loop
    // turns while the bridge and widget clocks advance explicitly. This mixed
    // clock fixture verifies protocol/lifecycle only, never phone or host speed.
    await ble.flush(tester);
    for (var elapsed = 0; !predicate() && elapsed < budgetMs; elapsed += 20) {
      await tester.runAsync(
        () => Future<void>.delayed(const Duration(milliseconds: 20)),
      );
      await ble.advance(tester, 20);
    }
    expect(predicate(), isTrue, reason: reason);
  }

  Future<void> gateLocalSearch(bool paused) async {
    // Default native bridge polling is synchronous. This explicit scheduling
    // gate pauses entry into the real local search; no move/result is invented.
    // Phone acceptance still drains/cancels the actual board search owner.
    await ble.command(tester, {'op': 'local_poll_gate', 'enabled': paused});
  }

  Future<void> load(String fen) async {
    await ble.command(tester, {'op': 'load_fen', 'fen': fen});
    occupancy = _occupancy(fen);
    await hall();
    await until(
      () =>
          service.latestHomeState?.position.fen == fen &&
          service.latestHomeState?.physicalStatus.placementMode == false,
      'production FEN and physical position settle',
    );
  }

  Future<void> configureCpu({int owner = 2}) async {
    await ble.confirmSetting(tester, service, 'VS_CPU_PLAYER', owner);
    await ble.confirmSetting(tester, service, 'VS_CPU_LEVEL', 1);
  }

  Future<void> prepareCpuCapturePosition() async {
    await load(_cpuBeforeFen);
    expect(service.latestHomeState!.position.sideToMove, HomeSide.white);
    await configureCpu();
  }

  Future<void> hall() async {
    await ble.command(tester, {
      'op': 'hall',
      'mask': occupancy.toRadixString(16).padLeft(16, '0'),
    });
    await ble.advance(tester, 20);
  }

  Future<void> move(int from, int to, {int? captureSquare}) async {
    if (captureSquare != null) {
      expect(
        occupancy & (BigInt.one << captureSquare),
        isNot(BigInt.zero),
        reason: 'the capture target is occupied before the physical move',
      );
      // Stage the victim removal before lifting and landing the capturer.
      occupancy &= ~(BigInt.one << captureSquare);
      expect(
        occupancy & (BigInt.one << captureSquare),
        BigInt.zero,
        reason: 'the victim is removed before the capturer is lifted',
      );
      await hall();
      expect(
        BigInt.parse(
          (await ble.frame(tester))['occupancy'] as String,
          radix: 16,
        ),
        occupancy,
        reason: 'the bridge observes the staged victim removal',
      );
      occupancy &= ~(BigInt.one << from);
      await hall();
    } else {
      occupancy &= ~(BigInt.one << from);
      await hall();
    }
    occupancy |= BigInt.one << to;
    await hall();
  }

  Future<void> tapHint() async {
    await until(
      () =>
          service.latestHomeState?.action == HomeStateAction.idle &&
          service.latestHomeState?.assistance?.manualAvailable == true,
      'human Hint is eligible',
    );
    final hint = find.byKey(const ValueKey('control:hint'));
    await ble.finishTesterWork(tester, tester.ensureVisible(hint));
    await ble.finishTesterWork(tester, tester.pump());
    expect(tester.widget<OutlinedButton>(hint).onPressed, isNotNull);
    await ble.finishTesterWork(tester, tester.tap(hint));
    await ble.flush(tester);
  }

  Future<void> physicalHint() async {
    for (final down in [true, false]) {
      await ble.command(tester, {
        'op': 'button',
        'owner': 1,
        'button': 6,
        'down': down,
      });
      await ble.advance(tester, 20);
    }
  }

  Future<_Search> waitForSearch(
    _Phone provider,
    ConnectedEnginePurpose purpose,
    String fen, {
    int after = 0,
  }) async {
    Iterable<_Search> matches() => provider.searches
        .skip(after)
        .where(
          (search) =>
              search.request.purpose == purpose && search.request.fen == fen,
        );
    try {
      await until(
        () => matches().isNotEmpty,
        'board-originated ${purpose.name} request reaches phone with the exact position',
      );
    } catch (error) {
      throw StateError(
        '$error; final_board_request_id=${await connectedHintRequestId()}, '
        'phone_requests=${provider.searches.where((search) => search.request.purpose == purpose).map((search) => "${search.request.fen}|clock=${search.request.clock}").toList()}, '
        'cpu_request_writes=${phoneControlWrites.where((packet) => packet.body.length >= 2 && packet.body[0] == 1 && packet.body[1] == 1).length}',
      );
    }
    expect(
      matches(),
      hasLength(1),
      reason: 'one board request creates one phone job',
    );
    return matches().single;
  }

  Future<int> nativeNow() async => (await ble.frame(tester))['now_ms'] as int;
  Future<int> acceptedCount() async =>
      (await ble.frame(tester))['connected_engine_accepted'] as int;
  Future<int> connectedHintRequestId() async =>
      (await ble.frame(tester))['connected_hint_request_id'] as int;
  Future<int> localSearchStarts() async =>
      (await ble.frame(tester))['local_search_starts'] as int;

  Future<void> waitForLocalSearchAfter(
    int previous, {
    int budgetMs = 850,
  }) async {
    for (var elapsed = 0; elapsed < budgetMs; elapsed += 20) {
      if (await localSearchStarts() > previous) return;
      await ble.advance(tester, 20);
    }
    expect(
      await localSearchStarts(),
      greaterThan(previous),
      reason: 'the board starts local search within the bounded handoff delay',
    );
  }

  Future<void> expectSideGuidance(List<int> squares) async {
    final frame = await ble.frame(tester);
    final board = frame['board'] as List<dynamic>;
    for (final square in squares) {
      expect(
        [
          ...(board[square][0] as List),
          ...(board[square][2] as List),
        ].any((channel) => channel != 0),
        isTrue,
        reason: 'production side LEDs guide ${_square(square)}',
      );
    }
  }

  Future<void> expectCaptureRemoval(int square) async {
    // The Home prompt may arrive during the victim's 100 ms fade and
    // 20 ms dark gap. Only the capture rails have this delayed onset.
    for (var elapsed = 0; elapsed <= 120; elapsed += 20) {
      if (elapsed != 0) await ble.advance(tester, 20);
      final frame = await ble.frame(tester);
      final slots = (frame['board'] as List)[square] as List;
      final left = (slots[0] as List).cast<int>();
      expect(slots[2], orderedEquals(left), reason: 'removal rails agree');
      if (left.every((channel) => channel == 0)) continue;
      expect(left, [
        greaterThan(left[1]),
        greaterThan(0),
        0,
        0,
      ], reason: 'both removal rails show amber on ${_square(square)}');
      // The bridge projects the two inward LEDs onto one semantic slot.
      expect(
        slots[1],
        everyElement(0),
        reason: 'the victim fades before the amber tap',
      );
      return;
    }
    fail('No amber removal cue on ${_square(square)} within 120 ms');
  }

  Future<void> finishCpuCapture({
    bool phoneSelected = true,
    int expectedFromSquare = 21,
    String checkedHomeFen = _cpuCheckedHomeFen,
    String afterFen = _cpuAfterFen,
  }) async {
    await ble.finishTesterWork(
      tester,
      tester.ensureVisible(
        find.byKey(const ValueKey('home-game-surface'), skipOffstage: false),
      ),
    );
    await ble.finishTesterWork(tester, tester.pump());
    final home = service.latestHomeState!;
    expect(home.action, HomeStateAction.cpu);
    final plan = home.physicalMovePrompt!;
    expect(
      (plan.fromSquare, plan.toSquare, plan.captureSquare),
      (expectedFromSquare, 31, 31),
    );
    expect(find.text('COMPUTER MOVE'), findsOneWidget);
    if (phoneSelected) {
      await until(
        () => service.phoneMoveReceipt.value != null,
        'board publishes its selected phone move receipt',
      );
      await until(
        () => find.byIcon(Icons.smartphone_outlined).evaluate().isNotEmpty,
        'projected Home counters preserve visible phone attribution',
      );
    }
    await expectSideGuidance([expectedFromSquare]);
    await expectCaptureRemoval(31);
    final before = await ble.frame(tester);
    expect(service.latestHomeState!.position.fen, checkedHomeFen);
    expect(BigInt.parse(before['occupancy'] as String, radix: 16), occupancy);
    occupancy &= ~(BigInt.one << 31); // Remove the captured white Queen first.
    await hall();
    expect(service.latestHomeState!.physicalMovePrompt?.toSquare, 31);
    expect(service.latestHomeState!.position.fen, checkedHomeFen);
    occupancy &= ~(BigInt.one << expectedFromSquare);
    await hall();
    await expectSideGuidance([31]);
    expect(service.latestHomeState!.physicalMovePrompt?.toSquare, 31);
    expect(service.latestHomeState!.position.fen, checkedHomeFen);
    occupancy |= BigInt.one << 31; // Land on h5; only physical ACK commits.
    await hall();
    await until(
      () =>
          service.latestHomeState?.position.fen == afterFen &&
          service.latestHomeState?.action == HomeStateAction.idle,
      'physical capture commits once and returns the human turn',
    );
    final after = await ble.frame(tester);
    expect(after['pending_token'], 0);
    expect(after['occupancy'], after['expected']);
    expect(service.latestHomeState!.physicalMovePrompt, isNull);
    expect(service.latestHomeState!.position.sideToMove, HomeSide.white);
  }

  Future<void> close() => _closing ??= _close();

  Future<void> _close() async {
    for (final search in phone?.searches ?? <_Search>[]) {
      search.complete(null);
    }
    try {
      if (service.isConnected) {
        await ble.completeTransaction(tester, service.disconnect());
      }
      await ble.finishTesterWork(
        tester,
        _creationZone.run(() => tester.pumpWidget(const SizedBox.shrink())),
      );
      await ble.finishTesterWork(tester, _creationZone.run(tester.pump));
    } finally {
      await ble.disposeJourney(tester, service);
      _retired = true;
    }
  }
}

BigInt _occupancy(String fen) {
  var square = 0;
  var mask = BigInt.zero;
  for (final character in fen.split(' ').first.split('')) {
    if (character == '/') continue;
    final empty = int.tryParse(character);
    if (empty != null) {
      square += empty;
    } else {
      mask |= BigInt.one << square++;
    }
  }
  return mask;
}

String _square(int square) =>
    '${String.fromCharCode(97 + square % 8)}${8 - square ~/ 8}';
