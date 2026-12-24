// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:convert';
import 'dart:typed_data';

class PublicHealthSnapshot {
  const PublicHealthSnapshot({
    required this.request,
    required this.validity,
    required this.healthRevision,
    required this.healthState,
    required this.healthCauses,
    required this.resetReason,
    required this.storageError,
    required this.bootLoadError,
    required this.uptimeMs,
    required this.hardwareMajor,
    required this.hardwareMinor,
    required this.digestAvailability,
    required this.firmwareDigest,
    required this.releaseLabel,
    required this.recoveryMode,
    required this.recoveryCause,
    required this.recoveryState,
    required this.recoveryFailure,
    required this.boots,
    required this.earlyCrashes,
    required this.updater,
    required this.storageAccess,
    required this.priorStage,
    required this.priorStageAtMs,
    required this.priorStageValid,
  });
  final int request,
      validity,
      healthRevision,
      healthState,
      healthCauses,
      resetReason,
      storageError,
      bootLoadError,
      uptimeMs,
      hardwareMajor,
      hardwareMinor,
      digestAvailability;
  final int recoveryMode,
      recoveryCause,
      recoveryState,
      recoveryFailure,
      boots,
      earlyCrashes,
      updater,
      storageAccess,
      priorStage,
      priorStageAtMs;
  final bool priorStageValid;
  final String? firmwareDigest;
  final String releaseLabel;
  static PublicHealthSnapshot decode(
    Uint8List bytes,
    int request, {
    required int lastStage,
  }) {
    if (bytes.length != 106 || bytes[0] != 2) {
      throw const FormatException('Invalid public support snapshot');
    }
    final d = ByteData.sublistView(bytes);
    if (d.getUint32(82, Endian.little) != request ||
        bytes[1] & ~15 != 0 ||
        bytes[4] > 3 ||
        bytes[20] > 3 ||
        bytes[53] > 28 ||
        bytes[86] > 1 ||
        bytes[87] > 5 ||
        bytes[88] > 8 ||
        bytes[89] > 2 ||
        bytes[98] > 3 ||
        bytes[99] > 2 ||
        bytes[105] > 1 ||
        (bytes[105] == 1 && bytes[100] > lastStage)) {
      throw const FormatException('Invalid public support fields');
    }
    if (d.getUint64(10, Endian.little) < 0) {
      throw const FormatException('Unsupported support uptime');
    }
    final label = bytes.sublist(54, 54 + bytes[53]);
    if (label.any((b) => b < 32 || b > 126)) {
      throw const FormatException('Invalid firmware label');
    }
    return PublicHealthSnapshot(
      request: request,
      validity: bytes[1],
      healthRevision: d.getUint16(2, Endian.little),
      healthState: bytes[4],
      healthCauses: d.getUint16(5, Endian.little),
      resetReason: bytes[7],
      storageError: bytes[8],
      bootLoadError: bytes[9],
      uptimeMs: d.getUint64(10, Endian.little),
      hardwareMajor: bytes[18],
      hardwareMinor: bytes[19],
      digestAvailability: bytes[20],
      firmwareDigest: bytes[20] == 2
          ? bytes
                .sublist(21, 53)
                .map((b) => b.toRadixString(16).padLeft(2, '0'))
                .join()
          : null,
      releaseLabel: ascii.decode(label),
      recoveryMode: bytes[86],
      recoveryCause: bytes[87],
      recoveryState: bytes[88],
      recoveryFailure: bytes[89],
      boots: d.getUint32(90, Endian.little),
      earlyCrashes: d.getUint32(94, Endian.little),
      updater: bytes[98],
      storageAccess: bytes[99],
      priorStage: bytes[100],
      priorStageAtMs: d.getUint32(101, Endian.little),
      priorStageValid: bytes[105] == 1,
    );
  }
}

/// Numeric values only. Product adapters supply labels and choose which
/// actions are eligible for inclusion in a reviewed report.
final class ActionSample {
  const ActionSample({
    required this.kind,
    required this.origin,
    required this.outcome,
    required this.sequence,
    required this.uptimeMs,
    required this.durationMs,
    required this.count,
    required this.secondCount,
  });
  final int kind, origin, outcome, sequence, uptimeMs, count, secondCount;
  final int? durationMs;
}

class SupportHistorySnapshot {
  const SupportHistorySnapshot({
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
  final List<ActionSample> actions;
  static SupportHistorySnapshot decode(
    Uint8List bytes,
    int request, {
    required int lastAction,
  }) {
    if (bytes.length < 80 ||
        bytes.length > 480 ||
        bytes[0] != 1 ||
        bytes[1] != 0) {
      throw const FormatException('Invalid support history');
    }
    final d = ByteData.sublistView(bytes);
    if (d.getUint32(2, Endian.little) != request ||
        bytes[6] > 1 ||
        bytes[7] > 20 ||
        bytes.length != 80 + bytes[7] * 20) {
      throw const FormatException('Invalid support history fields');
    }
    // Native Dart integers cannot represent uint64 values above INT64_MAX.
    // Reject an unrepresentable snapshot rather than print negative metrics.
    for (final at in [12, 20, 28, 36, 44, 52, 60]) {
      if (d.getUint64(at, Endian.little) < 0) {
        throw const FormatException('Unsupported support counter');
      }
    }
    final actions = <ActionSample>[];
    for (var i = 0; i < bytes[7]; i++) {
      final p = 80 + i * 20;
      final kind = bytes[p + 16], outcome = bytes[p + 17] & 15;
      if (kind < 1 ||
          kind > lastAction ||
          outcome > 8 ||
          bytes[p + 17] >> 4 > 2) {
        throw const FormatException('Unknown support action');
      }
      final at = d.getUint64(p, Endian.little);
      final sequence = d.getUint32(p + 8, Endian.little);
      if (at < 0 ||
          at > d.getUint64(28, Endian.little) ||
          sequence == 0 ||
          actions.any((a) => a.sequence == sequence) ||
          (actions.isNotEmpty && at < actions.last.uptimeMs)) {
        throw const FormatException('Invalid support chronology');
      }
      final duration = d.getUint32(p + 12, Endian.little);
      actions.add(
        ActionSample(
          sequence: sequence,
          uptimeMs: at,
          durationMs: duration == 0xffffffff ? null : duration,
          origin: bytes[p + 17] >> 4,
          kind: kind,
          outcome: outcome,
          count: bytes[p + 18],
          secondCount: bytes[p + 19],
        ),
      );
    }
    return SupportHistorySnapshot(
      available: bytes[6] == 1,
      omitted: d.getUint32(8, Endian.little),
      boots: d.getUint64(12, Endian.little),
      priorRuntimeMs: d.getUint64(20, Endian.little),
      uptimeMs: d.getUint64(28, Endian.little),
      savedCheckpointMs: d.getUint64(36, Endian.little),
      automaticSleeps: d.getUint64(44, Endian.little),
      manualSleeps: d.getUint64(52, Endian.little),
      otherSleeps: d.getUint64(60, Endian.little),
      saveTotal: d.getUint32(68, Endian.little),
      savesThisBoot: d.getUint32(72, Endian.little),
      errorsThisBoot: d.getUint32(76, Endian.little),
      actions: List.unmodifiable(actions),
    );
  }
}

/// Previous-boot crash clues. The wire format contains no stack contents.
class CrashEvidence {
  late final int flags, core, category, cause, pc, returnPc;
  late final int sampleMs, freeHeap, minHeap, stackBytes, otaReceived;
  late final String elfId;

  bool has(int flag) => flags & flag != 0;

  CrashEvidence.decode(
    Uint8List bytes, {
    required bool Function(int) executable,
    required bool Function(int core, int category, int flags, int cause)
    validPlatform,
  }) {
    if (bytes.length != 44 || bytes[0] != 1) {
      throw const FormatException('Invalid crash evidence');
    }
    final flags = bytes[1];
    final data = ByteData.sublistView(bytes);
    final words = <int>[
      for (var i = 0; i < 8; i++) data.getUint32(4 + i * 4, Endian.little),
    ];
    final elf = bytes.sublist(36);
    final classified = flags & 0x80 != 0;
    final abort = flags & 0x20 != 0;
    final reason = words[0];
    if ((flags & 0x81 == 0 && words[0] != 0) ||
        (classified && flags & 1 != 0) ||
        (abort && flags & 1 != 0) ||
        (abort && flags & 6 != 0 && !classified) ||
        (abort && flags & 4 != 0) ||
        (classified && !abort && flags & 6 != 0) ||
        !validPlatform(bytes[2], bytes[3], flags, reason) ||
        (flags & 2 == 0 ? words[1] != 0 : !executable(words[1])) ||
        (flags & 4 == 0 ? words[2] != 0 : !executable(words[2])) ||
        (flags & 8 == 0 && words.sublist(3, 7).any((v) => v != 0)) ||
        (flags & 16 == 0 && words[7] != 0) ||
        (flags & 64 == 0 && elf.any((v) => v != 0))) {
      throw const FormatException('Invalid crash evidence fields');
    }
    this.flags = flags;
    core = bytes[2];
    category = bytes[3];
    cause = words[0];
    pc = words[1];
    returnPc = words[2];
    sampleMs = words[3];
    freeHeap = words[4];
    minHeap = words[5];
    stackBytes = words[6];
    otaReceived = words[7];
    elfId = elf.map((v) => v.toRadixString(16).padLeft(2, '0')).join();
  }

  Map<String, Object> toJson() => <String, Object>{
    'version': 1,
    'flags': flags,
    'core': core,
    'category': category,
    if (has(1) && !has(32)) 'cause': cause,
    if (has(128)) 'classified_reason': cause,
    if (has(2)) 'pc': pc,
    if (has(4)) 'return_pc': returnPc,
    if (has(8)) ...<String, Object>{
      'sample_ms': sampleMs,
      'free_internal_heap': freeHeap,
      'min_internal_heap': minHeap,
      'loop_stack_min_bytes': stackBytes,
    },
    if (has(16)) 'ota_received': otaReceived,
    if (has(64)) 'elf_id': elfId,
  };
}

/// Check the envelope before handing product progress records to a decoder.
/// Only a correlated incident request can carry private crash evidence.
Uint8List? incidentExtension(
  Uint8List bytes,
  int request, {
  required int panicResetReason,
}) {
  final optedIn = request & 0xff000000 == 0xd1000000 && request & 0xffffff != 0;
  if ((bytes.length != 136 && !(optedIn && bytes.length == 180)) ||
      bytes[0] != 1 ||
      bytes[1] != 1) {
    throw const FormatException('Invalid support incident');
  }
  final d = ByteData.sublistView(bytes);
  if (d.getUint32(2, Endian.little) != request ||
      bytes[18] > 1 ||
      (bytes.length == 180 &&
          d.getUint32(6, Endian.little) != panicResetReason)) {
    throw const FormatException('Invalid incident request');
  }
  return bytes.length == 180 ? Uint8List.sublistView(bytes, 136) : null;
}
