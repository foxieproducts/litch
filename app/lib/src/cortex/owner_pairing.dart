// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';
import 'dart:typed_data';

import 'connection_session.dart';
import 'connection_session_codec.dart';

/// Lightweight consent state carried by the shared connection session.
enum OwnerPairingSessionState {
  unavailable,
  unpaired,
  awaitPhysical,
  securing,
  persistingOwner,
  ownerReady,
  ownedOther,
  clearing,
  failed,
  clearPrompt,
}

enum OwnerPairingSessionReason {
  none,
  malformed,
  unsupportedVersion,
  staleSession,
  physicalActionRequired,
  busy,
  mismatch,
  timeout,
  wrongConnection,
  securityFailed,
  storageFailed,
  bondDeleteFailed,
}

class PairingStatus {
  const PairingStatus({
    required this.state,
    this.reason = OwnerPairingSessionReason.none,
    this.flags = 0,
    this.attempt = 0,
    this.physicalEnd = 0,
  });

  final OwnerPairingSessionState state;
  final OwnerPairingSessionReason reason;
  final int flags;
  final int attempt;
  final int physicalEnd;
  bool get ownerRetained => flags & 1 != 0;
  bool get connectionOwnerReady => flags & 2 != 0;
  bool get identityDurable => flags & 4 != 0;
  bool get canAddPhone => flags & 8 != 0;
  bool get nativeBondAllowed => flags & 16 != 0;
  bool get canBegin =>
      state == OwnerPairingSessionState.unpaired || canAddPhone;
  bool get quietSavedOwner =>
      state == OwnerPairingSessionState.ownedOther &&
      reason == OwnerPairingSessionReason.none &&
      flags == 0x05 && // Owner retained and durable identity only.
      attempt == 0;
  bool get foreignOwnerRefused =>
      state == OwnerPairingSessionState.ownedOther &&
      reason == OwnerPairingSessionReason.wrongConnection &&
      ownerRetained &&
      !canAddPhone &&
      !connectionOwnerReady;
  bool get claimPending => switch (state) {
    OwnerPairingSessionState.awaitPhysical ||
    OwnerPairingSessionState.securing ||
    OwnerPairingSessionState.persistingOwner => true,
    _ => false,
  };

  static PairingStatus? decode(List<int> body, {required int eitherEnd}) {
    if (eitherEnd < 1 ||
        eitherEnd > 255 ||
        body.length != 8 ||
        body.any((value) => value < 0 || value > 255) ||
        body[0] != 1 ||
        body[1] >= OwnerPairingSessionState.values.length ||
        body[2] >= OwnerPairingSessionReason.values.length ||
        body[3] & ~31 != 0 ||
        body[6] > eitherEnd ||
        (body[6] == eitherEnd &&
            body[1] != OwnerPairingSessionState.awaitPhysical.index) ||
        body[7] != 0) {
      return null;
    }
    final status = PairingStatus(
      state: OwnerPairingSessionState.values[body[1]],
      reason: OwnerPairingSessionReason.values[body[2]],
      flags: body[3],
      attempt: body[4] | body[5] << 8,
      physicalEnd: body[6],
    );
    if (status.nativeBondAllowed &&
        (status.state != OwnerPairingSessionState.securing ||
            !status.identityDurable)) {
      return null;
    }
    if (status.canAddPhone &&
        (status.state != OwnerPairingSessionState.ownedOther ||
            !status.ownerRetained ||
            !status.identityDurable)) {
      return null;
    }
    if (status.connectionOwnerReady &&
        (!status.ownerRetained ||
            !status.identityDurable ||
            (status.state != OwnerPairingSessionState.ownerReady &&
                status.state != OwnerPairingSessionState.clearPrompt))) {
      return null;
    }
    if (status.state == OwnerPairingSessionState.ownerReady &&
        !status.connectionOwnerReady) {
      return null;
    }
    if ((status.claimPending ||
            status.state == OwnerPairingSessionState.clearPrompt) &&
        status.attempt == 0) {
      return null;
    }
    return status;
  }

  static Uint8List encodeCommand({
    required int eitherEnd,
    required bool cancel,
    required int attempt,
    required int physicalEnd,
    bool phoneInitiated = false,
  }) {
    if (eitherEnd < 1 ||
        eitherEnd > 255 ||
        attempt < 1 ||
        attempt > 0xffff ||
        physicalEnd < 0 ||
        physicalEnd > eitherEnd ||
        (cancel && phoneInitiated)) {
      throw const FormatException('Invalid owner pairing command.');
    }
    return Uint8List.fromList([
      1,
      cancel
          ? 2
          : phoneInitiated
          ? 3
          : 1,
      attempt & 255,
      attempt >> 8,
      physicalEnd,
    ]);
  }
}

/// Consumer-assigned stream codes and physical input selector. A consent
/// command can target any input or one specific input below [eitherEnd].
final class PairingProfile {
  PairingProfile({
    required this.orderedOpcode,
    required this.statusCode,
    required this.identityLowCode,
    required this.identityHighCode,
    required this.eitherEnd,
  }) {
    final codes = {statusCode, identityLowCode, identityHighCode};
    if (codes.length != 3 ||
        codes.any((code) => code < 1 || code > 255) ||
        orderedOpcode < 1 ||
        orderedOpcode > 255 ||
        eitherEnd < 1 ||
        eitherEnd > 255) {
      throw ArgumentError('Invalid pairing profile.');
    }
  }
  final int orderedOpcode;
  final int statusCode;
  final int identityLowCode;
  final int identityHighCode;
  final int eitherEnd;
}

/// Per-link owner verification. Only one coherent identity revision can
/// authorize a live link. An identity conflict or foreign-owner refusal is
/// terminal for this session. Product policy selects the two time budgets.
class CortexOwnerPairingSession<
  S extends CortexConnectionSession,
  T extends PairingStatus
> {
  final PairingProfile profile;
  final T Function(PairingStatus) adaptStatus;
  final Exception identityUnavailable;
  final String deviceLabel;

  CortexOwnerPairingSession(
    this.session, {
    required this.profile,
    required this.adaptStatus,
    required this.identityUnavailable,
    this.deviceLabel = 'Device',
    String? expectedOwnerIdentity,
    this.allowVerifiedOwnerPhysicalPairing = false,
    required Duration readinessTimeout,
    required Duration nativeSecurityTimeout,
  }) : _expectedOwnerIdentity = expectedOwnerIdentity,
       _readinessTimeout = readinessTimeout,
       _nativeSecurityTimeout = nativeSecurityTimeout {
    _subscription = session.states.listen(
      _accept,
      onDone: () {
        if (!_updates.isClosed) unawaited(_updates.close());
      },
    );
  }

  final S session;
  String? _expectedOwnerIdentity;

  /// Opt in only after an explicit user selection. The same link must prove
  /// the expected identity before a physical consent attempt can begin.
  final bool allowVerifiedOwnerPhysicalPairing;
  bool get verifyingSavedOwner => _expectedOwnerIdentity != null;
  bool _observedPairingAction = false;
  bool _verificationRefused = false;
  final Duration _readinessTimeout;
  final Duration _nativeSecurityTimeout;
  late final StreamSubscription<ConnectionSessionPacket> _subscription;
  final _updates = StreamController<T>.broadcast(sync: true);
  T? _status;
  int _statusRevision = 0;
  final Map<int, ({int revision, List<int> bytes})> _identityHalves = {};
  bool _identityConflict = false;
  int _nextAttempt = 1;
  int _claimStatusFloor = 0;
  int? _claimAttempt;
  bool _claimPhoneInitiated = false;
  String? _provenIdentity;
  bool _disposed = false;
  int? _phoneBondAttempt;
  bool _phoneBondTaken = false;

  bool get phoneBondRequested => _phoneBondAttempt != null;
  bool get quietSavedOwner =>
      _claimAttempt == null &&
      !_observedPairingAction &&
      !_verificationRefused &&
      _status?.quietSavedOwner == true;
  int? get activePhoneBondAttempt {
    final current = _status;
    if (!_phoneBondTaken ||
        current == null ||
        !current.claimPending ||
        current.attempt != _phoneBondAttempt) {
      return null;
    }
    return _phoneBondAttempt;
  }

  void retireNativeBondAttempt() => _phoneBondAttempt = null;
  int? takeNativeBondAttempt() {
    final current = _status;
    if (_disposed ||
        _phoneBondTaken ||
        _phoneBondAttempt == null ||
        !session.isActivated ||
        durableIdentity == null ||
        current?.nativeBondAllowed != true ||
        current!.attempt != _phoneBondAttempt ||
        _statusRevision <= _claimStatusFloor) {
      return null;
    }
    _phoneBondTaken = true;
    return _phoneBondAttempt;
  }

  T? get status => _status;
  Stream<T> get statuses => _updates.stream;
  String? get durableIdentity {
    if (_disposed ||
        _identityConflict ||
        !session.isActivated ||
        _status?.identityDurable != true) {
      return null;
    }
    return _provenIdentity;
  }

  String? get _coherentIdentity {
    if (_status?.identityDurable != true || _identityHalves.length != 2) {
      return null;
    }
    final low = _identityHalves[profile.identityLowCode]!;
    final high = _identityHalves[profile.identityHighCode]!;
    if (low.revision != _statusRevision || high.revision != _statusRevision) {
      return null;
    }
    final bytes = [...low.bytes, ...high.bytes];
    if (!bytes.any((byte) => byte != 0)) return null;
    return bytes.map((byte) => byte.toRadixString(16).padLeft(2, '0')).join();
  }

  bool get ready =>
      session.isActivated &&
      _status?.connectionOwnerReady == true &&
      durableIdentity != null &&
      !_verificationRefused &&
      (_expectedOwnerIdentity == null ||
          durableIdentity == _expectedOwnerIdentity);

  // The verified link can now use the ordinary settings and pairing controls.
  void finishSavedOwnerVerification() {
    if (ready) {
      _expectedOwnerIdentity = null;
    }
  }

  T? _decode(List<int> bytes) {
    final value = PairingStatus.decode(bytes, eitherEnd: profile.eitherEnd);
    return value == null ? null : adaptStatus(value);
  }

  void _accept(ConnectionSessionPacket packet) {
    if (_disposed || _status?.foreignOwnerRefused == true) return;
    if (packet.code == profile.statusCode) {
      final parsed = _decode(packet.body);
      if (parsed == null || packet.sequence <= _statusRevision) return;
      _statusRevision = packet.sequence;
      _status = parsed;
      if (parsed.canBegin ||
          parsed.claimPending ||
          parsed.reason != OwnerPairingSessionReason.none ||
          parsed.state == OwnerPairingSessionState.clearPrompt ||
          parsed.state == OwnerPairingSessionState.clearing ||
          parsed.state == OwnerPairingSessionState.failed) {
        _observedPairingAction = true;
      }
      if (_expectedOwnerIdentity != null &&
          !(parsed.quietSavedOwner ||
              // A user-selected alias may need the device's ordinary
              // physical add-phone flow. This state is provisional until the
              // same current-link identity halves prove the saved owner below.
              (allowVerifiedOwnerPhysicalPairing &&
                  _claimAttempt == null &&
                  parsed.canAddPhone &&
                  parsed.identityDurable &&
                  parsed.ownerRetained &&
                  parsed.reason == OwnerPairingSessionReason.wrongConnection) ||
              (allowVerifiedOwnerPhysicalPairing &&
                  parsed.claimPending &&
                  _claimAttempt != null &&
                  parsed.attempt == _claimAttempt &&
                  _provenIdentity == _expectedOwnerIdentity) ||
              (parsed.state == OwnerPairingSessionState.ownerReady &&
                  parsed.connectionOwnerReady &&
                  parsed.reason == OwnerPairingSessionReason.none &&
                  ((parsed.attempt == 0 &&
                          (!allowVerifiedOwnerPhysicalPairing ||
                              _claimAttempt == null)) ||
                      (allowVerifiedOwnerPhysicalPairing &&
                          _claimAttempt != null &&
                          parsed.attempt == _claimAttempt &&
                          _provenIdentity == _expectedOwnerIdentity))))) {
        _verificationRefused = true;
      }
    } else if (packet.code == profile.identityLowCode ||
        packet.code == profile.identityHighCode) {
      if (packet.body.length != 8 || packet.sequence < _statusRevision) return;
      final prior = _identityHalves[packet.code];
      if (prior != null && packet.sequence < prior.revision) return;
      _identityHalves[packet.code] = (
        revision: packet.sequence,
        bytes: List<int>.of(packet.body),
      );
    } else {
      return;
    }
    // State replay can interleave revisions. Pin and compare complete snapshots,
    // never a newly durable half combined with an older unavailable zero half.
    // An immutable identity already proven in this session survives assembly of
    // newer status revisions. Status flags still revoke product access at once.
    final identity = _coherentIdentity;
    if (identity != null) {
      if (_expectedOwnerIdentity != null &&
          identity != _expectedOwnerIdentity) {
        _verificationRefused = true;
      }
      if (_provenIdentity != null && identity != _provenIdentity) {
        _identityConflict = true;
      } else {
        _provenIdentity = identity;
      }
    }
    if (_status case final value?) _updates.add(value);
  }

  Future<T> readStatus() async {
    await session.readStateSnapshot<T>(
      code: profile.statusCode,
      accept: (packet) {
        _accept(packet);
        if (packet.code != profile.statusCode ||
            _decode(packet.body) == null ||
            packet.sequence < _statusRevision ||
            _status == null) {
          return null;
        }
        return _status;
      },
    );
    await _repairIdentity();
    return _status!;
  }

  /// A new device can connect before its first durable identity promotion.
  /// The common State reader owns this bounded wait and any Query repair.
  Future<T> waitForInitialIdentity() async {
    try {
      await session.readStateSnapshot<T>(
        code: profile.statusCode,
        timeout: _readinessTimeout,
        mode: ConnectionSessionStateReadMode.observeFirst,
        accept: (packet) {
          _accept(packet);
          final current = _status;
          if (current == null || _awaitingInitialIdentity(current)) return null;
          return current;
        },
      );
    } on TimeoutException {
      if (!_disposed && session.isActivated && awaitingInitialIdentity) {
        throw identityUnavailable;
      }
      rethrow;
    }
    await _repairIdentity();
    return _status!;
  }

  static bool _awaitingInitialIdentity(PairingStatus status) =>
      status.state == OwnerPairingSessionState.unavailable &&
      status.reason == OwnerPairingSessionReason.none &&
      !status.identityDurable;

  bool get awaitingInitialIdentity =>
      _status != null && _awaitingInitialIdentity(_status!);

  Future<void> _repairIdentity() async {
    if (_status!.foreignOwnerRefused) return;
    if (_status!.identityDurable && durableIdentity == null) {
      await session.readStateSnapshot<bool>(
        code: profile.statusCode,
        accept: (packet) {
          _accept(packet);
          return !_status!.identityDurable ||
                  durableIdentity != null ||
                  _identityConflict
              ? true
              : null;
        },
      );
    }
  }

  /// Begin only admits the device's physical prompt. Final State is authority.
  Future<ConnectionSessionOutcome> begin({bool phoneInitiated = false}) {
    if (_disposed) throw StateError('Pairing session retired.');
    if (_expectedOwnerIdentity != null &&
        (!allowVerifiedOwnerPhysicalPairing ||
            _verificationRefused ||
            durableIdentity != _expectedOwnerIdentity)) {
      throw StateError('This reconnect only verifies the saved owner.');
    }
    _claimStatusFloor = _statusRevision;
    final attempt = _nextAttempt++;
    if (_nextAttempt > 0xffff) _nextAttempt = 1;
    _claimAttempt = attempt;
    _claimPhoneInitiated = phoneInitiated;
    _phoneBondAttempt = phoneInitiated ? attempt : null;
    _phoneBondTaken = false;
    return session.sendOrdered(
      profile.orderedOpcode,
      PairingStatus.encodeCommand(
        eitherEnd: profile.eitherEnd,
        cancel: false,
        physicalEnd: profile.eitherEnd,
        attempt: attempt,
        phoneInitiated: phoneInitiated,
      ),
    );
  }

  Future<ConnectionSessionOutcome> cancel() {
    if (_disposed) throw StateError('Pairing session retired.');
    final current = _status;
    if (current == null ||
        current.state != OwnerPairingSessionState.awaitPhysical) {
      throw StateError('Physical confirmation has already ended.');
    }
    retireNativeBondAttempt();
    return session.sendOrdered(
      profile.orderedOpcode,
      PairingStatus.encodeCommand(
        eitherEnd: profile.eitherEnd,
        cancel: true,
        attempt: current.attempt,
        physicalEnd: current.physicalEnd,
      ),
    );
  }

  bool get _nativeSecurityAdmitted {
    final current = _status;
    return current != null &&
        _claimAttempt != null &&
        current.attempt == _claimAttempt &&
        _statusRevision > _claimStatusFloor &&
        (current.state == OwnerPairingSessionState.persistingOwner ||
            (current.state == OwnerPairingSessionState.securing &&
                (!_claimPhoneInitiated || current.nativeBondAllowed)));
  }

  Future<void> waitUntilReady() async {
    if (_verificationRefused) {
      throw StateError('Saved owner could not be verified.');
    }
    if (_status?.foreignOwnerRefused == true) {
      throw StateError('$deviceLabel belongs to another device.');
    }
    if (ready) return;
    var securityWindow = _nativeSecurityAdmitted;
    var timeout = _readinessTimeout;
    try {
      while (true) {
        if (ready) return;
        timeout = securityWindow ? _nativeSecurityTimeout : _readinessTimeout;
        final finished = await session.readStateSnapshot<bool>(
          code: profile.statusCode,
          timeout: timeout,
          mode: ConnectionSessionStateReadMode.observeFirst,
          accept: (packet) {
            _accept(packet);
            if (ready) return true;
            if (_verificationRefused) {
              throw StateError('Saved owner could not be verified.');
            }
            final current = _status;
            if (current != null &&
                _statusRevision > _claimStatusFloor &&
                !current.claimPending &&
                current.state != OwnerPairingSessionState.clearPrompt &&
                current.state != OwnerPairingSessionState.ownerReady &&
                !(current.state == OwnerPairingSessionState.ownedOther &&
                    current.reason == OwnerPairingSessionReason.none)) {
              throw StateError(
                '$deviceLabel pairing ended: ${current.reason.name}.',
              );
            }
            if (_identityConflict) {
              throw StateError('$deviceLabel identity changed during pairing.');
            }
            // Start the native pairing deadline once for this claim, after
            // physical consent. Replayed status keeps the original deadline.
            if (!securityWindow && _nativeSecurityAdmitted) return false;
            return null;
          },
        );
        if (finished) return;
        securityWindow = true;
      }
    } on TimeoutException {
      if (_status != null) {
        throw TimeoutException(
          '$deviceLabel owner verification did not finish',
          timeout,
        );
      }
      rethrow;
    }
  }

  Future<void> dispose() async {
    if (_disposed) return;
    _disposed = true;
    retireNativeBondAttempt();
    await _subscription.cancel();
    await _updates.close();
  }
}
