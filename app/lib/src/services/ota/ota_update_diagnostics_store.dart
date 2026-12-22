import 'dart:convert';
import 'dart:io';

import 'package:path_provider/path_provider.dart';

import 'ota_update_diagnostics.dart';

enum OtaDiagnosticsAvailability { available, empty, unavailable }

enum OtaDiagnosticsWriteResult { saved, staleAttempt, unavailable }

class OtaDiagnosticsReadResult {
  const OtaDiagnosticsReadResult({
    required this.availability,
    this.latestUpload,
    this.lastVerification,
  });

  final OtaDiagnosticsAvailability availability;
  final OtaUpdateDiagnostics? latestUpload;
  final OtaPostBootDiagnostics? lastVerification;
}

/// Opaque in-memory identity. No lease or attempt identifier is serialized.
final class OtaDiagnosticsAttempt {
  OtaDiagnosticsAttempt._();
}

/// Opaque in-memory guard for a post-boot verification workflow.
final class OtaDiagnosticsVerificationLease {
  OtaDiagnosticsVerificationLease._();
}

/// Keeps one upload summary and an independent latest verification result.
/// The caller obtains a verification lease only after the durable OTA owner
/// confirms the active board against its pending target.
class OtaUpdateDiagnosticsStore {
  OtaUpdateDiagnosticsStore(this.file);

  final File file;
  File get _temporary => File('${file.path}.tmp');
  static const int _maximumBytes = otaUpdateDiagnosticsMaximumBytes;
  OtaDiagnosticsAttempt? _activeAttempt;
  OtaDiagnosticsVerificationLease? _activeVerification;
  Future<void> _writes = Future<void>.value();

  static Future<OtaUpdateDiagnosticsStore> open({File? file}) async {
    if (file != null) return OtaUpdateDiagnosticsStore(file);
    final directory = await getApplicationSupportDirectory();
    return OtaUpdateDiagnosticsStore(
      File('${directory.path}/ota_update_diagnostics.json'),
    );
  }

  Future<OtaDiagnosticsReadResult> load() async {
    try {
      if (!await file.exists()) {
        return const OtaDiagnosticsReadResult(
          availability: OtaDiagnosticsAvailability.empty,
        );
      }
      final document = await _readDocument(file);
      return OtaDiagnosticsReadResult(
        availability: OtaDiagnosticsAvailability.available,
        latestUpload: document.latestUpload,
        lastVerification: document.lastVerification,
      );
    } on FileSystemException {
      return const OtaDiagnosticsReadResult(
        availability: OtaDiagnosticsAvailability.unavailable,
      );
    } on FormatException {
      return const OtaDiagnosticsReadResult(
        availability: OtaDiagnosticsAvailability.unavailable,
      );
    }
  }

  /// Waits for queued atomic writes started by snapshot callbacks.
  Future<void> flush() => _writes;

  Future<OtaDiagnosticsAttempt> beginAttempt(
    OtaUpdateDiagnostics initial,
  ) async {
    if (initial.stage != OtaDiagnosticStage.preparing ||
        initial.outcome != OtaDiagnosticOutcome.inProgress) {
      throw ArgumentError('A new update summary must start in preparation.');
    }
    final attempt = OtaDiagnosticsAttempt._();
    _activeAttempt = attempt;
    _activeVerification = null;
    await update(attempt, initial);
    return attempt;
  }

  Future<OtaDiagnosticsWriteResult> update(
    OtaDiagnosticsAttempt attempt,
    OtaUpdateDiagnostics diagnostics,
  ) async {
    if (!identical(_activeAttempt, attempt)) {
      return OtaDiagnosticsWriteResult.staleAttempt;
    }
    try {
      diagnostics.validate();
      diagnostics.toJson();
      bool becameStale = false;
      final work = _writes.then((_) async {
        if (!identical(_activeAttempt, attempt)) {
          becameStale = true;
          return;
        }
        final current = await _readCurrentOrEmpty();
        becameStale = !await _writeDocument(
          _OtaDiagnosticsDocument(
            latestUpload: diagnostics,
            lastVerification: current.lastVerification,
          ),
          stillCurrent: () => identical(_activeAttempt, attempt),
        );
      });
      _writes = work.catchError((Object _) {});
      await work;
      if (becameStale || !identical(_activeAttempt, attempt)) {
        return OtaDiagnosticsWriteResult.staleAttempt;
      }
      return OtaDiagnosticsWriteResult.saved;
    } on FileSystemException {
      return OtaDiagnosticsWriteResult.unavailable;
    } on FormatException {
      return OtaDiagnosticsWriteResult.unavailable;
    }
  }

  /// Start this lease only after the service's pending-target owner has
  /// validated the current board and connection for this verification.
  OtaDiagnosticsVerificationLease beginVerifiedWorkflow() {
    final lease = OtaDiagnosticsVerificationLease._();
    _activeVerification = lease;
    return lease;
  }

  /// Writes a standalone latest verification result; it never changes or
  /// claims an upload summary, including after an app restart.
  Future<OtaDiagnosticsWriteResult> recordVerification(
    OtaDiagnosticsVerificationLease lease,
    OtaPostBootDiagnostics verification, {
    bool Function()? stillCurrent,
  }) async {
    bool leaseCurrent() {
      try {
        return identical(_activeVerification, lease) &&
            (stillCurrent?.call() ?? true);
      } catch (_) {
        return false;
      }
    }

    if (!leaseCurrent()) {
      return OtaDiagnosticsWriteResult.staleAttempt;
    }
    try {
      verification.toJson();
      bool becameStale = false;
      final work = _writes.then((_) async {
        if (!leaseCurrent()) {
          becameStale = true;
          return;
        }
        final current = await _readCurrentOrEmpty();
        becameStale = !await _writeDocument(
          _OtaDiagnosticsDocument(
            latestUpload: current.latestUpload,
            lastVerification: verification,
          ),
          stillCurrent: leaseCurrent,
        );
      });
      _writes = work.catchError((Object _) {});
      await work;
      if (becameStale || !leaseCurrent()) {
        return OtaDiagnosticsWriteResult.staleAttempt;
      }
      return OtaDiagnosticsWriteResult.saved;
    } on FileSystemException {
      return OtaDiagnosticsWriteResult.unavailable;
    } on FormatException {
      return OtaDiagnosticsWriteResult.unavailable;
    }
  }

  Future<_OtaDiagnosticsDocument> _readCurrentOrEmpty() async {
    if (!await file.exists()) return const _OtaDiagnosticsDocument();
    try {
      return await _readDocument(file);
    } on FormatException {
      // A corrupt old diagnostics file is not OTA authority. Replace it with
      // the next valid bounded capture instead of blocking the upload.
      return const _OtaDiagnosticsDocument();
    }
  }

  Future<_OtaDiagnosticsDocument> _readDocument(File input) async {
    final int length = await input.length();
    if (length <= 0 || length > _maximumBytes) {
      throw const FormatException('Update diagnostics size is invalid.');
    }
    final Object? decoded = jsonDecode(await input.readAsString());
    if (decoded is! Map<String, Object?> ||
        decoded.length != 3 ||
        !decoded.containsKey('schema') ||
        !decoded.containsKey('latestUpload') ||
        !decoded.containsKey('lastVerification') ||
        decoded['schema'] != otaUpdateDiagnosticsSchemaVersion) {
      throw const FormatException('Invalid update diagnostics document.');
    }
    final Object? uploadRaw = decoded['latestUpload'];
    final Object? verificationRaw = decoded['lastVerification'];
    if ((uploadRaw != null && uploadRaw is! Map<String, Object?>) ||
        (verificationRaw != null && verificationRaw is! Map<String, Object?>)) {
      throw const FormatException('Invalid update diagnostics sections.');
    }
    return _OtaDiagnosticsDocument(
      latestUpload: uploadRaw == null
          ? null
          : OtaUpdateDiagnostics.fromJson(uploadRaw as Map<String, Object?>),
      lastVerification: verificationRaw == null
          ? null
          : OtaPostBootDiagnostics.fromJson(
              verificationRaw as Map<String, Object?>,
            ),
    );
  }

  Future<bool> _writeDocument(
    _OtaDiagnosticsDocument document, {
    required bool Function() stillCurrent,
  }) async {
    final encoded = '${jsonEncode(document.toJson())}\n';
    if (utf8.encode(encoded).length > _maximumBytes) {
      throw const FormatException('Update diagnostics exceed their bound.');
    }
    await file.parent.create(recursive: true);
    if (await _temporary.exists()) await _temporary.delete();
    final handle = await _temporary.open(mode: FileMode.writeOnly);
    try {
      await handle.writeString(encoded);
      await handle.flush();
    } finally {
      await handle.close();
    }
    await _readDocument(_temporary);
    if (!stillCurrent()) {
      await _temporary.delete();
      return false;
    }
    await _temporary.rename(file.path);
    return true;
  }
}

class _OtaDiagnosticsDocument {
  const _OtaDiagnosticsDocument({this.latestUpload, this.lastVerification});

  final OtaUpdateDiagnostics? latestUpload;
  final OtaPostBootDiagnostics? lastVerification;

  Map<String, Object?> toJson() => <String, Object?>{
    'schema': otaUpdateDiagnosticsSchemaVersion,
    'latestUpload': latestUpload?.toJson(),
    'lastVerification': lastVerification?.toJson(),
  };
}
