import 'dart:async';
import 'dart:math';

import 'package:flutter/foundation.dart';

import '../models/game_resume_position.dart';

enum GameResumePhase {
  disconnected,
  unavailable,
  unknown,
  idle,
  prepared,
  setup,
  committed,
  cancelled,
  failed,
  reconcile,
  craft,
  saving,
}

class GameResumeBoardState {
  const GameResumeBoardState({
    required this.phase,
    this.requestId = 0,
    this.reason = 0,
    this.occupancyMatches = false,
    this.automaticPlacement = false,
    this.suspended = false,
    this.connectionEpoch = 0,
    this.revision = 0,
  });
  final GameResumePhase phase;
  final int requestId;
  final int reason;
  final bool occupancyMatches;
  final bool automaticPlacement;
  final bool suspended;
  // Transport-local epoch and reliable State sequence; zero supports local
  // states/test adapters. Sequence comparison handles the nonzero uint32 wrap.
  final int connectionEpoch;
  final int revision;
  bool isOlderThan(GameResumeBoardState other) {
    if (connectionEpoch != other.connectionEpoch) {
      return connectionEpoch < other.connectionEpoch;
    }
    if (revision == 0 || other.revision == 0 || revision == other.revision) {
      return false;
    }
    final delta = (other.revision - revision) & 0xffffffff;
    return delta > 0 && delta < 0x80000000;
  }

  bool get pending =>
      phase == GameResumePhase.prepared || phase == GameResumePhase.setup;

  /// The caller supplies the hold witnessed during this Craft visit. A cold
  /// terminal receipt can outlive its game and cannot identify a later editor.
  bool confirmsCraftExit({required int requestId, required int epoch}) =>
      requestId != 0 &&
      epoch != 0 &&
      this.requestId == requestId &&
      connectionEpoch == epoch &&
      !suspended &&
      reason == 0 &&
      (phase == GameResumePhase.reconcile ||
          phase == GameResumePhase.setup ||
          phase == GameResumePhase.idle ||
          phase == GameResumePhase.committed);
}

/// The active Ordered stream explicitly rejected or cancelled this command.
/// A missing reply remains uncertain and is handled separately.
final class GameResumeCommandRefused implements Exception {
  const GameResumeCommandRefused(
    this.requestId,
    this.connectionEpoch,
    this.reason,
  );

  // guided_resume::Reason::Stale on the board.
  static const int staleReason = 3;
  final int requestId;
  final int connectionEpoch;
  final int reason;
}

abstract interface class GameResumeTransport {
  Stream<GameResumeBoardState> get states;
  GameResumePosition? get returnPosition;
  Future<GameResumeBoardState> refresh();
  Future<bool> supportsGuidedCraftClear(int expectedEpoch);
  Future<GameResumeBoardState> prepare(
    GameResumePosition position,
    int requestId,
  );
  Future<GameResumeBoardState> begin(int requestId, {bool automatic = false});
  Future<GameResumeBoardState> commit(int requestId);
  Future<GameResumeBoardState> cancel(int requestId);
  Future<GameResumeBoardState> suspend(
    int requestId, {
    required int expectedEpoch,
    GameResumePhase? heldPhase,
    bool Function()? stillCurrent,
  });
  Future<bool> supportsNewGameAtCurrentPlacement(GameResumeBoardState held);
  Future<GameResumeBoardState> discardHeldGame(
    int requestId, {
    required bool confirmed,
    required int expectedEpoch,
    bool allowOccupied = false,
  });
  Future<GameResumeBoardState> returnFromCraft(
    int requestId, {
    required int expectedEpoch,
    required bool Function() stillCurrent,
  });
  Future<GameResumeBoardState> confirmReturn(int requestId);
  void dispose();
}

/// App-owned intent survives routes and Craft visits. The board alone owns
/// completion. Reconnect/status refresh never repeats a mutating operation.
class GameResumeController extends ChangeNotifier {
  GameResumeController(this.transport, {int Function()? nextRequestId})
    : _nextRequestId =
          nextRequestId ?? (() => Random.secure().nextInt(0x7ffffffe) + 1) {
    _subscription = transport.states.listen(_observe);
  }

  final GameResumeTransport transport;
  final int Function() _nextRequestId;
  late final StreamSubscription<GameResumeBoardState> _subscription;
  GameResumeBoardState state = const GameResumeBoardState(
    phase: GameResumePhase.unknown,
  );
  GameResumePosition? position;
  int? requestId;
  bool busy = false;
  Completer<void>? _inFlight;
  bool _disposed = false;
  int? _confirmingReturnId;
  int? _requestEpoch;
  int? _completedIntentEpoch;
  int _operation = 0;
  bool _inFlightStatusRead = false;
  GameResumeBoardState? _pendingHeldDiscard;

  bool get ownsState => requestId != null && requestId == state.requestId;
  bool get hasPendingIntent =>
      (state.requestId != 0 &&
          (state.pending ||
              state.phase == GameResumePhase.reconcile ||
              state.phase == GameResumePhase.craft ||
              state.phase == GameResumePhase.saving)) ||
      (position != null &&
          !(ownsState &&
              (state.phase == GameResumePhase.committed ||
                  state.phase == GameResumePhase.cancelled)));
  GameResumePosition? get displayedPosition =>
      state.phase == GameResumePhase.reconcile
      ? transport.returnPosition
      : position ?? transport.returnPosition;
  bool get canConfirmReturn =>
      !busy &&
      state.phase == GameResumePhase.reconcile &&
      state.requestId != 0 &&
      state.occupancyMatches &&
      !state.suspended;

  bool get canCommit =>
      !busy &&
      ownsState &&
      state.phase == GameResumePhase.setup &&
      state.occupancyMatches &&
      !state.suspended;

  void _observe(GameResumeBoardState value) {
    if (_disposed || value.isOlderThan(state)) return;
    final pending = _pendingHeldDiscard;
    if (pending != null &&
        (value.connectionEpoch != pending.connectionEpoch ||
            value.phase == GameResumePhase.disconnected ||
            (value.phase != GameResumePhase.unknown &&
                value.requestId != pending.requestId))) {
      _pendingHeldDiscard = null;
    }
    final bool retireCompletedIntent =
        requestId != null &&
        _completedIntentEpoch != null &&
        value.connectionEpoch > _completedIntentEpoch!;
    if (retireCompletedIntent) {
      _confirmingReturnId = null;
      _clearLocalIntent();
    }
    if (value.phase == GameResumePhase.committed &&
        value.reason == 0 &&
        requestId != null &&
        value.requestId == requestId &&
        (_requestEpoch == null || value.connectionEpoch >= _requestEpoch!)) {
      _completedIntentEpoch = value.connectionEpoch;
    }
    state = value;
    if (value.reason == 0 &&
        value.phase == GameResumePhase.idle &&
        (value.requestId == requestId ||
            value.requestId == _confirmingReturnId)) {
      // The player can finish the same piece check on the board while Play is away.
      _confirmingReturnId = null;
      _clearLocalIntent();
    }
    notifyListeners();
  }

  void _clearLocalIntent() {
    position = null;
    requestId = null;
    _requestEpoch = null;
    _completedIntentEpoch = null;
  }

  Future<void> _perform(
    Future<GameResumeBoardState> Function() action, {
    bool statusRead = false,
  }) async {
    if (busy || _disposed) return;
    final operation = ++_operation;
    final startingEpoch = state.connectionEpoch;
    final settled = Completer<void>();
    _inFlight = settled;
    _inFlightStatusRead = statusRead;
    busy = true;
    notifyListeners();
    try {
      final result = await action();
      if (!_disposed && operation == _operation) _observe(result);
    } on GameResumeCommandRefused catch (refusal) {
      if (!_disposed &&
          operation == _operation &&
          state.connectionEpoch == refusal.connectionEpoch &&
          state.requestId == refusal.requestId) {
        // The command acknowledgement has its own reason; the board may keep
        // publishing the existing held phase unchanged (notably older boards).
        _observe(
          GameResumeBoardState(
            phase: state.phase,
            requestId: state.requestId,
            reason: refusal.reason,
            occupancyMatches: state.occupancyMatches,
            automaticPlacement: state.automaticPlacement,
            suspended: state.suspended,
            connectionEpoch: state.connectionEpoch,
            revision: state.revision,
          ),
        );
      }
    } catch (_) {
      if (!_disposed &&
          operation == _operation &&
          state.connectionEpoch == startingEpoch &&
          state.phase != GameResumePhase.disconnected) {
        state = GameResumeBoardState(
          phase: GameResumePhase.unknown,
          connectionEpoch: state.connectionEpoch,
        );
      }
    } finally {
      if (identical(_inFlight, settled)) {
        _inFlight = null;
        _inFlightStatusRead = false;
        if (!_disposed && operation == _operation) {
          busy = false;
          notifyListeners();
        }
        if (!settled.isCompleted) settled.complete();
      }
    }
  }

  /// Waits for the actual in-flight board operation without starting another.
  Future<void> waitUntilIdle() => _inFlight?.future ?? Future<void>.value();

  Future<void> refresh() => _perform(transport.refresh, statusRead: true);

  Future<void> prepare(GameResumePosition target, {bool automatic = false}) async {
    if (busy ||
        (automatic && !state.automaticPlacement) ||
        hasPendingIntent ||
        (state.phase != GameResumePhase.idle &&
            state.phase != GameResumePhase.committed &&
            state.phase != GameResumePhase.cancelled) ||
        state.pending ||
        state.phase == GameResumePhase.disconnected ||
        state.phase == GameResumePhase.unavailable ||
        state.phase == GameResumePhase.unknown) {
      return;
    }
    position = target;
    requestId = _nextRequestId();
    _requestEpoch = state.connectionEpoch;
    _completedIntentEpoch = null;
    await _perform(() async {
      final prepared = await transport.prepare(target, requestId!);
      // A stale/foreign status can never authorize the next lifecycle action.
      if (prepared.requestId != requestId ||
          prepared.phase != GameResumePhase.prepared ||
          prepared.reason != 0) {
        return prepared;
      }
      return transport.begin(requestId!, automatic: automatic);
    });
    if ((state.phase == GameResumePhase.idle ||
            state.phase == GameResumePhase.failed) &&
        state.requestId == requestId &&
        state.reason != 0) {
      // A correlated non-mutating refusal releases only local intent. Another
      // preparation still requires a new explicit user action and fresh CAS.
      _clearLocalIntent();
      notifyListeners();
    }
  }

  Future<void> beginPrepared({bool automatic = false}) async {
    if (!ownsState ||
        (automatic && !state.automaticPlacement) ||
        state.phase != GameResumePhase.prepared ||
        state.suspended) {
      return;
    }
    await _perform(() => transport.begin(requestId!, automatic: automatic));
  }

  Future<void> commit({required bool identitiesConfirmed}) async {
    if (!identitiesConfirmed || !canCommit) return;
    await _perform(() => transport.commit(requestId!));
  }

  bool get canCancel =>
      !busy &&
      (state.pending ||
          (state.phase == GameResumePhase.idle && requestId != null));

  bool get hasPendingHeldDiscard => _pendingHeldDiscard != null;
  GameResumeBoardState? get pendingHeldDiscard => _pendingHeldDiscard;

  Future<void> cancel() async {
    if (!canCancel) return;
    final retiring = state.pending ? state.requestId : requestId!;
    await _perform(() => transport.cancel(retiring));
    if (state.phase == GameResumePhase.idle) {
      _clearLocalIntent();
      notifyListeners();
    }
  }

  bool get canSuspendToCraft =>
      !busy &&
      !hasPendingHeldDiscard &&
      switch (state.phase) {
        GameResumePhase.idle || GameResumePhase.committed => state.reason == 0,
        GameResumePhase.setup =>
          state.requestId != 0 && ownsState && state.reason == 0,
        GameResumePhase.reconcile =>
          state.requestId != 0 && state.connectionEpoch != 0,
        _ => false,
      };

  Future<bool> suspendToCraft({
    GameResumeBoardState? held,
    GameResumeBoardState? expectedState,
    bool Function()? stillCurrent,
  }) async {
    final expectedAdmission = expectedState ?? state;
    if (busy) {
      if (!_inFlightStatusRead) return false;
      final inFlight = _inFlight;
      if (inFlight == null) return false;
      await inFlight.future;
    }
    bool sameAdmissionState(GameResumeBoardState actual) =>
        actual.phase == expectedAdmission.phase &&
        actual.requestId == expectedAdmission.requestId &&
        actual.reason == expectedAdmission.reason &&
        actual.connectionEpoch == expectedAdmission.connectionEpoch;
    if (_disposed || busy || hasPendingHeldDiscard ||
        stillCurrent?.call() == false || !sameAdmissionState(state)) {
      return false;
    }
    final staged = held != null &&
        held.phase == GameResumePhase.setup &&
        state.reason == 0 &&
        _sameHeldRequest(state, held);
    if ((!canSuspendToCraft && !staged) || stillCurrent?.call() == false) {
      return false;
    }
    if (held != null || state.phase == GameResumePhase.reconcile) {
      final expected = held ?? state;
      if (!_sameHeldRequest(state, expected)) return false;
      final observedEpoch = expected.connectionEpoch;
      // An older board can clear the read-only discard rejection on the next
      // status read. An explicit Continue still owns the same held request.
      final canClearReason =
          expectedState == null && expected.phase == GameResumePhase.reconcile;
      var granted = false;
      await _perform(() async {
        final current = await transport.refresh();
        if (stillCurrent?.call() == false ||
            !_sameHeldRequest(current, expected) ||
            !_sameHeldRequest(state, expected)) {
          return current;
        }
        final suspended = await transport.suspend(
          expected.requestId,
          expectedEpoch: observedEpoch,
          heldPhase: expected.phase,
          stillCurrent: () =>
              stillCurrent?.call() != false &&
              _sameHeldRequest(state, expected) &&
              (state.reason == expectedAdmission.reason ||
                  (canClearReason && state.reason == 0)),
        );
        granted =
            suspended.phase == GameResumePhase.craft &&
            suspended.reason == 0 &&
            suspended.requestId == expected.requestId &&
            suspended.connectionEpoch == observedEpoch;
        return suspended;
      });
      if (granted &&
          !_disposed &&
          state.phase == GameResumePhase.craft &&
          state.reason == 0 &&
          state.requestId == expected.requestId &&
          state.connectionEpoch == observedEpoch) {
        // A cold app may borrow the board's staged Setup for artwork. Only
        // the original prepare/approval can confer local Commit authority.
        if (expected.phase == GameResumePhase.reconcile) {
          requestId = expected.requestId;
          _requestEpoch = observedEpoch;
          _completedIntentEpoch = null;
          position ??= transport.returnPosition;
        }
        notifyListeners();
        return true;
      }
      return false;
    }
    if (state.phase != GameResumePhase.idle &&
        state.phase != GameResumePhase.setup &&
        state.phase != GameResumePhase.committed) {
      return false;
    }
    final id = state.pending ? state.requestId : _nextRequestId();
    final epoch = state.connectionEpoch;
    var granted = false;
    bool admissionStillCurrent() =>
        stillCurrent?.call() != false && sameAdmissionState(state);
    await _perform(() async {
      final result = await transport.suspend(
        id,
        expectedEpoch: epoch,
        stillCurrent: admissionStillCurrent,
      );
      granted =
          result.phase == GameResumePhase.craft &&
          result.reason == 0 &&
          result.requestId == id &&
          result.connectionEpoch == epoch;
      return result;
    });
    if (!granted ||
        _disposed ||
        state.phase != GameResumePhase.craft ||
        state.reason != 0 ||
        state.requestId != id ||
        state.connectionEpoch != epoch) {
      return false;
    }
    requestId = id;
    _requestEpoch = epoch;
    _completedIntentEpoch = null;
    notifyListeners();
    return true;
  }

  bool _matchesHeldReconcile(
    GameResumeBoardState actual,
    GameResumeBoardState expected,
  ) =>
      expected.phase == GameResumePhase.reconcile &&
      expected.requestId != 0 &&
      expected.connectionEpoch != 0 &&
      actual.phase == GameResumePhase.reconcile &&
      actual.requestId == expected.requestId &&
      actual.connectionEpoch == expected.connectionEpoch;

  /// Proves this exact held request is discardable on the current connection.
  /// The firmware check is read-only and also acts as an old-firmware gate.
  Future<bool> canDiscardHeldGame(GameResumeBoardState held) async {
    if (busy ||
        _pendingHeldDiscard != null ||
        !_matchesHeldReconcile(state, held)) {
      return false;
    }
    var allowed = false;
    await _perform(() async {
      final current = await transport.refresh();
      if (!_matchesHeldReconcile(current, held) ||
          !_matchesHeldReconcile(state, held)) {
        return current;
      }
      final checked = await transport.discardHeldGame(
        held.requestId,
        confirmed: false,
        expectedEpoch: held.connectionEpoch,
      );
      allowed =
          checked.reason == 0 &&
          _matchesHeldReconcile(checked, held) &&
          _matchesHeldReconcile(state, held);
      return checked;
    });
    return allowed && !_disposed && _matchesHeldReconcile(state, held);
  }

  /// Performs one explicitly confirmed discard of the exact verified hold.
  /// The caller still needs a fresh Home proof before entering Craft.
  Future<bool> discardHeldGame(
    GameResumeBoardState held, {
    required bool confirmed,
    bool allowOccupied = false,
  }) async {
    final pending = _pendingHeldDiscard;
    if (pending != null) {
      if (!_sameHeldRequest(pending, held)) return false;
      return reconcilePendingHeldDiscard(held);
    }
    if (!confirmed || busy || !_sameHeldRequest(state, held) ||
        (!allowOccupied && held.phase != GameResumePhase.reconcile)) {
      return false;
    }
    var discarded = false;
    await _perform(() async {
      final current = await transport.refresh();
      if (!_sameHeldRequest(current, held) ||
          (!allowOccupied && current.reason != 0) ||
          !_sameHeldRequest(state, held)) {
        return current;
      }
      final useOccupied = allowOccupied &&
          await transport.supportsNewGameAtCurrentPlacement(held);
      if (!_sameHeldRequest(state, held) ||
          (!useOccupied && held.phase != GameResumePhase.reconcile)) {
        return state;
      }
      final checked = await transport.discardHeldGame(
        held.requestId,
        confirmed: false,
        expectedEpoch: held.connectionEpoch,
        allowOccupied: useOccupied,
      );
      // A read-only op7 is acknowledged separately from the retained State.
      // After a failed Hall rescan that State can still carry the last attempt's
      // Mismatch. An explicit New game relies on the new preflight outcome.
      if ((!allowOccupied && checked.reason != 0) ||
          !_sameHeldRequest(checked, held) ||
          !_sameHeldRequest(state, held)) {
        return checked;
      }
      _pendingHeldDiscard = held;
      final GameResumeBoardState completed;
      try {
        completed = await transport.discardHeldGame(
          held.requestId,
          confirmed: true,
          expectedEpoch: held.connectionEpoch,
          allowOccupied: useOccupied,
        );
      } on GameResumeCommandRefused {
        _pendingHeldDiscard = null;
        rethrow;
      }
      if (!_isCompletedHeldDiscard(completed, held) ||
          state.connectionEpoch != held.connectionEpoch) {
        if (_sameHeldRequest(completed, held) && completed.reason != 0) {
          _pendingHeldDiscard = null;
        }
        return completed;
      }
      final receipt = await _checkPendingHeldDiscard(held);
      discarded =
          _isCompletedHeldDiscard(receipt, held) &&
          state.connectionEpoch == held.connectionEpoch;
      return receipt;
    });
    return _finishHeldDiscard(held, discarded);
  }

  /// Resolves a possibly lost discard response using only the op7 check form.
  /// It never resends the confirmed mutation and is bound to the same epoch.
  Future<bool> reconcilePendingHeldDiscard(GameResumeBoardState held) async {
    final pending = _pendingHeldDiscard;
    if (busy ||
        pending == null ||
        !_sameHeldRequest(pending, held) ||
        state.connectionEpoch != held.connectionEpoch) {
      return false;
    }
    var discarded = false;
    await _perform(() async {
      final receipt = await _checkPendingHeldDiscard(held);
      discarded =
          _isCompletedHeldDiscard(receipt, held) &&
          state.connectionEpoch == held.connectionEpoch;
      return receipt;
    });
    return _finishHeldDiscard(held, discarded);
  }

  bool _finishHeldDiscard(GameResumeBoardState held, bool proven) {
    if (!proven ||
        _disposed ||
        _pendingHeldDiscard == null ||
        !_isCompletedHeldDiscard(state, held)) {
      return false;
    }
    _pendingHeldDiscard = null;
    _clearLocalIntent();
    _confirmingReturnId = null;
    notifyListeners();
    return true;
  }

  Future<GameResumeBoardState> _checkPendingHeldDiscard(
    GameResumeBoardState held,
  ) async {
    try {
      final receipt = await transport.discardHeldGame(
        held.requestId,
        confirmed: false,
        expectedEpoch: held.connectionEpoch,
        allowOccupied: held.phase == GameResumePhase.setup,
      );
      // The read-only check is serialized after confirmation. Reconcile now
      // means the requested replacement did not commit. Saving remains pending.
      if (_sameHeldRequest(receipt, held)) {
        _pendingHeldDiscard = null;
      }
      return receipt;
    } on GameResumeCommandRefused catch (refusal) {
      if (state.phase != GameResumePhase.saving ||
          refusal.reason == GameResumeCommandRefused.staleReason) {
        _pendingHeldDiscard = null;
      }
      rethrow;
    }
  }

  bool _sameHeldRequest(
    GameResumeBoardState left,
    GameResumeBoardState right,
  ) =>
      (left.phase == GameResumePhase.reconcile ||
          left.phase == GameResumePhase.setup) &&
      left.phase == right.phase &&
      left.requestId != 0 &&
      left.requestId == right.requestId &&
      left.connectionEpoch != 0 &&
      left.connectionEpoch == right.connectionEpoch;

  bool _isCompletedHeldDiscard(
    GameResumeBoardState actual,
    GameResumeBoardState expected,
  ) =>
      actual.phase == GameResumePhase.idle &&
      actual.reason == 0 &&
      actual.requestId == expected.requestId &&
      actual.connectionEpoch == expected.connectionEpoch;

  Future<bool> returnFromCraft({
    GameResumeBoardState? held,
    bool Function()? stillCurrent,
  }) async {
    final departing = held ?? state;
    final id = departing.requestId;
    final epoch = departing.connectionEpoch;
    if (id == 0 ||
        epoch == 0 ||
        (departing.phase != GameResumePhase.craft &&
            departing.phase != GameResumePhase.setup &&
            departing.phase != GameResumePhase.reconcile)) {
      return false;
    }
    bool current() =>
        !_disposed &&
        state.requestId == id &&
        state.connectionEpoch == epoch &&
        (stillCurrent == null || stillCurrent());
    while (busy && !_disposed) {
      await waitUntilIdle();
    }
    if (!current()) return false;
    if (state.confirmsCraftExit(requestId: id, epoch: epoch)) return true;
    if (state.phase != GameResumePhase.craft &&
        state.phase != GameResumePhase.saving) {
      return false;
    }
    var confirmed = false;
    await _perform(() async {
      final result = await transport.returnFromCraft(
        id,
        expectedEpoch: epoch,
        stillCurrent: current,
      );
      confirmed = result.confirmsCraftExit(requestId: id, epoch: epoch);
      return result;
    });
    return confirmed &&
        current() &&
        state.confirmsCraftExit(requestId: id, epoch: epoch);
  }

  Future<void> confirmReturn({required bool identitiesConfirmed}) async {
    if (!identitiesConfirmed || !canConfirmReturn) return;
    final id = state.requestId;
    _confirmingReturnId = id;
    await _perform(() => transport.confirmReturn(id));
  }

  @override
  void dispose() {
    _disposed = true;
    ++_operation;
    busy = false;
    final inFlight = _inFlight;
    _inFlight = null;
    if (inFlight != null && !inFlight.isCompleted) inFlight.complete();
    unawaited(_subscription.cancel());
    transport.dispose();
    super.dispose();
  }
}
