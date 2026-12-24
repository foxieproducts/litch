// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';

/// One peripheral at a time. The native adapter chooses its peer and performs
/// discovery, subscription and teardown. Logical retirement is synchronous
/// even when a platform operation never completes.
final class BluetoothLink<S extends Object> {
  int _generation = 0;
  int get generation => _generation;
  S? _session;
  S? get session => _session;
  String? _peer;
  String? _openingPeer;
  Future<S?>? _opening;
  Future<S?>? get opening => _opening;
  Future<void>? _disconnecting;
  Future<void>? get disconnecting => _disconnecting;
  Future<void> _writeTail = Future<void>.value();
  final _waiters = <void Function()>{};

  /// Retain even a partially activated session. A failed handshake may
  /// already have changed the peer, so the caller must reconnect to retry.
  bool retain(int generation, String peer, S session) {
    if (generation != _generation ||
        (_openingPeer != null && _openingPeer != peer) ||
        (_peer != null && _peer != peer) ||
        (_session != null && !identical(_session, session))) {
      return false;
    }
    _peer = peer;
    _session = session;
    return true;
  }

  Future<S?> open(
    String peer, {
    required bool Function(S) activated,
    required Future<S?> Function(S?) start,
  }) {
    final current = _session;
    if (_peer != null && _peer != peer) return Future<S?>.value();
    if (current != null && activated(current)) return Future<S?>.value(current);
    final pending = _opening;
    if (pending != null) {
      return _openingPeer == peer ? pending : Future<S?>.value();
    }
    final completion = Completer<S?>();
    final result = completion.future;
    _openingPeer = peer;
    _opening = result;
    void release() {
      if (identical(_opening, result)) {
        _opening = null;
        _openingPeer = null;
      }
    }

    Future<S?>.sync(() => start(current)).then<void>(
      (value) {
        release();
        // A caller may reconnect during an open. Only the session actually
        // retained on the resulting generation is eligible for publication.
        completion.complete(
          _peer == peer && identical(value, _session) ? value : null,
        );
      },
      onError: (Object error, StackTrace stack) {
        release();
        completion.completeError(error, stack);
      },
    );
    return result;
  }

  /// Join all disconnect callers, including reentrant observers. A subsequent
  /// connection can wait for cleanup independently of the retired write lane.
  Future<void> disconnect(Future<void> Function() cleanup) {
    final prior = _disconnecting;
    if (prior != null) return prior;
    final completion = Completer<void>();
    _disconnecting = completion.future;
    Future<void>.sync(cleanup).then<void>(
      (_) {
        _disconnecting = null;
        completion.complete();
      },
      onError: (Object error, StackTrace stack) {
        _disconnecting = null;
        completion.completeError(error, stack);
      },
    );
    return completion.future;
  }

  void Function() onRetire(void Function() cancel) {
    _waiters.add(cancel);
    return () => _waiters.remove(cancel);
  }

  Future<T> untilRetired<T>(Future<T> operation) {
    final result = Completer<T>();
    final remove = onRetire(() {
      if (!result.isCompleted) result.completeError(_retired());
    });
    operation.then<void>(
      (value) {
        remove();
        if (!result.isCompleted) result.complete(value);
      },
      onError: (Object error, StackTrace stack) {
        remove();
        if (!result.isCompleted) result.completeError(error, stack);
      },
    );
    return result.future;
  }

  /// A failed write must not poison the next admission. Queued writes check
  /// their generation again immediately before calling the native adapter.
  Future<void> serializeWrite(Future<void> Function() write) {
    final issued = _generation;
    final result = _writeTail.then((_) {
      if (issued != _generation) throw _retired();
      return write();
    });
    _writeTail = result.catchError((Object _, StackTrace _) {});
    return result;
  }

  S? retire() {
    final prior = _session;
    _session = null;
    _peer = null;
    _opening = null;
    _openingPeer = null;
    ++_generation;
    _writeTail = Future<void>.value();
    final waiting = _waiters.toList();
    _waiters.clear();
    for (final cancel in waiting) {
      cancel();
    }
    return prior;
  }

  StateError _retired() => StateError('BLE connection generation changed.');
}
