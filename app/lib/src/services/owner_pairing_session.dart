import '../cortex/owner_pairing.dart'
    show CortexOwnerPairingSession, PairingProfile;
import '../models/owner_pairing_session.dart';
import 'connection_session.dart';

/// Product access was refused by the current board ownership boundary.
final class OwnerPairingNotReady implements Exception {
  const OwnerPairingNotReady();
  @override
  String toString() => 'Confirm this board before using it.';
}

/// State40 arrived, but the board has not proven canonical identity storage.
/// This is a durable-readiness failure, not a missing transport response.
final class OwnerIdentityNotDurable implements Exception {
  const OwnerIdentityNotDurable();
  @override
  String toString() => 'Board identity has not been durably restored.';
}

/// Pairing has separate physical, native-security and saved-owner deadlines.
final class OwnerPairingSession
    extends
        CortexOwnerPairingSession<
          ConnectionSession,
          OwnerPairingSessionStatus
        > {
  static const defaultReadinessTimeout = Duration(seconds: 20);
  // Allow the 30-second SMP procedure and durable owner receipt to finish.
  static const defaultNativeSecurityTimeout = Duration(seconds: 40);

  OwnerPairingSession(
    super.session, {
    super.expectedOwnerIdentity,
    super.allowVerifiedOwnerPhysicalPairing,
    super.readinessTimeout = defaultReadinessTimeout,
    super.nativeSecurityTimeout = defaultNativeSecurityTimeout,
  }) : super(
         profile: PairingProfile(
           orderedOpcode: OwnerPairingSessionStatus.orderedOpcode,
           statusCode: OwnerPairingSessionStatus.stateCode,
           identityLowCode: OwnerPairingSessionStatus.identityLowCode,
           identityHighCode: OwnerPairingSessionStatus.identityHighCode,
           eitherEnd: OwnerPairingSessionStatus.eitherEnd,
         ),
         adaptStatus: OwnerPairingSessionStatus.fromStatus,
         deviceLabel: 'Board',
         identityUnavailable: const OwnerIdentityNotDurable(),
       );
}
