import 'dart:async';
import 'dart:typed_data';

import 'package:flutter_reactive_ble/flutter_reactive_ble.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/models/game_archive.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';
import 'package:litch_mobile/src/models/litch_device_capabilities.dart';
import 'package:litch_mobile/src/services/ble_game_resume_transport.dart';
import 'package:litch_mobile/src/services/connection_session.dart';
import 'package:litch_mobile/src/services/connection_session_codec.dart';
import 'package:litch_mobile/src/services/game_resume_protocol.dart';
import 'package:litch_mobile/src/services/litch_ble_service.dart';

import 'post_game_review_test_fixture.dart';
import 'support/owner_pairing_board.dart';

GameArchive _boardArchive() => GameArchive(
  libraryId: '000102030405060708090a0b0c0d0e0f',
  boardGameId: '000102030405060708090a0b0c0d0e0f',
  createdAt: DateTime.utc(2026),
  updatedAt: DateTime.utc(2026),
  status: GameArchiveStatus.active,
  captureQuality: GameCaptureQuality.complete,
  variant: GameVariant.classic,
  outcome: GameOutcome.ongoing,
  winner: GameWinner.none,
  lineRevision: 1,
  positions: const [ArchivedPosition(ply: 0, fen: classicInitialFen)],
  transitions: const [],
);

// The peer owns the retained State and Ordered outcomes independently, as the
// physical board does. Both the transport and the session pump are production.
class _Board extends OwnerPairingBoard {
  _Board() {
    onProductQuery = (code) {
      if (code == GameResumeProtocol.stateCode && !withholdState) publishHold();
    };
  }

  int hold = 73;
  int phase = 4;
  int stateRevision = 9;
  bool rejectProbe = false;
  bool rejectAutomaticProbe = false;
  bool rejectGuidedCraftClear = false;
  bool rejectAutomaticBegin = false;
  bool rejectTerminal = false;
  bool rejectSuspend = false;
  bool rejectConfirmation = false;
  int occupiedProbeRejection = 0;
  int retainedReason = 0;
  bool supportsOccupiedDiscard = true;
  bool cancelOutcome = false;
  bool hideStateOnConfirm = false;
  bool withholdState = false;
  bool dropConfirmAck = false;
  int Function(ConnectionSessionPacket)? onReturn;
  int? droppedSequence;
  final _resumePayload = <int>[];
  final confirmed = Completer<void>();
  final operations = <(int, int, int)>[];

  void publishHold() {
    final body = Uint8List(10);
    ByteData.sublistView(body).setUint32(0, hold, Endian.little);
    body[4] = phase;
    body[5] = retainedReason;
    body[7] = 1;
    emitState(GameResumeProtocol.stateCode, body, sequence: stateRevision);
  }

  @override
  Future<void> sharedWrite(Uint8List value) async {
    final packet = ConnectionSessionCodec.decode(value);
    await super.sharedWrite(value);
    if (packet?.kind != ConnectionSessionKind.object ||
        packet?.code != GameResumeProtocol.objectOpcode) {
      return;
    }
    final body = packet!.body;
    if (body.length < 3 || body[0] != 1) return;
    final first = (body[1] & 1) != 0;
    final finalFragment = (body[1] & 2) != 0;
    if (first) {
      _resumePayload
        ..clear()
        ..addAll(body.sublist(4));
    } else {
      _resumePayload.addAll(body.sublist(2));
    }
    if (finalFragment && _resumePayload.length == 85) {
      hold = ByteData.sublistView(Uint8List.fromList(_resumePayload))
          .getUint32(3, Endian.little);
      phase = 1;
      stateRevision++;
      publishHold();
      _resumePayload.clear();
    }
  }

  @override
  int orderedRejection(ConnectionSessionPacket packet) {
    if (packet.code != GameResumeProtocol.orderedOpcode) {
      return super.orderedRejection(packet);
    }
    final id = ByteData.sublistView(packet.body).getUint32(0, Endian.little);
    final op = packet.body[4], flag = packet.body[5];
    operations.add((id, op, flag));
    if (op == 0 && flag == 1 && rejectAutomaticProbe) return 3;
    if (op == 0 && flag == 4 && rejectGuidedCraftClear) return 3;
    if (op == 0 && flag == 2 && !supportsOccupiedDiscard) return 3;
    if (op == 5) return onReturn?.call(packet) ?? 0;
    if (op == 1) {
      if (flag == 1 && rejectAutomaticBegin) return 3;
      hold = id;
      phase = 2;
      stateRevision++;
      publishHold();
    }
    if (op == 7 &&
        flag == 0 &&
        (rejectProbe || (rejectTerminal && phase == 0))) {
      return 3;
    }
    if (op == 7 && flag == 2) return occupiedProbeRejection;
    if (op == 3) {
      phase = 0;
      retainedReason = 0;
      stateRevision++;
      publishHold();
    }
    if (op == 7 && (flag == 1 || flag == 3)) {
      if (rejectConfirmation) return 6;
      retainedReason = 0;
      if (!confirmed.isCompleted) confirmed.complete();
      droppedSequence = dropConfirmAck ? packet.sequence : null;
      withholdState = hideStateOnConfirm;
      phase = 0;
      stateRevision++;
    }
    if (op == 4) {
      if (phase == 0 || phase == 3) hold = id;
      phase = 5;
      stateRevision++;
      if (rejectSuspend) {
        // An independently retained domain publication can look exactly like
        // success even when the matching Ordered submission was rejected.
        publishHold();
        return 2;
      }
    }
    return 0;
  }

  @override
  void control(int code, int token, int sequence, Uint8List body) {
    if (code == ConnectionSessionControl.checkpoint &&
        sequence == droppedSequence &&
        token == 2) {
      return;
    }
    if (code == ConnectionSessionControl.outcome && token == 2) {
      // Positive evidence on a different Ordered stream must be ignored.
      super.control(
        ConnectionSessionControl.checkpoint,
        token + 10,
        sequence,
        Uint8List(10),
      );
      if (cancelOutcome) body = Uint8List.fromList(body)..[0] = 2;
    }
    super.control(code, token, sequence, body);
  }
}

class _Link implements LitchBleService {
  Completer<void>? orderedWriteGate;
  final updates = StreamController<ConnectionStateUpdate>.broadcast(sync: true);
  @override
  int connectionSessionToken = 1;
  @override
  String connectedId = 'board-a';
  @override
  bool get isConnected => true;
  @override
  bool get productReady => true;
  @override
  Stream<ConnectionStateUpdate> get connectionStream => updates.stream;
  @override
  LitchDeviceCapabilities deviceCapabilities(String id) =>
      LitchDeviceCapabilities.unavailable;
  late ConnectionSession session;
  @override
  Future<ConnectionSession?> openConnectionSession(String id) async => session;
  @override
  dynamic noSuchMethod(Invocation invocation) => super.noSuchMethod(invocation);

  Future<void> attach(_Board board) async {
    session = ConnectionSession(
      packets: board.sessionPackets.stream,
      send: (bytes) async {
        // Match BLE's asynchronous write boundary; avoid reentrant delivery
        // from the fake's synchronous broadcast stream.
        await Future<void>.value();
        final gate = orderedWriteGate;
        if (gate != null &&
            ConnectionSessionCodec.decode(bytes)?.kind ==
                ConnectionSessionKind.ordered) {
          await gate.future;
        }
        await board.sharedWrite(bytes);
      },
      clientNonce: connectionSessionToken,
      recoveryProbeDelay: const Duration(milliseconds: 25),
      recoveryFailureTimeout: const Duration(milliseconds: 180),
      receivedHeadCompletionTimeout: const Duration(milliseconds: 360),
    );
    await session.activate();
  }
}

void main() {
  late _Board board;
  late _Link link;
  late BleGameResumeTransport resumeTransport;
  late GameResumeController owner;
  late GameResumeBoardState held;
  late List<_Board> boards;
  late Future<GameArchive> Function(String) archiveCurrent;
  setUp(() async {
    archiveCurrent = (_) async => partialClassicArchive();
    board = _Board();
    boards = [board];
    link = _Link();
    await link.attach(board);
    resumeTransport = BleGameResumeTransport(
      link,
      archiveCurrent: (deviceId) => archiveCurrent(deviceId),
    );
    owner = GameResumeController(resumeTransport);
    await owner.refresh();
    held = owner.state;
    expect(held.phase, GameResumePhase.reconcile);
  });
  tearDown(() async {
    owner.dispose();
    await link.session.dispose();
    await link.updates.close();
    for (final peer in boards) {
      await peer.packets.close();
      await peer.sessionPackets.close();
    }
  });

  test('New game replaces an explicitly selected partial position once', () async {
    for (final phase in [4, 2]) {
      board.phase = phase;
      board.hold++;
      board.stateRevision++;
      board.publishHold();
      await owner.refresh();
      final selected = owner.state;
      expect(selected.occupancyMatches, isFalse);
      expect(await owner.discardHeldGame(selected,
          confirmed: true, allowOccupied: true), isTrue);
      final flags = board.operations.where((op) => op.$1 == selected.requestId &&
          op.$2 == 7).map((op) => op.$3);
      expect(flags, [2, 3, phase == 4 ? 0 : 2]);
    }
  });

  test(
    'terminal State read after rejoining its owner releases the board lock',
    () async {
      expect(await owner.suspendToCraft(held: held), isTrue);
      final oldSession = link.session;
      link.connectionSessionToken++;
      await oldSession.dispose();

      // Board A finishes its retained request while the app is away.
      board.phase = 3;
      board.stateRevision++;
      await link.attach(board);
      await resumeTransport.refresh();
      expect(owner.state.phase, GameResumePhase.committed);
      expect(owner.state.requestId, 73);

      // A fresh, idle board B must be reachable after A's completion.
      final retiredA = link.session;
      link.connectionSessionToken++;
      link.connectedId = 'board-b';
      await retiredA.dispose();
      final next = _Board()
        ..hold = 0
        ..phase = 0;
      boards.add(next);
      await link.attach(next);

      final idle = await resumeTransport.refresh();
      expect(idle.phase, GameResumePhase.idle);
      expect(next.operations.where((op) => op.$2 == 0), contains((0, 0, 1)));
    },
  );

  test(
    'prepare completed on owner A retires controller intent before idle board B',
    () async {
      board.hold = 0;
      board.phase = 0;
      board.stateRevision++;
      board.publishHold();
      await owner.refresh();
      final target = GameResumePosition.fromFen(classicAfterE4);
      archiveCurrent = (_) async => _boardArchive();
      await owner.prepare(target);
      expect(owner.state.phase, GameResumePhase.setup);
      final requestId = owner.requestId!;

      // A commits while disconnected. Rejoining A confirms the same request
      // on a newer transport epoch, which is positive ownership evidence.
      final awaySession = link.session;
      link.connectionSessionToken++;
      await awaySession.dispose();
      board.phase = 3;
      board.stateRevision++;
      await link.attach(board);
      await owner.refresh();
      expect(owner.state.phase, GameResumePhase.committed);
      expect(owner.state.requestId, requestId);

      // A matching terminal Idle is also authoritative for the held request.
      board.phase = 0;
      board.stateRevision++;
      board.publishHold();
      await owner.refresh();
      expect(owner.position, isNull);
      expect(owner.requestId, isNull);

      // A different board's newer Idle(0) may then start a new intent.
      final completedSession = link.session;
      link.connectionSessionToken++;
      link.connectedId = 'board-b';
      await completedSession.dispose();
      final next = _Board()
        ..hold = 0
        ..phase = 0;
      boards.add(next);
      await link.attach(next);
      await owner.refresh();
      expect(owner.state.phase, GameResumePhase.idle);
      expect(owner.hasPendingIntent, isFalse);
      await owner.prepare(target);
      expect(owner.state.phase, GameResumePhase.setup);
      expect(owner.requestId, isNot(requestId));
      expect(next.operations.where((op) => op.$2 == 1), hasLength(1));
    },
  );

  test('a still-held owner request continues blocking a replacement board', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    final retiredA = link.session;
    link.connectionSessionToken++;
    link.connectedId = 'board-b';
    await retiredA.dispose();
    final next = _Board()
      ..hold = 0
      ..phase = 0;
    boards.add(next);
    await link.attach(next);

    await expectLater(resumeTransport.refresh(), throwsA(isA<StateError>()));
    expect(next.operations, isEmpty);
  });

  test('fresh Craft hold returns before the optional archive completes', () async {
    board.phase = 0;
    board.hold = 0;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();
    expect(owner.state.phase, GameResumePhase.idle);

    final archiveStarted = Completer<void>();
    final archiveResult = Completer<GameArchive>();
    archiveCurrent = (_) {
      if (!archiveStarted.isCompleted) archiveStarted.complete();
      return archiveResult.future;
    };

    final suspending = owner.suspendToCraft();
    try {
      await archiveStarted.future;
      expect(board.operations.where((op) => op.$2 == 4), hasLength(1));
      expect(await suspending.timeout(const Duration(milliseconds: 500)), isTrue);
      expect(owner.state.phase, GameResumePhase.craft);

      board.onReturn = (_) {
        board.phase = 2;
        board.stateRevision++;
        board.publishHold();
        return 0;
      };
      expect(await owner.returnFromCraft(), isTrue);
      expect(owner.state.phase, GameResumePhase.setup);
      await owner.cancel().timeout(const Duration(milliseconds: 500));
      expect(owner.state.phase, GameResumePhase.idle);

      archiveResult.complete(partialClassicArchive());
      await Future<void>.delayed(Duration.zero);
      expect(resumeTransport.returnPosition, isNull);
    } finally {
      if (!archiveResult.isCompleted) {
        archiveResult.complete(partialClassicArchive());
      }
      await suspending;
    }
  });

  test('a failing optional archive does not undo a confirmed Craft hold', () async {
    board.phase = 0;
    board.hold = 0;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();

    final archiveStarted = Completer<void>();
    final archiveFailure = Completer<void>();
    archiveCurrent = (_) async {
      archiveStarted.complete();
      await archiveFailure.future;
      throw StateError('optional archive unavailable');
    };

    final suspending = owner.suspendToCraft();
    await archiveStarted.future;
    expect(await suspending.timeout(const Duration(milliseconds: 500)), isTrue);
    expect(board.operations.where((op) => op.$2 == 4), hasLength(1));
    expect(owner.state.phase, GameResumePhase.craft);

    archiveFailure.complete();
    await Future<void>.delayed(Duration.zero);
    expect(owner.state.phase, GameResumePhase.craft);
  });

  test('a late Craft snapshot is dropped after its connection is retired', () async {
    board.phase = 0;
    board.hold = 0;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();
    final archiveStarted = Completer<void>();
    final archiveResult = Completer<GameArchive>();
    archiveCurrent = (_) {
      archiveStarted.complete();
      return archiveResult.future;
    };

    final suspending = owner.suspendToCraft();
    await archiveStarted.future;
    expect(await suspending, isTrue);
    final retiredSession = link.session;
    link.connectionSessionToken++;
    await retiredSession.dispose();
    archiveResult.complete(partialClassicArchive());
    await Future<void>.delayed(Duration.zero);
    expect(resumeTransport.returnPosition, isNull);
  });

  test('a late Craft snapshot is dropped after State changes request', () async {
    board.phase = 0;
    board.hold = 0;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();
    final archiveStarted = Completer<void>();
    final archiveResult = Completer<GameArchive>();
    archiveCurrent = (_) {
      archiveStarted.complete();
      return archiveResult.future;
    };

    final suspending = owner.suspendToCraft();
    await archiveStarted.future;
    expect(await suspending, isTrue);
    board.hold = 99;
    board.phase = 2;
    board.stateRevision++;
    board.publishHold();
    await Future<void>.delayed(Duration.zero);
    archiveResult.complete(partialClassicArchive());
    await Future<void>.delayed(Duration.zero);
    expect(resumeTransport.returnPosition, isNull);
  });

  test('archive refusal keeps a partial game and never falls back', () async {
    board.occupiedProbeRejection = 4;
    expect(await owner.discardHeldGame(held,
        confirmed: true, allowOccupied: true), isFalse);
    expect(board.operations.where((op) => op.$2 == 7), [(73, 7, 2)]);
    expect(owner.state.phase, GameResumePhase.reconcile);
  });

  test('settled retry succeeds after the preceding scan mismatch', () async {
    board.retainedReason = 6;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();
    expect(owner.state.reason, 6);
    expect(await owner.discardHeldGame(owner.state,
        confirmed: true, allowOccupied: true), isTrue);
    expect(board.operations.where((op) => op.$2 == 7),
        [(73, 7, 2), (73, 7, 3), (73, 7, 0)]);
  });

  test('old firmware checks its original empty-board rule before replacing', () async {
    board.supportsOccupiedDiscard = false;
    board.rejectConfirmation = true;
    expect(await owner.discardHeldGame(held,
        confirmed: true, allowOccupied: true), isFalse);
    expect(board.operations.where((op) => op.$2 == 7),
        [(73, 7, 0), (73, 7, 1)]);
    expect(owner.state.phase, GameResumePhase.reconcile);
  });

  test('guided Craft clear support is independent of automatic placement', () async {
    expect(owner.state.automaticPlacement, isTrue);
    board.rejectGuidedCraftClear = true;
    expect(await resumeTransport.supportsGuidedCraftClear(held.connectionEpoch), isFalse);
    expect(await resumeTransport.supportsGuidedCraftClear(held.connectionEpoch), isFalse);
    expect(board.operations.where((op) => op.$2 == 0 && op.$3 == 4), [(0, 0, 4)]);
    expect(board.operations.where((op) => op.$2 == 4), isEmpty);
    final replacement = _Board();
    boards.add(replacement);
    await link.session.dispose();
    link.connectionSessionToken++;
    await link.attach(replacement);
    expect(await resumeTransport.supportsGuidedCraftClear(link.connectionSessionToken), isTrue);
    expect(replacement.operations, contains((0, 0, 4)));
  });

  test('automatic placement probe is cached per session and legacy refusal falls back', () async {
    expect(owner.state.automaticPlacement, isTrue);
    expect(board.operations.where((op) => op.$2 == 0).toList(), [(0, 0, 1)]);

    final begun = await resumeTransport.begin(held.requestId, automatic: true);
    expect(board.operations.where((op) => op.$2 == 1).toList(), [(73, 1, 1)]);
    expect(begun.phase, GameResumePhase.setup);
    expect(begun.automaticPlacement, isTrue);

    await owner.refresh();
    expect(
      board.operations.where((op) => op.$2 == 0).toList(),
      [(0, 0, 1), (0, 0, 0)],
    );
    expect(owner.state.automaticPlacement, isTrue);

    final replacement = _Board()..hold = 81;
    boards.add(replacement);
    final retired = link.session;
    link.connectionSessionToken++;
    await retired.dispose();
    await link.attach(replacement);
    link.updates.add(
      ConnectionStateUpdate(
        deviceId: link.connectedId,
        connectionState: DeviceConnectionState.connected,
        failure: null,
      ),
    );
    await owner.refresh();
    expect(
      replacement.operations.where((op) => op.$2 == 0).toList(),
      [(0, 0, 1)],
      reason: 'A new connection generation must negotiate independently.',
    );
    expect(owner.state.automaticPlacement, isTrue);

    final oldBoard = _Board()..rejectAutomaticProbe = true;
    final oldLink = _Link();
    await oldLink.attach(oldBoard);
    final oldTransport = BleGameResumeTransport(
      oldLink,
      archiveCurrent: (_) async => partialClassicArchive(),
    );
    final oldOwner = GameResumeController(
      oldTransport,
    );
    try {
      await oldOwner.refresh();
      expect(oldOwner.state.automaticPlacement, isFalse);
      oldBoard.rejectAutomaticBegin = true;
      await expectLater(
        oldTransport.begin(73, automatic: true),
        throwsA(isA<GameResumeCommandRefused>()),
      );
      expect(oldBoard.operations.where((op) => op.$2 == 1), [(73, 1, 1)]);
      oldBoard.rejectAutomaticBegin = false;
      final legacyStarted = await oldTransport.begin(73);
      expect(oldBoard.operations.where((op) => op.$2 == 1), [
        (73, 1, 1),
        (73, 1, 0),
      ]);
      expect(legacyStarted.phase, GameResumePhase.setup);
      expect(legacyStarted.automaticPlacement, isFalse);
      expect(
        oldBoard.operations.where((op) => op.$2 == 0).toList(),
        [(0, 0, 1), (0, 0, 0)],
      );
      await oldOwner.refresh();
      expect(
        oldBoard.operations.where((op) => op.$2 == 0).toList(),
        [(0, 0, 1), (0, 0, 0), (0, 0, 0)],
      );
      expect(oldOwner.state.automaticPlacement, isFalse);
    } finally {
      oldOwner.dispose();
      await oldLink.session.dispose();
      await oldLink.updates.close();
      await oldBoard.packets.close();
      await oldBoard.sessionPackets.close();
    }
  });

  for (final cancelled in [false, true]) {
    test(
      'retained Reconcile cannot prove discard after Ordered ${cancelled ? "cancel" : "rejection"}',
      () async {
        board.rejectProbe = true;
        board.cancelOutcome = cancelled;
        expect(await owner.canDiscardHeldGame(held), isFalse);
        expect(owner.state.phase, GameResumePhase.reconcile);
        expect(owner.state.reason, isNot(0));
        expect(owner.canSuspendToCraft, isTrue);
        expect(board.operations.where((op) => op.$2 == 7), [(73, 7, 0)]);
        await owner.suspendToCraft(held: held);
        expect(owner.state.phase, GameResumePhase.craft);
        expect(owner.ownsState, isTrue);
      },
    );
  }
  test('rejected suspend cannot adopt a retained Craft state', () async {
    board.rejectSuspend = true;
    await owner.suspendToCraft(held: held);
    expect(owner.ownsState, isFalse);
    expect(owner.state.phase, GameResumePhase.craft);
    expect(owner.state.reason, isNot(0));
  });
  test('op5 waits for the delayed piece check with a missing piece', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    board.onReturn = (_) {
      Timer(const Duration(milliseconds: 80), () {
        board.phase = 4;
        board.stateRevision++;
        board.publishHold();
      });
      return 0;
    };
    expect(await owner.returnFromCraft(), isTrue);
    expect(owner.state.phase, GameResumePhase.reconcile);
    expect(owner.state.occupancyMatches, isFalse);
    expect(await owner.returnFromCraft(), isTrue);
    expect(board.operations.where((op) => op.$2 == 5), [(73, 5, 0)]);
  });
  test('persisting Craft is unconfirmed and repeated checks are read-only', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    expect(await owner.returnFromCraft(), isFalse);
    expect(await owner.returnFromCraft(), isFalse);
    expect(owner.state.phase, GameResumePhase.craft);
    expect(board.operations.where((op) => op.$2 == 5), [(73, 5, 0)]);
  });
  for (final sameRequest in [true, false]) {
    test('queued op5 rechecks the held request before issue (same=$sameRequest)', () async {
      expect(await owner.suspendToCraft(held: held), isTrue);
      final gate = link.orderedWriteGate = Completer<void>();
      final earlier = link.session.sendOrdered(
        GameResumeProtocol.orderedOpcode,
        GameResumeProtocol.command(0, 0),
      );
      final returning = owner.returnFromCraft();
      await Future<void>.delayed(Duration.zero);
      board.phase = 4;
      if (!sameRequest) board.hold++;
      board.stateRevision++;
      board.publishHold();
      gate.complete();
      await earlier;
      expect(await returning, sameRequest);
      expect(board.operations.where((op) => op.$2 == 5), isEmpty);
    });
  }
  for (final terminal in [0, 3]) {
    test('op5 accepts terminal $terminal after the witnessed departure', () async {
      expect(await owner.suspendToCraft(held: held), isTrue);
      board.onReturn = (_) {
        board.phase = terminal;
        board.stateRevision++;
        return 0;
      };
      expect(await owner.returnFromCraft(), isTrue);
      expect(owner.state.phase, terminal == 0 ? GameResumePhase.idle : GameResumePhase.committed);
      expect(owner.state.requestId, 73);
    });
  }
  test('a witnessed return already saving waits for completion without op5', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    final craft = owner.state;
    board.phase = 6;
    board.stateRevision++;
    board.publishHold();
    Timer(const Duration(milliseconds: 80), () {
      board.phase = 0;
      board.stateRevision++;
      board.publishHold();
    });
    expect(await owner.returnFromCraft(held: craft), isTrue);
    expect(owner.state.phase, GameResumePhase.idle);
    expect(board.operations.where((op) => op.$2 == 5), isEmpty);
  });
  test('an uncertain op5 checkpoint resolves from the same-link exit publication', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    board.onReturn = (packet) {
      board.droppedSequence = packet.sequence;
      board.phase = 4;
      board.stateRevision++;
      board.publishHold();
      return 0;
    };
    expect(await owner.returnFromCraft(), isTrue);
    expect(owner.state.phase, GameResumePhase.reconcile);
    expect(board.operations.where((op) => op.$2 == 5), [(73, 5, 0)]);
  });
  test('definite op5 rejection wins over a plausible domain publication', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    board.onReturn = (_) {
      board.phase = 4;
      board.stateRevision++;
      board.publishHold();
      return 2;
    };
    expect(await owner.returnFromCraft(), isFalse);
    expect(owner.state.reason, 2);
    expect(board.operations.where((op) => op.$2 == 5), [(73, 5, 0)]);
  });
  test('a replacement owner cannot resolve or receive the old op5', () async {
    expect(await owner.suspendToCraft(held: held), isTrue);
    final submitted = Completer<void>();
    board.onReturn = (_) {
      submitted.complete();
      return 0;
    };
    final returning = owner.returnFromCraft();
    await submitted.future;
    final oldSession = link.session;
    link.connectionSessionToken++;
    link.connectedId = 'board-b';
    link.updates.add(ConnectionStateUpdate(
      deviceId: link.connectedId,
      connectionState: DeviceConnectionState.connected,
      failure: null,
    ));
    final next = _Board();
    boards.add(next);
    await oldSession.dispose();
    await link.attach(next);
    expect(await returning, isFalse);
    expect(owner.state.phase, GameResumePhase.unknown);
    expect(next.operations.where((op) => op.$2 == 5), isEmpty);
  });
  test('stale held choice cannot turn into a fresh suspension', () async {
    board.phase = 0;
    board.stateRevision++;
    board.publishHold();
    await owner.refresh();
    await owner.suspendToCraft(held: held);
    expect(board.operations.where((op) => op.$2 == 4), isEmpty);
  });
  test(
    'retained Idle cannot prove terminal discard when action 7 zero is rejected',
    () async {
      board.rejectTerminal = true;
      expect(await owner.discardHeldGame(held, confirmed: true), isFalse);
      expect(owner.hasPendingHeldDiscard, isFalse);
      expect(board.operations.where((op) => op.$2 == 7), [
        (73, 7, 0),
        (73, 7, 1),
        (73, 7, 0),
      ]);
    },
  );
  test('confirmed rejection retires intent and preserves Continue', () async {
    board.rejectConfirmation = true;
    expect(await owner.discardHeldGame(held, confirmed: true), isFalse);
    expect(owner.hasPendingHeldDiscard, isFalse);
    expect(owner.state.phase, GameResumePhase.reconcile);
    expect(owner.canSuspendToCraft, isTrue);
  });
  test(
    'late State after successful confirmation is resolved with only its read-only receipt',
    () async {
      board.hideStateOnConfirm = true;
      expect(await owner.discardHeldGame(held, confirmed: true), isFalse);
      expect(owner.hasPendingHeldDiscard, isTrue);
      board.withholdState = false;
      expect(await owner.reconcilePendingHeldDiscard(held), isTrue);
      expect(owner.hasPendingHeldDiscard, isFalse);
      expect(board.operations.where((op) => op.$2 == 7), [
        (73, 7, 0),
        (73, 7, 1),
        (73, 7, 0),
      ]);
    },
  );
  test(
    'lost confirmation on a retired link cannot query or reset the new owner',
    () async {
      board.dropConfirmAck = true;
      final inFlight = owner.discardHeldGame(held, confirmed: true);
      await board.confirmed.future;
      final oldSession = link.session;
      link.connectionSessionToken++;
      link.connectedId = 'board-b';
      link.updates.add(
        ConnectionStateUpdate(
          deviceId: link.connectedId,
          connectionState: DeviceConnectionState.connected,
          failure: null,
        ),
      );
      await oldSession.dispose();
      expect(await inFlight, isFalse);
      final next = _Board()..hold = 194;
      boards.add(next);
      await link.attach(next);
      await owner.refresh();
      expect(owner.hasPendingHeldDiscard, isFalse);
      expect(owner.state.requestId, 194);
      expect(await owner.reconcilePendingHeldDiscard(held), isFalse);
      expect(next.operations.where((op) => op.$2 == 7), isEmpty);
      expect(
        board.operations.where((op) => op.$2 == 7 && op.$3 == 1),
        hasLength(1),
      );
    },
  );
  test(
    'applied discard and terminal receipt both come from the original link',
    () async {
      expect(await owner.discardHeldGame(held, confirmed: true), isTrue);
      expect(owner.state.phase, GameResumePhase.idle);
      expect(owner.hasPendingHeldDiscard, isFalse);
      expect(board.operations.where((op) => op.$2 == 7), [
        (73, 7, 0),
        (73, 7, 1),
        (73, 7, 0),
      ]);
    },
  );
}
