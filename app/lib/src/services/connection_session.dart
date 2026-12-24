// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import '../cortex/connection_session.dart' show CortexConnectionSession;
import 'connection_ota_codec.dart';

export '../cortex/connection_session.dart' hide CortexConnectionSession;

/// Litch's topics, command vocabulary and transfer policy for the v4 peer.
/// The shared session owns negotiation, admission, repair and retirement.
final class ConnectionSession extends CortexConnectionSession {
  ConnectionSession({
    required super.packets,
    required super.send,
    super.reopenNotifications,
    super.sendBatch,
    required super.clientNonce,
    super.packetMaximum,
    super.orderedTopic = litchcraftOrderedTopic,
    super.orderedCapacity = 8,
    super.recoveryProbeDelay,
    super.recoveryFailureTimeout,
    super.receivedHeadCompletionTimeout,
    super.onRetired,
    super.onStateReadCompleted,
    super.canSubmitObject,
    super.observationMicroseconds,
  }) : super(
         objectTopic: litchcraftOrderedTopic,
         stateTopic: litchcraftStateTopic,
         reverseObjectTopic: litchcraftReverseObjectTopic,
         stateCapacity: stateCapacity,
         reverseObjectCapacity: reverseObjectCapacity,
         firmwareDataOpcode: ConnectionOtaCodec.dataObjectOpcode,
         firmwareDataTimeout: const Duration(seconds: 8),
       );

  static const orderedFeature = CortexConnectionSession.orderedFeature;
  static const stateFeature = CortexConnectionSession.stateFeature;
  static const objectFeature = CortexConnectionSession.objectFeature;
  static const reverseObjectFeature =
      CortexConnectionSession.reverseObjectFeature;
  static const litchcraftOrderedTopic = 1;
  static const litchcraftStateTopic = 1;
  static const litchcraftReverseObjectTopic = 2;
  static const reverseObjectCapacity = 8;
  static const litchcraftStateCode = 1;
  static const runtimeHealthStateCode = 2;
  static const boardHealthContextStateCode = 3;
  static const litchcraftStoreEditStateCode = 22;
  static const litchcraftStoreAuthorityStateCode = 37;
  static const stateCapacity = 37;
  static const stateMaximumBody = CortexConnectionSession.stateMaximumBody;
  static const litchcraftTimelineOpcode = 2;
  static const litchcraftModeOpcode = 1;
  static const litchcraftPaintOpcode = 3;
  static const litchcraftEffectOpcode = 4;
  static const litchcraftToolOpcode = 5;
  static const litchcraftUndoOpcode = 6;
  static const litchcraftRedoOpcode = 7;
  static const litchcraftStoreGuardOpcode = 8;
  static const litchcraftStoreCanvasOpcode = 9;
  static const litchcraftStoreFrameEditOpcode = 10;
  static const litchcraftStoreNewCanvasOpcode = 11;
  static const storeGuardEpochFeature = 0x0020;
  static const orderedModeFeature = 0x0040;
  static const otaStatusReceiptCode = 0x32;
  static const expectedFeedbackMs = CortexConnectionSession.expectedFeedbackMs;
  static const objectSubmissionQueueCapacity =
      CortexConnectionSession.objectSubmissionQueueCapacity;
  static const maximumConsecutiveInteractiveObjectBursts =
      CortexConnectionSession.maximumConsecutiveInteractiveObjectBursts;

  bool get storeGuardEpochSupported =>
      (peerFeatures & storeGuardEpochFeature) != 0;
  bool get orderedModeSupported => (peerFeatures & orderedModeFeature) != 0;
}
