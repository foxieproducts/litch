// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

/// On mobile and POSIX hosts an ENOENT plus an empty directory entry is
/// required. A dangling link, wrong type or inaccessible path is occupied.
Future<bool> confirmedMissing(File file) async {
  try {
    await file.length();
    return false;
  } on FileSystemException catch (error) {
    return error.osError?.errorCode == 2 &&
        await FileSystemEntity.type(file.path, followLinks: false) ==
            FileSystemEntityType.notFound;
  }
}

/// Reject non-files and verify deletion. No recursive deletion or link traversal.
Future<void> removeFile(File file) async {
  if (await confirmedMissing(file)) return;
  if (await FileSystemEntity.type(file.path, followLinks: false) !=
      FileSystemEntityType.file) {
    throw FileSystemException('Expected a regular file.', file.path);
  }
  await file.delete();
  if (!await confirmedMissing(file)) {
    throw FileSystemException(
      'File deletion could not be verified.',
      file.path,
    );
  }
}

/// Check the bound on the open descriptor. Reject short reads and growth
/// instead of accepting a truncated prefix or allocating an unbounded buffer.
Future<Uint8List> readBounded(
  File file,
  int maximumBytes, {
  int minimumBytes = 0,
}) async {
  if (minimumBytes < 0 || maximumBytes < minimumBytes) {
    throw ArgumentError('Invalid storage bounds');
  }
  final handle = await file.open();
  try {
    final length = await handle.length();
    if (length < minimumBytes || length > maximumBytes) {
      throw const FormatException('Stored record size is invalid.');
    }
    final bytes = Uint8List(length);
    var offset = 0;
    while (offset < length) {
      final n = await handle.readInto(bytes, offset);
      if (n == 0) throw FileSystemException('Short read.', file.path);
      offset += n;
    }
    if (await handle.readByte() != -1) {
      throw FileSystemException('Record changed while reading.', file.path);
    }
    return bytes;
  } finally {
    await handle.close();
  }
}

Future<Map<String, Object?>> readJsonObject(File file, int maximumBytes) async {
  final bytes = await readBounded(file, maximumBytes, minimumBytes: 1);
  final value = jsonDecode(utf8.decode(bytes));
  if (value is! Map<String, Object?>) {
    throw const FormatException('Expected a stored JSON object.');
  }
  return value;
}

/// Return the first valid record and its source. Never repair during a read.
/// Applications separately distinguish confirmed absence from rejected data.
Future<({T value, File source})?> readFirstValid<T extends Object>(
  Iterable<File> files,
  Future<T> Function(File) read,
) async {
  for (final file in files) {
    try {
      return (value: await read(file), source: file);
    } on FormatException {
      // Preserve malformed records for diagnosis.
    } on FileSystemException {
      // An inaccessible file is not proof of absence.
    }
  }
  return null;
}

/// One writer per target, serialized by the caller. The sibling rename is the
/// publication point. These operations do not promise directory fsync.
final class StagedFile {
  const StagedFile(this.target);
  final File target;
  File get temporary => File('${target.path}.tmp');

  /// For an intent, even a failed or interrupted write is authority. Reserve
  /// the temporary name exclusively and never clean it up on failure.
  Future<void> createIntent(List<int> bytes) => _publishIntent(bytes, null);

  /// A successor must revalidate the authoritative primary after flushing
  /// the stage. Rejection deliberately retains both files for recovery.
  Future<void> replaceIntent(
    List<int> bytes, {
    required Future<void> Function() verifyPrimary,
  }) => _publishIntent(bytes, verifyPrimary);

  Future<void> _publishIntent(
    List<int> bytes,
    Future<void> Function()? verifyPrimary,
  ) async {
    final stage = temporary;
    await stage.create(exclusive: true);
    await _write(stage, bytes);
    if (verifyPrimary != null) {
      await verifyPrimary();
    } else if (!await confirmedMissing(target)) {
      throw FileSystemException('An intent already exists.', target.path);
    }
    await stage.rename(target.path);
  }

  /// Failed ordinary writes discard their scratch bytes. When a backup is
  /// requested, validate the proposed record and the old primary before
  /// replacing the last good copy. A corrupt primary cannot poison it.
  Future<void> replace(
    List<int> bytes, {
    Future<void> Function(File)? validate,
    File? previous,
    Future<void> Function()? beforePublish,
  }) async {
    final stage = temporary;
    if (previous != null &&
        (validate == null ||
            previous.path == target.path ||
            previous.path == stage.path ||
            '${previous.path}.tmp' == target.path)) {
      throw ArgumentError('A distinct backup and validator are required.');
    }
    await _prepare(stage);
    try {
      await _write(stage, bytes);
      if (validate != null) await validate(stage);
      if (previous != null) await _backup(previous, validate!);
      if (beforePublish != null) await beforePublish();
      await stage.rename(target.path);
    } finally {
      if (await stage.exists()) await stage.delete();
    }
  }

  static Future<void> _prepare(File stage) async {
    // Refuse to truncate through a link, including a dangling link.
    final type = await FileSystemEntity.type(stage.path, followLinks: false);
    if (type != FileSystemEntityType.notFound &&
        type != FileSystemEntityType.file) {
      throw FileSystemException('Invalid staging path.', stage.path);
    }
  }

  static Future<void> _write(File stage, List<int> bytes) async {
    await stage.writeAsBytes(bytes, flush: true);
    if (await stage.length() != bytes.length) {
      throw FileSystemException('Incomplete staged write.', stage.path);
    }
  }

  Future<void> _backup(
    File previous,
    Future<void> Function(File) validate,
  ) async {
    if (!await target.exists()) return;
    try {
      await validate(target);
    } on FormatException {
      return;
    } on FileSystemException {
      return;
    }
    // Never copy directly over the last good version. A failed copy or
    // readback leaves both the primary and the previous backup untouched.
    final scratch = StagedFile(previous).temporary;
    await _prepare(scratch);
    try {
      await target.copy(scratch.path);
      await validate(scratch);
      await scratch.rename(previous.path);
    } finally {
      if (await scratch.exists()) await scratch.delete();
    }
  }
}
