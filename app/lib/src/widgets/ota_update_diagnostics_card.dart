import 'package:flutter/material.dart';

import '../../l10n/generated/app_localizations.dart';
import '../services/ota/ota_update_diagnostics.dart';
import '../services/ota/ota_update_diagnostics_store.dart';

/// Labels are injected so the owning screen can use its app-localized copy.
class OtaUpdateDiagnosticsLabels {
  const OtaUpdateDiagnosticsLabels({
    required this.title,
    required this.unavailable,
    required this.empty,
    required this.lastUpload,
    required this.confirmed,
    required this.transferRate,
    required this.uploadTime,
    required this.streamTime,
    required this.negotiatedTransfer,
    required this.availableCredit,
    required this.creditWaits,
    required this.progressGaps,
    required this.boardWrite,
    required this.retryReason,
    required this.packetCeiling,
    required this.objectSubmissions,
    required this.nativeTransport,
    required this.grantWait,
    required this.admissionTail,
    required this.preparation,
    required this.retries,
    required this.lastVerification,
    required this.stages,
    required this.outcomes,
    required this.retryReasons,
  });

  factory OtaUpdateDiagnosticsLabels.fromAppLocalizations(
    AppLocalizations strings,
  ) => OtaUpdateDiagnosticsLabels(
    title: strings.otaDiagnosticsTitle,
    unavailable: strings.otaDiagnosticsUnavailable,
    empty: strings.otaDiagnosticsEmpty,
    lastUpload: strings.otaDiagnosticsLastUpload,
    confirmed: strings.otaDiagnosticsConfirmed,
    transferRate: strings.otaDiagnosticsTransferRate,
    uploadTime: strings.otaDiagnosticsUploadTime,
    streamTime: strings.otaDiagnosticsStreamTime,
    negotiatedTransfer: strings.otaDiagnosticsNegotiatedTransfer,
    availableCredit: strings.otaDiagnosticsAvailableCredit,
    creditWaits: strings.otaDiagnosticsCreditWaits,
    progressGaps: strings.otaDiagnosticsProgressGap,
    boardWrite: strings.otaDiagnosticsBoardWrite,
    retryReason: strings.otaDiagnosticsRetryReason,
    packetCeiling: strings.otaDiagnosticsPacketCeiling,
    objectSubmissions: strings.otaDiagnosticsObjectSubmissions,
    nativeTransport: strings.otaDiagnosticsNativeTransport,
    grantWait: strings.otaDiagnosticsGrantWait,
    admissionTail: strings.otaDiagnosticsAdmissionTail,
    preparation: strings.otaDiagnosticsPreparation,
    retries: strings.otaDiagnosticsRetries,
    lastVerification: strings.otaDiagnosticsLastVerification,
    stages: <OtaDiagnosticStage, String>{
      OtaDiagnosticStage.preparing: strings.preparingUpdate,
      OtaDiagnosticStage.starting: strings.startingInstallation,
      OtaDiagnosticStage.transferring: strings.installingUpdate,
      OtaDiagnosticStage.finalizing: strings.waitingUpdateVerification,
      OtaDiagnosticStage.awaitingVerification:
          strings.waitingUpdateVerification,
      OtaDiagnosticStage.finished: '',
    },
    outcomes: <OtaDiagnosticOutcome, String>{
      OtaDiagnosticOutcome.inProgress: strings.installingUpdate,
      OtaDiagnosticOutcome.preparationFailed: strings.updateBeforeUploadFailed,
      OtaDiagnosticOutcome.transferNotStarted: strings.updateBeforeUploadFailed,
      OtaDiagnosticOutcome.failed: strings.updateFailedRecovery,
      OtaDiagnosticOutcome.pendingVerification:
          strings.waitingUpdateVerification,
      OtaDiagnosticOutcome.finalized: strings.waitingUpdateVerification,
      OtaDiagnosticOutcome.verified: strings.updateVerified,
      OtaDiagnosticOutcome.differentImage: strings.updateMismatchRecovery,
      OtaDiagnosticOutcome.verificationFailed:
          strings.provenanceUnverifiedTitle,
    },
    retryReasons: <OtaDiagnosticRetryReason, String>{
      OtaDiagnosticRetryReason.none: '',
      OtaDiagnosticRetryReason.readinessBusy: strings.updatePersistNotReady,
      OtaDiagnosticRetryReason.transferInterrupted:
          strings.updateFailedRecovery,
    },
  );

  final String title;
  final String unavailable;
  final String empty;
  final String lastUpload;
  final String confirmed;
  final String transferRate;
  final String uploadTime;
  final String streamTime;
  final String negotiatedTransfer;
  final String availableCredit;
  final String creditWaits;
  final String progressGaps;
  final String boardWrite;
  final String retryReason;
  final String packetCeiling;
  final String objectSubmissions;
  final String nativeTransport;
  final String grantWait;
  final String admissionTail;
  final String preparation;
  final String retries;
  final String lastVerification;
  final Map<OtaDiagnosticStage, String> stages;
  final Map<OtaDiagnosticOutcome, String> outcomes;
  final Map<OtaDiagnosticRetryReason, String> retryReasons;
}

/// Read-only presentation for the saved local OTA summary.
class OtaUpdateDiagnosticsCard extends StatelessWidget {
  const OtaUpdateDiagnosticsCard({
    super.key,
    required this.result,
    this.labels,
  });

  final OtaDiagnosticsReadResult result;
  final OtaUpdateDiagnosticsLabels? labels;

  @override
  Widget build(BuildContext context) {
    final OtaUpdateDiagnostics? upload = result.latestUpload;
    final OtaPostBootDiagnostics? verification = result.lastVerification;
    final OtaUpdateDiagnosticsLabels labels =
        this.labels ??
        OtaUpdateDiagnosticsLabels.fromAppLocalizations(
          AppLocalizations.of(context),
        );
    return Card(
      child: ExpansionTile(
        title: Text(labels.title),
        childrenPadding: const EdgeInsets.fromLTRB(16, 0, 16, 16),
        children: <Widget>[
          ConstrainedBox(
            constraints: const BoxConstraints(maxHeight: 360),
            child: SingleChildScrollView(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: <Widget>[
                  if (result.availability ==
                      OtaDiagnosticsAvailability.unavailable)
                    _row(labels.unavailable, '')
                  else if (upload == null && verification == null)
                    _row(labels.empty, '')
                  else ...<Widget>[
                    if (upload != null) ...<Widget>[
                      _row(
                        labels.lastUpload,
                        upload.stage == OtaDiagnosticStage.finished
                            ? labels.outcomes[upload.outcome] ??
                                  labels.outcomes[OtaDiagnosticOutcome
                                      .failed] ??
                                  ''
                            : labels.stages[upload.stage] ?? '',
                      ),
                      _row(
                        labels.confirmed,
                        '${upload.confirmedRxBytes} / ${upload.totalBytes} bytes',
                      ),
                      if (upload.throughputBytesPerSecond case final rate?)
                        _row(labels.transferRate, '$rate bytes/s'),
                      if (upload.elapsedMilliseconds > 0)
                        _row(
                          labels.uploadTime,
                          '${upload.elapsedMilliseconds} ms',
                        ),
                      if (upload.streamMilliseconds > 0)
                        _row(
                          labels.streamTime,
                          '${upload.streamMilliseconds} ms',
                        ),
                      if (upload.chunkBytes > 0)
                        _row(
                          labels.negotiatedTransfer,
                          '${upload.chunkBytes} B chunks · ${upload.windowBytes} B window',
                        ),
                      if (upload.availableCreditBytes case final credit?)
                        _row(labels.availableCredit, '$credit bytes'),
                      if (upload.creditWaitCount > 0)
                        _row(
                          labels.creditWaits,
                          '${upload.creditWaitCount} · ${upload.creditWaitMilliseconds} ms',
                        ),
                      if (upload.maximumProgressGapMilliseconds > 0)
                        _row(
                          labels.progressGaps,
                          '${upload.maximumProgressGapMilliseconds} ms',
                        ),
                      if (upload.firmwareWriteBytes != null)
                        _row(labels.boardWrite, _boardWriteValue(upload)),
                      if (upload.retryReason != OtaDiagnosticRetryReason.none)
                        _row(
                          labels.retryReason,
                          labels.retryReasons[upload.retryReason] ?? '',
                        ),
                      if (upload.selectedPacketCeilingBytes case final ceiling?)
                        _row(labels.packetCeiling, '$ceiling bytes'),
                      if (upload.objectSubmissionCount case final submissions?)
                        _row(labels.objectSubmissions, '$submissions'),
                      if (upload.nativeTransportMilliseconds
                          case final nativeMs?)
                        _row(labels.nativeTransport, '$nativeMs ms'),
                      if (upload.grantWaitMilliseconds case final grantMs?)
                        _row(labels.grantWait, '$grantMs ms'),
                      if (upload.admissionTailMilliseconds case final tailMs?)
                        _row(labels.admissionTail, '$tailMs ms'),
                      if (upload.preparationMilliseconds case final prepareMs?)
                        _row(labels.preparation, '$prepareMs ms'),
                      if (upload.retryCount case final retryCount?)
                        _row(labels.retries, '$retryCount'),
                    ],
                    if (verification != null)
                      _row(
                        labels.lastVerification,
                        '${labels.outcomes[verification.outcome] ?? labels.outcomes[OtaDiagnosticOutcome.verificationFailed] ?? ''} · '
                        '${verification.elapsedMilliseconds} ms',
                      ),
                  ],
                ],
              ),
            ),
          ),
        ],
      ),
    );
  }

  Widget _row(String label, String value) => ListTile(
    dense: true,
    contentPadding: EdgeInsets.zero,
    title: Text(label),
    subtitle: value.isEmpty ? null : SelectableText(value),
  );

  String _boardWriteValue(OtaUpdateDiagnostics upload) {
    final int? milliseconds = upload.firmwareWriteMilliseconds;
    final String duration = milliseconds == null ? '' : ' · $milliseconds ms';
    return '${upload.firmwareWriteBytes} bytes$duration';
  }
}
