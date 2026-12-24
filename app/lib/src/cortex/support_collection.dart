// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';
import 'dart:typed_data';

import 'connection_session.dart';
import 'object_framing.dart';

enum SupportQueryOutcome {
  available,
  ownerNotReady,
  unavailable,
  timedOut,
  notAttemptedDeadline,
  sessionChanged,
  busy,
  canceled,
}

class SupportQueryResult<T> {
  const SupportQueryResult({required this.outcome, this.value});

  final SupportQueryOutcome outcome;
  final T? value;
}

/// Cancellation and outstanding SDK work for one support collection only.
/// A returned partial report does not mean its uncancelable native call ended.
class SupportCollectionScope {
  SupportCollectionScope({
    required this.isCurrent,
    required Duration timeout,
    Future<void>? cancelled,
  }) {
    _timer = Timer(timeout, () => stop(SupportQueryOutcome.timedOut));
    cancelled?.then(
      (_) => stop(SupportQueryOutcome.canceled),
      onError: (Object _) => stop(SupportQueryOutcome.canceled),
    );
  }

  final bool Function() isCurrent;
  final Completer<void> _stopped = Completer<void>();
  Timer? _timer;
  SupportQueryOutcome? _reason;
  int _nativePending = 0;
  Completer<void>? _nativeDrained;

  Future<void> get stopped => _stopped.future;
  SupportQueryOutcome? get reason {
    if (!isCurrent()) stop(SupportQueryOutcome.sessionChanged);
    return _reason;
  }

  Future<void> get nativeDrained =>
      _nativeDrained?.future ?? Future<void>.value();

  void stop(SupportQueryOutcome reason) {
    if (_reason != null) return;
    _reason = reason;
    _timer?.cancel();
    _stopped.complete();
  }

  void check() {
    final SupportQueryOutcome? stoppedReason = reason;
    if (stoppedReason != null) throw SupportCollectionStopped(stoppedReason);
  }

  Future<T> wait<T>(Future<T> pending) {
    // Register both continuations even if already stopped, consuming late SDK
    // errors without allowing them to restart the collection.
    final Future<T> stoppedResult = stopped.then<T>((_) {
      throw SupportCollectionStopped(_reason!);
    });
    reason;
    return Future.any(<Future<T>>[stoppedResult, pending]);
  }

  Future<T> native<T>(Future<T> Function() issue) {
    check();
    if (_nativePending++ == 0) _nativeDrained = Completer<void>();
    final Future<T> pending = Future<T>.sync(issue).whenComplete(() {
      if (--_nativePending == 0) _nativeDrained!.complete();
    });
    return wait(pending);
  }

  Future<SupportQueryResult<T>> read<T>(Future<T> Function() query) async {
    final reason = this.reason;
    if (reason != null) {
      return SupportQueryResult(
        outcome: reason == SupportQueryOutcome.timedOut
            ? SupportQueryOutcome.notAttemptedDeadline
            : reason,
      );
    }
    try {
      await wait(nativeDrained);
      check();
      final value = await wait(query());
      check();
      return SupportQueryResult(
        outcome: SupportQueryOutcome.available,
        value: value,
      );
    } on SupportCollectionStopped catch (stopped) {
      return SupportQueryResult(outcome: stopped.outcome);
    } catch (_) {
      return const SupportQueryResult(outcome: SupportQueryOutcome.unavailable);
    }
  }

  void finish() {
    _timer?.cancel();
    stop(SupportQueryOutcome.canceled);
  }
}

class SupportCollectionStopped implements Exception {
  const SupportCollectionStopped(this.outcome);
  final SupportQueryOutcome outcome;
}

/// One active collection per transport. A timeout may return a partial report
/// while an issued SDK operation still owns the link.
final class SupportCollector {
  SupportCollectionScope? _active;
  bool get busy => _active != null;

  SupportCollectionScope? begin({
    required bool Function() isCurrent,
    required Duration timeout,
    Future<void>? cancelled,
  }) {
    if (busy || !isCurrent()) return null;
    return _active = SupportCollectionScope(
      isCurrent: isCurrent,
      timeout: timeout,
      cancelled: cancelled,
    );
  }

  void stop(SupportQueryOutcome reason) => _active?.stop(reason);

  void finish(SupportCollectionScope scope) {
    if (!identical(_active, scope)) return;
    scope.finish();
    unawaited(
      scope.nativeDrained.then((_) {
        if (identical(_active, scope)) _active = null;
      }),
    );
  }
}

enum SupportSection { publicHealth, history, incident }

typedef SupportResponse = ({int request, Uint8List bytes});

/// A bounded, read-only exchange over the existing v4 Object lane.
/// Product access is checked before issue and again at delivery.
final class SupportReader {
  SupportReader({
    required this.publicOpcode,
    required this.privateOpcode,
    this.maximumBytes = 500,
  }) {
    if (publicOpcode == privateOpcode ||
        publicOpcode < 1 ||
        publicOpcode > 255 ||
        privateOpcode < 1 ||
        privateOpcode > 255 ||
        maximumBytes < 8 ||
        maximumBytes > 65535) {
      throw ArgumentError('Invalid support profile');
    }
  }
  final int publicOpcode, privateOpcode, maximumBytes;
  int _counter = 0;

  Future<SupportResponse> read({
    required CortexConnectionSession session,
    required SupportSection section,
    required SupportCollectionScope scope,
    required bool Function() isActive,
    required bool Function() privateAllowed,
    bool includeCrash = false,
  }) async {
    final publicOnly = section == SupportSection.publicHealth;
    final kind = section == SupportSection.incident ? 1 : 0;
    if (includeCrash && section != SupportSection.incident) {
      throw ArgumentError('Only an incident can include crash evidence');
    }
    void checkAccess() {
      scope.check();
      if (!isActive() ||
          !session.isActivated ||
          (!publicOnly && !privateAllowed())) {
        throw StateError('Support session unavailable');
      }
    }

    checkAccess();
    _counter = (_counter + 1) & 0xffffffff;
    if (_counter == 0) _counter = 1;
    // Reserve the high byte for explicit crash opt-in even after wrap.
    if (!includeCrash && _counter >> 24 == 0xd1) {
      _counter = 0xd2000000;
    }
    if (includeCrash && _counter & 0xffffff == 0) ++_counter;
    final request = includeCrash
        ? 0xd1000000 | (_counter & 0xffffff)
        : _counter;
    final opcode = publicOnly ? publicOpcode : privateOpcode;
    final assembler = ObjectAssembler(
      minimumBytes: 8,
      maximumBytes: maximumBytes,
    );
    final response = Completer<Uint8List>();
    final subscription = session.objectReceipts.listen(
      (packet) {
        if (response.isCompleted ||
            scope.reason != null ||
            packet.code != opcode ||
            !isActive()) {
          return;
        }
        try {
          final bytes = assembler.accept(packet.body);
          if (bytes == null) return;
          if (bytes.length > maximumBytes || bytes[0] != (publicOnly ? 2 : 1)) {
            throw const FormatException('Invalid support object');
          }
          final at = publicOnly ? 82 : 2;
          if (bytes.length < at + 4) {
            throw const FormatException('Invalid support object');
          }
          if (ByteData.sublistView(bytes).getUint32(at, Endian.little) !=
              request) {
            return;
          }
          if (!publicOnly && bytes[1] != kind) {
            throw const FormatException('Invalid support kind');
          }
          response.complete(bytes);
        } catch (_) {
          if (!response.isCompleted) {
            response.completeError(
              const FormatException('Malformed support response'),
            );
          }
        }
      },
      onError: (Object error) {
        if (!response.isCompleted) response.completeError(error);
      },
      onDone: () {
        if (!response.isCompleted) {
          response.completeError(StateError('Support session ended'));
        }
      },
    );
    // Consume a response error even while an uncancelable native send is held.
    final result = scope.wait(response.future);
    result.ignore();
    try {
      final body = Uint8List(6);
      body[0] = 1;
      body[1] = kind;
      ByteData.sublistView(body).setUint32(2, request, Endian.little);
      checkAccess();
      await scope.native(
        () => session.sendObjectBatch([
          (opcode: opcode, body: body),
        ], priority: ConnectionSessionObjectPriority.bulk),
      );
      final bytes = await result;
      checkAccess();
      return (request: request, bytes: bytes);
    } finally {
      await subscription.cancel();
    }
  }
}
