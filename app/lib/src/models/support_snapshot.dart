import 'dart:convert';
import 'dart:typed_data';
import '../cortex/support_snapshot.dart';
import 'board_health_status.dart';
import 'runtime_health_snapshot.dart';
import 'support_action.dart';

class SupportPublicHealth extends PublicHealthSnapshot {
  const SupportPublicHealth({
    required super.request,
    required super.validity,
    required super.healthRevision,
    required super.healthState,
    required super.healthCauses,
    required super.resetReason,
    required super.storageError,
    required super.bootLoadError,
    required super.uptimeMs,
    required super.hardwareMajor,
    required super.hardwareMinor,
    required super.digestAvailability,
    required super.firmwareDigest,
    required super.releaseLabel,
    required super.recoveryMode,
    required super.recoveryCause,
    required super.recoveryState,
    required super.recoveryFailure,
    required super.boots,
    required super.earlyCrashes,
    required super.updater,
    required super.storageAccess,
    required super.priorStage,
    required super.priorStageAtMs,
    required super.priorStageValid,
  });
  String get recoveryReason => switch (recoveryCause) {
    1 => 'earlyCrash',
    2 => 'storage',
    3 || 4 => 'update',
    _ => 'other',
  };
  String get recoveryCauseToken => switch (recoveryCause) {
    0 => 'none',
    1 => 'early_crash',
    2 => 'persisted_state_corrupt',
    3 => 'update_pending',
    4 => 'update_failed',
    5 => 'manual_factory_reset',
    _ => 'unavailable',
  };
  RuntimeHealthResult? get runtimeHealth => validity & 1 == 0
      ? null
      : RuntimeHealthAvailable(
          RuntimeHealthSnapshot(
            revision: healthRevision,
            stateCode: healthState,
            state: RuntimeHealthState.values[healthState],
            causeMask: healthCauses,
          ),
        );
  static SupportPublicHealth decode(Uint8List bytes, int request) {
    final health = PublicHealthSnapshot.decode(bytes, request, lastStage: 18);
    return SupportPublicHealth(
      request: health.request,
      validity: health.validity,
      healthRevision: health.healthRevision,
      healthState: health.healthState,
      healthCauses: health.healthCauses,
      resetReason: health.resetReason,
      storageError: health.storageError,
      bootLoadError: health.bootLoadError,
      uptimeMs: health.uptimeMs,
      hardwareMajor: health.hardwareMajor,
      hardwareMinor: health.hardwareMinor,
      digestAvailability: health.digestAvailability,
      firmwareDigest: health.firmwareDigest,
      releaseLabel: health.releaseLabel,
      recoveryMode: health.recoveryMode,
      recoveryCause: health.recoveryCause,
      recoveryState: health.recoveryState,
      recoveryFailure: health.recoveryFailure,
      boots: health.boots,
      earlyCrashes: health.earlyCrashes,
      updater: health.updater,
      storageAccess: health.storageAccess,
      priorStage: health.priorStage,
      priorStageAtMs: health.priorStageAtMs,
      priorStageValid: health.priorStageValid,
    );
  }
}

class SupportBoardHistory {
  const SupportBoardHistory({
    required this.available,
    required this.boots,
    required this.priorRuntimeMs,
    required this.uptimeMs,
    required this.savedCheckpointMs,
    required this.automaticSleeps,
    required this.manualSleeps,
    required this.otherSleeps,
    required this.saveTotal,
    required this.savesThisBoot,
    required this.errorsThisBoot,
    required this.omitted,
    required this.actions,
    this.appRequestedMs,
    this.appReceivedMs,
    this.bootNonce,
  });
  final bool available;
  final int boots,
      priorRuntimeMs,
      uptimeMs,
      savedCheckpointMs,
      automaticSleeps,
      manualSleeps,
      otherSleeps,
      saveTotal,
      savesThisBoot,
      errorsThisBoot,
      omitted;
  final List<SupportAction> actions;
  final int? appRequestedMs, appReceivedMs, bootNonce;
  static SupportBoardHistory decode(
    Uint8List bytes,
    int request, {
    int? appRequestedMs,
    int? appReceivedMs,
    int? bootNonce,
  }) {
    final history = SupportHistorySnapshot.decode(
      bytes,
      request,
      lastAction: SupportActionKind.values.length,
    );
    return SupportBoardHistory(
      available: history.available,
      boots: history.boots,
      priorRuntimeMs: history.priorRuntimeMs,
      uptimeMs: history.uptimeMs,
      savedCheckpointMs: history.savedCheckpointMs,
      automaticSleeps: history.automaticSleeps,
      manualSleeps: history.manualSleeps,
      otherSleeps: history.otherSleeps,
      saveTotal: history.saveTotal,
      savesThisBoot: history.savesThisBoot,
      errorsThisBoot: history.errorsThisBoot,
      omitted: history.omitted,
      actions: List.unmodifiable(
        history.actions.map(
          (row) => SupportAction(
            sequence: row.sequence,
            uptimeMs: row.uptimeMs,
            durationMs: row.durationMs,
            kind: SupportActionKind.values[row.kind - 1],
            outcome: SupportActionOutcome.values[row.outcome],
            count: row.count,
            secondCount: row.secondCount,
          ),
        ),
      ),
      appRequestedMs: appRequestedMs,
      appReceivedMs: appReceivedMs,
      bootNonce: bootNonce,
    );
  }
}

SupportIncident decodeSupportIncident(Uint8List bytes, int request) {
  final extension = incidentExtension(bytes, request, panicResetReason: 4);
  final d = ByteData.sublistView(bytes);
  final fields = <String, Object>{
    'event': 'support_incident',
    'v': 1,
    'rr': d.getUint32(6, Endian.little),
    'boot': d.getUint32(10, Endian.little),
    'wd': d.getUint32(14, Endian.little),
    'prior': bytes[18],
  };
  for (var record = 0; record < 2; record++) {
    final p = 19 + record * 54, prefix = record == 0 ? '' : 'prior_';
    fields['${prefix}up'] = d.getUint32(p, Endian.little);
    for (final (name, at) in [('expected', 4), ('observed', 12)]) {
      // Render exact LE bytes rather than a potentially signed Dart uint64.
      fields['$prefix$name'] = bytes
          .sublist(p + at, p + at + 8)
          .reversed
          .map((b) => b.toRadixString(16).padLeft(2, '0'))
          .join()
          .toUpperCase();
    }
    fields['${prefix}hc'] = d.getUint16(p + 20, Endian.little);
    fields['${prefix}phase'] = bytes[p + 22];
    fields['${prefix}variant'] = bytes[p + 23];
    fields['${prefix}se'] = bytes[p + 24];
    fields['${prefix}flags'] = bytes[p + 25];
    fields[record == 0 ? 'now_stages' : 'stages'] = bytes.sublist(
      p + 26,
      p + 30,
    );
    fields[record == 0 ? 'now_ms' : 'stage_ms'] = [
      for (var i = 0; i < 4; i++) d.getUint32(p + 30 + i * 4, Endian.little),
    ];
    if (record == 1) fields['recent'] = bytes.sublist(p + 46, p + 54);
  }
  fields['saved'] = d.getUint32(127, Endian.little);
  fields['failed'] = d.getUint32(131, Endian.little);
  fields['be'] = bytes[135];
  final crash = extension != null
      ? SupportCrashEvidence.decode(extension)
      : null;
  final result = SupportIncident.tryParse(jsonEncode(fields), crash: crash);
  if (result == null) throw const FormatException('Invalid incident field');
  return result;
}
