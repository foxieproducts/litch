import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';

import 'game_resume_test_transport.dart';
import 'post_game_review_test_fixture.dart';

void main() {
  late FakeGameResumeTransport transport;
  late GameResumeController controller;
  final target = GameResumePosition.fromFen(classicAfterE4);
  setUp(() {
    transport = FakeGameResumeTransport()
      ..returnPosition = GameResumePosition.fromFen(classicInitialFen);
    controller = GameResumeController(transport, nextRequestId: () => 42);
  });
  tearDown(() => controller.dispose());

  test(
    'a return confirmed on the board retires the matching setup in Play',
    () async {
      await controller.refresh();
      await controller.prepare(target);
      await controller.cancel();
      expect(controller.state.phase, GameResumePhase.reconcile);

      // A reconnect may reveal that the player already finished the piece check.
      transport.emit(
        const GameResumeBoardState(phase: GameResumePhase.disconnected),
      );
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 99,
        connectionEpoch: 1,
      );
      await controller.refresh();
      expect(controller.position, same(target));
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 42,
        connectionEpoch: 1,
        revision: 2,
      );
      await controller.refresh();

      expect(controller.hasPendingIntent, false);
      expect(controller.requestId, isNull);
      expect(
        transport.calls.where((call) => call.startsWith('confirmReturn:')),
        isEmpty,
      );
    },
  );

  test(
    'newer idle on a replacement link retires a committed local marker',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        connectionEpoch: 1,
      );
      await controller.refresh();
      await controller.prepare(target);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: 42,
          connectionEpoch: 1,
        ),
      );
      expect(controller.hasPendingIntent, isFalse);

      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.disconnected,
          connectionEpoch: 2,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.idle,
          requestId: 0,
          connectionEpoch: 2,
        ),
      );

      expect(controller.position, isNull);
      expect(controller.requestId, isNull);
      expect(controller.hasPendingIntent, isFalse);
      await controller.prepare(target);
      expect(
        transport.calls.where((call) => call.startsWith('prepare:')),
        ['prepare:42', 'prepare:42'],
      );
    },
  );

  test('newer idle does not retire a still-held local setup', () async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      connectionEpoch: 1,
    );
    await controller.refresh();
    await controller.prepare(target);
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.disconnected,
        connectionEpoch: 2,
      ),
    );
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 0,
        connectionEpoch: 2,
      ),
    );

    expect(controller.position, same(target));
    expect(controller.requestId, 42);
    expect(controller.hasPendingIntent, isTrue);
    final calls = List<String>.of(transport.calls);
    await controller.prepare(target);
    expect(transport.calls, calls);
  });

  test('newer foreign terminal state retires a proven completed request', () async {
    for (final terminal in [
      const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 99,
        connectionEpoch: 3,
      ),
      const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 99,
        connectionEpoch: 3,
      ),
    ]) {
      final transport = FakeGameResumeTransport()
        ..current = const GameResumeBoardState(
          phase: GameResumePhase.idle,
          connectionEpoch: 1,
        );
      var nextId = 41;
      final controller = GameResumeController(
        transport,
        nextRequestId: () => nextId++,
      );
      await controller.refresh();
      await controller.prepare(target);
      final ownedRequest = controller.requestId!;
      transport.emit(
        GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: ownedRequest,
          connectionEpoch: 2,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.disconnected,
          connectionEpoch: 2,
        ),
      );
      transport.emit(terminal);
      expect(controller.position, isNull);
      expect(controller.requestId, isNull);
      expect(controller.hasPendingIntent, isFalse);
      await controller.prepare(target);
      expect(controller.state.phase, GameResumePhase.setup);
      expect(controller.requestId, isNot(ownedRequest));
      controller.dispose();
    }
  });

  test('new epoch retires only a completed local marker before foreign setup', () async {
    for (final incoming in [
      const GameResumeBoardState(
        phase: GameResumePhase.setup,
        requestId: 99,
        connectionEpoch: 2,
      ),
      const GameResumeBoardState(
        phase: GameResumePhase.prepared,
        requestId: 42,
        connectionEpoch: 2,
      ),
    ]) {
      final transport = FakeGameResumeTransport()
        ..current = const GameResumeBoardState(
          phase: GameResumePhase.idle,
          connectionEpoch: 1,
        )
        ..returnPosition = GameResumePosition.fromFen(classicAfterE5);
      final controller = GameResumeController(
        transport,
        nextRequestId: () => 42,
      );
      await controller.refresh();
      await controller.prepare(target);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: 42,
          connectionEpoch: 1,
        ),
      );
      transport.emit(incoming);

      expect(controller.state.phase, incoming.phase);
      expect(controller.state.requestId, incoming.requestId);
      expect(controller.position, isNull);
      expect(controller.requestId, isNull);
      expect(controller.hasPendingIntent, isTrue);
      expect(
        controller.displayedPosition?.position.fen,
        classicAfterE5,
      );
      final calls = List<String>.of(transport.calls);
      await controller.prepare(target);
      expect(transport.calls, calls);
      controller.dispose();
    }
  });

  test('same-id committed state on a new epoch cannot revive completed intent', () async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      connectionEpoch: 1,
    );
    await controller.refresh();
    await controller.prepare(target);
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 42,
        connectionEpoch: 1,
      ),
    );
    expect(controller.position, same(target));

    // Board B can independently reuse the numeric request ID. The already
    // proven completion on A must be retired before inspecting B's status.
    transport.emit(
      const GameResumeBoardState(
        phase: GameResumePhase.committed,
        requestId: 42,
        connectionEpoch: 2,
      ),
    );

    expect(controller.state.phase, GameResumePhase.committed);
    expect(controller.state.requestId, 42);
    expect(controller.position, isNull);
    expect(controller.requestId, isNull);
    expect(controller.hasPendingIntent, isFalse);
  });

  test('automatic placement requires the probed board capability', () async {
    await controller.refresh();
    await controller.prepare(target, automatic: true);
    expect(transport.calls, ['refresh']);
    expect(controller.requestId, isNull);

    await controller.prepare(target);
    expect(transport.calls, ['refresh', 'prepare:42', 'begin:42']);
    expect(controller.state.phase, GameResumePhase.setup);
    expect(controller.state.automaticPlacement, isFalse);
  });

  test('opted-in automatic placement begins exactly once with the same request', () async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.idle,
      automaticPlacement: true,
    );
    await controller.refresh();
    await controller.prepare(target, automatic: true);

    expect(transport.calls, ['refresh', 'prepare:42', 'beginAuto:42']);
    expect(controller.state.phase, GameResumePhase.setup);
    expect(controller.state.requestId, 42);
    expect(controller.state.automaticPlacement, isTrue);
  });

  test(
    'late durable return clears intent without replay after reconnect',
    () async {
      await controller.refresh();
      await controller.prepare(target);
      await controller.cancel();
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.reconcile,
          requestId: 42,
          occupancyMatches: true,
        ),
      );
      transport.returnSaving = true;
      await controller.confirmReturn(identitiesConfirmed: true);
      expect(controller.hasPendingIntent, true);
      transport.emit(
        const GameResumeBoardState(phase: GameResumePhase.disconnected),
      );
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 42,
      );
      await controller.refresh();
      expect(controller.hasPendingIntent, false);
      expect(controller.requestId, isNull);
      expect(
        transport.calls.where((call) => call.startsWith('confirmReturn')),
        ['confirmReturn:42'],
      );
    },
  );

  test(
    'late read cannot replace newer State or a retired connection',
    () async {
      transport.refreshResult = Completer<GameResumeBoardState>();
      final pending = controller.refresh();
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: 42,
          connectionEpoch: 3,
          revision: 9,
        ),
      );
      transport.refreshResult!.complete(
        const GameResumeBoardState(
          phase: GameResumePhase.saving,
          requestId: 42,
          connectionEpoch: 3,
          revision: 8,
        ),
      );
      await pending;
      expect(controller.state.phase, GameResumePhase.committed);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.disconnected,
          connectionEpoch: 4,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          connectionEpoch: 3,
          revision: 10,
        ),
      );
      expect(controller.state.phase, GameResumePhase.disconnected);
    },
  );

  test(
    'reliable State revision accepts uint32 wrap and rejects older replay',
    () {
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.saving,
          requestId: 42,
          connectionEpoch: 1,
          revision: 0xfffffffe,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.committed,
          requestId: 42,
          connectionEpoch: 1,
          revision: 1,
        ),
      );
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.saving,
          requestId: 42,
          connectionEpoch: 1,
          revision: 0xffffffff,
        ),
      );
      expect(controller.state.phase, GameResumePhase.committed);
    },
  );

  test(
    'requires status proof, settled occupancy and explicit identity confirmation',
    () async {
      await controller.prepare(target);
      expect(transport.calls, isEmpty);
      await controller.refresh();
      await controller.prepare(target);
      expect(transport.calls, ['refresh', 'prepare:42', 'begin:42']);
      await controller.commit(identitiesConfirmed: true);
      expect(transport.calls, isNot(contains('commit:42')));
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
        ),
      );
      await controller.commit(identitiesConfirmed: false);
      expect(transport.calls, isNot(contains('commit:42')));
      await controller.commit(identitiesConfirmed: true);
      expect(controller.state.phase, GameResumePhase.saving);
      await controller.commit(identitiesConfirmed: true);
      expect(transport.calls.where((e) => e == 'commit:42'), hasLength(1));
    },
  );

  test(
    'unknown post-send result never automatically replays on refresh',
    () async {
      await controller.refresh();
      await controller.prepare(target);
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.setup,
          requestId: 42,
          occupancyMatches: true,
        ),
      );
      transport.failCommit = true;
      await controller.commit(identitiesConfirmed: true);
      expect(controller.state.phase, GameResumePhase.unknown);
      expect(controller.position, same(target));
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.saving,
        requestId: 42,
      );
      await controller.refresh();
      expect(transport.calls.where((e) => e == 'commit:42'), hasLength(1));
      expect(controller.canCommit, false);
    },
  );

  test(
    'Craft retains staged target and cancel requires old-position reconciliation',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        connectionEpoch: 1,
      );
      await controller.refresh();
      await controller.prepare(target);
      await controller.suspendToCraft();
      expect(controller.position, same(target));
      expect(controller.state.suspended, true);
      await controller.returnFromCraft();
      expect(controller.position, same(target));
      await controller.cancel();
      expect(controller.displayedPosition!.position.fen, classicInitialFen);
      await controller.confirmReturn(identitiesConfirmed: true);
      expect(transport.calls, isNot(contains('confirmReturn:42')));
      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.reconcile,
          requestId: 42,
          occupancyMatches: true,
          connectionEpoch: 1,
        ),
      );
      await controller.confirmReturn(identitiesConfirmed: true);
      expect(controller.hasPendingIntent, false);
    },
  );

  test('a queued Craft departure cannot switch to a replacement hold', () async {
    const outgoing = GameResumeBoardState(
      phase: GameResumePhase.craft, requestId: 42, connectionEpoch: 1,
    );
    transport.emit(outgoing);
    transport.refreshResult = Completer<GameResumeBoardState>();
    final refreshing = controller.refresh();
    final departure = controller.returnFromCraft();
    transport.refreshResult!.complete(const GameResumeBoardState(
      phase: GameResumePhase.craft, requestId: 43, connectionEpoch: 1,
    ));
    await refreshing;
    expect(await departure, isFalse);
    expect(transport.calls, ['refresh']);
  });

  test(
    'Reconcile re-enters Craft with the same request on the same epoch',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      expect(await controller.suspendToCraft(held: controller.state), isTrue);

      expect(transport.calls.where((call) => call.startsWith('suspend:')), [
        'suspend:73',
      ]);
      expect(controller.state.phase, GameResumePhase.craft);
      expect(controller.state.requestId, 73);
      expect(controller.state.connectionEpoch, 8);
      expect(controller.requestId, 73);
      expect(controller.hasPendingIntent, isTrue);
    },
  );

  test(
    'Reconcile does not suspend across a changed connection epoch',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      expect(controller.canSuspendToCraft, isTrue);
      expect(
        await controller.suspendToCraft(
          held: const GameResumeBoardState(
            phase: GameResumePhase.reconcile,
            requestId: 74,
            connectionEpoch: 8,
          ),
        ),
        isFalse,
      );
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 9,
        revision: 13,
      );
      await controller.suspendToCraft();

      expect(
        transport.calls.where((call) => call.startsWith('suspend:')),
        isEmpty,
      );
      expect(controller.state.phase, GameResumePhase.reconcile);
      expect(controller.state.connectionEpoch, 9);
    },
  );

  test(
    'held discard is checked, explicitly confirmed once, then proven complete',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      final held = controller.state;

      expect(await controller.canDiscardHeldGame(held), isTrue);
      expect(await controller.discardHeldGame(held, confirmed: false), isFalse);
      expect(transport.calls.where((call) => call == 'discard:73:1'), isEmpty);

      expect(await controller.discardHeldGame(held, confirmed: true), isTrue);
      expect(transport.calls.where((call) => call == 'discard:73:1'), [
        'discard:73:1',
      ]);
      expect(
        transport.calls.where((call) => call == 'discard:73:0'),
        hasLength(3),
      );
      expect(controller.state.phase, GameResumePhase.idle);
      expect(controller.state.requestId, 73);
      expect(controller.requestId, isNull);
    },
  );

  test('old firmware held-discard check never sends confirmation', () async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.reconcile,
      requestId: 73,
      connectionEpoch: 8,
      revision: 12,
    );
    await controller.refresh();
    final held = controller.state;
    transport.rejectHeldDiscardCheck = true;

    expect(await controller.canDiscardHeldGame(held), isFalse);
    expect(transport.calls.where((call) => call == 'discard:73:1'), isEmpty);
    expect(controller.state.phase, GameResumePhase.reconcile);
    expect(controller.state.reason, 3);
  });

  for (final clearsReason in [false, true]) {
    final suffix = clearsReason ? ' and the next status clears the reason' : '';
    test('old firmware can still continue a held game after discard is '
        'unsupported$suffix', () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      final held = controller.state;
      transport.rejectHeldDiscardCheck = true;

      expect(await controller.canDiscardHeldGame(held), isFalse);
      expect(controller.state.reason, 3);
      expect(controller.canSuspendToCraft, isTrue);

      final refresh = Completer<GameResumeBoardState>();
      transport.refreshResult = refresh;
      final continued = controller.suspendToCraft(held: held);
      if (clearsReason) transport.emit(held);
      refresh.complete(transport.current);
      expect(await continued, isTrue);

      expect(transport.calls.where((call) => call == 'suspend:73'), [
        'suspend:73',
      ]);
      expect(transport.calls.where((call) => call == 'discard:73:1'), isEmpty);
      expect(controller.state.phase, GameResumePhase.craft);
      expect(controller.state.requestId, 73);
      expect(controller.state.connectionEpoch, 8);
    });
  }

  test(
    'lost held-discard reply is resolved by read-only receipt, never replayed',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      final held = controller.state;
      expect(await controller.canDiscardHeldGame(held), isTrue);
      transport.loseHeldDiscardReply = true;

      expect(await controller.discardHeldGame(held, confirmed: true), isFalse);
      expect(controller.hasPendingHeldDiscard, isTrue);
      expect(transport.calls.where((call) => call == 'discard:73:1'), [
        'discard:73:1',
      ]);

      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.idle,
        requestId: 73,
        connectionEpoch: 8,
      );
      expect(await controller.reconcilePendingHeldDiscard(held), isTrue);
      expect(controller.hasPendingHeldDiscard, isFalse);
      expect(transport.calls.where((call) => call == 'discard:73:1'), [
        'discard:73:1',
      ]);
    },
  );

  test(
    'replacing a held game retires its unfinished receipt on the same link',
    () async {
      const original = GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      transport.emit(original);
      transport.loseHeldDiscardReply = true;
      expect(
        await controller.discardHeldGame(original, confirmed: true),
        isFalse,
      );
      expect(controller.hasPendingHeldDiscard, isTrue);

      transport.emit(
        const GameResumeBoardState(
          phase: GameResumePhase.reconcile,
          requestId: 74,
          connectionEpoch: 8,
          revision: 13,
        ),
      );
      expect(controller.hasPendingHeldDiscard, isFalse);
      final calls = [...transport.calls];
      expect(await controller.reconcilePendingHeldDiscard(original), isFalse);
      expect(transport.calls, calls);
      expect(controller.canSuspendToCraft, isTrue);
    },
  );

  test('prepared state must return to Setup before Craft admission', () async {
    transport.current = const GameResumeBoardState(
      phase: GameResumePhase.prepared,
      requestId: 42,
      connectionEpoch: 3,
    );
    await controller.refresh();

    expect(controller.canSuspendToCraft, isFalse);
    await controller.suspendToCraft();
    expect(
      transport.calls.where((call) => call.startsWith('suspend:')),
      isEmpty,
    );
  });

  test(
    'held discard cannot act on a replaced id or connection epoch',
    () async {
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 73,
        connectionEpoch: 8,
        revision: 12,
      );
      await controller.refresh();
      final held = controller.state;
      transport.current = const GameResumeBoardState(
        phase: GameResumePhase.reconcile,
        requestId: 74,
        connectionEpoch: 9,
        revision: 13,
      );

      expect(await controller.discardHeldGame(held, confirmed: true), isFalse);
      expect(
        transport.calls.where((call) => call.startsWith('discard:')),
        isEmpty,
      );
    },
  );

  test('foreign prepared reply cannot start setup', () async {
    transport.wrongPreparedId = 99;
    await controller.refresh();
    await controller.prepare(target);
    expect(transport.calls, isNot(contains('begin:42')));
    await controller.prepare(GameResumePosition.fromFen(classicInitialFen));
    expect(transport.calls.where((e) => e.startsWith('prepare')), hasLength(1));
  });
}
