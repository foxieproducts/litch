// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:async';

/// Serializes mutations for one logical store. Failures are returned to the
/// caller without poisoning subsequent operations. Never await a nested run
/// from the same queue.
final class StorageQueue {
  Future<void> _tail = Future<void>.value();

  Future<T> run<T>(Future<T> Function() operation) {
    final result = _tail.then<T>((_) => operation());
    _tail = result.then<void>((_) {}, onError: (Object _, StackTrace _) {});
    return result;
  }
}

/// Select a validated preference value without overwriting rejected evidence.
/// Only malformed content permits fallback. Backend and programming errors
/// propagate. The caller decides what to do when neither value is usable.
({T? value, bool recovered, bool rejected}) recoverValue<T extends Object>({
  required String? current,
  required String? Function() previous,
  required T Function(String) decode,
}) {
  if (current != null) {
    try {
      return (value: decode(current), recovered: false, rejected: false);
    } on FormatException {
      // Try the last valid snapshot.
    }
  }
  final backup = previous();
  if (backup != null) {
    try {
      return (
        value: decode(backup),
        recovered: true,
        rejected: current != null,
      );
    } on FormatException {
      // Keep both values untouched for the consumer.
    }
  }
  return (
    value: null,
    recovered: false,
    rejected: current != null || backup != null,
  );
}

/// Validate both strings before rotating a key-value snapshot. A refused
/// backup blocks the primary write. Corrupt current values never become backups.
Future<void> saveValue({
  required String encoded,
  required String? current,
  required void Function(String) validate,
  required Future<bool> Function(String) writePrevious,
  required Future<bool> Function(String) writeCurrent,
  required String backupError,
  required String writeError,
}) async {
  validate(encoded);
  if (current != null) {
    bool valid = true;
    try {
      validate(current);
    } on FormatException {
      valid = false;
    }
    if (valid && !await writePrevious(current)) throw StateError(backupError);
  }
  if (!await writeCurrent(encoded)) throw StateError(writeError);
}
