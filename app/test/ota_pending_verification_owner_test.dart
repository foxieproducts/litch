import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/ota/ota_pending_verification_owner.dart';
import 'package:litch_mobile/src/services/ota/ota_post_reboot_verifier.dart';
import 'package:litch_mobile/src/services/ota/pending_ota_target_store.dart';

class _PublishedThenFailedStore implements OtaPendingTargetStore {
  _PublishedThenFailedStore(this.actual, {this.failSave = true});
  final OtaPendingTargetStore actual;
  final bool failSave;
  @override
  Future<OtaVerificationTarget?> load() => actual.load();
  @override
  Future<bool> clear(
    OtaVerificationTarget target, {
    bool Function()? stillValid,
  }) => actual.clear(target, stillValid: stillValid);
  @override
  Future<void> save(OtaVerificationTarget target) async {
    await actual.save(target);
    if (!failSave) return;
    throw const FileSystemException(
      'Publication completed before failure return',
    );
  }

  @override
  Future<void> replace(
    OtaVerificationTarget expected,
    OtaVerificationTarget target,
  ) async {
    await actual.replace(expected, target);
    throw const FileSystemException(
      'Replacement completed before failure return',
    );
  }
}

class _HeldClearStore implements OtaPendingTargetStore {
  _HeldClearStore(this.actual);
  final OtaPendingTargetStore actual;
  final entered = Completer<void>();
  final release = Completer<void>();

  @override
  Future<OtaVerificationTarget?> load() => actual.load();

  @override
  Future<void> save(OtaVerificationTarget target) => actual.save(target);

  @override
  Future<void> replace(
    OtaVerificationTarget expected,
    OtaVerificationTarget target,
  ) => actual.replace(expected, target);

  @override
  Future<bool> clear(
    OtaVerificationTarget target, {
    bool Function()? stillValid,
  }) async {
    entered.complete();
    await release.future;
    return actual.clear(target, stillValid: stillValid);
  }
}

void main() {
  test(
    'a link lost while storage clear is queued retains the pending file',
    () async {
      final directory = await Directory.systemTemp.createTemp(
        'litch-owner-intent-clear-',
      );
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/intent.json');
      final store = _HeldClearStore(FilePendingOtaTargetStore(file));
      final owner = OtaPendingVerificationOwner(store: store);
      final target = OtaVerificationTarget(
        deviceId: 'board',
        uploadConnectionToken: 7,
        version: '0.9.0-5',
        imageSha256: 'a' * 64,
        artifactSha256: 'b' * 64,
        attempt: const OtaAttemptIdentity(
          preBootNonce: 'fedcba9876543210',
          attempt: 1,
          sourceSlot: 0,
          sourceSector: 0,
          sourceSequence: 23,
          targetSlot: 1,
          targetSector: 1,
          expectedSequence: 24,
        ),
      );
      await owner.remember(target);
      var currentLink = true;
      final clearing = owner.clear(target, stillValid: () => currentLink);
      await store.entered.future;
      currentLink = false;
      store.release.complete();
      expect(await clearing, isFalse);
      expect(owner.pending, same(target));
      expect(owner.storageError, isNull);
      expect(await file.exists(), isTrue);
    },
  );

  test(
    'a delayed stale clear cannot erase a durably replaced target',
    () async {
      final directory = await Directory.systemTemp.createTemp(
        'litch-owner-replace-queued-',
      );
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/intent.json');
      final store = _HeldClearStore(FilePendingOtaTargetStore(file));
      final owner = OtaPendingVerificationOwner(store: store);
      final old = OtaVerificationTarget(
        deviceId: 'board-old',
        uploadConnectionToken: 7,
        version: '0.9.0-5',
        imageSha256: 'a' * 64,
        artifactSha256: 'b' * 64,
        attempt: const OtaAttemptIdentity(
          preBootNonce: 'fedcba9876543210',
          attempt: 1,
          sourceSlot: 0,
          sourceSector: 0,
          sourceSequence: 23,
          targetSlot: 1,
          targetSector: 1,
          expectedSequence: 24,
        ),
      );
      final replacement = OtaVerificationTarget(
        deviceId: 'board-new',
        uploadConnectionToken: 12,
        version: '1.0.6',
        imageSha256: 'c' * 64,
        artifactSha256: 'd' * 64,
        attempt: const OtaAttemptIdentity(
          preBootNonce: '0123456789abcdef',
          attempt: 2,
          sourceSlot: 1,
          sourceSector: 1,
          sourceSequence: 24,
          targetSlot: 0,
          targetSector: 0,
          expectedSequence: 25,
        ),
      );
      await owner.remember(old);
      var oldProofStillCurrent = true;
      final staleClear = owner.clear(
        old,
        stillValid: () => oldProofStillCurrent,
      );
      await store.entered.future;
      oldProofStillCurrent = false;
      final replacing = owner.remember(replacement, replacing: old);
      store.release.complete();
      expect(await staleClear, isFalse);
      await replacing;
      expect(owner.pending, same(replacement));
      expect(
        await FilePendingOtaTargetStore(file).load(),
        sameTarget(replacement),
      );
      expect(await owner.clear(old), isFalse);
      expect(owner.pending, same(replacement));
    },
  );

  test(
    'failed save return reloads published intent before allowing another update',
    () async {
      final directory = await Directory.systemTemp.createTemp(
        'litch-owner-intent-',
      );
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/intent.json');
      final owner = OtaPendingVerificationOwner(
        store: _PublishedThenFailedStore(FilePendingOtaTargetStore(file)),
      );
      final target = OtaVerificationTarget(
        deviceId: 'board',
        uploadConnectionToken: 7,
        version: '0.9.0-5',
        imageSha256: 'a' * 64,
        artifactSha256: 'b' * 64,
        attempt: const OtaAttemptIdentity(
          preBootNonce: 'fedcba9876543210',
          attempt: 1,
          sourceSlot: 0,
          sourceSector: 0,
          sourceSequence: 23,
          targetSlot: 1,
          targetSector: 1,
          expectedSequence: 24,
        ),
      );
      await expectLater(
        owner.remember(target),
        throwsA(isA<FileSystemException>()),
      );
      expect(owner.storageError, isNotNull);
      await owner.restore();
      final restored = owner.pending!;
      expect(restored.attempt!.expectedSequence, 24);
      expect(restored.uploadConnectionToken, -1);
      expect(owner.storageError, isNull);
      await expectLater(owner.remember(target), throwsA(isA<StateError>()));
      expect(await owner.clear(restored), isTrue);
      expect(await file.exists(), isFalse);
    },
  );

  test('replacement return failure reloads the durable successor', () async {
    final directory = await Directory.systemTemp.createTemp(
      'litch-owner-replace-published-',
    );
    addTearDown(() => directory.delete(recursive: true));
    final file = File('${directory.path}/intent.json');
    final store = _PublishedThenFailedStore(
      FilePendingOtaTargetStore(file),
      failSave: false,
    );
    final owner = OtaPendingVerificationOwner(store: store);
    final old = OtaVerificationTarget(
      deviceId: 'board-old',
      uploadConnectionToken: 7,
      version: '0.9.0-5',
      imageSha256: 'a' * 64,
      artifactSha256: 'b' * 64,
      attempt: const OtaAttemptIdentity(
        preBootNonce: 'fedcba9876543210',
        attempt: 1,
        sourceSlot: 0,
        sourceSector: 0,
        sourceSequence: 23,
        targetSlot: 1,
        targetSector: 1,
        expectedSequence: 24,
      ),
    );
    final replacement = OtaVerificationTarget(
      deviceId: 'board-new',
      uploadConnectionToken: 12,
      version: '1.0.6',
      imageSha256: 'c' * 64,
      artifactSha256: 'd' * 64,
      attempt: const OtaAttemptIdentity(
        preBootNonce: '0123456789abcdef',
        attempt: 2,
        sourceSlot: 1,
        sourceSector: 1,
        sourceSequence: 24,
        targetSlot: 0,
        targetSector: 0,
        expectedSequence: 25,
      ),
    );
    await owner.remember(old);
    await expectLater(
      owner.remember(replacement, replacing: old),
      throwsA(isA<FileSystemException>()),
    );
    expect(owner.storageError, isNotNull);
    await owner.restore();
    expect(owner.pending, sameTarget(replacement));
    expect(owner.storageError, isNull);
  });
}

Matcher sameTarget(OtaVerificationTarget expected) =>
    predicate<OtaVerificationTarget?>(
      (actual) =>
          actual != null &&
          actual.deviceId == expected.deviceId &&
          actual.version == expected.version &&
          actual.imageSha256 == expected.imageSha256 &&
          actual.artifactSha256 == expected.artifactSha256 &&
          actual.attempt?.attempt == expected.attempt?.attempt,
    );
