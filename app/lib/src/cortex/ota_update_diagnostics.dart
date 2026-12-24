// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:convert';

const int otaUpdateDiagnosticsSchemaVersion = 1;
const int otaUpdateDiagnosticsMaximumBytes = 4096;

enum OtaDiagnosticStage {
  preparing,
  starting,
  transferring,
  finalizing,
  awaitingVerification,
  finished,
}

enum OtaDiagnosticOutcome {
  inProgress,
  preparationFailed,
  transferNotStarted,
  failed,
  pendingVerification,
  finalized,
  verified,
  differentImage,
  verificationFailed,
}

enum OtaDiagnosticRetryReason { none, readinessBusy, transferInterrupted }

class OtaPostBootDiagnostics {
  const OtaPostBootDiagnostics({
    required this.outcome,
    required this.elapsedMilliseconds,
  });

  final OtaDiagnosticOutcome outcome;
  final int elapsedMilliseconds;

  Map<String, Object> toJson() {
    if (!const {
          OtaDiagnosticOutcome.verified,
          OtaDiagnosticOutcome.differentImage,
          OtaDiagnosticOutcome.verificationFailed,
          OtaDiagnosticOutcome.pendingVerification,
        }.contains(outcome) ||
        elapsedMilliseconds < 0 ||
        elapsedMilliseconds > 0x7fffffff) {
      throw const FormatException('Invalid post-boot diagnostics.');
    }
    return <String, Object>{
      'outcome': outcome.name,
      'elapsedMilliseconds': elapsedMilliseconds,
    };
  }

  factory OtaPostBootDiagnostics.fromJson(Map<String, Object?> json) {
    final Object? rawOutcome = json['outcome'];
    final Object? rawElapsed = json['elapsedMilliseconds'];
    if (json.length != 2 || rawOutcome is! String || rawElapsed is! int) {
      throw const FormatException('Invalid post-boot diagnostics fields.');
    }
    final outcome = OtaUpdateDiagnostics._enumByName(
      OtaDiagnosticOutcome.values,
      rawOutcome,
    );
    final result = OtaPostBootDiagnostics(
      outcome: outcome,
      elapsedMilliseconds: rawElapsed,
    );
    result.toJson();
    return result;
  }
}

class OtaUpdateDiagnosticContext {
  const OtaUpdateDiagnosticContext({
    this.objectSubmissionCount,
    this.nativeTransportMilliseconds,
    this.grantWaitMilliseconds,
    this.admissionTailMilliseconds,
    this.selectedPacketCeilingBytes,
    this.preparationMilliseconds,
    this.retryCount,
  });

  final int? objectSubmissionCount;
  final int? nativeTransportMilliseconds;
  final int? grantWaitMilliseconds;
  final int? admissionTailMilliseconds;
  final int? selectedPacketCeilingBytes;
  final int? preparationMilliseconds;
  final int? retryCount;
}

/// Bounded local observations from one upload. It deliberately contains no
/// board, connection, package path, image digest, error text, or attempt ID.
class OtaUpdateDiagnostics {
  const OtaUpdateDiagnostics({
    required this.stage,
    required this.outcome,
    required this.totalBytes,
    required this.sentBytes,
    required this.confirmedRxBytes,
    required this.elapsedMilliseconds,
    this.startRxBytes = 0,
    this.beginMilliseconds = 0,
    this.beginControlMilliseconds = 0,
    this.streamMilliseconds = 0,
    this.finalRxWaitMilliseconds = 0,
    this.finalizeMilliseconds = 0,
    this.terminalMilliseconds = 0,
    this.transferMode = 'unknown',
    this.chunkBytes = 0,
    this.windowBytes = 0,
    this.burst = 0,
    this.reliableWriteCount = 0,
    this.reliableWriteMilliseconds = 0,
    this.maximumReliableWriteMilliseconds = 0,
    this.unreliableWriteCount = 0,
    this.unreliableWriteMilliseconds = 0,
    this.maximumUnreliableWriteMilliseconds = 0,
    this.creditWaitCount = 0,
    this.creditWaitMilliseconds = 0,
    this.maximumCreditWaitMilliseconds = 0,
    this.progressCount = 0,
    this.maximumProgressGapMilliseconds = 0,
    this.firmwareWriteBytes,
    this.firmwareWriteMilliseconds,
    this.firmwareTransportErrors,
    this.retryReason = OtaDiagnosticRetryReason.none,
    this.acceptedResumeBytes = 0,
    this.verificationMilliseconds,
    this.objectSubmissionCount,
    this.nativeTransportMilliseconds,
    this.grantWaitMilliseconds,
    this.admissionTailMilliseconds,
    this.selectedPacketCeilingBytes,
    this.preparationMilliseconds,
    this.retryCount,
  });

  final OtaDiagnosticStage stage;
  final OtaDiagnosticOutcome outcome;
  final int totalBytes;
  final int sentBytes;
  final int confirmedRxBytes;
  final int startRxBytes;
  final int elapsedMilliseconds;
  final int beginMilliseconds;
  final int beginControlMilliseconds;
  final int streamMilliseconds;
  final int finalRxWaitMilliseconds;
  final int finalizeMilliseconds;
  final int terminalMilliseconds;
  final String transferMode;
  final int chunkBytes;
  final int windowBytes;
  final int burst;
  final int reliableWriteCount;
  final int reliableWriteMilliseconds;
  final int maximumReliableWriteMilliseconds;
  final int unreliableWriteCount;
  final int unreliableWriteMilliseconds;
  final int maximumUnreliableWriteMilliseconds;
  final int creditWaitCount;
  final int creditWaitMilliseconds;
  final int maximumCreditWaitMilliseconds;
  final int progressCount;
  final int maximumProgressGapMilliseconds;
  final int? firmwareWriteBytes;
  final int? firmwareWriteMilliseconds;
  final int? firmwareTransportErrors;
  final OtaDiagnosticRetryReason retryReason;
  final int acceptedResumeBytes;
  final int? verificationMilliseconds;
  final int? objectSubmissionCount;
  final int? nativeTransportMilliseconds;
  final int? grantWaitMilliseconds;
  final int? admissionTailMilliseconds;
  final int? selectedPacketCeilingBytes;
  final int? preparationMilliseconds;
  final int? retryCount;

  int get outstandingBytes =>
      (sentBytes - confirmedRxBytes).clamp(0, totalBytes);

  int? get availableCreditBytes => windowBytes <= 0
      ? null
      : (windowBytes - outstandingBytes).clamp(0, windowBytes);

  factory OtaUpdateDiagnostics.initial({required int totalBytes}) =>
      OtaUpdateDiagnostics(
        stage: OtaDiagnosticStage.preparing,
        outcome: OtaDiagnosticOutcome.inProgress,
        totalBytes: totalBytes.clamp(0, 0x7fffffff).toInt(),
        sentBytes: 0,
        confirmedRxBytes: 0,
        elapsedMilliseconds: 0,
      );

  int? get throughputBytesPerSecond {
    final int newBytes = confirmedRxBytes - startRxBytes;
    if (newBytes <= 0 || streamMilliseconds <= 0) return null;
    return (newBytes * 1000) ~/ streamMilliseconds;
  }

  OtaUpdateDiagnostics withContext(OtaUpdateDiagnosticContext context) =>
      OtaUpdateDiagnostics(
        stage: stage,
        outcome: outcome,
        totalBytes: totalBytes,
        sentBytes: sentBytes,
        confirmedRxBytes: confirmedRxBytes,
        startRxBytes: startRxBytes,
        elapsedMilliseconds: elapsedMilliseconds,
        beginMilliseconds: beginMilliseconds,
        beginControlMilliseconds: beginControlMilliseconds,
        streamMilliseconds: streamMilliseconds,
        finalRxWaitMilliseconds: finalRxWaitMilliseconds,
        finalizeMilliseconds: finalizeMilliseconds,
        terminalMilliseconds: terminalMilliseconds,
        transferMode: transferMode,
        chunkBytes: chunkBytes,
        windowBytes: windowBytes,
        burst: burst,
        reliableWriteCount: reliableWriteCount,
        reliableWriteMilliseconds: reliableWriteMilliseconds,
        maximumReliableWriteMilliseconds: maximumReliableWriteMilliseconds,
        unreliableWriteCount: unreliableWriteCount,
        unreliableWriteMilliseconds: unreliableWriteMilliseconds,
        maximumUnreliableWriteMilliseconds: maximumUnreliableWriteMilliseconds,
        creditWaitCount: creditWaitCount,
        creditWaitMilliseconds: creditWaitMilliseconds,
        maximumCreditWaitMilliseconds: maximumCreditWaitMilliseconds,
        progressCount: progressCount,
        maximumProgressGapMilliseconds: maximumProgressGapMilliseconds,
        firmwareWriteBytes: firmwareWriteBytes,
        firmwareWriteMilliseconds: firmwareWriteMilliseconds,
        firmwareTransportErrors: firmwareTransportErrors,
        retryReason: retryReason,
        acceptedResumeBytes: acceptedResumeBytes,
        verificationMilliseconds: verificationMilliseconds,
        objectSubmissionCount: context.objectSubmissionCount,
        nativeTransportMilliseconds: context.nativeTransportMilliseconds,
        grantWaitMilliseconds: context.grantWaitMilliseconds,
        admissionTailMilliseconds: context.admissionTailMilliseconds,
        selectedPacketCeilingBytes: context.selectedPacketCeilingBytes,
        preparationMilliseconds: context.preparationMilliseconds,
        retryCount: context.retryCount,
      );

  Map<String, Object?> toJson() {
    validate();
    return <String, Object?>{
      'schema': otaUpdateDiagnosticsSchemaVersion,
      'stage': stage.name,
      'outcome': outcome.name,
      'totalBytes': totalBytes,
      'sentBytes': sentBytes,
      'confirmedRxBytes': confirmedRxBytes,
      'startRxBytes': startRxBytes,
      'elapsedMilliseconds': elapsedMilliseconds,
      'beginMilliseconds': beginMilliseconds,
      'beginControlMilliseconds': beginControlMilliseconds,
      'streamMilliseconds': streamMilliseconds,
      'finalRxWaitMilliseconds': finalRxWaitMilliseconds,
      'finalizeMilliseconds': finalizeMilliseconds,
      'terminalMilliseconds': terminalMilliseconds,
      'transferMode': transferMode,
      'chunkBytes': chunkBytes,
      'windowBytes': windowBytes,
      'burst': burst,
      'reliableWriteCount': reliableWriteCount,
      'reliableWriteMilliseconds': reliableWriteMilliseconds,
      'maximumReliableWriteMilliseconds': maximumReliableWriteMilliseconds,
      'unreliableWriteCount': unreliableWriteCount,
      'unreliableWriteMilliseconds': unreliableWriteMilliseconds,
      'maximumUnreliableWriteMilliseconds': maximumUnreliableWriteMilliseconds,
      'creditWaitCount': creditWaitCount,
      'creditWaitMilliseconds': creditWaitMilliseconds,
      'maximumCreditWaitMilliseconds': maximumCreditWaitMilliseconds,
      'progressCount': progressCount,
      'maximumProgressGapMilliseconds': maximumProgressGapMilliseconds,
      if (firmwareWriteBytes != null) 'firmwareWriteBytes': firmwareWriteBytes,
      if (firmwareWriteMilliseconds != null)
        'firmwareWriteMilliseconds': firmwareWriteMilliseconds,
      if (firmwareTransportErrors != null)
        'firmwareTransportErrors': firmwareTransportErrors,
      'retryReason': retryReason.name,
      'acceptedResumeBytes': acceptedResumeBytes,
      if (verificationMilliseconds != null)
        'verificationMilliseconds': verificationMilliseconds,
      if (objectSubmissionCount != null)
        'objectSubmissionCount': objectSubmissionCount,
      if (nativeTransportMilliseconds != null)
        'nativeTransportMilliseconds': nativeTransportMilliseconds,
      if (grantWaitMilliseconds != null)
        'grantWaitMilliseconds': grantWaitMilliseconds,
      if (admissionTailMilliseconds != null)
        'admissionTailMilliseconds': admissionTailMilliseconds,
      if (selectedPacketCeilingBytes != null)
        'selectedPacketCeilingBytes': selectedPacketCeilingBytes,
      if (preparationMilliseconds != null)
        'preparationMilliseconds': preparationMilliseconds,
      if (retryCount != null) 'retryCount': retryCount,
    };
  }

  factory OtaUpdateDiagnostics.fromJson(Map<String, Object?> json) {
    const requiredKeys = <String>{
      'schema',
      'stage',
      'outcome',
      'totalBytes',
      'sentBytes',
      'confirmedRxBytes',
      'startRxBytes',
      'elapsedMilliseconds',
      'beginMilliseconds',
      'beginControlMilliseconds',
      'streamMilliseconds',
      'finalRxWaitMilliseconds',
      'finalizeMilliseconds',
      'terminalMilliseconds',
      'transferMode',
      'chunkBytes',
      'windowBytes',
      'burst',
      'reliableWriteCount',
      'reliableWriteMilliseconds',
      'maximumReliableWriteMilliseconds',
      'unreliableWriteCount',
      'unreliableWriteMilliseconds',
      'maximumUnreliableWriteMilliseconds',
      'creditWaitCount',
      'creditWaitMilliseconds',
      'maximumCreditWaitMilliseconds',
      'progressCount',
      'maximumProgressGapMilliseconds',
      'retryReason',
      'acceptedResumeBytes',
    };
    const optionalKeys = <String>{
      'firmwareWriteBytes',
      'firmwareWriteMilliseconds',
      'firmwareTransportErrors',
      'verificationMilliseconds',
      'objectSubmissionCount',
      'nativeTransportMilliseconds',
      'grantWaitMilliseconds',
      'admissionTailMilliseconds',
      'selectedPacketCeilingBytes',
      'preparationMilliseconds',
      'retryCount',
    };
    if (json.keys.any(
          (key) => !requiredKeys.contains(key) && !optionalKeys.contains(key),
        ) ||
        requiredKeys.any((key) => !json.containsKey(key)) ||
        json['schema'] != otaUpdateDiagnosticsSchemaVersion ||
        json['stage'] is! String ||
        json['outcome'] is! String ||
        json['retryReason'] is! String ||
        json['transferMode'] is! String) {
      throw const FormatException('Invalid update diagnostics header.');
    }
    final stage = _enumByName(OtaDiagnosticStage.values, json['stage']);
    final outcome = _enumByName(OtaDiagnosticOutcome.values, json['outcome']);
    final retry = _enumByName(
      OtaDiagnosticRetryReason.values,
      json['retryReason'],
    );
    final mode = json['transferMode']! as String;
    if (!const {'unknown', 'compact', 'negotiated'}.contains(mode)) {
      throw const FormatException('Invalid update diagnostics transfer mode.');
    }
    int value(String key) {
      final Object? raw = json[key];
      if (raw is! int) throw FormatException('Invalid update metric: $key.');
      return raw;
    }

    int? optional(String key) {
      final Object? raw = json[key];
      if (raw != null && raw is! int) {
        throw FormatException('Invalid optional update metric: $key.');
      }
      return raw as int?;
    }

    final result = OtaUpdateDiagnostics(
      stage: stage,
      outcome: outcome,
      totalBytes: value('totalBytes'),
      sentBytes: value('sentBytes'),
      confirmedRxBytes: value('confirmedRxBytes'),
      startRxBytes: value('startRxBytes'),
      elapsedMilliseconds: value('elapsedMilliseconds'),
      beginMilliseconds: value('beginMilliseconds'),
      beginControlMilliseconds: value('beginControlMilliseconds'),
      streamMilliseconds: value('streamMilliseconds'),
      finalRxWaitMilliseconds: value('finalRxWaitMilliseconds'),
      finalizeMilliseconds: value('finalizeMilliseconds'),
      terminalMilliseconds: value('terminalMilliseconds'),
      transferMode: mode,
      chunkBytes: value('chunkBytes'),
      windowBytes: value('windowBytes'),
      burst: value('burst'),
      reliableWriteCount: value('reliableWriteCount'),
      reliableWriteMilliseconds: value('reliableWriteMilliseconds'),
      maximumReliableWriteMilliseconds: value(
        'maximumReliableWriteMilliseconds',
      ),
      unreliableWriteCount: value('unreliableWriteCount'),
      unreliableWriteMilliseconds: value('unreliableWriteMilliseconds'),
      maximumUnreliableWriteMilliseconds: value(
        'maximumUnreliableWriteMilliseconds',
      ),
      creditWaitCount: value('creditWaitCount'),
      creditWaitMilliseconds: value('creditWaitMilliseconds'),
      maximumCreditWaitMilliseconds: value('maximumCreditWaitMilliseconds'),
      progressCount: value('progressCount'),
      maximumProgressGapMilliseconds: value('maximumProgressGapMilliseconds'),
      firmwareWriteBytes: optional('firmwareWriteBytes'),
      firmwareWriteMilliseconds: optional('firmwareWriteMilliseconds'),
      firmwareTransportErrors: optional('firmwareTransportErrors'),
      retryReason: retry,
      acceptedResumeBytes: value('acceptedResumeBytes'),
      verificationMilliseconds: optional('verificationMilliseconds'),
      objectSubmissionCount: optional('objectSubmissionCount'),
      nativeTransportMilliseconds: optional('nativeTransportMilliseconds'),
      grantWaitMilliseconds: optional('grantWaitMilliseconds'),
      admissionTailMilliseconds: optional('admissionTailMilliseconds'),
      selectedPacketCeilingBytes: optional('selectedPacketCeilingBytes'),
      preparationMilliseconds: optional('preparationMilliseconds'),
      retryCount: optional('retryCount'),
    );
    result.validate();
    return result;
  }

  void validate() {
    const int maximumMetric = 0x7fffffff;
    final values = <int>[
      totalBytes,
      sentBytes,
      confirmedRxBytes,
      startRxBytes,
      elapsedMilliseconds,
      beginMilliseconds,
      beginControlMilliseconds,
      streamMilliseconds,
      finalRxWaitMilliseconds,
      finalizeMilliseconds,
      terminalMilliseconds,
      chunkBytes,
      windowBytes,
      burst,
      reliableWriteCount,
      reliableWriteMilliseconds,
      maximumReliableWriteMilliseconds,
      unreliableWriteCount,
      unreliableWriteMilliseconds,
      maximumUnreliableWriteMilliseconds,
      creditWaitCount,
      creditWaitMilliseconds,
      maximumCreditWaitMilliseconds,
      progressCount,
      maximumProgressGapMilliseconds,
      acceptedResumeBytes,
      if (firmwareWriteBytes != null) firmwareWriteBytes!,
      if (firmwareWriteMilliseconds != null) firmwareWriteMilliseconds!,
      if (firmwareTransportErrors != null) firmwareTransportErrors!,
      if (verificationMilliseconds != null) verificationMilliseconds!,
      if (objectSubmissionCount != null) objectSubmissionCount!,
      if (nativeTransportMilliseconds != null) nativeTransportMilliseconds!,
      if (grantWaitMilliseconds != null) grantWaitMilliseconds!,
      if (admissionTailMilliseconds != null) admissionTailMilliseconds!,
      if (selectedPacketCeilingBytes != null) selectedPacketCeilingBytes!,
      if (preparationMilliseconds != null) preparationMilliseconds!,
      if (retryCount != null) retryCount!,
    ];
    if (values.any((value) => value < 0 || value > maximumMetric) ||
        sentBytes > totalBytes ||
        confirmedRxBytes > totalBytes ||
        startRxBytes > totalBytes ||
        acceptedResumeBytes > totalBytes ||
        confirmedRxBytes > sentBytes && stage != OtaDiagnosticStage.preparing) {
      throw const FormatException('Update diagnostics are out of range.');
    }
  }

  static T _enumByName<T extends Enum>(List<T> values, Object? name) {
    for (final value in values) {
      if (value.name == name) return value;
    }
    throw const FormatException('Unsupported update diagnostics enum.');
  }
}

String encodeOtaUpdateDiagnostics(OtaUpdateDiagnostics diagnostics) {
  final encoded = '${jsonEncode(diagnostics.toJson())}\n';
  if (utf8.encode(encoded).length > otaUpdateDiagnosticsMaximumBytes) {
    throw const FormatException('Update diagnostics exceed their size bound.');
  }
  return encoded;
}
