import '../cortex/diagnostics.dart' show SettingReadDiagnosticsSnapshot;

export '../cortex/diagnostics.dart' show SettingReadDiagnosticsSnapshot;

class LitchSupportSessionDiagnostics {
  static const String missingPreservedSelectorsReason =
      'missing_preserved_selectors';

  const LitchSupportSessionDiagnostics({
    required this.settingsWriteAttempts,
    required this.settingsWriteSucceeded,
    required this.settingsWriteFailed,
    this.lastSettingsOperation,
    this.lastSettingsFailureToken,
    this.settingReads = const SettingReadDiagnosticsSnapshot(),
    this.controlNativeWrites = 0,
    this.controlTimeouts = 0,
    this.controlIntents = 0,
    this.controlCoalescedTaps = 0,
    this.controlRecoveryReadRequests = 0,
    this.controlBusyRetries = 0,
    this.controlRecoveryConfirmed = 0,
    this.controlRecoveryUnconfirmed = 0,
    this.notificationRepairOperations = 0,
    this.notificationRepairAttempts = 0,
    this.notificationRepairRecovered = 0,
    this.notificationRepairExhausted = 0,
    this.notificationRepairCancelled = 0,
    this.notificationRepairSaturated = false,
    this.lastOtaVerificationSupportReason,
  });

  final SettingReadDiagnosticsSnapshot settingReads;
  final int settingsWriteAttempts;
  final int settingsWriteSucceeded;
  final int settingsWriteFailed;
  final String? lastSettingsOperation;
  final String? lastSettingsFailureToken;

  /// Counts since this app service started, across its connections.
  final int controlNativeWrites;
  final int controlTimeouts;
  final int controlIntents;
  final int controlCoalescedTaps;
  final int controlRecoveryReadRequests;
  final int controlBusyRetries;
  final int controlRecoveryConfirmed;
  final int controlRecoveryUnconfirmed;

  /// Bounded automatic Litchcraft notification-repair sequences since this
  /// app BLE service was created. Outcomes are disjoint and terminal.
  final int notificationRepairOperations;
  final int notificationRepairAttempts;
  final int notificationRepairRecovered;
  final int notificationRepairExhausted;
  final int notificationRepairCancelled;
  final bool notificationRepairSaturated;

  /// One allowlisted, in-memory reason from the latest current OTA proof.
  final String? lastOtaVerificationSupportReason;

  int get settingsWriteCompleted =>
      settingsWriteSucceeded + settingsWriteFailed;

  int get notificationRepairCompleted =>
      notificationRepairRecovered +
      notificationRepairExhausted +
      notificationRepairCancelled;

  int get notificationRepairPending =>
      (notificationRepairOperations - notificationRepairCompleted)
          .clamp(0, 0xffffffff)
          .toInt();
}
