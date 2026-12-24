// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'ota_update_diagnostics.dart';

/// A fresh sequential reader positioned at the offset accepted by the peer.
/// Each read returns independent storage retained by the transport as needed.
abstract interface class OtaImageReader {
  Future<Uint8List> read(int count);
  Future<void> close();
}

class OtaImageReadFailure implements Exception {
  const OtaImageReadFailure();
}

/// Already authorized by the consumer. The peer still has to prove exact
/// acceptance. The CRC is the running state before the final complement.
final class OtaResumePrefix {
  const OtaResumePrefix({
    required this.offset,
    required this.crcState,
    required this.offer,
  });
  final int offset, crcState;
  final String offer;
}

/// Leave the most recently acknowledged sector out of the offer when the
/// backend may still hold that sector in a volatile write buffer.
int otaResumeOffset(int confirmed, int total, {required int sectorBytes}) {
  if (sectorBytes <= 0) throw ArgumentError.value(sectorBytes, 'sectorBytes');
  if (total <= 1 || confirmed <= 0) return 0;
  final sectors = confirmed.clamp(0, total - 1) ~/ sectorBytes;
  return sectors < 2 ? 0 : (sectors - 1) * sectorBytes;
}

/// One budget per user action. Only a strictly advancing, verified prefix
/// can replenish it. Readiness waits and uncertain End never enter this path.
final class OtaRetryBudget {
  OtaRetryBudget({required this.maximumFailures}) {
    if (maximumFailures <= 0) throw ArgumentError.value(maximumFailures);
  }
  final int maximumFailures;
  int _failures = 0, _highestOffset = 0;
  bool get exhausted => _failures >= maximumFailures;
  void interrupted({
    required int acceptedResumeBytes,
    required int confirmedRxBytes,
  }) {
    if (exhausted) return;
    if (acceptedResumeBytes > _highestOffset &&
        confirmedRxBytes >= acceptedResumeBytes) {
      _highestOffset = acceptedResumeBytes;
      _failures = 0;
    } else {
      _failures++;
    }
  }
}

enum OtaReceiptKind { begin, progress, done, aborted, error }

/// Only receipts from this transfer's live connection belong in the stream.
/// Keep compact Begin fields intact so a legacy restart cannot imply resume.
final class OtaReceipt {
  const OtaReceipt(
    this.kind, {
    this.payload = const {},
    this.rxBytes,
    this.detail = '',
    this.retryableTransfer = false,
    this.refusedWhileBusy = false,
    this.firmwareWriteBytes,
    this.firmwareWriteMilliseconds,
    this.firmwareTransportErrors,
  });
  final OtaReceiptKind kind;
  final Map<String, Object?> payload;
  final int? rxBytes,
      firmwareWriteBytes,
      firmwareWriteMilliseconds,
      firmwareTransportErrors;
  final String detail;

  /// The product identifies transient pre-End errors and a refused Begin
  /// that acquired no transaction and must not be aborted.
  final bool retryableTransfer, refusedWhileBusy;
  bool get isTerminal =>
      kind == OtaReceiptKind.done ||
      kind == OtaReceiptKind.aborted ||
      kind == OtaReceiptKind.error;
}

typedef OtaControlSender = Future<bool> Function(Map<String, Object> payload);
typedef OtaChunkSender =
    Future<void> Function(List<int> bytes, {required bool reliable});

/// The sender only establishes that the board accepted the write transaction.
/// A rebooting board must be checked again before the UI can call an update
/// successful.
sealed class OtaTransferResult {
  const OtaTransferResult(this.message);

  final String message;
}

class OtaTransferFinalized extends OtaTransferResult {
  const OtaTransferFinalized(super.message, {required this.connectionToken});

  final int connectionToken;
}

class OtaTransferPendingVerification extends OtaTransferResult {
  const OtaTransferPendingVerification(
    super.message, {
    required this.connectionToken,
  });

  final int connectionToken;
}

class OtaTransferFailed extends OtaTransferResult {
  const OtaTransferFailed(
    super.message, {
    this.detail = '',
    this.retryableTransfer = false,
    this.retryableReadiness = false,
    this.confirmedRxBytes = 0,
    this.acceptedResumeBytes = 0,
  });

  final String detail;

  /// A transient image-transfer interruption before End could be submitted.
  /// The caller must reauthorize the same board and start a new full attempt.
  final bool retryableTransfer;

  /// Begin was refused without acquiring a transaction. Recheck readiness.
  final bool retryableReadiness;

  /// Board-confirmed bytes from this interrupted, pre-End attempt only.
  final int confirmedRxBytes;

  /// Exact nonzero start accepted by a verified `resumed: 1` Begin reply.
  final int acceptedResumeBytes;
}

/// Raised only by the image transport for a known transient interruption.
class OtaTransferInterrupted implements Exception {
  const OtaTransferInterrupted();
}

class OtaUploadOptions {
  const OtaUploadOptions({
    this.chunkBytes = 96,
    this.compactStatusWindowBytes = 4096,
    this.maximumWindowBytes = 12288,
    this.reliableBurst = 12,
    this.beginTimeout = const Duration(seconds: 6),
    this.receiveTimeout = const Duration(seconds: 12),
    // Allow time for persistence and flash acquisition.
    this.terminalTimeout = const Duration(seconds: 20),
  });

  final int chunkBytes;
  final int compactStatusWindowBytes;
  final int maximumWindowBytes;
  final int reliableBurst;
  final Duration beginTimeout;
  final Duration receiveTimeout;
  final Duration terminalTimeout;
}

/// Poll one post-update connection under a single deadline. An outstanding
/// native read may finish after timeout. It cannot issue another read or
/// authorize a different session. Products decide what proves installation.
Future<T?> readOtaEvidence<C, T>(
  C channel,
  Future<T?> Function(C) read,
  bool Function(C) isCurrent, {
  required bool Function(T?) retryWhile,
  required Duration timeout,
  required Duration retryDelay,
  int? maximumAttempts,
}) async {
  if (maximumAttempts != null && maximumAttempts <= 0) {
    throw ArgumentError.value(maximumAttempts, 'maximumAttempts');
  }
  bool active = true;
  Future<T?> recover() async {
    for (int attempt = 1; ; ++attempt) {
      if (!active || !isCurrent(channel)) return null;
      final value = await read(channel);
      if (!active || !isCurrent(channel)) return null;
      if (!retryWhile(value)) return value;
      if (maximumAttempts != null && attempt >= maximumAttempts) return null;
      await Future<void>.delayed(retryDelay);
    }
  }

  try {
    return await recover().timeout(timeout);
  } finally {
    active = false;
  }
}

class CortexFirmwareUploader {
  CortexFirmwareUploader({
    required this.connectionToken,
    required Stream<OtaReceipt> events,
    required OtaControlSender sendControl,
    required OtaChunkSender writeChunk,
    Stream<void>? disconnects,
    this.beforeEnd,
    required this.maximumControlBytes,
    this.beginRejectionMessage,
    this.flushPendingChunks,
    this.finishPendingChunks,
    this.options = const OtaUploadOptions(),
  }) : _events = events,
       _sendControl = sendControl,
       _writeChunk = writeChunk,
       _disconnects = disconnects;

  final Stream<OtaReceipt> _events;
  final int connectionToken;
  final OtaControlSender _sendControl;
  final OtaChunkSender _writeChunk;
  final Stream<void>? _disconnects;
  final OtaUploadOptions options;
  // Must durably retain the exact admitted attempt before End can be submitted.
  // Without this callback the sender fails closed before submitting End.
  final Future<void> Function()? beforeEnd;
  final int maximumControlBytes;
  final String Function(OtaReceipt)? beginRejectionMessage;
  // Shared adapters may buffer chunks until a native batch boundary.
  final Future<void> Function()? flushPendingChunks;
  // Drains all peer admissions after the final batch, before final Rx/End.
  final Future<void> Function()? finishPendingChunks;

  Future<OtaTransferResult> upload({
    required Future<OtaImageReader> Function(int offset) openImage,
    required int totalBytes,
    Future<OtaResumePrefix?> Function()? prepareResume,

    /// Reports monotonically confirmed board RX for the accepted stream.
    void Function(double progress)? onProgress,
    void Function(String status)? onStatus,
    // One bounded diagnostic record; never a user-facing status or success gate.
    void Function(String summary)? onDiagnostics,
    void Function(OtaUpdateDiagnostics snapshot)? onDiagnosticSnapshot,
  }) async {
    if (totalBytes <= 0 ||
        totalBytes > 0xffffffff ||
        maximumControlBytes <= 0 ||
        options.chunkBytes <= 0 ||
        options.maximumWindowBytes < options.chunkBytes ||
        options.reliableBurst <= 0 ||
        options.compactStatusWindowBytes <= 0) {
      return const OtaTransferFailed('Invalid firmware transfer bounds.');
    }
    final _OtaUploadMetrics metrics = _OtaUploadMetrics(totalBytes);
    void emitDiagnosticSnapshot() {
      try {
        onDiagnosticSnapshot?.call(metrics.snapshot());
      } catch (_) {
        // Diagnostics cannot change OTA behavior.
      }
    }

    final _OtaUploadSignals signals = _OtaUploadSignals(
      _events,
      metrics,
      disconnects: _disconnects,
      onVerifiedRx: (rxBytes) {
        metrics.confirmedRxBytes = rxBytes;
        if (metrics.streamStartedUs == null) return;
        if (!metrics.checkpointDiagnosticSent &&
            rxBytes - metrics.startRx >= 24576) {
          metrics.checkpointDiagnosticSent = true;
          emitDiagnosticSnapshot();
          try {
            onDiagnostics?.call(
              'OTA stream checkpoint: start_rx=${metrics.startRx} '
              'rx=$rxBytes total_bytes=$totalBytes',
            );
          } catch (_) {}
        }
        if (totalBytes > 0) {
          onProgress?.call(rxBytes / totalBytes);
        }
      },
    );
    OtaImageReader? reader;
    bool beginAttempted = false;
    bool transferCompleted = false;
    bool endMayBeSubmitted = false;
    int offeredOffset = 0;
    int prefixCrc = 0xFFFFFFFF;
    bool retryableTerminal(OtaReceipt? event) =>
        event?.kind == OtaReceiptKind.error && event!.retryableTransfer;
    void checkTransferTerminal() {
      if (signals.invalidReceipt) {
        throw StateError('Invalid OTA receive receipt.');
      }
      final terminal = signals.terminal;
      if (retryableTerminal(terminal)) throw const OtaTransferInterrupted();
      if (terminal != null) {
        throw StateError('board reported OTA ${terminal.kind.name}');
      }
    }

    Future<T> transferOperation<T>(Future<T> Function() operation) async {
      try {
        return await operation();
      } on TimeoutException {
        throw const OtaTransferInterrupted();
      }
    }

    OtaTransferPendingVerification pendingVerification(String message) {
      metrics.outcome = 'pending_verification';
      metrics.stage = OtaDiagnosticStage.awaitingVerification;
      emitDiagnosticSnapshot();
      try {
        onStatus?.call(message);
      } catch (_) {
        // A retired presentation consumer cannot discard uncertain End proof.
      }
      return OtaTransferPendingVerification(
        message,
        connectionToken: connectionToken,
      );
    }

    try {
      emitDiagnosticSnapshot();
      await signals.start();
      final prefix = prepareResume == null ? null : await prepareResume();
      final control = <String, Object>{
        'cmd': 'ota_begin',
        'size': totalBytes,
        'chunk': options.chunkBytes,
        'burst': options.reliableBurst,
        'window': options.maximumWindowBytes,
      };
      if (prefix != null) {
        if (prefix.offset <= 0 ||
            prefix.offset >= totalBytes ||
            prefix.crcState < 0 ||
            prefix.crcState > 0xffffffff ||
            prefix.offer.isEmpty) {
          throw StateError('Invalid firmware prefix.');
        }
        offeredOffset = prefix.offset;
        prefixCrc = prefix.crcState;
        control['r'] = prefix.offer;
      }
      if (utf8.encode(jsonEncode(control)).length > maximumControlBytes) {
        throw StateError('OTA control exceeds the shared limit.');
      }
      if (signals.transportDisconnected) {
        const message =
            'The board disconnected before the update could start. Reconnect it and try again.';
        onStatus?.call(message);
        return const OtaTransferFailed(message);
      }
      beginAttempted = true;
      metrics.stage = OtaDiagnosticStage.starting;
      emitDiagnosticSnapshot();
      signals.armForBegin();
      final bool beginSent = await _sendControl(control);
      metrics.beginControlUs = metrics.now;
      if (!beginSent) {
        onStatus?.call('Failed to send OTA start request.');
        return const OtaTransferFailed('Failed to send OTA start request.');
      }

      final OtaReceipt? begin = await signals.waitForBegin(
        options.beginTimeout,
      );
      final OtaReceipt? beginTerminal = signals.terminal;
      if (beginTerminal != null) {
        final String message =
            beginRejectionMessage?.call(beginTerminal) ??
            'The device refused the firmware update.';
        onStatus?.call(message);
        final refusedWhileBusy =
            beginTerminal.kind == OtaReceiptKind.error &&
            beginTerminal.refusedWhileBusy;
        // An explicitly refused Begin did not acquire the OTA transaction.
        if (refusedWhileBusy) {
          metrics.retryReason = OtaDiagnosticRetryReason.readinessBusy;
          beginAttempted = false;
        }
        return OtaTransferFailed(
          message,
          detail: beginTerminal.detail,
          retryableReadiness: refusedWhileBusy,
        );
      }
      if (signals.transportDisconnected) {
        const String message =
            'The board disconnected before the update could start. Reconnect it and try again.';
        onStatus?.call(message);
        return const OtaTransferFailed(message);
      }
      if (begin == null) {
        onStatus?.call('Board did not acknowledge OTA start.');
        return const OtaTransferFailed('Board did not acknowledge OTA start.');
      }
      if (signals.invalidReceipt) {
        throw StateError('Invalid OTA begin receipt.');
      }

      final ackRx = begin.payload['rx'];
      final ackResume = begin.payload['resumed'];
      final bool resumed =
          offeredOffset > 0 &&
          begin.payload['st'] == 'begin' &&
          !begin.payload.containsKey('r') &&
          ackResume is int &&
          ackResume == 1 &&
          ackRx is int &&
          ackRx == offeredOffset &&
          begin.rxBytes == offeredOffset;
      final bool explicitFreshBegin = ackRx is int && ackRx == 0;
      final bool compactFreshBegin =
          begin.payload['b'] == 1 || begin.payload['s'] == 'b';
      if (!resumed &&
          (begin.payload.containsKey('resumed') ||
              begin.payload.containsKey('r') ||
              (offeredOffset > 0 &&
                  !explicitFreshBegin &&
                  !compactFreshBegin) ||
              (begin.payload.containsKey('rx') &&
                  (ackRx is! int || ackRx != 0)) ||
              (begin.rxBytes ?? 0) != 0)) {
        throw StateError('Invalid OTA resume acknowledgement.');
      }

      metrics.beginUs = metrics.now;
      metrics.startRx = resumed ? offeredOffset : 0;
      metrics.streamStartedUs = metrics.now;
      metrics.phase = 'stream';
      if (totalBytes > 0) onProgress?.call(signals.rxBytes / totalBytes);
      final bool modern = _asInt(begin.payload['proto']) >= 2;
      final int chunkBytes = _boundedChunkBytes(begin);
      final int windowBytes = _boundedWindowBytes(begin, modern, chunkBytes);
      final int burst = _boundedBurst(begin);
      metrics.mode = modern ? 'negotiated' : 'compact';
      metrics.chunkBytes = chunkBytes;
      metrics.windowBytes = windowBytes;
      metrics.burst = modern ? burst : 1;
      metrics.sentBytes = metrics.startRx;
      metrics.stage = OtaDiagnosticStage.transferring;
      emitDiagnosticSnapshot();
      onStatus?.call('Board accepted the update.');

      reader = await openImage(metrics.startRx);
      // Read one bounded receive window at a time. Each batch has its own
      // storage so a sender retaining a chunk never sees a later read replace it.
      final int fileReadBatchBytes = (windowBytes ~/ chunkBytes) * chunkBytes;
      Uint8List readBatch = Uint8List(0);
      int readOffset = 0;
      int sentBytes = resumed ? offeredOffset : 0;
      int crc32 = resumed ? prefixCrc : 0xFFFFFFFF;
      metrics.sentBytes = sentBytes;
      int burstIndex = 0;
      while (sentBytes < totalBytes) {
        final int readBytes = (totalBytes - sentBytes < chunkBytes)
            ? totalBytes - sentBytes
            : chunkBytes;
        final flush = flushPendingChunks;
        if (flush != null &&
            !signals.transportDisconnected &&
            !signals.invalidReceipt &&
            signals.terminal == null &&
            sentBytes + readBytes - signals.rxBytes > windowBytes) {
          // Buffered chunks already count against sent-rx. Hand them to the
          // native owner before waiting for credit they may need to release.
          await transferOperation(flush);
          burstIndex = 0;
        }
        await signals.waitForCapacity(
          sentBytes: sentBytes,
          nextBytes: readBytes,
          windowBytes: windowBytes,
          timeout: options.receiveTimeout,
        );
        if (signals.transportDisconnected) {
          throw const OtaTransferInterrupted();
        }
        checkTransferTerminal();
        if (sentBytes + readBytes - signals.rxBytes > windowBytes) {
          throw const OtaTransferInterrupted();
        }

        if (readOffset == readBatch.length) {
          final int remaining = totalBytes - sentBytes;
          final int batchBytes = remaining < fileReadBatchBytes
              ? remaining
              : fileReadBatchBytes;
          final int readStartedUs = metrics.now;
          try {
            metrics.readCount += 1;
            readBatch = await reader.read(batchBytes);
          } finally {
            metrics.readUs += metrics.now - readStartedUs;
          }
          if (readBatch.length != batchBytes) {
            throw StateError('firmware file ended before $totalBytes bytes');
          }
          readOffset = 0;
        }
        final chunk = Uint8List.sublistView(
          readBatch,
          readOffset,
          readOffset + readBytes,
        );
        readOffset += readBytes;
        burstIndex += 1;
        final bool reliable =
            !modern ||
            burstIndex >= burst ||
            sentBytes + readBytes == totalBytes;
        // A synchronous transport can return the receipt inside writeChunk.
        // No receipt may authorize bytes that have never been submitted.
        if (signals.transportDisconnected) throw const OtaTransferInterrupted();
        checkTransferTerminal();
        signals.offeredThrough = sentBytes + readBytes;
        final int writeStartedUs = metrics.now;
        try {
          await transferOperation(() => _writeChunk(chunk, reliable: reliable));
        } finally {
          (reliable ? metrics.responseWrites : metrics.noResponseWrites).add(
            metrics.now - writeStartedUs,
          );
        }
        if (reliable) {
          burstIndex = 0;
        }

        sentBytes += chunk.length;
        metrics.sentBytes = sentBytes;
        final int crcStartedUs = metrics.now;
        crc32 = updateCrc32(crc32, chunk);
        metrics.crcUs += metrics.now - crcStartedUs;
      }

      if (signals.transportDisconnected) throw const OtaTransferInterrupted();
      checkTransferTerminal();
      if (finishPendingChunks case final finish?) {
        await transferOperation(finish);
      }
      final int finalRxStartedUs = metrics.now;
      try {
        await signals.waitForRx(totalBytes, options.receiveTimeout);
      } finally {
        metrics.finalRxUs = metrics.now - finalRxStartedUs;
      }
      if (signals.transportDisconnected) {
        throw const OtaTransferInterrupted();
      }
      checkTransferTerminal();
      if (signals.rxBytes < totalBytes) {
        throw const OtaTransferInterrupted();
      }

      try {
        final prepare = beforeEnd;
        if (prepare == null) {
          throw StateError('missing durable update intent owner');
        }
        await prepare();
      } catch (_) {
        const message =
            'Could not preserve update verification intent. Finalization was not submitted.';
        onStatus?.call(message);
        return const OtaTransferFailed(message);
      }
      if (signals.transportDisconnected ||
          signals.invalidReceipt ||
          signals.terminal != null) {
        throw StateError('board connection changed before finalization');
      }
      metrics.streamUs = metrics.now - metrics.streamStartedUs!;
      metrics.phase = 'end';
      metrics.stage = OtaDiagnosticStage.finalizing;
      emitDiagnosticSnapshot();
      metrics.endStartedUs = metrics.now;
      final String finalCrc = _formatCrc32(crc32 ^ 0xFFFFFFFF);
      signals.armForRebootDisconnect();
      // A false/throwing native submission cannot establish that no bytes left.
      endMayBeSubmitted = true;
      final bool endSent = await _sendControl(<String, Object>{
        'cmd': 'ota_end',
        'size': totalBytes,
        'crc32': finalCrc,
      });
      if (!endSent) {
        return pendingVerification(
          'Finalization may have reached the board; verification is pending.',
        );
      }

      metrics.endUs = metrics.now - metrics.endStartedUs!;
      metrics.phase = 'terminal';
      metrics.terminalStartedUs = metrics.now;
      final OtaReceipt? terminal = await signals.waitForTerminal(
        options.terminalTimeout,
      );
      if (terminal == null && signals.rebootDisconnectObserved) {
        transferCompleted = true;
        onProgress?.call(1);
        onStatus?.call(
          'Update sent. Board disconnected; verification is pending.',
        );
        metrics.outcome = 'pending_verification';
        return OtaTransferPendingVerification(
          'Board disconnected after the update was sent; verification is pending.',
          connectionToken: connectionToken,
        );
      }
      if (terminal == null) {
        return pendingVerification(
          'Finalization has not been confirmed; verification is pending.',
        );
      }
      if (terminal.kind != OtaReceiptKind.done) {
        // Activation can precede a failed readback or status. Only correlated
        // SDK evidence can resolve that outcome after End may be submitted.
        return pendingVerification(
          'The board reported a finalization problem; verification is pending.',
        );
      }
      onProgress?.call(1);
      onStatus?.call(
        'Board accepted finalization. Waiting to verify after reboot.',
      );
      transferCompleted = true;
      metrics.outcome = 'finalized';
      return OtaTransferFinalized(
        'Board accepted finalization; post-reboot verification is required.',
        connectionToken: connectionToken,
      );
    } on OtaTransferInterrupted {
      metrics.retryReason = OtaDiagnosticRetryReason.transferInterrupted;
      if (endMayBeSubmitted) {
        return pendingVerification(
          'Finalization could not be confirmed; verification is pending.',
        );
      }
      const message =
          'The firmware transfer was interrupted before finalization.';
      onStatus?.call(message);
      return OtaTransferFailed(
        message,
        retryableTransfer:
            !signals.invalidReceipt &&
            (signals.terminal == null || retryableTerminal(signals.terminal)),
        confirmedRxBytes: beginAttempted
            ? signals.rxBytes.clamp(0, metrics.sentBytes).toInt()
            : 0,
        acceptedResumeBytes: metrics.startRx,
      );
    } on TimeoutException {
      if (endMayBeSubmitted) {
        return pendingVerification(
          'Finalization timed out; verification is pending.',
        );
      }
      const String message = 'OTA timed out before finalization completed.';
      onStatus?.call(message);
      return const OtaTransferFailed(message);
    } on StateError {
      if (endMayBeSubmitted) {
        return pendingVerification(
          'The update connection ended during finalization; verification is pending.',
        );
      }
      const String message =
          'OTA connection ended before finalization completed.';
      onStatus?.call(message);
      return const OtaTransferFailed(message);
    } on OtaImageReadFailure {
      if (endMayBeSubmitted) {
        return pendingVerification(
          'Finalization could not be confirmed; verification is pending.',
        );
      }
      const String message = 'Could not read the firmware package.';
      onStatus?.call(message);
      return const OtaTransferFailed(message);
    } catch (_) {
      if (endMayBeSubmitted) {
        return pendingVerification(
          'Finalization could not be confirmed; verification is pending.',
        );
      }
      const message =
          'The update could not be sent. Reconnect the board and try again.';
      onStatus?.call(message);
      return const OtaTransferFailed(message);
    } finally {
      // Stop transfer timing before close/abort cleanup or diagnostic formatting.
      metrics.stop();
      final String? summary = onDiagnostics == null
          ? null
          : metrics.summary(rxBytes: signals.rxBytes);
      try {
        try {
          await reader?.close();
        } catch (_) {
          // Closing the local file cannot change the board's End outcome.
        }
        if (beginAttempted && !transferCompleted && !endMayBeSubmitted) {
          try {
            await _sendControl(<String, Object>{'cmd': 'ota_abort'});
          } catch (_) {}
        }
        await signals.dispose();
      } finally {
        try {
          metrics.stage = OtaDiagnosticStage.finished;
          emitDiagnosticSnapshot();
          if (summary != null) onDiagnostics?.call(summary);
        } catch (_) {
          // Diagnostic consumers cannot change transfer/cleanup outcomes.
        }
      }
    }
  }

  int _boundedChunkBytes(OtaReceipt begin) {
    final int advertised = _asInt(begin.payload['chunk']);
    final int preferred = advertised > 0 ? advertised : options.chunkBytes;
    return preferred.clamp(1, options.chunkBytes).toInt();
  }

  int _boundedWindowBytes(OtaReceipt begin, bool modern, int chunkBytes) {
    final int advertised = _asInt(begin.payload['window']);
    final int preferred = modern && advertised > 0
        ? advertised
        : options.compactStatusWindowBytes;
    return preferred.clamp(chunkBytes, options.maximumWindowBytes).toInt();
  }

  int _boundedBurst(OtaReceipt begin) {
    final int advertised = _asInt(begin.payload['burst']);
    final int preferred = advertised > 0 ? advertised : options.reliableBurst;
    return preferred.clamp(1, options.reliableBurst).toInt();
  }

  static int _asInt(Object? value) {
    if (value is num) {
      return value.toInt();
    }
    return int.tryParse(value?.toString() ?? '') ?? 0;
  }

  /// Extend the running CRC from 0xffffffff, before the final XOR.
  static int updateCrc32(int current, List<int> bytes) {
    int crc = current & 0xFFFFFFFF;
    for (final int byte in bytes) {
      crc ^= byte & 0xFF;
      for (int bit = 0; bit < 8; ++bit) {
        final bool lowBit = (crc & 1) != 0;
        crc = crc >>> 1;
        if (lowBit) {
          crc ^= 0xEDB88320;
        }
      }
      crc &= 0xFFFFFFFF;
    }
    return crc;
  }

  static String _formatCrc32(int crc) {
    return (crc & 0xFFFFFFFF).toRadixString(16).padLeft(8, '0');
  }
}

class _OtaUploadSignals {
  _OtaUploadSignals(
    this._events,
    this._metrics, {
    Stream<void>? disconnects,
    void Function(int rxBytes)? onVerifiedRx,
  }) : _disconnects = disconnects,
       _onVerifiedRx = onVerifiedRx;

  final Stream<OtaReceipt> _events;
  final _OtaUploadMetrics _metrics;
  final Stream<void>? _disconnects;
  final void Function(int rxBytes)? _onVerifiedRx;
  final StreamController<void> _changes = StreamController<void>.broadcast(
    sync: true,
  );
  StreamSubscription<OtaReceipt>? _subscription;
  StreamSubscription<void>? _disconnectSubscription;
  OtaReceipt? _begin;
  OtaReceipt? _terminal;
  int rxBytes = 0;
  int offeredThrough = 0;
  bool transportDisconnected = false;
  bool invalidReceipt = false;
  bool _beginArmed = false;
  bool rebootDisconnectObserved = false;
  bool _rebootDisconnectArmed = false;

  OtaReceipt? get terminal => _terminal;

  void armForBegin() => _beginArmed = true;

  Future<void> start() async {
    _subscription = _events.listen(
      (OtaReceipt event) {
        if (!_beginArmed) return;
        if (event.kind == OtaReceiptKind.begin) {
          if (_begin != null ||
              (event.rxBytes != null &&
                  (event.rxBytes! < 0 ||
                      event.rxBytes! > _metrics.totalBytes))) {
            invalidReceipt = true;
            _notifyChanged();
            return;
          }
          _begin = event;
          rxBytes = event.rxBytes ?? 0;
          offeredThrough = rxBytes;
          _metrics.lastProgressUs = _metrics.now;
          _onVerifiedRx?.call(rxBytes);
        } else if (_begin != null &&
            event.kind == OtaReceiptKind.progress &&
            event.rxBytes != null) {
          if (event.rxBytes! < 0 || event.rxBytes! > offeredThrough) {
            invalidReceipt = true;
          } else if (event.rxBytes! > rxBytes) {
            rxBytes = event.rxBytes!;
            _onVerifiedRx?.call(rxBytes);
          }
        }
        if (event.kind == OtaReceiptKind.progress && event.rxBytes != null) {
          final int now = _metrics.now;
          final int? previous = _metrics.lastProgressUs;
          if (previous != null) {
            _metrics.progressGaps.add(now - previous);
          }
          _metrics.lastProgressUs = now;
        }
        if (event.isTerminal) {
          _terminal = event;
          if (event.kind == OtaReceiptKind.done) {
            _metrics.firmwareWriteBytes = event.firmwareWriteBytes;
            _metrics.firmwareWriteMs = event.firmwareWriteMilliseconds;
            _metrics.firmwareTransportErrors = event.firmwareTransportErrors;
          }
        }
        _notifyChanged();
      },
      onError: (Object _) {
        transportDisconnected = true;
        _notifyChanged();
      },
      onDone: () {
        transportDisconnected = true;
        _notifyChanged();
      },
    );
    _disconnectSubscription = _disconnects?.listen((_) {
      if (_rebootDisconnectArmed) {
        rebootDisconnectObserved = true;
      } else {
        transportDisconnected = true;
      }
      _notifyChanged();
    });
  }

  void armForRebootDisconnect() {
    _rebootDisconnectArmed = true;
  }

  Future<OtaReceipt?> waitForBegin(Duration timeout) async {
    await _waitUntil(
      () =>
          _begin != null ||
          _terminal != null ||
          transportDisconnected ||
          invalidReceipt,
      timeout,
    );
    return _begin;
  }

  Future<OtaReceipt?> waitForTerminal(Duration timeout) async {
    await _waitUntil(
      () =>
          _terminal != null ||
          rebootDisconnectObserved ||
          transportDisconnected,
      timeout,
    );
    return _terminal;
  }

  Future<void> waitForRx(int target, Duration timeout) {
    return _waitUntil(
      () =>
          rxBytes >= target ||
          _terminal != null ||
          transportDisconnected ||
          invalidReceipt,
      timeout,
    );
  }

  Future<void> waitForCapacity({
    required int sentBytes,
    required int nextBytes,
    required int windowBytes,
    required Duration timeout,
  }) {
    return _waitUntil(
      () =>
          sentBytes + nextBytes - rxBytes <= windowBytes ||
          _terminal != null ||
          transportDisconnected ||
          invalidReceipt,
      timeout,
      waitingTime: _metrics.creditWaits,
    );
  }

  Future<void> _waitUntil(
    bool Function() ready,
    Duration timeout, {
    _OtaTiming? waitingTime,
  }) async {
    if (ready()) {
      return;
    }
    final int startedUs = _metrics.now;
    try {
      await _changes.stream.firstWhere((_) => ready()).timeout(timeout);
    } on TimeoutException {
      return;
    } finally {
      waitingTime?.add(_metrics.now - startedUs);
    }
  }

  void _notifyChanged() {
    if (!_changes.isClosed) {
      _changes.add(null);
    }
  }

  Future<void> dispose() async {
    try {
      await _subscription?.cancel();
    } catch (_) {
      // A retired upstream owner must not override the transfer result.
    }
    try {
      await _disconnectSubscription?.cancel();
    } catch (_) {
      // Still release the local change owner if native retirement throws.
    }
    await _changes.close();
  }
}

// Timings use one monotonic clock. Chunk-write spans include sender retries;
// stream time includes file reads, CRC, callbacks and receive-window waits.
// This measures upload only, not download or post-reboot verification.
class _OtaUploadMetrics {
  _OtaUploadMetrics(this.totalBytes);

  final int totalBytes;
  final Stopwatch _clock = Stopwatch()..start();
  final _OtaTiming responseWrites = _OtaTiming();
  final _OtaTiming noResponseWrites = _OtaTiming();
  final _OtaTiming creditWaits = _OtaTiming();
  final _OtaTiming progressGaps = _OtaTiming();
  String outcome = 'failed';
  OtaDiagnosticStage stage = OtaDiagnosticStage.preparing;
  OtaDiagnosticRetryReason retryReason = OtaDiagnosticRetryReason.none;
  int confirmedRxBytes = 0;
  String phase = 'begin';
  String mode = 'unknown';
  int chunkBytes = 0, windowBytes = 0, burst = 0, sentBytes = 0, startRx = 0;
  bool checkpointDiagnosticSent = false;
  int beginUs = 0, streamUs = 0, finalRxUs = 0, endUs = 0, terminalUs = 0;
  int beginControlUs = 0;
  int readCount = 0, readUs = 0, crcUs = 0;
  int? firmwareWriteBytes, firmwareWriteMs;
  int? firmwareTransportErrors;
  int? streamStartedUs, endStartedUs, terminalStartedUs, lastProgressUs;

  int get now => _clock.elapsedMicroseconds;

  OtaUpdateDiagnostics snapshot() {
    int milliseconds(int microseconds) =>
        (microseconds / 1000).round().clamp(0, 0x7fffffff).toInt();
    final OtaDiagnosticOutcome diagnosticOutcome = switch (outcome) {
      'pending_verification' => OtaDiagnosticOutcome.pendingVerification,
      'finalized' => OtaDiagnosticOutcome.finalized,
      _ when stage != OtaDiagnosticStage.finished =>
        OtaDiagnosticOutcome.inProgress,
      _ => OtaDiagnosticOutcome.failed,
    };
    final int boundedTotal = totalBytes.clamp(0, 0x7fffffff).toInt();
    final int boundedSent = sentBytes.clamp(0, boundedTotal).toInt();
    final int boundedRx = confirmedRxBytes.clamp(0, boundedTotal).toInt();
    final int boundedStartRx = startRx.clamp(0, boundedTotal).toInt();
    final int activeStreamUs = phase == 'stream' && streamStartedUs != null
        ? now - streamStartedUs!
        : streamUs;
    return OtaUpdateDiagnostics(
      stage: stage,
      outcome: diagnosticOutcome,
      totalBytes: boundedTotal,
      sentBytes: boundedSent,
      confirmedRxBytes: boundedRx,
      startRxBytes: boundedStartRx,
      elapsedMilliseconds: milliseconds(now),
      beginMilliseconds: milliseconds(beginUs),
      beginControlMilliseconds: milliseconds(beginControlUs),
      streamMilliseconds: milliseconds(activeStreamUs),
      finalRxWaitMilliseconds: milliseconds(finalRxUs),
      finalizeMilliseconds: milliseconds(endUs),
      terminalMilliseconds: milliseconds(terminalUs),
      transferMode: mode,
      chunkBytes: chunkBytes,
      windowBytes: windowBytes,
      burst: burst,
      reliableWriteCount: responseWrites.count,
      reliableWriteMilliseconds: milliseconds(responseWrites.totalUs),
      maximumReliableWriteMilliseconds: milliseconds(responseWrites.maxUs),
      unreliableWriteCount: noResponseWrites.count,
      unreliableWriteMilliseconds: milliseconds(noResponseWrites.totalUs),
      maximumUnreliableWriteMilliseconds: milliseconds(noResponseWrites.maxUs),
      creditWaitCount: creditWaits.count,
      creditWaitMilliseconds: milliseconds(creditWaits.totalUs),
      maximumCreditWaitMilliseconds: milliseconds(creditWaits.maxUs),
      progressCount: progressGaps.count,
      maximumProgressGapMilliseconds: milliseconds(progressGaps.maxUs),
      firmwareWriteBytes: firmwareWriteBytes,
      firmwareWriteMilliseconds: firmwareWriteMs,
      firmwareTransportErrors: firmwareTransportErrors,
      retryReason: retryReason,
      acceptedResumeBytes: boundedStartRx,
    );
  }

  void stop() {
    _clock.stop();
    if (phase == 'begin') beginUs = now;
    if (phase == 'stream') streamUs = now - streamStartedUs!;
    if (phase == 'end') endUs = now - endStartedUs!;
    if (phase == 'terminal') terminalUs = now - terminalStartedUs!;
  }

  String summary({required int rxBytes}) =>
      'OTA upload metrics: outcome=$outcome phase=$phase mode=$mode '
      'chunk=$chunkBytes window=$windowBytes burst=$burst '
      'total_bytes=$totalBytes start_rx=$startRx sent_bytes=$sentBytes rx_bytes=$rxBytes '
      'elapsed_ms=${_ms(now)} begin_ms=${_ms(beginUs)} '
      'begin_control_ms=${_ms(beginControlUs)} '
      'begin_status_ms=${_ms(beginUs - beginControlUs)} '
      'stream_ms=${_ms(streamUs)} final_rx_ms=${_ms(finalRxUs)} '
      'end_ms=${_ms(endUs)} terminal_ms=${_ms(terminalUs)} '
      'read_count=$readCount read_ms=${_ms(readUs)} crc_ms=${_ms(crcUs)} '
      'chunk_rsp_count=${responseWrites.count} '
      'chunk_rsp_ms=${_ms(responseWrites.totalUs)} '
      'chunk_rsp_max_ms=${_ms(responseWrites.maxUs)} '
      'chunk_no_rsp_count=${noResponseWrites.count} '
      'chunk_no_rsp_ms=${_ms(noResponseWrites.totalUs)} '
      'chunk_no_rsp_max_ms=${_ms(noResponseWrites.maxUs)} '
      'credit_wait_count=${creditWaits.count} '
      'credit_wait_ms=${_ms(creditWaits.totalUs)} '
      'credit_wait_max_ms=${_ms(creditWaits.maxUs)} '
      'progress_count=${progressGaps.count} '
      'progress_gap_max_ms=${_ms(progressGaps.maxUs)}'
      '${firmwareWriteBytes == null ? '' : ' fw_write_bytes=$firmwareWriteBytes'}'
      '${firmwareWriteMs == null ? '' : ' fw_write_ms=$firmwareWriteMs'}'
      '${firmwareTransportErrors == null ? '' : ' fw_tx_errors=$firmwareTransportErrors'}';

  static String _ms(int microseconds) =>
      (microseconds / 1000).toStringAsFixed(3);
}

class _OtaTiming {
  int count = 0, totalUs = 0, maxUs = 0;

  void add(int elapsedUs) {
    count += 1;
    totalUs += elapsedUs;
    if (elapsedUs > maxUs) maxUs = elapsedUs;
  }
}
