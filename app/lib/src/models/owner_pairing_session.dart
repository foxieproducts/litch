import 'dart:typed_data';

import '../cortex/owner_pairing.dart' show PairingStatus;

export '../cortex/owner_pairing.dart'
    show OwnerPairingSessionState, OwnerPairingSessionReason;

/// Litch's v4 stream assignments and two physical confirmation banks.
final class OwnerPairingSessionStatus extends PairingStatus {
  const OwnerPairingSessionStatus({
    required super.state,
    super.reason,
    super.flags,
    super.attempt,
    super.physicalEnd,
  });

  OwnerPairingSessionStatus.fromStatus(PairingStatus value)
    : super(
        state: value.state,
        reason: value.reason,
        flags: value.flags,
        attempt: value.attempt,
        physicalEnd: value.physicalEnd,
      );

  static const stateCode = 40;
  static const identityLowCode = 41;
  static const identityHighCode = 42;
  static const orderedOpcode = 27;
  static const eitherEnd = 2;

  static OwnerPairingSessionStatus? tryParse(List<int> body) {
    final value = PairingStatus.decode(body, eitherEnd: eitherEnd);
    return value == null ? null : OwnerPairingSessionStatus.fromStatus(value);
  }

  static Uint8List command({
    required bool cancel,
    required int attempt,
    int physicalEnd = eitherEnd,
    bool phoneInitiated = false,
  }) => PairingStatus.encodeCommand(
    eitherEnd: eitherEnd,
    cancel: cancel,
    attempt: attempt,
    physicalEnd: physicalEnd,
    phoneInitiated: phoneInitiated,
  );
}
