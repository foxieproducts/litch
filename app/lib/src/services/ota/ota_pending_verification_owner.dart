import 'dart:async';
import 'dart:io';

import 'package:path_provider/path_provider.dart';

import 'ota_post_reboot_verifier.dart';
import 'pending_ota_target_store.dart';

/// One pending update survives screens, native retirement and process death.
class OtaPendingVerificationOwner {
  OtaPendingVerificationOwner({OtaPendingTargetStore? store}) : _store = store;

  OtaPendingTargetStore? _store;
  Future<void>? _loading;
  bool _loaded = false;
  OtaVerificationTarget? _pending;
  bool _finalizationAcknowledged = false;
  ({OtaVerificationTarget target, OtaPostRebootDifferentImage result})? _failed;
  Object? storageError;
  Future<void> _mutationTail = Future<void>.value();

  OtaVerificationTarget? get pending => _pending;
  bool get finalizationAcknowledged => _finalizationAcknowledged;
  ({OtaVerificationTarget target, OtaPostRebootDifferentImage result})?
  get failed => _failed;

  Future<OtaPendingTargetStore> _resolveStore() async {
    if (_store case final store?) return store;
    final directory = await getApplicationSupportDirectory();
    return _store ??= FilePendingOtaTargetStore(
      File('${directory.path}/pending_firmware_update.json'),
    );
  }

  Future<void> restore() async {
    if (_loaded) return;
    if (_loading case final loading?) return loading;
    final work = _load();
    _loading = work;
    try {
      await work;
    } finally {
      _loading = null;
    }
  }

  Future<void> _load() async {
    try {
      final store = await _resolveStore();
      _pending = await store.load();
      _finalizationAcknowledged = false;
      _loaded = true;
      storageError = null;
    } catch (error) {
      storageError = error;
      rethrow;
    }
  }

  Future<void> remember(
    OtaVerificationTarget target, {
    OtaVerificationTarget? replacing,
  }) => _serialize(() async {
    await restore();
    final current = _pending;
    if (current != null &&
        (replacing == null || !identical(current, replacing))) {
      throw StateError('An update is still awaiting verification.');
    }
    final store = await _resolveStore();
    try {
      if (current == null) {
        await store.save(target);
      } else {
        await store.replace(current, target);
      }
    } catch (error) {
      // A failed return may follow publication. Reload the actual file before
      // permitting another attempt; absence is never inferred from an error.
      _loaded = false;
      storageError = error;
      rethrow;
    }
    _pending = target;
    _finalizationAcknowledged = false;
    _failed = null;
    storageError = null;
  });

  void acknowledgeFinalization(int uploadConnectionToken) {
    if (_pending?.uploadConnectionToken == uploadConnectionToken) {
      _finalizationAcknowledged = true;
    }
  }

  Future<bool> clear(
    OtaVerificationTarget target, {
    bool Function()? stillValid,
  }) => _serialize(() => _clear(target, stillValid: stillValid));

  Future<bool> _clear(
    OtaVerificationTarget target, {
    bool Function()? stillValid,
  }) async {
    await restore();
    if (!identical(_pending, target) || (stillValid != null && !stillValid())) {
      return false;
    }
    final store = await _resolveStore();
    try {
      final removed = await store.clear(target, stillValid: stillValid);
      if (!removed) return false;
    } catch (error) {
      storageError = error;
      rethrow;
    }
    _pending = null;
    _finalizationAcknowledged = false;
    storageError = null;
    return true;
  }

  Future<void> resolveFailure(
    OtaVerificationTarget target,
    OtaPostRebootDifferentImage result, {
    bool Function()? stillValid,
  }) => _serialize(() async {
    if (!await _clear(target, stillValid: stillValid)) {
      throw StateError('The pending update changed during verification.');
    }
    _failed = (target: target, result: result);
  });

  Future<T> _serialize<T>(Future<T> Function() operation) {
    final previous = _mutationTail;
    final release = Completer<void>();
    _mutationTail = release.future;
    return () async {
      try {
        await previous;
        return await operation();
      } finally {
        release.complete();
      }
    }();
  }
}
