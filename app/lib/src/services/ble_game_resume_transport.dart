import 'dart:async';

import '../controllers/game_resume_controller.dart';
import '../models/game_archive.dart';
import '../models/game_resume_position.dart';
import 'connection_session.dart';
import 'game_resume_protocol.dart';
import 'litch_ble_service.dart';

class BleGameResumeTransport implements GameResumeTransport {
  BleGameResumeTransport(this.ble, {required this.archiveCurrent}) {
    _connection = ble.connectionStream.listen((_) {
      if (ble.productReady && ble.connectionSessionToken == _generation) {
        return;
      }
      _retireDiscardOnLinkChange();
      _latest = null;
      _publish(
        GameResumeBoardState(
          connectionEpoch: ble.connectionSessionToken,
          phase: ble.isConnected
              ? GameResumePhase.unknown
              : GameResumePhase.disconnected,
        ),
      );
    });
  }
  final LitchBleService ble;
  final Future<GameArchive> Function(String deviceId) archiveCurrent;
  final _states = StreamController<GameResumeBoardState>.broadcast(sync: true);
  StreamSubscription<Object>? _connection;
  StreamSubscription<Object>? _packets;
  ConnectionSession? _session;
  int _generation = -1;
  bool? _supportsAutomaticPlacement;
  bool? _supportsGuidedCraftClear;
  String? _intentBoard;
  int? _intentRequestId;
  int? _returnRequestId;
  Object? _optionalArchiveCapture;
  int? _discardEpoch;
  GameResumeBoardState? _pendingCraftReturn;
  bool _disposed = false;
  GameResumeBoardState? _latest;
  @override
  GameResumePosition? returnPosition;
  @override
  Stream<GameResumeBoardState> get states => _states.stream;

  void _publish(GameResumeBoardState state) {
    if (!_disposed) _states.add(state);
  }

  void _retireDiscardOnLinkChange() {
    if (_discardEpoch != null &&
        (!ble.isConnected || ble.connectionSessionToken != _discardEpoch)) {
      _discardEpoch = null;
      _intentBoard = null;
      _intentRequestId = null;
      _returnRequestId = null;
      _optionalArchiveCapture = null;
      returnPosition = null;
    }
  }

  Future<ConnectionSession> _connect() async {
    _retireDiscardOnLinkChange();
    final id = ble.connectedId;
    final generation = ble.connectionSessionToken;
    if (!ble.isConnected ||
        id == null ||
        (_intentBoard != null && _intentBoard != id)) {
      throw StateError('Reconnect to the board that owns this setup.');
    }
    if (!ble.productReady || ble.deviceCapabilities(id).recoveryOnly) {
      throw StateError('Owner access is required.');
    }
    final session = await ble.openConnectionSession(id);
    if (!ble.productReady ||
        ble.connectedId != id ||
        generation != ble.connectionSessionToken ||
        session?.isActivated != true) {
      throw StateError('Board connection changed.');
    }
    if (!identical(session, _session) || _generation != generation) {
      await _packets?.cancel();
      if (!ble.productReady ||
          ble.connectedId != id ||
          generation != ble.connectionSessionToken) {
        throw StateError('Board connection changed.');
      }
      _session = session;
      _generation = generation;
      _supportsAutomaticPlacement = null;
      _supportsGuidedCraftClear = null;
      _latest = null;
      _pendingCraftReturn = null;
      _optionalArchiveCapture = null;
      returnPosition = null;
      _returnRequestId = null;
      _packets = session!.states.listen((packet) {
        if (!identical(session, _session) ||
            generation != ble.connectionSessionToken ||
            ble.connectedId != id ||
            !ble.productReady ||
            packet.code != GameResumeProtocol.stateCode) {
          return;
        }
        final state = GameResumeProtocol.decode(
          packet.body,
          supportsAutomaticPlacement: _supportsAutomaticPlacement == true,
          connectionEpoch: generation,
          revision: packet.sequence,
        );
        if (state != null &&
            (_latest == null || !state.isOlderThan(_latest!))) {
          final pending = _pendingCraftReturn;
          if (pending != null &&
              (state.requestId != pending.requestId ||
                  state.confirmsCraftExit(
                    requestId: pending.requestId,
                    epoch: pending.connectionEpoch,
                  ))) {
            _pendingCraftReturn = null;
          }
          if (state.requestId != _returnRequestId) {
            returnPosition = null;
          }
          if (_intentBoard == id &&
              _intentRequestId == state.requestId &&
              (state.phase == GameResumePhase.idle ||
                  state.phase == GameResumePhase.committed)) {
            _intentBoard = null;
            _intentRequestId = null;
          }
          if (_optionalArchiveCapture != null &&
              (state.requestId != _intentRequestId ||
                  state.phase != GameResumePhase.craft)) {
            _optionalArchiveCapture = null;
          }
          _latest = state;
          _publish(state);
        }
      });
    }
    return session!;
  }

  bool _current(ConnectionSession session, int generation) =>
      !_disposed &&
      generation == ble.connectionSessionToken &&
      ble.isConnected &&
      ble.productReady &&
      session.isActivated &&
      identical(session, _session);

  Future<GameResumeBoardState> _read(
    ConnectionSession session, {
    GameResumeBoardState? after,
    bool Function(GameResumeBoardState)? accept,
  }) async {
    final generation = _generation;
    final packet = await session.readState(
      code: GameResumeProtocol.stateCode,
      accept: (packet) {
        final value = GameResumeProtocol.decode(
          packet.body,
          supportsAutomaticPlacement: _supportsAutomaticPlacement == true,
          connectionEpoch: generation,
          revision: packet.sequence,
        );
        return value != null &&
            (after == null ||
                (!value.isOlderThan(after) &&
                    value.revision != after.revision)) &&
            (accept == null || accept(value));
      },
    );
    if (!_current(session, generation)) {
      throw StateError('Resume reply belongs to a retired connection.');
    }
    final result = GameResumeProtocol.decode(
      packet.body,
      supportsAutomaticPlacement: _supportsAutomaticPlacement == true,
      connectionEpoch: generation,
      revision: packet.sequence,
    )!;
    return _latest != null && result.isOlderThan(_latest!) ? _latest! : result;
  }

  @override
  Future<GameResumeBoardState> refresh() async {
    final generation = ble.connectionSessionToken;
    final id = ble.connectedId;
    if (!ble.isConnected || id == null) {
      return GameResumeBoardState(
        phase: GameResumePhase.disconnected,
        connectionEpoch: generation,
      );
    }
    if (!ble.productReady) {
      return GameResumeBoardState(
        phase: GameResumePhase.unknown,
        connectionEpoch: generation,
      );
    }
    final session = await _connect();
    if (!_current(session, generation)) {
      throw StateError('Board connection changed.');
    }
    Future<ConnectionSessionOutcome> probe({bool automatic = false}) =>
        session.sendOrdered(
          GameResumeProtocol.orderedOpcode,
          GameResumeProtocol.command(0, 0, automatic: automatic),
          canIssue: () => _current(session, generation),
        );
    final discover = _supportsAutomaticPlacement == null;
    var outcome = await probe(automatic: discover);
    if (!_current(session, generation)) {
      throw StateError('Board connection changed.');
    }
    if (discover && outcome.disposition == ConnectionSessionDisposition.applied) {
      _supportsAutomaticPlacement = true;
    } else if (discover && outcome.disposition == ConnectionSessionDisposition.rejected) {
      _supportsAutomaticPlacement = false;
      outcome = await probe();
    }
    if (!_current(session, generation)) {
      throw StateError('Resume reply belongs to a retired connection.');
    }
    if (outcome.disposition == ConnectionSessionDisposition.rejected) {
      return GameResumeBoardState(
        phase: GameResumePhase.unavailable,
        connectionEpoch: generation,
      );
    }
    if (outcome.disposition != ConnectionSessionDisposition.applied) {
      throw StateError('Resume status was not acknowledged.');
    }
    final state = await _read(session);
    if ((state.phase == GameResumePhase.setup ||
            state.phase == GameResumePhase.prepared ||
            state.phase == GameResumePhase.reconcile ||
            state.phase == GameResumePhase.craft) &&
        (returnPosition == null || _returnRequestId != state.requestId)) {
      returnPosition = null;
      GameArchive? current;
      try {
        current = await archiveCurrent(id);
      } catch (_) {
        // The board can confirm a pause before its position is available.
        // Keep showing that pause. Opening the piece check can retry the read.
      }
      if (!_current(session, generation)) {
        throw StateError('Connection changed.');
      }
      if (current != null &&
          (_latest == null || _latest!.requestId == state.requestId)) {
        returnPosition = GameResumePosition.fromArchive(
          current,
          current.positions.length - 1,
        );
        _returnRequestId = state.requestId;
      }
    }
    return _latest != null && state.isOlderThan(_latest!) ? _latest! : state;
  }

  @override
  Future<GameResumeBoardState> prepare(
    GameResumePosition position,
    int requestId,
  ) async {
    _optionalArchiveCapture = null;
    final session = await _connect();
    final id = ble.connectedId!;
    final generation = _generation;
    final GameArchive current;
    try {
      current = await archiveCurrent(id);
    } catch (_) {
      // No Object bytes have been submitted: this is a known local preflight
      // failure, not an uncertain board mutation.
      return GameResumeBoardState(
        phase: GameResumePhase.failed,
        requestId: requestId,
        reason: 5,
        connectionEpoch: generation,
      );
    }
    if (generation != ble.connectionSessionToken || ble.connectedId != id) {
      throw StateError('Connection changed.');
    }
    final payload = GameResumeProtocol.prepare(
      target: position,
      current: current,
      requestId: requestId,
    );
    returnPosition = GameResumePosition.fromArchive(
      current,
      current.positions.length - 1,
    );
    _intentBoard = id;
    _intentRequestId = requestId;
    _optionalArchiveCapture = null;
    _returnRequestId = requestId;
    await session.sendObjectBatch(
      [
        for (final body in GameResumeProtocol.fragments(
          payload,
          session.objectMaximumBody,
        ))
          (opcode: GameResumeProtocol.objectOpcode, body: body),
      ],
      priority: ConnectionSessionObjectPriority.interactive,
      atomicMessage: true,
    );
    await session.drainObjects();
    final result = await _read(session);
    if (result.phase == GameResumePhase.idle &&
        result.requestId == requestId &&
        result.reason != 0) {
      _intentBoard = null;
      _intentRequestId = null;
    }
    return result;
  }

  Future<GameResumeBoardState> _command(
    int requestId,
    int operation, {
    bool confirmed = false,
    bool automatic = false,
    bool allowOccupied = false,
    int? expectedEpoch,
    ConnectionSession? boundSession,
    bool Function()? stillCurrent,
  }) async {
    final generation = expectedEpoch ?? ble.connectionSessionToken;
    final id = ble.connectedId;
    if (generation != ble.connectionSessionToken) {
      throw StateError('Board connection changed.');
    }
    final session = boundSession ?? await _connect();
    bool current() => _current(session, generation) && ble.connectedId == id;
    bool canIssue() => current() && stillCurrent?.call() != false;
    if (!current()) {
      throw StateError('Board connection changed.');
    }
    final confirmingDiscard = operation == 7 && confirmed;
    final beforeDiscard = confirmingDiscard ? _latest : null;
    if (confirmingDiscard) _discardEpoch = generation;
    final ConnectionSessionOutcome outcome;
    try {
      outcome = await session.sendOrdered(
        GameResumeProtocol.orderedOpcode,
        GameResumeProtocol.command(
          requestId,
          operation,
          confirmed: confirmed,
          automatic: automatic,
          allowOccupied: allowOccupied,
        ),
        canIssue: canIssue,
      );
    } on ConnectionSessionOrderedCancelled {
      if (confirmingDiscard && _discardEpoch == generation) {
        _discardEpoch = null;
      }
      throw GameResumeCommandRefused(
        requestId,
        generation,
        GameResumeCommandRefused.staleReason,
      );
    }
    if (!current()) {
      throw StateError('Resume reply belongs to a retired connection.');
    }
    if (outcome.disposition != ConnectionSessionDisposition.applied) {
      if (confirmingDiscard) _discardEpoch = null;
      throw GameResumeCommandRefused(requestId, generation, outcome.reason);
    }
    final awaitCraft = operation == 4;
    var result = await _read(
      session,
      after: beforeDiscard,
      accept: awaitCraft || confirmingDiscard
          ? (value) =>
                value.requestId == requestId &&
                (value.reason != 0 ||
                    value.phase == GameResumePhase.saving ||
                    value.phase ==
                        (awaitCraft
                            ? GameResumePhase.craft
                            : GameResumePhase.idle))
          : null,
    );
    if ((awaitCraft || operation == 6 || confirmingDiscard) &&
        result.phase == GameResumePhase.saving &&
        result.reason == 0) {
      // Craft attachment and held-game discard require durable completion.
      // Observe/query the existing transaction; never replay its Ordered action.
      result = await _read(
        session,
        after: result,
        accept: (state) =>
            state.requestId == requestId &&
            (state.phase != GameResumePhase.saving || state.reason != 0),
      );
    }
    if (result.requestId == requestId &&
        (result.phase == GameResumePhase.idle ||
            result.phase == GameResumePhase.committed)) {
      if (_intentRequestId == requestId) {
        _intentBoard = null;
        _intentRequestId = null;
      }
    }
    if (operation == 7 && result.requestId == requestId) {
      if (result.phase == GameResumePhase.idle && result.reason == 0) {
        _returnRequestId = null;
        returnPosition = null;
        _discardEpoch = null;
      } else if (result.phase == GameResumePhase.reconcile ||
          result.phase == GameResumePhase.setup) {
        _discardEpoch = null;
      }
    }
    return result;
  }

  @override
  Future<GameResumeBoardState> begin(int requestId, {bool automatic = false}) =>
      _command(requestId, 1, automatic: automatic);
  @override
  Future<GameResumeBoardState> commit(int requestId) => _command(requestId, 2);
  @override
  Future<GameResumeBoardState> cancel(int requestId) => _command(requestId, 3);
  @override
  Future<GameResumeBoardState> returnFromCraft(
    int requestId, {
    required int expectedEpoch,
    required bool Function() stillCurrent,
  }) async {
    final id = ble.connectedId;
    bool ownsBoard() =>
        !_disposed &&
        id != null &&
        ble.connectedId == id &&
        ble.isConnected &&
        ble.productReady &&
        expectedEpoch != 0 &&
        ble.connectionSessionToken == expectedEpoch &&
        stillCurrent();
    final stale = GameResumeCommandRefused(
      requestId,
      expectedEpoch,
      GameResumeCommandRefused.staleReason,
    );
    if (!ownsBoard()) throw stale;
    final session = await _connect();
    bool current() => ownsBoard() && identical(session, _session);
    bool proof(GameResumeBoardState state) =>
        state.confirmsCraftExit(requestId: requestId, epoch: expectedEpoch);
    final held = _latest;
    if (!current() ||
        held == null ||
        held.requestId != requestId ||
        held.connectionEpoch != expectedEpoch) {
      throw stale;
    }
    if (proof(held)) return held;
    if (held.phase != GameResumePhase.craft &&
        held.phase != GameResumePhase.saving) {
      throw stale;
    }

    // Ordered can queue behind artwork. Recheck the outgoing hold immediately
    // before its sequence is allocated, including after waiting for credit.
    final pending = _pendingCraftReturn;
    final alreadyIssued =
        pending?.requestId == requestId &&
        pending?.connectionEpoch == expectedEpoch;
    Future<ConnectionSessionOutcome>? command;
    if (held.phase == GameResumePhase.craft && !alreadyIssued) {
      _optionalArchiveCapture = null;
      _pendingCraftReturn = held;
      command = session.sendOrdered(
        GameResumeProtocol.orderedOpcode,
        GameResumeProtocol.command(requestId, 5),
        canIssue: () =>
            current() &&
            _latest?.requestId == requestId &&
            _latest?.phase == GameResumePhase.craft,
      );
    }
    // Keep the bounded State reader active during ACK recovery. The board can
    // publish the exit before the checkpoint, or replay old Craft after it.
    Future<GameResumeBoardState?> readExit() async {
      try {
        return await _read(
          session,
          after: held,
          accept: (state) =>
              state.requestId != requestId || state.reason != 0 || proof(state),
        );
      } on TimeoutException {
        return null;
      }
    }

    var awaitingAck = command != null;
    var expiredBeforeAck = false;
    final reading = readExit().then((state) {
      expiredBeforeAck = awaitingAck && state == null;
      return state;
    });
    reading.ignore();
    if (command != null) {
      ConnectionSessionOutcome? outcome;
      try {
        outcome = await command;
      } on ConnectionSessionOrderedCancelled {
        if (identical(_pendingCraftReturn, held)) _pendingCraftReturn = null;
        final latest = _latest;
        if (current() && latest != null && proof(latest)) return latest;
        throw stale;
      } catch (_) {
        // A lost checkpoint leaves the mutation uncertain. Only its
        // independently observed, same-connection mode can resolve it.
        if (!current()) rethrow;
      }
      awaitingAck = false;
      if (outcome != null &&
          outcome.disposition != ConnectionSessionDisposition.applied) {
        if (identical(_pendingCraftReturn, held)) _pendingCraftReturn = null;
        throw GameResumeCommandRefused(requestId, expectedEpoch, outcome.reason);
      }
    }
    if (!current()) throw stale;
    var result = await reading;
    if (!current()) throw stale;
    final latest = _latest;
    if (latest != null && proof(latest)) return latest;
    if (expiredBeforeAck && session.isActivated) {
      // A long Ordered queue can consume the initial read's entire deadline.
      // Give the applied return its own bounded chance to publish.
      result = await readExit();
    }
    if (!current()) throw stale;
    return _latest ?? result ?? held;
  }

  @override
  Future<GameResumeBoardState> confirmReturn(int requestId) =>
      _command(requestId, 6);
  @override
  Future<GameResumeBoardState> suspend(
    int requestId, {
    required int expectedEpoch,
    GameResumePhase? heldPhase,
    bool Function()? stillCurrent,
  }) async {
    final generation = expectedEpoch;
    if (generation != ble.connectionSessionToken) {
      throw StateError('Board connection changed.');
    }
    final session = await _connect();
    final id = ble.connectedId!;
    if (!_current(session, generation)) {
      throw StateError('Board connection changed.');
    }
    GameResumePosition? target;
    if (heldPhase != null) {
      final held = await _read(session);
      if ((heldPhase != GameResumePhase.setup && heldPhase != GameResumePhase.reconcile) ||
          held.requestId != requestId || held.phase != heldPhase) {
        throw GameResumeCommandRefused(
          requestId,
          generation,
          GameResumeCommandRefused.staleReason,
        );
      }
      // The board already holds this exact game. Its game snapshot may be
      // missing after a reconnect, but resuming requires no new archive.
      if (_returnRequestId == requestId) target = returnPosition;
    }
    _optionalArchiveCapture = null;
    if (heldPhase == null) returnPosition = null;
    final result = await _command(
      requestId,
      4,
      expectedEpoch: generation,
      boundSession: session,
      stillCurrent: () =>
          stillCurrent?.call() != false &&
          (heldPhase == null ||
              (_latest?.requestId == requestId && _latest?.phase == heldPhase)),
    );
    if (!_current(session, generation) || ble.connectedId != id) {
      throw StateError('Connection changed.');
    }
    if (result.requestId == requestId &&
        result.phase == GameResumePhase.craft &&
        result.reason == 0) {
      _intentBoard = id;
      _intentRequestId = requestId;
      _returnRequestId = requestId;
      returnPosition = target;
      if (heldPhase == null) {
        final capture = Object();
        _optionalArchiveCapture = capture;
        unawaited(
          _captureOptionalCraftArchive(
            session: session,
            boardId: id,
            generation: generation,
            requestId: requestId,
            capture: capture,
          ),
        );
      }
    }
    return result;
  }

  Future<void> _captureOptionalCraftArchive({
    required ConnectionSession session,
    required String boardId,
    required int generation,
    required int requestId,
    required Object capture,
  }) async {
    try {
      final current = await archiveCurrent(boardId);
      final state = _latest;
      if (!identical(_optionalArchiveCapture, capture) ||
          !_current(session, generation) ||
          ble.connectedId != boardId ||
          _intentBoard != boardId ||
          _intentRequestId != requestId ||
          state?.requestId != requestId ||
          state?.connectionEpoch != generation ||
          state?.phase != GameResumePhase.craft) {
        return;
      }
      returnPosition = GameResumePosition.fromArchive(
        current,
        current.positions.length - 1,
      );
    } catch (_) {
      // Craft holds do not depend on the optional game snapshot.
    } finally {
      if (identical(_optionalArchiveCapture, capture)) {
        _optionalArchiveCapture = null;
      }
    }
  }

  @override
  Future<bool> supportsGuidedCraftClear(int expectedEpoch) async {
    final session = await _connect();
    bool current() => expectedEpoch != 0 && _current(session, expectedEpoch);
    if (!current()) throw StateError('Board connection changed.');
    final cached = _supportsGuidedCraftClear;
    if (cached != null) return cached;
    final outcome = await session.sendOrdered(
      GameResumeProtocol.orderedOpcode,
      GameResumeProtocol.probeGuidedCraftClear(),
      canIssue: current,
    );
    if (!current()) throw StateError('Board connection changed.');
    if (outcome.disposition == ConnectionSessionDisposition.applied) {
      return _supportsGuidedCraftClear = true;
    }
    if (outcome.disposition == ConnectionSessionDisposition.rejected &&
        outcome.reason == 3) {
      return _supportsGuidedCraftClear = false;
    }
    throw StateError('The board has not confirmed guided Craft support.');
  }

  @override
  Future<bool> supportsNewGameAtCurrentPlacement(GameResumeBoardState held) async {
    final session = await _connect();
    bool current() =>
        _current(session, held.connectionEpoch) &&
        _latest?.requestId == held.requestId &&
        _latest?.phase == held.phase;
    if (!current()) throw StateError('Board placement changed.');
    final outcome = await session.sendOrdered(
      GameResumeProtocol.orderedOpcode,
      GameResumeProtocol.command(0, 0, allowOccupied: true),
      canIssue: current,
    );
    if (!current()) throw StateError('Board placement changed.');
    if (outcome.disposition == ConnectionSessionDisposition.applied) return true;
    // This capability probe contains no request ID, so the older board's
    // Malformed reply is unambiguous. Never downgrade a refused op7.
    if (outcome.disposition == ConnectionSessionDisposition.rejected &&
        outcome.reason == 3) {
      return false;
    }
    throw GameResumeCommandRefused(
      held.requestId,
      held.connectionEpoch,
      outcome.reason,
    );
  }

  @override
  Future<GameResumeBoardState> discardHeldGame(
    int requestId, {
    required bool confirmed,
    required int expectedEpoch,
    bool allowOccupied = false,
  }) {
    final phase = _latest?.phase;
    bool stillAtPlacement() =>
        _latest?.requestId == requestId &&
        _latest?.phase == phase &&
        (phase == GameResumePhase.reconcile ||
            (allowOccupied && phase == GameResumePhase.setup));
    return _command(
      requestId,
      7,
      confirmed: confirmed,
      allowOccupied: allowOccupied,
      expectedEpoch: expectedEpoch,
      stillCurrent: confirmed ? stillAtPlacement : null,
    );
  }

  @override
  void dispose() {
    _disposed = true;
    unawaited(_connection?.cancel());
    unawaited(_packets?.cancel());
    unawaited(_states.close());
  }
}
