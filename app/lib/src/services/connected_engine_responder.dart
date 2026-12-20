import 'dart:async';
import 'dart:typed_data';

import 'connected_engine_codec.dart';
import 'connected_engine_provider.dart';

/// The authenticated Ordered owner checks [canIssue] when assigning a sequence.
/// True is Applied, false is a board refusal, null is local pre-issue retirement.
typedef ConnectedEngineSubmit =
    Future<bool?> Function(Uint8List body, bool Function() canIssue);

enum _EngineOffer {
  disabled(0),
  legacy(1),
  progressive(2),
  positions(2);

  const _EngineOffer(this.wireVersion);
  final int wireVersion;

  Uint8List encode() => switch (this) {
    _EngineOffer.disabled => ConnectedEngineCodec.encodeDisable(),
    _EngineOffer.legacy => ConnectedEngineCodec.encodeReady(),
    _EngineOffer.progressive => ConnectedEngineCodec.encodeReady(
      progressive: true,
    ),
    _EngineOffer.positions => ConnectedEngineCodec.encodeSubscribePositions(),
  };
}

/// One shared BLE session's optional phone engine. The board owns requests,
/// legality, fallback and presentation. Results never change Home locally.
final class ConnectedEngineResponder {
  ConnectedEngineResponder({
    required ConnectedEngineProvider provider,
    required ConnectedEngineSubmit submit,
    required bool Function() isCurrent,
    this.onSearchEvent,
  }) : _provider = provider,
       _submit = submit,
       _isCurrent = isCurrent;

  final ConnectedEngineProvider _provider;
  final ConnectedEngineSubmit _submit;
  final bool Function() _isCurrent;
  final void Function(
    String event,
    int requestId,
    ConnectedEnginePurpose purpose,
  )?
  onSearchEvent;

  bool _closed = false;
  bool _available = false;
  bool _progressive = false;
  bool _rejected = false;
  bool _progressiveRejected = false;
  bool _positionsRejected = false;
  bool _subscribed = false;
  bool _foreground = true;
  bool _refreshPositions = false;
  int? _abandonedPositionId;
  bool _syncing = false;
  _EngineOffer _offered = _EngineOffer.disabled;
  int _readinessRevision = 0;
  int? _lastRequestId;
  Object? _declineToken;
  _ConnectedEngineRun? _active;
  // The reliable reverse Object may precede the subscription's Ordered
  // receipt. Keep only the latest context and charge its wait to its budget.
  _ConnectedEngineRun? _awaitingSubscription;
  // Cancellation retires BLE authority immediately. A replacement can wait
  // here for the old provider future to settle without overlapping workers.
  _ConnectedEngineRun? _running;

  bool get _current => !_closed && _isCurrent();
  bool get _canSearch =>
      _current && _available && !_rejected && _provider.isAvailable;

  _EngineOffer get _desiredOffer {
    if (!_available || !_provider.isAvailable) return _EngineOffer.disabled;
    final provider = _provider;
    if (_progressive &&
        !_progressiveRejected &&
        provider is ProgressiveConnectedEngineProvider &&
        provider.supportsProgressive) {
      return _positionsRejected
          ? _EngineOffer.progressive
          : _EngineOffer.positions;
    }
    return _EngineOffer.legacy;
  }

  void setAvailable(bool available, {bool foreground = true}) {
    if (_closed) return;
    _foreground = foreground;
    final next = available && _provider.isAvailable;
    if (next != _available) _readinessRevision++;
    _available = next;
    if (!_available) {
      final position = (_awaitingSubscription ?? _active)?.request;
      if (!foreground && position != null && position.isPositionContext) {
        _refreshPositions = true;
        _abandonedPositionId = position.requestId;
      }
      if (_awaitingSubscription case final pending?) {
        _lastRequestId = pending.request.requestId;
        _awaitingSubscription = null;
      }
      _declineToken = null;
      _cancelActive();
    }
    unawaited(_syncReadiness());
  }

  /// Protected State 50 identifies the progressive Ordered domain. It may
  /// arrive before the base capability. Old stock boards announce neither.
  void setProgressiveCapability(bool supported) {
    if (_closed || _progressive == supported) return;
    _progressive = supported;
    _readinessRevision++;
    if (!supported) {
      _refreshPositions = false;
      _abandonedPositionId = null;
      if (_active?.request.wireVersion == 2) _cancelActive();
    }
    unawaited(_syncReadiness());
  }

  Future<void> _syncReadiness() async {
    if (_syncing || !_current || _rejected) return;
    _syncing = true;
    try {
      while (_current && !_rejected) {
        final desired = _desiredOffer;
        final previous = _offered;
        final revision = _readinessRevision;
        final refresh = desired == _EngineOffer.positions && _refreshPositions;
        if (desired == previous && !refresh) return;
        final abandoned = _abandonedPositionId;
        if (refresh && abandoned != null) {
          // The board can still be waiting on the old ID after a short iOS
          // suspension. Its standing subscription is idempotent while healthy.
          // Retire exactly this unfinished context before re-registering.
          bool canRetire() =>
              _current &&
              _foreground &&
              _desiredOffer == _EngineOffer.positions &&
              _abandonedPositionId == abandoned &&
              _lastRequestId == abandoned;
          if (!canRetire()) return;
          bool? applied;
          try {
            applied = await _submit(
              ConnectedEngineCodec.encodeDecline(abandoned),
              canRetire,
            );
          } catch (_) {
            // An uncertain issued reply must never be sent twice.
            applied = false;
          }
          if (!_current) return;
          if (_abandonedPositionId == abandoned) {
            if (applied == null) {
              if (revision != _readinessRevision) continue;
              return;
            }
            _abandonedPositionId = null;
          }
          continue;
        }
        // A Ready upgrade may retire a board request. Deliver the outstanding
        // legacy result through its own protocol before offering the new one.
        bool readyToIssue() {
          if (!_current || desired.index > _desiredOffer.index) return false;
          return desired.wireVersion < 2 || _active?.request.wireVersion != 1;
        }

        if (!readyToIssue()) return;
        _offered = desired;
        if (refresh) _refreshPositions = false;
        bool? applied = false;
        try {
          applied = await _submit(desired.encode(), readyToIssue);
        } catch (_) {
          // Firmware may decline optional capabilities.
        }
        if (!_current) return;
        if (applied == true) {
          _subscribed = desired == _EngineOffer.positions;
          if (desired == _EngineOffer.disabled) {
            _refreshPositions = false;
            _abandonedPositionId = null;
          }
          final pending = _awaitingSubscription;
          _awaitingSubscription = null;
          if (_subscribed && pending != null && _canSearch) {
            _acceptRequest(pending.request, waiting: pending);
          }
          continue;
        }
        if (applied == null) {
          // Local cancellation happened before a sequence was assigned.
          // The board still has the previous offer. Reconcile on resume.
          _offered = previous;
          if (refresh) _refreshPositions = true;
          if (!_subscribed) _awaitingSubscription = null;
          if (revision != _readinessRevision) continue;
          return;
        }
        _awaitingSubscription = null;
        _subscribed = false;
        _offered = _EngineOffer.disabled;
        if (desired == _EngineOffer.positions) {
          // Older progressive firmware understands this domain and rejects
          // the optional action. Its ReadyV2 remains usable on this stream.
          _positionsRejected = true;
          _refreshPositions = false;
          _abandonedPositionId = null;
          if (previous == _EngineOffer.legacy) _offered = previous;
        } else if (desired == _EngineOffer.progressive) {
          _progressiveRejected = true;
          if (_active?.request.wireVersion == 2) _cancelActive();
          if (previous == _EngineOffer.legacy) _offered = previous;
        } else {
          _rejected = true;
          _cancelActive();
        }
      }
    } finally {
      _syncing = false;
    }
  }

  void accept(Uint8List body) {
    if (!_current) return;
    final packet = ConnectedEngineCodec.tryDecode(body);
    if (packet is ConnectedEngineCancel) {
      if (packet.wireVersion == 2 && _abandonedPositionId == packet.requestId) {
        _abandonedPositionId = null;
      }
      if (packet.wireVersion == 2 &&
          _awaitingSubscription?.request.requestId == packet.requestId) {
        _lastRequestId = packet.requestId;
        _awaitingSubscription = null;
      }
      if (_lastRequestId == packet.requestId) _declineToken = null;
      if (_active?.request.requestId == packet.requestId &&
          _active?.request.wireVersion == packet.wireVersion) {
        _cancelActive();
        unawaited(_syncReadiness());
      }
      return;
    }
    if (packet is! ConnectedEngineRequest) return;
    // A peer cannot supersede an accepted legacy request with a protocol
    // it has not negotiated. Ignore those bytes without advancing the ID.
    if (packet.isPositionContext) {
      if (!_progressive || (!_subscribed && _offered != _EngineOffer.positions)) {
        return;
      }
    } else if (packet.wireVersion == 2 &&
        _offered.wireVersion < 2 &&
        !_subscribed) {
      return;
    }
    if (!_isNewerRequest(packet.requestId, _lastRequestId) ||
        !_isNewerRequest(
          packet.requestId,
          _awaitingSubscription?.request.requestId,
        )) {
      return;
    }
    if (packet.isPositionContext && !_subscribed && _canSearch) {
      _awaitingSubscription = _ConnectedEngineRun(packet, queued: true);
      return;
    }
    _awaitingSubscription = null;
    _acceptRequest(packet);
  }

  static bool _isNewerRequest(int id, int? previous) {
    if (previous == null) return true;
    final distance = (id - previous) & 0xffffffff;
    return distance != 0 && distance < 0x80000000;
  }

  void _acceptRequest(
    ConnectedEngineRequest packet, {
    _ConnectedEngineRun? waiting,
  }) {
    _lastRequestId = packet.requestId;
    _refreshPositions = false;
    _abandonedPositionId = null;
    _declineToken = null;
    _cancelActive();
    final queued = _running != null;
    if (!_canSearch ||
        _offered.wireVersion < packet.wireVersion ||
        (queued && packet.wireVersion == 1)) {
      if (!_foreground && packet.isPositionContext) {
        _refreshPositions = true;
        _abandonedPositionId = packet.requestId;
        return;
      }
      _decline(packet);
      return;
    }
    final run = waiting ?? _ConnectedEngineRun(packet, queued: queued);
    _active = run;
    // Include queue wait in this request's deadline. The margin permits the
    // native worker to publish the result of its bounded search.
    run.deadline = Timer(
      packet.maxTime +
          const Duration(milliseconds: 100) -
          (waiting?.wait.elapsed ?? Duration.zero),
      () {
        if (!identical(_active, run)) return;
        _cancelActive();
        _decline(packet);
        unawaited(_syncReadiness());
      },
    );
    if (!queued) _start(run);
  }

  bool _owns(_ConnectedEngineRun run) => identical(_active, run) && _canSearch;

  void _start(_ConnectedEngineRun run) {
    var request = run.request;
    if (run.queued) {
      final remaining = request.maxTime - run.wait.elapsed;
      if (remaining.inMilliseconds <= 0 || remaining < request.minCalcTime) {
        _cancelActive();
        _decline(request);
        return;
      }
      request = request.withTimeBudget(remaining);
    }
    final ConnectedEngineSearch search;
    try {
      search = _provider.start(request);
    } catch (_) {
      _cancelActive();
      _decline(run.request);
      unawaited(_syncReadiness());
      return;
    }
    run.search = search;
    _running = run;
    if (request.isPositionContext) _trace('position_context', request);
    _trace('start', run.request);
    unawaited(_complete(run, search));
    if (request.progressiveHint && search is ProgressiveConnectedEngineSearch) {
      try {
        run.refinements = search.refinements.listen(
          (move) => _refine(run, move),
          onError: (Object _) {},
        );
      } catch (_) {
        // The terminal future remains usable if optional observations fail.
      }
    }
  }

  void _refine(_ConnectedEngineRun run, ConnectedEngineResult move) {
    if (!_owns(run) ||
        run.finished ||
        run.sentCount >= 4 ||
        !ConnectedEngineCodec.isValidResult(run.request, move)) {
      return;
    }
    if (!run.sawCandidate) {
      run.sawCandidate = true;
      _trace('first', run.request);
    }
    // Keep only the newest decision between radio updates, even when it
    // returns to the last transmitted decision.
    run.latest = move;
    unawaited(_drain(run));
  }

  Future<void> _complete(
    _ConnectedEngineRun run,
    ConnectedEngineSearch search,
  ) async {
    ConnectedEngineResult? result;
    try {
      result = await search.result;
    } catch (_) {
      // A provider failure has the same board-owned fallback as no candidate.
    } finally {
      if (identical(_running, run)) _running = null;
    }
    if (!_owns(run)) {
      if (identical(_active, run)) _cancelActive();
      final next = _active;
      if (next != null &&
          _owns(next) &&
          next.search == null &&
          _running == null) {
        _start(next);
      }
      return;
    }
    run.deadline?.cancel();
    run.cooldown?.cancel();
    run.finished = true;
    run.latest = null;
    if (result == null ||
        !ConnectedEngineCodec.isValidResult(run.request, result)) {
      _cancelActive();
      _decline(run.request);
      unawaited(_syncReadiness());
      return;
    }
    if (!run.sawCandidate) _trace('first', run.request);
    _trace('final', run.request);
    run.finalMove = result;
    await _drain(run);
  }

  Future<void> _drain(_ConnectedEngineRun run) async {
    if (run.sending) return;
    run.sending = true;
    try {
      while (_owns(run)) {
        final terminal = run.finished;
        final move = terminal ? run.finalMove : run.latest;
        if (move == null) return;
        if (!terminal) {
          if (run.cooldown?.isActive == true || run.sentCount >= 4) return;
          run.latest = null;
          if (move.sameMoveAs(run.lastSent)) return;
          run.lastSent = move;
          run.sentCount++;
          // Roughly 0.25s, 1s, 2.25s and 4s are the earliest radio updates.
          final pauseMs = 250 + 500 * run.sentCount;
          run.cooldown = Timer(
            Duration(milliseconds: pauseMs),
            () => unawaited(_drain(run)),
          );
        }
        try {
          await _submit(
            ConnectedEngineCodec.encodeResult(
              run.request,
              move,
              provisional: !terminal,
            ),
            () => _owns(run) && (terminal || !run.finished),
          );
        } catch (_) {
          // Never replay an uncertain write. The board owns result admission.
        }
        if (terminal) {
          if (_owns(run)) {
            _cancelActive();
            unawaited(_syncReadiness());
          }
          return;
        }
      }
    } finally {
      run.sending = false;
    }
  }

  void _trace(String event, ConnectedEngineRequest request) {
    try {
      onSearchEvent?.call(event, request.requestId, request.purpose);
    } catch (_) {
      // Diagnostic observers have no control authority.
    }
  }

  void _decline(ConnectedEngineRequest request) {
    if (!_current) return;
    _trace('decline', request);
    final token = Object();
    _declineToken = token;
    unawaited(() async {
      try {
        await _submit(
          ConnectedEngineCodec.encodeDecline(request.requestId),
          () => _current && identical(_declineToken, token),
        );
      } catch (_) {
        // The board deadline still applies after loss of the link.
      }
    }());
  }

  void _cancelActive() {
    final run = _active;
    _active = null;
    run?.deadline?.cancel();
    run?.cooldown?.cancel();
    final refinements = run?.refinements;
    if (refinements != null) unawaited(refinements.cancel());
    if (run != null && !run.finished) {
      try {
        run.search?.cancel();
      } catch (_) {
        // Authority was retired before invoking the provider.
      }
    }
  }

  void close() {
    if (_closed) return;
    _closed = true;
    _available = false;
    _declineToken = null;
    _awaitingSubscription = null;
    _cancelActive();
  }
}

final class _ConnectedEngineRun {
  _ConnectedEngineRun(this.request, {required this.queued});
  final ConnectedEngineRequest request;
  final bool queued;
  final wait = Stopwatch()..start();
  ConnectedEngineSearch? search;
  StreamSubscription<ConnectedEngineResult>? refinements;
  Timer? deadline;
  Timer? cooldown;
  ConnectedEngineResult? latest;
  ConnectedEngineResult? lastSent;
  ConnectedEngineResult? finalMove;
  int sentCount = 0;
  bool sawCandidate = false;
  bool sending = false;
  bool finished = false;
}
