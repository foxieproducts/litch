// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';

import '../../cortex/ota_upload.dart';
import '../connection_ota_codec.dart';
import 'ota_status_event.dart';
import 'ota_update_diagnostics.dart';

export '../../cortex/ota_upload.dart'
    show OtaControlSender, OtaChunkSender, OtaTransferInterrupted;

typedef LitchFirmwareUploadOptions = OtaUploadOptions;

/// The sender only establishes that the board accepted the write transaction.
/// A rebooting board must be checked again before the UI can call an update
/// successful.
sealed class OtaUploadResult {
  const OtaUploadResult(this.message);

  final String message;
}

class OtaUploadFinalized extends OtaUploadResult {
  const OtaUploadFinalized(super.message, {required this.connectionToken});

  final int connectionToken;
}

class OtaUploadPendingVerification extends OtaUploadResult {
  const OtaUploadPendingVerification(
    super.message, {
    required this.connectionToken,
  });

  final int connectionToken;
}

class OtaUploadFailed extends OtaUploadResult {
  const OtaUploadFailed(
    super.message, {
    this.detail = '',
    this.retryableTransfer = false,
    this.retryableReadiness = false,
    this.confirmedRxBytes = 0,
    this.acceptedResumeBytes = 0,
    this.checkpoint,
  });

  final String detail;

  /// A transient image-transfer interruption before End could be submitted.
  /// The caller must reauthorize the same board and start a new full attempt.
  final bool retryableTransfer;

  /// No transaction was acquired. Recheck readiness before retrying.
  final bool retryableReadiness;

  /// Board-confirmed bytes from this interrupted, pre-End attempt only.
  final int confirmedRxBytes;

  /// Exact nonzero start accepted by a verified `resumed: 1` Begin reply.
  final int acceptedResumeBytes;
  final OtaResumeCheckpoint? checkpoint;
}

/// In-memory, single-action retry authority. The service rechecks the owner,
/// artifact and source selector before using this offer on a fresh session.
class OtaResumeCheckpoint {
  const OtaResumeCheckpoint({
    required this.confirmedRxBytes,
    required this.acceptedResumeBytes,
    required this.deviceId,
    required this.ownerIdentity,
    required this.artifactSha256,
    required this.sourceSlot,
    required this.sourceSector,
    required this.sourceSequence,
    required this.sourceBootNonce,
  });

  final int confirmedRxBytes, acceptedResumeBytes;
  final int sourceSlot, sourceSector, sourceSequence;
  final String deviceId, ownerIdentity, artifactSha256;
  final String sourceBootNonce;
}

class LitchFirmwareUploader {
  // Native batches and the independent peer-admission window are bounded.
  static const int sharedDataBurstLimit = 8;
  static const int sharedDataOutstandingLimit = 16;

  LitchFirmwareUploader({
    required this.connectionToken,
    required Stream<OtaStatusEvent> events,
    required OtaControlSender sendControl,
    required OtaChunkSender writeChunk,
    Stream<void>? disconnects,
    this.beforeEnd,
    this.beforeResumeOffer,
    this.flushPendingChunks,
    this.finishPendingChunks,
    this.options = const LitchFirmwareUploadOptions(),
  }) : _events = events,
       _sendControl = sendControl,
       _writeChunk = writeChunk,
       _disconnects = disconnects;

  final Stream<OtaStatusEvent> _events;
  final int connectionToken;
  final OtaControlSender _sendControl;
  final OtaChunkSender _writeChunk;
  final Stream<void>? _disconnects;
  final LitchFirmwareUploadOptions options;
  // Must durably retain the exact admitted attempt before End can be submitted.
  // Nullable only for source compatibility: absence prevents finalization.
  final Future<void> Function()? beforeEnd;
  final Future<void> Function()? beforeResumeOffer;
  // Shared adapters may buffer chunks until a native batch boundary.
  final Future<void> Function()? flushPendingChunks;
  // Drains all peer admissions after the final batch, before final Rx/End.
  final Future<void> Function()? finishPendingChunks;

  Future<OtaUploadResult> upload({
    required File firmwareFile,
    required int totalBytes,
    int resumeConfirmedBytes = 0,

    /// Reports monotonically confirmed board RX for the accepted stream.
    void Function(double progress)? onProgress,
    void Function(String status)? onStatus,
    // One bounded diagnostic record; never a user-facing status or success gate.
    void Function(String summary)? onDiagnostics,
    void Function(OtaUpdateDiagnostics snapshot)? onDiagnosticSnapshot,
  }) async {
    final transfer = CortexFirmwareUploader(
      connectionToken: connectionToken,
      events: _events
          .map(_receipt)
          .where((event) => event != null)
          .cast<OtaReceipt>(),
      sendControl: _sendControl,
      writeChunk: _writeChunk,
      disconnects: _disconnects,
      maximumControlBytes: ConnectionOtaCodec.maximumControlBytes,
      beforeEnd: beforeEnd,
      beginRejectionMessage: _beginTerminalMessage,
      flushPendingChunks: flushPendingChunks,
      finishPendingChunks: finishPendingChunks,
      options: options,
    );
    final result = await transfer.upload(
      totalBytes: totalBytes,
      openImage: (offset) => _FirmwareReader.open(firmwareFile, offset),
      prepareResume: resumeConfirmedBytes <= 0
          ? null
          : () =>
                _prepareResume(firmwareFile, totalBytes, resumeConfirmedBytes),
      onProgress: onProgress,
      onStatus: onStatus,
      onDiagnostics: onDiagnostics,
      onDiagnosticSnapshot: onDiagnosticSnapshot,
    );
    return switch (result) {
      OtaTransferFinalized() => OtaUploadFinalized(
        result.message,
        connectionToken: result.connectionToken,
      ),
      OtaTransferPendingVerification() => OtaUploadPendingVerification(
        result.message,
        connectionToken: result.connectionToken,
      ),
      OtaTransferFailed() => OtaUploadFailed(
        result.message,
        detail: result.detail,
        retryableTransfer: result.retryableTransfer,
        retryableReadiness: result.retryableReadiness,
        confirmedRxBytes: result.confirmedRxBytes,
        acceptedResumeBytes: result.acceptedResumeBytes,
      ),
    };
  }

  // Identity, boot proof and diagnostics share this channel. They do not
  // acknowledge transfer bytes and cannot complete the upload.
  static OtaReceipt? _receipt(OtaStatusEvent event) {
    final kind = switch (event.kind) {
      OtaStatusKind.begin => OtaReceiptKind.begin,
      OtaStatusKind.progress => OtaReceiptKind.progress,
      OtaStatusKind.error => OtaReceiptKind.error,
      OtaStatusKind.aborted => OtaReceiptKind.aborted,
      OtaStatusKind.done => OtaReceiptKind.done,
      _ => null,
    };
    if (kind == null) return null;
    return OtaReceipt(
      kind,
      payload: event.payload,
      detail: event.detail,
      refusedWhileBusy: event.detail == 'busy_digest',
      retryableTransfer: const {
        'write_failed',
        'queue_full',
        'timeout',
      }.contains(event.detail),
      rxBytes: event.rxBytes,
      firmwareWriteBytes: event.firmwareWriteBytes,
      firmwareWriteMilliseconds: event.firmwareWriteMilliseconds,
      firmwareTransportErrors: event.firmwareTransportErrors,
    );
  }

  Future<OtaResumePrefix?> _prepareResume(
    File firmwareFile,
    int totalBytes,
    int confirmedBytes,
  ) async {
    // This flash backend may keep its last complete sector in RAM.
    final candidate = otaResumeOffset(
      confirmedBytes,
      totalBytes,
      sectorBytes: 4096,
    );
    if (candidate == 0) return null;
    var prefixCrc = 0xffffffff;
    try {
      var prefixBytes = 0;
      final header = await firmwareFile
          .openRead(0, 16)
          .fold<List<int>>(<int>[], (out, chunk) => out..addAll(chunk));
      if (header.length != 16) throw StateError('Invalid firmware header.');
      final digest = await sha256
          .bind(
            firmwareFile.openRead(0, candidate).map((chunk) {
              prefixBytes += chunk.length;
              prefixCrc = CortexFirmwareUploader.updateCrc32(prefixCrc, chunk);
              return chunk;
            }),
          )
          .first;
      if (prefixBytes != candidate) {
        throw StateError('Incomplete firmware prefix.');
      }
      final resumeOffer =
          '${candidate.toRadixString(16).padLeft(8, '0')}'
          '${header.map((b) => b.toRadixString(16).padLeft(2, '0')).join()}'
          '${digest.toString()}';
      await beforeResumeOffer?.call();
      return OtaResumePrefix(
        offset: candidate,
        crcState: prefixCrc,
        offer: resumeOffer,
      );
    } on FileSystemException {
      throw const OtaImageReadFailure();
    }
  }

  String _beginTerminalMessage(OtaReceipt terminal) {
    if (terminal.kind == OtaReceiptKind.aborted) {
      return 'The board canceled the update. Try again.';
    }
    if (terminal.kind != OtaReceiptKind.error) {
      return 'The board returned an unexpected update result. Reconnect it and try again.';
    }
    return switch (terminal.detail) {
      'busy_digest' =>
        'The board is checking its installed software. Wait a moment and try again.',
      'busy_store_clear' ||
      'busy_test' => 'The board is busy. Wait a moment and try again.',
      'reboot_pending' ||
      'reboot_wait' => 'The board is restarting. Reconnect it, then try again.',
      'image_too_large' || 'image_large' =>
        'This update does not fit on this board. Contact support for help.',
      _ => 'The board could not start the update. Contact support for help.',
    };
  }
}

final class _FirmwareReader implements OtaImageReader {
  _FirmwareReader(this._file);
  final RandomAccessFile _file;

  static Future<_FirmwareReader> open(File file, int offset) async {
    try {
      final reader = await file.open();
      try {
        if (offset != 0) await reader.setPosition(offset);
        return _FirmwareReader(reader);
      } catch (_) {
        await reader.close();
        rethrow;
      }
    } on FileSystemException {
      throw const OtaImageReadFailure();
    }
  }

  @override
  Future<Uint8List> read(int count) async {
    try {
      return await _file.read(count);
    } on FileSystemException {
      throw const OtaImageReadFailure();
    }
  }

  @override
  Future<void> close() => _file.close();
}
