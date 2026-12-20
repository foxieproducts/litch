import 'dart:async';

import 'package:litch_mobile/src/controllers/game_resume_controller.dart';
import 'package:litch_mobile/src/models/game_resume_position.dart';

class FakeGameResumeTransport implements GameResumeTransport {
  final changes = StreamController<GameResumeBoardState>.broadcast(sync: true);
  final calls = <String>[];
  GameResumeBoardState current = const GameResumeBoardState(
    phase: GameResumePhase.idle,
  );
  bool failCommit = false;
  bool guidedCraftClearSupported = true;
  @override
  Future<bool> supportsGuidedCraftClear(int expectedEpoch) async =>
      guidedCraftClearSupported;
  bool returnSaving = false;
  GameResumePhase craftReturnPhase = GameResumePhase.setup;
  bool rejectHeldDiscardCheck = false;
  bool loseHeldDiscardReply = false;
  Completer<GameResumeBoardState>? refreshResult;
  int? wrongPreparedId;
  GameResumePosition? preparedPosition;
  @override
  GameResumePosition? returnPosition;
  @override
  Stream<GameResumeBoardState> get states => changes.stream;
  void emit(GameResumeBoardState value) {
    current = value;
    changes.add(value);
  }

  @override
  Future<GameResumeBoardState> refresh() async {
    calls.add('refresh');
    return refreshResult?.future ?? current;
  }

  @override
  Future<GameResumeBoardState> prepare(
    GameResumePosition position,
    int requestId,
  ) async {
    calls.add('prepare:$requestId');
    preparedPosition = position;
    return current = GameResumeBoardState(
      phase: GameResumePhase.prepared,
      automaticPlacement: current.automaticPlacement,
      requestId: wrongPreparedId ?? requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> begin(int requestId, {bool automatic = false}) async {
    calls.add(automatic ? 'beginAuto:$requestId' : 'begin:$requestId');
    return current = GameResumeBoardState(
      phase: GameResumePhase.setup,
      automaticPlacement: automatic,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> commit(int requestId) async {
    calls.add('commit:$requestId');
    if (failCommit) throw StateError('connection lost after send');
    return current = GameResumeBoardState(
      phase: GameResumePhase.saving,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> cancel(int requestId) async {
    calls.add('cancel:$requestId');
    return current = GameResumeBoardState(
      phase: GameResumePhase.reconcile,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> suspend(
    int requestId, {
    required int expectedEpoch,
    GameResumePhase? heldPhase,
    bool Function()? stillCurrent,
  }) async {
    if (stillCurrent?.call() == false) return current;
    calls.add('suspend:$requestId');
    return current = GameResumeBoardState(
      phase: GameResumePhase.craft,
      requestId: requestId,
      suspended: true,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<bool> supportsNewGameAtCurrentPlacement(GameResumeBoardState held) async => true;

  @override
  Future<GameResumeBoardState> discardHeldGame(
    int requestId, {
    required bool confirmed,
    required int expectedEpoch,
    bool allowOccupied = false,
  }) async {
    final flags = (confirmed ? 1 : 0) | (allowOccupied ? 2 : 0);
    calls.add('discard:$requestId:$flags');
    if (!confirmed) {
      if (rejectHeldDiscardCheck) {
        return current = GameResumeBoardState(
          phase: GameResumePhase.reconcile,
          requestId: requestId,
          reason: 3,
          connectionEpoch: current.connectionEpoch,
        );
      }
      return current;
    }
    if (loseHeldDiscardReply) {
      current = GameResumeBoardState(
        phase: GameResumePhase.saving,
        requestId: requestId,
        connectionEpoch: current.connectionEpoch,
      );
      throw StateError('discard response lost after send');
    }
    return current = GameResumeBoardState(
      phase: GameResumePhase.idle,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> returnFromCraft(
    int requestId, {
    required int expectedEpoch,
    required bool Function() stillCurrent,
  }) async {
    calls.add('return:$requestId');
    return current = GameResumeBoardState(
      phase: craftReturnPhase,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  Future<GameResumeBoardState> confirmReturn(int requestId) async {
    calls.add('confirmReturn:$requestId');
    return current = GameResumeBoardState(
      phase: returnSaving ? GameResumePhase.saving : GameResumePhase.idle,
      requestId: requestId,
      connectionEpoch: current.connectionEpoch,
    );
  }

  @override
  void dispose() {
    unawaited(changes.close());
  }
}
