// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

import 'dart:typed_data';

/// Version 1 envelope inside an ordered Object stream. The outer stream
/// handles sequencing and repair. Every fragment carries at least one byte.
abstract final class ObjectFraming {
  static const version = 1;
  static const beginFlag = 1;
  static const endFlag = 2;
  static const beginHeaderBytes = 4;
  static const continuationHeaderBytes = 2;

  static List<Uint8List> encode(
    Uint8List bytes, {
    required int maximumBodyBytes,
    required int maximumBytes,
    int minimumBytes = 1,
  }) {
    if (minimumBytes < 1 ||
        bytes.length < minimumBytes ||
        bytes.length > maximumBytes ||
        bytes.length > 0xffff) {
      throw const FormatException('Invalid Object length.');
    }
    if (maximumBodyBytes <= beginHeaderBytes) {
      throw const FormatException('Object body is too small.');
    }
    final fragments = <Uint8List>[];
    var offset = 0;
    while (offset < bytes.length) {
      final first = offset == 0;
      final header = first ? beginHeaderBytes : continuationHeaderBytes;
      final count = (bytes.length - offset).clamp(1, maximumBodyBytes - header);
      final last = offset + count == bytes.length;
      final fragment = Uint8List(header + count);
      fragment[0] = version;
      fragment[1] = (first ? beginFlag : 0) | (last ? endFlag : 0);
      if (first) {
        ByteData.sublistView(
          fragment,
        ).setUint16(2, bytes.length, Endian.little);
      }
      fragment.setRange(header, fragment.length, bytes, offset);
      fragments.add(fragment);
      offset += count;
    }
    return fragments;
  }
}

/// Use one assembler per ordered source and clear it when the stream retires.
/// Opt into replacement only if a newer Begin supersedes the partial value.
final class ObjectAssembler {
  ObjectAssembler({
    required this.maximumBytes,
    this.minimumBytes = 1,
    this.replaceIncomplete = false,
  }) {
    if (minimumBytes < 1 ||
        minimumBytes > maximumBytes ||
        minimumBytes > 0xffff) {
      throw ArgumentError('Invalid Object length bounds.');
    }
  }

  final int minimumBytes;
  final int maximumBytes;
  final bool replaceIncomplete;
  Uint8List? _buffer;
  int _written = 0;

  void clear() {
    _buffer = null;
    _written = 0;
  }

  Never _invalid() {
    clear();
    throw const FormatException('Invalid Object fragment or boundary.');
  }

  Uint8List? accept(Uint8List fragment) {
    if (fragment.length <= ObjectFraming.continuationHeaderBytes ||
        fragment[0] != ObjectFraming.version) {
      _invalid();
    }
    final flags = fragment[1];
    if (flags & ~(ObjectFraming.beginFlag | ObjectFraming.endFlag) != 0) {
      _invalid();
    }
    final first = flags & ObjectFraming.beginFlag != 0;
    final last = flags & ObjectFraming.endFlag != 0;
    final header = first
        ? ObjectFraming.beginHeaderBytes
        : ObjectFraming.continuationHeaderBytes;
    if (fragment.length <= header) _invalid();
    if (first) {
      if (_buffer != null && !replaceIncomplete) _invalid();
      final size = ByteData.sublistView(fragment).getUint16(2, Endian.little);
      if (size < minimumBytes || size > maximumBytes) _invalid();
      _buffer = Uint8List(size);
      _written = 0;
    }
    final buffer = _buffer;
    final end = _written + fragment.length - header;
    if (buffer == null ||
        end > buffer.length ||
        last != (end == buffer.length)) {
      _invalid();
    }
    buffer.setRange(_written, end, fragment, header);
    _written = end;
    if (!last) return null;
    clear();
    return buffer;
  }
}

/// Group complete messages for submission without splitting their cancellation
/// boundaries. A single message may span more than one grant window. In that
/// case the session still owns one message and paces its fragments by credit.
Iterable<ObjectBatch<T>> objectBatches<T>(
  Iterable<List<T>> messages, {
  required int maximumFragments,
}) sync* {
  if (maximumFragments < 1) throw ArgumentError.value(maximumFragments);
  var fragments = <T>[];
  var ends = <int>[];
  var before = 0;
  for (final message in messages) {
    if (message.isEmpty) throw ArgumentError('Empty Object message.');
    if (fragments.isNotEmpty &&
        fragments.length + message.length > maximumFragments) {
      yield ObjectBatch._(fragments, ends, before);
      before += ends.length;
      fragments = <T>[];
      ends = <int>[];
    }
    fragments.addAll(message);
    ends.add(fragments.length);
  }
  if (fragments.isNotEmpty) yield ObjectBatch._(fragments, ends, before);
}

final class ObjectBatch<T> {
  ObjectBatch._(this.fragments, this.messageEnds, this._before);

  final List<T> fragments;
  final List<int> messageEnds;
  final int _before;

  /// Convert cumulative peer admission to whole-message progress. Ignore
  /// repeated and older watermarks, including after a retained replay.
  void Function(int, int)? observe(void Function(int)? onProgress) {
    if (onProgress == null) return null;
    var completed = 0;
    return (admitted, _) {
      final previous = completed;
      while (completed < messageEnds.length &&
          messageEnds[completed] <= admitted) {
        completed++;
      }
      if (completed != previous) onProgress(_before + completed);
    };
  }
}
